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

constexpr float kMinGainDb = -60.0f;
constexpr float kMaxGainDb = 6.0f;
constexpr double kMeterFrameSeconds = 1.0 / 30.0;
constexpr float kMeterFallDbPerSecond = 24.0f;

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
    if (!options_.noAudio) {
        StartAudio();
    }
    UpdateScale();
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
    PushGraph();
}

void DawApp::PushGraph() {
    auto graph = std::make_unique<audio::RenderGraph>();
    graph->sampleRate = device_ ? device_->SampleRate() : 48000.0;
    graph->maxBlockFrames = 2048;
    audio::TrackNode node;
    node.id = track_.id;
    node.toneHz = track_.toneHz;
    node.toneLevel = 0.2f;
    node.gain = DbToLinear(track_.gainDb);
    node.muted = track_.muted;
    graph->tracks.push_back(node);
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

void DawApp::HandleKey(const SDL_Event& event) {
    switch (event.key.key) {
    case SDLK_SPACE:
        if (engine_.IsPlaying()) {
            engine_.Stop();
        } else {
            engine_.Play();
            lastMeterTime_ = static_cast<double>(SDL_GetTicksNS()) * 1e-9;
        }
        break;
    case SDLK_M:
        track_.muted = !track_.muted;
        PushGraph();
        break;
    case SDLK_UP:
        track_.gainDb = std::min(kMaxGainDb, track_.gainDb + 1.0f);
        PushGraph();
        break;
    case SDLK_DOWN:
        track_.gainDb = std::max(kMinGainDb, track_.gainDb - 1.0f);
        PushGraph();
        break;
    default:
        return; // unknown key: nothing changed, nothing to redraw
    }
    DamageAll();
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
        if (!event.key.repeat || event.key.key == SDLK_UP || event.key.key == SDLK_DOWN) {
            HandleKey(event);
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

DawApp::Layout DawApp::ComputeLayout() const {
    const float s = scale_;
    const float w = static_cast<float>(pixelWidth_);
    const float h = static_cast<float>(pixelHeight_);
    const float pad = std::round(theme::kPadding * s);
    Layout l;
    l.header = {0, 0, w, std::round(theme::kHeaderHeight * s)};
    l.status = {0, h - std::round(theme::kStatusHeight * s), w, std::round(theme::kStatusHeight * s)};
    l.track = {pad, l.header.Bottom() + pad, w - 2 * pad, std::round(theme::kTrackHeight * s)};
    const float meterW = std::round(160 * s);
    l.meter = {l.track.Right() - meterW - pad, l.track.y + pad, meterW, l.track.h - 2 * pad};
    return l;
}

void DawApp::DrawFrame() {
    const float s = scale_;
    const Layout l = ComputeLayout();
    const ui::Point white = text_.Atlas().WhiteUv();
    regular_->SetPixelSize(theme::kFontSize * s);
    bold_->SetPixelSize(theme::kTitleFontSize * s);
    const float pad = std::round(theme::kPadding * s);
    auto centredY = [](const ui::Rect& r, const ui::Font& f) { return std::round(r.y + (r.h - f.LineHeight()) * 0.5f); };

    list_.Clear();
    list_.AddRect({0, 0, static_cast<float>(pixelWidth_), static_cast<float>(pixelHeight_)}, theme::kBackground, white);

    // Header: app name, project name, transport state.
    list_.AddRect(l.header, theme::kPanel, white);
    list_.AddRect({0, l.header.Bottom() - s, l.header.w, s}, theme::kBorder, white);
    const float nameW = bold_->Draw(list_, {pad, centredY(l.header, *bold_)}, "RGS-DAW", theme::kAccent);
    regular_->Draw(list_, {pad + nameW + pad, centredY(l.header, *regular_)}, "Untitled project", theme::kText);
    const bool playing = engine_.IsPlaying();
    const char* transport = playing ? "PLAYING" : "STOPPED";
    const float transportW = bold_->Measure(transport);
    const float dot = std::round(10 * s);
    const float transportX = l.header.Right() - pad - transportW;
    list_.AddRect({transportX - dot - std::round(8 * s), std::round(l.header.y + (l.header.h - dot) * 0.5f), dot, dot},
                  playing ? theme::kGood : theme::kTextDim, white);
    bold_->Draw(list_, {transportX, centredY(l.header, *bold_)}, transport, playing ? theme::kGood : theme::kTextDim);

    // Track row: name, source, gain, mute, meter.
    list_.AddRect(l.track, theme::kPanelRaised, white);
    list_.AddFrame(l.track, std::max(1.0f, std::round(s)), theme::kBorder, white);
    float x = l.track.x + pad;
    x += bold_->Draw(list_, {x, centredY(l.track, *bold_)}, track_.name, theme::kText) + 2 * pad;
    char source[64];
    std::snprintf(source, sizeof(source), "Test tone %.0f Hz", static_cast<double>(track_.toneHz));
    x += regular_->Draw(list_, {x, centredY(l.track, *regular_)}, source, theme::kTextDim) + 2 * pad;
    char gain[32];
    std::snprintf(gain, sizeof(gain), "%+.1f dB", static_cast<double>(track_.gainDb));
    x += regular_->Draw(list_, {x, centredY(l.track, *regular_)}, gain, theme::kText) + 2 * pad;
    const ui::Rect muteBox{x, l.track.y + pad, std::round(28 * s), l.track.h - 2 * pad};
    list_.AddRect(muteBox, track_.muted ? theme::kWarning : theme::kPanel, white);
    const float mW = bold_->Measure("M");
    bold_->Draw(list_, {std::round(muteBox.x + (muteBox.w - mW) * 0.5f), centredY(muteBox, *bold_)}, "M",
                track_.muted ? theme::kBackground : theme::kTextDim);

    // Stereo meter: -60 dB to 0 dB, two bars.
    list_.AddRect(l.meter, theme::kBackground, white);
    const float barGap = std::max(1.0f, std::round(2 * s));
    const float barH = (l.meter.h - barGap) * 0.5f;
    auto drawBar = [&](float level, float y) {
        const float db = level > 0.0f ? 20.0f * std::log10(level) : -60.0f;
        const float fraction = std::clamp((db + 60.0f) / 60.0f, 0.0f, 1.0f);
        const ui::Color c = db > -0.5f ? theme::kMeterClip : (db > -12.0f ? theme::kMeterHigh : theme::kMeterLow);
        list_.AddRect({l.meter.x, y, std::round(l.meter.w * fraction), barH}, c, white);
    };
    drawBar(meterLeft_, l.meter.y);
    drawBar(meterRight_, l.meter.y + barH + barGap);

    // Help line under the track.
    regular_->Draw(list_, {pad, l.track.Bottom() + pad}, "Space play/stop    M mute    Up/Down gain",
                   theme::kTextDim);

    // Status bar.
    list_.AddRect(l.status, theme::kPanel, white);
    list_.AddRect({0, l.status.y, l.status.w, s}, theme::kBorder, white);
    char status[256];
    std::snprintf(status, sizeof(status), "%s   |   %s   |   GPU: %s   |   scale %.0f%%",
                  std::string(core::VersionString()).c_str(), audioStatus_.c_str(),
                  renderer_->DriverName().c_str(), static_cast<double>(s * 100.0f));
    regular_->Draw(list_, {pad, centredY(l.status, *regular_)}, status,
                   audioRunning_ ? theme::kTextDim : theme::kWarning);

    if (renderer_->Render(list_, text_.Atlas(), damage_.Bounds(), pixelWidth_, pixelHeight_)) {
        ++framesDrawn_;
    }
    damage_.Clear();
}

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
    }
    return 0;
}

} // namespace rgsdaw::app
