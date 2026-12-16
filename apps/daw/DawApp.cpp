#include "DawApp.h"

#include "Theme.h"

#include "rgsdaw/core/Version.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>

namespace rgsdaw::app {

namespace {

std::filesystem::path AssetsDir() {
    const char* base = SDL_GetBasePath(); // folder of the executable, owned by SDL
    return std::filesystem::path(base != nullptr ? base : "") / "assets";
}

float DbToLinear(float db) { return std::pow(10.0f, db / 20.0f); }

constexpr double kMeterFrameSeconds = 1.0 / 30.0;
constexpr float kMeterFallDbPerSecond = 24.0f;
constexpr std::size_t kPickerRows = 10;

model::KeyChord ToChord(const SDL_KeyboardEvent& key) {
    std::uint8_t mods = model::kModNone;
    if (key.mod & (SDL_KMOD_CTRL | SDL_KMOD_GUI)) mods |= model::kModCtrl; // Cmd on macOS
    if (key.mod & SDL_KMOD_SHIFT) mods |= model::kModShift;
    if (key.mod & SDL_KMOD_ALT) mods |= model::kModAlt;
    return {static_cast<std::uint32_t>(key.key), mods};
}

} // namespace

DawApp::DawApp(AppOptions options) : options_(options) {}

DawApp::~DawApp() {
    if (device_) {
        device_->Stop(); // no audio callbacks after this
    }
    regular_.reset();
    bold_.reset();
    renderer_.reset();
    if (window_ != nullptr) {
        SDL_DestroyWindow(window_);
    }
    SDL_Quit();
}

// --- AppServices -------------------------------------------------------------

void DawApp::TogglePlay() {
    if (engine_.IsPlaying()) {
        engine_.Stop();
    } else {
        engine_.Play();
        lastMeterTime_ = static_cast<double>(SDL_GetTicksNS()) * 1e-9;
    }
}

bool DawApp::IsPlaying() const { return engine_.IsPlaying(); }

void DawApp::OpenPalette() {
    std::vector<PickerItem> items;
    for (const model::Command* c : controller_.Commands().Search("")) {
        if (c->id == "app.palette") continue;
        std::string hint = c->keys.empty() ? std::string() : model::ToLabel(c->keys.front());
        const std::string id = c->id;
        items.push_back({c->title, hint, [this, id] { controller_.Commands().Run(id); }});
    }
    picker_.Open("Run a command", std::move(items));
    SDL_StartTextInput(window_);
}

void DawApp::Quit() { running_ = false; }

// --- Setup -------------------------------------------------------------------

bool DawApp::Init(std::string& error) {
    SDL_SetAppMetadata("RGS-DAW", "0.0.1", "com.squashedbuggames.rgsdaw");
    if (!SDL_Init(SDL_INIT_VIDEO)) {
        error = std::string("SDL_Init failed: ") + SDL_GetError();
        return false;
    }
    window_ = SDL_CreateWindow(std::string(core::VersionString()).c_str(), 1280, 720,
                               SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY | SDL_WINDOW_HIDDEN);
    if (window_ == nullptr) {
        error = std::string("cannot create window: ") + SDL_GetError();
        return false;
    }
    renderer_ = ui::Renderer::CreateForWindow(window_, error);
    if (!renderer_) {
        return false;
    }
    const auto fonts = AssetsDir() / "fonts";
    regular_ = text_.LoadFont(fonts / "Inter-Regular.ttf", error);
    bold_ = text_.LoadFont(fonts / "Inter-SemiBold.ttf", error);
    if (!regular_ || !bold_) {
        return false;
    }

    // A new project starts with one track, and that isn't an undo step.
    controller_.AddTrack();
    undo_ = model::UndoStack(undo_.Document());
    controller_.FixSelection();

    if (!options_.noAudio) {
        StartAudio();
    }
    SyncWithDocument();
    UpdateScale();
    SDL_StopTextInput(window_);
    SDL_ShowWindow(window_);
    return true;
}

void DawApp::StartAudio() {
    device_ = audio::CreateJackDevice("RGS-DAW");
    std::string error;
    if (!device_->Start(engine_, error)) {
        audioStatus_ = "No audio: " + error;
        audioRunning_ = false;
        return;
    }
    char text[96];
    std::snprintf(text, sizeof(text), "%s %.0f Hz, %u frames", device_->Name().c_str(), device_->SampleRate(),
                  device_->BlockFrames());
    audioStatus_ = text;
    audioRunning_ = true;
}

// Rebuilds what depends on the document whenever it changed.
void DawApp::SyncWithDocument() {
    if (syncedVersion_ == undo_.Version()) {
        return;
    }
    syncedVersion_ = undo_.Version();
    controller_.FixSelection();
    PushGraph();
    DamageAll();
}

void DawApp::PushGraph() {
    auto graph = std::make_unique<audio::RenderGraph>();
    graph->sampleRate = device_ ? device_->SampleRate() : 48000.0;
    graph->maxBlockFrames = 2048;
    for (const model::Track& track : undo_.Document().tracks) {
        audio::TrackNode node;
        node.id = track.id;
        node.toneHz = track.toneHz;
        node.toneLevel = 0.2f;
        node.gain = DbToLinear(track.gainDb);
        node.muted = track.muted;
        graph->tracks.push_back(node);
    }
    graph->Prepare();
    engine_.SetGraph(std::move(graph));
}

void DawApp::UpdateScale() {
    SDL_GetWindowSizeInPixels(window_, &pixelWidth_, &pixelHeight_);
    const float scale = SDL_GetWindowDisplayScale(window_);
    scale_ = scale > 0.0f ? scale : 1.0f;
    DamageAll();
}

void DawApp::DamageAll() {
    damage_.AddAll(static_cast<float>(pixelWidth_), static_cast<float>(pixelHeight_));
}

// --- Input -------------------------------------------------------------------

void DawApp::HandlePickerKey(const SDL_Event& event) {
    switch (event.key.key) {
    case SDLK_ESCAPE: picker_.Close(); break;
    case SDLK_RETURN:
    case SDLK_KP_ENTER: picker_.Choose(); break;
    case SDLK_UP: picker_.Move(-1); break;
    case SDLK_DOWN: picker_.Move(+1); break;
    case SDLK_BACKSPACE: picker_.Backspace(); break;
    default: return;
    }
    if (!picker_.IsOpen()) {
        SDL_StopTextInput(window_);
    }
    DamageAll();
}

void DawApp::HandleKey(const SDL_Event& event) {
    if (picker_.IsOpen()) {
        HandlePickerKey(event);
        return;
    }
    const model::KeyChord chord = ToChord(event.key);
    if (event.key.repeat) {
        // Only continuous actions repeat (selection and gain), not toggles.
        const model::Command* c = controller_.Commands().FindByKey(chord);
        if (c == nullptr || (c->id.rfind("track.gain_", 0) != 0 && c->id.rfind("track.select_", 0) != 0)) {
            return;
        }
    }
    const auto selectedBefore = controller_.SelectedTrack();
    const bool wasPlaying = engine_.IsPlaying();
    if (!controller_.Commands().RunKey(chord)) {
        return; // no command for this key: nothing changed, nothing to redraw
    }
    if (picker_.IsOpen() || selectedBefore != controller_.SelectedTrack() || wasPlaying != engine_.IsPlaying()) {
        DamageAll();
    }
    SyncWithDocument();
}

void DawApp::HandleEvent(const SDL_Event& event) {
    switch (event.type) {
    case SDL_EVENT_QUIT:
    case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
        running_ = false;
        break;
    case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
    case SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED:
        UpdateScale();
        break;
    case SDL_EVENT_WINDOW_EXPOSED:
        DamageAll();
        break;
    case SDL_EVENT_KEY_DOWN:
        HandleKey(event);
        break;
    case SDL_EVENT_TEXT_INPUT:
        if (picker_.IsOpen()) {
            picker_.Type(event.text.text);
            DamageAll();
        }
        break;
    default:
        break;
    }
}

// Meter: shows peaks immediately and falls off smoothly. Damages only the
// meter area, and only while there is something to show.
void DawApp::UpdateMeter(double now) {
    const double dt = std::min(0.25, now - lastMeterTime_);
    lastMeterTime_ = now;
    const audio::MeterReading reading = engine_.ReadMeter();
    const float fall = DbToLinear(-kMeterFallDbPerSecond * static_cast<float>(dt));
    const float left = std::max(reading.peakLeft, meterLeft_ * fall);
    const float right = std::max(reading.peakRight, meterRight_ * fall);
    const float newLeft = left < 0.001f ? 0.0f : left;
    const float newRight = right < 0.001f ? 0.0f : right;
    if (newLeft != meterLeft_ || newRight != meterRight_) {
        meterLeft_ = newLeft;
        meterRight_ = newRight;
        damage_.Add(ComputeLayout().meter);
    }
}

// --- Drawing -----------------------------------------------------------------

DawApp::Layout DawApp::ComputeLayout() const {
    const float s = scale_;
    const float w = static_cast<float>(pixelWidth_);
    const float h = static_cast<float>(pixelHeight_);
    const float pad = std::round(theme::kPadding * s);
    Layout l;
    l.header = {0, 0, w, std::round(theme::kHeaderHeight * s)};
    l.status = {0, h - std::round(theme::kStatusHeight * s), w, std::round(theme::kStatusHeight * s)};
    const float meterW = std::round(140 * s);
    const float transportW = std::round(110 * s);
    l.meter = {w - pad - transportW - pad - meterW, l.header.y + std::round(12 * s), meterW,
               l.header.h - std::round(24 * s)};
    l.tracks = {pad, l.header.Bottom() + pad, w - 2 * pad, l.status.y - l.header.Bottom() - 2 * pad};
    l.trackHeight = std::round(theme::kTrackHeight * s);
    l.trackGap = std::round(6 * s);
    return l;
}

void DawApp::DrawFrame() {
    const float s = scale_;
    const Layout l = ComputeLayout();
    const ui::Point white = text_.Atlas().WhiteUv();
    regular_->SetPixelSize(theme::kFontSize * s);
    bold_->SetPixelSize(theme::kTitleFontSize * s);
    const float pad = std::round(theme::kPadding * s);
    const float line = std::max(1.0f, std::round(s));
    auto centredY = [](const ui::Rect& r, const ui::Font& f) { return std::round(r.y + (r.h - f.LineHeight()) * 0.5f); };

    list_.Clear();
    list_.AddRect({0, 0, static_cast<float>(pixelWidth_), static_cast<float>(pixelHeight_)}, theme::kBackground, white);

    // Header: app name, project name, master meter, transport state.
    list_.AddRect(l.header, theme::kPanel, white);
    list_.AddRect({0, l.header.Bottom() - line, l.header.w, line}, theme::kBorder, white);
    const float nameW = bold_->Draw(list_, {pad, centredY(l.header, *bold_)}, "RGS-DAW", theme::kAccent);
    regular_->Draw(list_, {pad + nameW + pad, centredY(l.header, *regular_)}, undo_.Document().name, theme::kText);

    list_.AddRect(l.meter, theme::kBackground, white);
    const float barGap = line;
    const float barH = std::floor((l.meter.h - barGap) * 0.5f);
    auto drawBar = [&](float level, float y) {
        const float db = level > 0.0f ? 20.0f * std::log10(level) : -60.0f;
        const float fraction = std::clamp((db + 60.0f) / 60.0f, 0.0f, 1.0f);
        const ui::Color c = db > -0.5f ? theme::kMeterClip : (db > -12.0f ? theme::kMeterHigh : theme::kMeterLow);
        list_.AddRect({l.meter.x, y, std::round(l.meter.w * fraction), barH}, c, white);
    };
    drawBar(meterLeft_, l.meter.y);
    drawBar(meterRight_, l.meter.y + barH + barGap);

    const bool playing = engine_.IsPlaying();
    const char* transport = playing ? "PLAYING" : "STOPPED";
    const float transportW = bold_->Measure(transport);
    const float dot = std::round(10 * s);
    const float transportX = l.header.Right() - pad - transportW;
    list_.AddRect({transportX - dot - std::round(8 * s), std::round(l.header.y + (l.header.h - dot) * 0.5f), dot, dot},
                  playing ? theme::kGood : theme::kTextDim, white);
    bold_->Draw(list_, {transportX, centredY(l.header, *bold_)}, transport, playing ? theme::kGood : theme::kTextDim);

    // Tracks.
    const auto& tracks = undo_.Document().tracks;
    float y = l.tracks.y;
    for (const model::Track& track : tracks) {
        const ui::Rect row{l.tracks.x, y, l.tracks.w, l.trackHeight};
        if (row.Bottom() > l.tracks.Bottom()) break;
        const bool selected = controller_.SelectedTrack() == track.id;
        list_.AddRect(row, theme::kPanelRaised, white);
        list_.AddFrame(row, selected ? std::round(2 * s) : line, selected ? theme::kAccent : theme::kBorder, white);
        float x = row.x + pad;
        x += bold_->Draw(list_, {x, centredY(row, *bold_)}, track.name, theme::kText) + 2 * pad;
        char source[64];
        std::snprintf(source, sizeof(source), "Test tone %.0f Hz", static_cast<double>(track.toneHz));
        x += regular_->Draw(list_, {x, centredY(row, *regular_)}, source, theme::kTextDim) + 2 * pad;
        char gain[32];
        std::snprintf(gain, sizeof(gain), "%+.1f dB", static_cast<double>(track.gainDb));
        const float gainW = regular_->Measure("-60.0 dB");
        regular_->Draw(list_, {x, centredY(row, *regular_)}, gain, theme::kText);
        x += gainW + 2 * pad;
        const ui::Rect muteBox{x, row.y + pad, std::round(28 * s), row.h - 2 * pad};
        list_.AddRect(muteBox, track.muted ? theme::kWarning : theme::kPanel, white);
        const float mW = bold_->Measure("M");
        bold_->Draw(list_, {std::round(muteBox.x + (muteBox.w - mW) * 0.5f), centredY(muteBox, *bold_)}, "M",
                    track.muted ? theme::kBackground : theme::kTextDim);
        x = muteBox.Right() + 2 * pad;
        const ui::Rect slot{x, row.y + pad, std::round(220 * s), row.h - 2 * pad};
        list_.AddRect(slot, theme::kPanel, white);
        const std::string slotText = track.plugin ? track.plugin->name : "No plugin   (P to add)";
        regular_->Draw(list_, {slot.x + pad, centredY(slot, *regular_)}, slotText,
                       track.plugin ? theme::kText : theme::kTextDim);
        y += l.trackHeight + l.trackGap;
    }
    if (tracks.empty()) {
        const char* empty = "No tracks. Ctrl+T adds one.";
        regular_->Draw(list_, {l.tracks.x, l.tracks.y}, empty, theme::kTextDim);
    }

    // Status bar: last undoable action, audio, GPU.
    list_.AddRect(l.status, theme::kPanel, white);
    list_.AddRect({0, l.status.y, l.status.w, line}, theme::kBorder, white);
    const std::string undoHint = undo_.CanUndo() ? "Ctrl+Z: " + undo_.UndoName() : "Nothing to undo";
    char status[384];
    std::snprintf(status, sizeof(status), "Ctrl+K commands   |   %s   |   %s   |   GPU: %s   |   %.0f%%", undoHint.c_str(),
                  audioStatus_.c_str(), renderer_->DriverName().c_str(), static_cast<double>(s * 100.0f));
    regular_->Draw(list_, {pad, centredY(l.status, *regular_)}, status,
                   audioRunning_ ? theme::kTextDim : theme::kWarning);

    if (picker_.IsOpen()) {
        DrawPicker(s, pad);
    }

    if (renderer_->Render(list_, text_.Atlas(), damage_.Bounds(), pixelWidth_, pixelHeight_)) {
        ++framesDrawn_;
    }
    damage_.Clear();
}

void DawApp::DrawPicker(float s, float pad) {
    const ui::Point white = text_.Atlas().WhiteUv();
    const float w = static_cast<float>(pixelWidth_);
    const float h = static_cast<float>(pixelHeight_);
    list_.AddRect({0, 0, w, h}, {0, 0, 0, 120}, white); // dim the app behind

    const float rowH = std::round(30 * s);
    const float boxW = std::min(w - 2 * pad, std::round(560 * s));
    const std::size_t rows = std::min<std::size_t>(picker_.VisibleCount(), kPickerRows);
    const float boxH = rowH * static_cast<float>(rows + 1) + 3 * pad;
    const ui::Rect box{std::round((w - boxW) * 0.5f), std::round(h * 0.12f), boxW, boxH};
    list_.AddRect(box, theme::kPanelRaised, white);
    list_.AddFrame(box, std::max(1.0f, std::round(s)), theme::kBorder, white);

    const ui::Rect input{box.x + pad, box.y + pad, box.w - 2 * pad, rowH};
    list_.AddRect(input, theme::kBackground, white);
    const float textY = std::round(input.y + (input.h - regular_->LineHeight()) * 0.5f);
    const std::string& query = picker_.Query();
    const float typed = query.empty()
        ? regular_->Draw(list_, {input.x + pad, textY}, picker_.Prompt() + "...", theme::kTextDim) * 0.0f
        : regular_->Draw(list_, {input.x + pad, textY}, query, theme::kText);
    list_.AddRect({input.x + pad + typed + 1, input.y + std::round(6 * s), std::max(1.0f, std::round(s)),
                   input.h - std::round(12 * s)},
                  theme::kAccent, white); // caret

    // Scroll so the selected row is always visible.
    const auto selected = static_cast<std::size_t>(picker_.Selected());
    const std::size_t first = selected >= rows ? selected - rows + 1 : 0;
    float y = input.Bottom() + pad;
    for (std::size_t i = first; i < first + rows; ++i) {
        const PickerItem& item = picker_.Visible(i);
        const ui::Rect row{box.x + pad, y, box.w - 2 * pad, rowH};
        if (static_cast<int>(i) == picker_.Selected()) {
            list_.AddRect(row, theme::kSelection, white);
        }
        const float rowTextY = std::round(row.y + (row.h - regular_->LineHeight()) * 0.5f);
        regular_->Draw(list_, {row.x + pad, rowTextY}, item.title, theme::kText);
        if (!item.hint.empty()) {
            const float hintW = regular_->Measure(item.hint);
            regular_->Draw(list_, {row.Right() - pad - hintW, rowTextY}, item.hint, theme::kTextDim);
        }
        y += rowH;
    }
    if (rows == 0) {
        regular_->Draw(list_, {box.x + 2 * pad, y + std::round(6 * s)}, "No matches", theme::kTextDim);
    }
}

// --- Loop --------------------------------------------------------------------

int DawApp::Run() {
    std::string error;
    if (!Init(error)) {
        std::fprintf(stderr, "RGS-DAW: %s\n", error.c_str());
        return 1;
    }

    while (running_) {
        // The meter animates while playing or while it is still falling;
        // otherwise the loop sleeps until an event arrives.
        const bool animating = engine_.IsPlaying() || meterLeft_ > 0.0f || meterRight_ > 0.0f;
        if (damage_.Empty()) {
            SDL_Event event;
            const bool got = animating
                ? SDL_WaitEventTimeout(&event, static_cast<Sint32>(kMeterFrameSeconds * 1000))
                : SDL_WaitEvent(&event);
            if (got) {
                HandleEvent(event);
            }
        }
        SDL_Event event;
        while (SDL_PollEvent(&event)) {
            HandleEvent(event);
        }
        if (!running_) {
            break;
        }
        SyncWithDocument();
        engine_.CollectGarbage();
        if (animating) {
            UpdateMeter(static_cast<double>(SDL_GetTicksNS()) * 1e-9);
        }
        if (!damage_.Empty()) {
            DrawFrame();
            if (options_.exitAfterFirstFrame && framesDrawn_ > 0) {
                std::printf("FIRST_FRAME\n");
                std::fflush(stdout);
                running_ = false;
            }
        }
    }

    if (options_.printStats) {
        std::printf("frames drawn: %llu\n", static_cast<unsigned long long>(framesDrawn_));
        std::printf("audio blocks: %llu, xruns: %llu\n", static_cast<unsigned long long>(engine_.BlocksProcessed()),
                    static_cast<unsigned long long>(device_ ? device_->XrunCount() : 0));
        std::printf("tracks: %zu, undo steps: %zu\n", undo_.Document().tracks.size(), undo_.UndoDepth());
    }
    return 0;
}

} // namespace rgsdaw::app
