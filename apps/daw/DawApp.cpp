#include "DawApp.h"

#include "rgsdaw/model/Timing.h"

#include "Theme.h"

#include "rgsdaw/core/Version.h"
#include "rgsdaw/model/ProjectFile.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ctime>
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

// Shortens text with "..." so it fits in `width` pixels.
std::string FitText(ui::Font& font, const std::string& text, float width) {
    if (font.Measure(text) <= width) return text;
    std::string cut = text;
    while (!cut.empty() && font.Measure(cut + "...") > width) {
        cut.pop_back();
        while (!cut.empty() && (static_cast<unsigned char>(cut.back()) & 0xC0) == 0x80) cut.pop_back(); // whole UTF-8 chars
    }
    return cut + "...";
}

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
    recorder_.Stop(); // finish any take still being written
#if RGSDAW_HAVE_PLUGINS
    if (scanThread_.joinable()) {
        scanThread_.join();
    }
    pluginSlots_.clear();
#endif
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
    if (engine_.IsRecording()) {
        StopRecording();
    } else if (engine_.IsPlaying()) {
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
    pluginPickerTrack_.reset();
    SDL_StartTextInput(window_);
}

void DawApp::Quit() {
    if (ConfirmDiscard("app.quit", "quit")) running_ = false;
}

// --- Recording -----------------------------------------------------------------

std::filesystem::path DawApp::TakesFolder() const {
    return projectDir_ / model::kTakesFolderName;
}

// --- Project files ---------------------------------------------------------------

bool DawApp::IsDirty() const { return !(undo_.Document() == savedProject_); }

void DawApp::UpdateWindowTitle() {
    const std::string title = undo_.Document().name + (IsDirty() ? " *" : "") + " - RGS-DAW";
    if (title != windowTitle_) {
        windowTitle_ = title;
        SDL_SetWindowTitle(window_, title.c_str());
    }
}

bool DawApp::ConfirmDiscard(const std::string& commandId, const char* what) {
    if (!IsDirty()) return true;
    const std::uint64_t now = SDL_GetTicks();
    if (pendingDiscard_ == commandId && now < pendingDiscardUntil_) {
        pendingDiscard_.clear();
        return true;
    }
    pendingDiscard_ = commandId;
    pendingDiscardUntil_ = now + 3000;
    pluginNote_ = std::string("Unsaved changes: press again to ") + what + " without saving (Ctrl+S saves)";
    DamageAll();
    return false;
}

// A fresh session gets a time-stamped folder; Save As renames it.
void DawApp::StartUntitledProject() {
    char stamp[32];
    const std::time_t now = std::time(nullptr);
    std::strftime(stamp, sizeof(stamp), "%Y%m%d-%H%M%S", std::localtime(&now));
    projectDir_ = model::DefaultProjectsRoot() / (std::string("Untitled-") + stamp);
    projectNamed_ = false;
}

bool DawApp::SaveTo(const std::filesystem::path& folder, const std::string& name) {
    namespace fs = std::filesystem;
    std::error_code ec;
    if (folder != projectDir_) {
        if (fs::exists(folder, ec)) {
            pluginNote_ = "Cannot save: " + folder.string() + " already exists";
            return false;
        }
        fs::create_directories(folder.parent_path(), ec);
        if (fs::exists(projectDir_, ec)) {
            if (projectNamed_) {
                fs::copy(projectDir_, folder, fs::copy_options::recursive, ec); // Save As keeps the original
            } else {
                fs::rename(projectDir_, folder, ec); // an untitled session becomes the named project
            }
            if (ec) {
                pluginNote_ = "Cannot save to " + folder.string() + ": " + ec.message();
                return false;
            }
        }
        projectDir_ = folder;
        takeClips_.clear();
    }
    undo_.SetProjectName(name);
    std::string error;
    if (!model::SaveProject(projectDir_, undo_.Document(), error)) {
        pluginNote_ = "Cannot save: " + error;
        return false;
    }
    projectNamed_ = true;
    savedProject_ = undo_.Document();
    pluginNote_ = "Saved " + projectDir_.string();
    return true;
}

void DawApp::SaveProject() {
    if (!projectNamed_) {
        SaveProjectAs();
        return;
    }
    SaveTo(projectDir_, undo_.Document().name);
    DamageAll();
}

void DawApp::SaveProjectAs() {
    const std::string current = projectNamed_ ? undo_.Document().name : std::string();
    picker_.OpenText("Project name", current, [this](const std::string& typed) {
        const std::string folderName = model::SafeFolderName(typed);
        SaveTo(model::DefaultProjectsRoot() / folderName, typed.empty() ? folderName : typed);
        DamageAll();
    });
    pluginPickerTrack_.reset();
    SDL_StartTextInput(window_);
}

void DawApp::LoadFrom(const std::filesystem::path& folder) {
    const model::ProjectLoadResult loaded = model::LoadProject(folder);
    if (!loaded.Ok()) {
        const model::ProjectError& e = loaded.errors.front();
        pluginNote_ = "Cannot open " + folder.filename().string() + ": " + (e.path.empty() ? "" : e.path + " ") + e.message;
        return;
    }
    if (engine_.IsRecording()) StopRecording();
    engine_.Stop();
    undo_ = model::UndoStack(*loaded.project);
    savedProject_ = *loaded.project;
    projectDir_ = folder;
    projectNamed_ = true;
    takeClips_.clear();
    controller_.Select(std::nullopt);
    controller_.FixSelection();
    pluginNote_ = "Opened " + folder.filename().string();
}

void DawApp::OpenProject() {
    std::vector<PickerItem> items;
    for (const std::filesystem::path& folder : model::ListProjects(model::DefaultProjectsRoot())) {
        const model::ProjectLoadResult info = model::LoadProject(folder);
        const std::string name = info.Ok() ? info.project->name : folder.filename().string();
        const std::string hint = info.Ok() ? std::to_string(info.project->tracks.size()) + " tracks" : "cannot read";
        items.push_back({name, hint, [this, folder] {
            // Unsaved changes: the first choice warns; choosing again within 3 s opens.
            if (ConfirmDiscard("file.open", "open another project")) {
                LoadFrom(folder);
            }
            DamageAll();
        }});
    }
    if (items.empty()) items.push_back({"No saved projects in " + model::DefaultProjectsRoot().string(), "", nullptr});
    picker_.Open(IsDirty() ? "Open a project (unsaved changes here)" : "Open a project", std::move(items));
    pluginPickerTrack_.reset();
    SDL_StartTextInput(window_);
}

void DawApp::NewProject() {
    if (!ConfirmDiscard("file.new", "start a new project")) return;
    if (engine_.IsRecording()) StopRecording();
    engine_.Stop();
    undo_ = model::UndoStack(model::Project{});
    controller_.AddTrack();
    undo_ = model::UndoStack(undo_.Document());
    savedProject_ = undo_.Document();
    takeClips_.clear();
    StartUntitledProject();
    controller_.FixSelection();
    pluginNote_ = "New project";
    DamageAll();
}

bool DawApp::HasAudioInput() const { return device_ != nullptr; }

bool DawApp::CanRecord() const {
    if (engine_.IsRecording()) return true; // so Ctrl+R can also stop
    if (!device_) return false;
    for (const model::Track& t : undo_.Document().tracks) {
        if (t.armed && t.source == model::TrackSource::Input) return true;
    }
    return false;
}

void DawApp::ToggleRecord() {
    if (engine_.IsRecording()) {
        StopRecording();
        return;
    }
    // One take file per armed track, named after the track and the time.
    char stamp[32];
    const std::time_t now = std::time(nullptr);
    std::strftime(stamp, sizeof(stamp), "%Y%m%d-%H%M%S", std::localtime(&now));
    std::vector<audio::TakeRequest> takes;
    for (const model::Track& t : undo_.Document().tracks) {
        if (!t.armed || t.source != model::TrackSource::Input) continue;
        std::string name = t.name;
        for (char& c : name) if (!std::isalnum(static_cast<unsigned char>(c))) c = '-';
        takes.push_back({t.id, TakesFolder() / (name + "-" + stamp + ".wav"), t.stereo ? 2u : 1u});
    }
    std::string error;
    const std::uint32_t latency = device_->RoundTripLatencyFrames();
    if (takes.empty() || !recorder_.Start(takes, static_cast<std::uint32_t>(device_->SampleRate()), error, latency)) {
        pluginNote_ = takes.empty() ? "Arm a track with A first" : "Cannot record: " + error;
        DamageAll();
        return;
    }
    PushGraph(); // hands the record streams to the audio thread
    engine_.CollectGarbage();
    engine_.Record();
    lastMeterTime_ = static_cast<double>(SDL_GetTicksNS()) * 1e-9;
    char note[96];
    std::snprintf(note, sizeof(note), "Recording (latency compensation %u frames, %.1f ms)", latency,
                  1000.0 * latency / device_->SampleRate());
    pluginNote_ = note;
    DamageAll();
}

void DawApp::StopRecording() {
    engine_.Stop();
    const auto finished = recorder_.Stop();
    std::uint64_t dropped = 0;
    for (const audio::FinishedTake& take : finished) {
        dropped += take.droppedFrames;
        const std::string relative = std::string(model::kTakesFolderName) + "/" + take.file.filename().string();
        takeClips_.erase(relative); // reload from disk
        undo_.Do(model::MakeSetTake(undo_.Document(), take.trackId, relative));
    }
    pluginNote_ = dropped > 0 ? "Recording lost " + std::to_string(dropped) + " samples (disk too slow)"
                              : (finished.empty() ? "" : "Recorded " + std::to_string(finished.size()) + " take(s)");
    PushGraph();
    DamageAll();
}

std::shared_ptr<const audio::Clip> DawApp::TakeClip(const std::string& file) {
    if (auto it = takeClips_.find(file); it != takeClips_.end()) return it->second;
    audio::WavInfo info;
    std::string error;
    // Take paths are relative to the project folder.
    std::shared_ptr<const audio::Clip> clip = audio::ReadWav(projectDir_ / file, info, error);
    if (!clip) pluginNote_ = error;
    takeClips_[file] = clip;
    return clip;
}

void DawApp::ChooseInputDevice() {
    if (!device_) return;
    std::vector<PickerItem> items;
    const std::string current = device_->SelectedInputDevice();
    for (const audio::InputDevice& d : device_->ListInputDevices()) {
        std::string hint = std::to_string(d.channels) + " inputs";
        if (audio::IsM4Name(d.name) || audio::IsM4Name(d.id)) hint = "MOTU M4, " + hint;
        if (d.id == current) hint += ", in use";
        const std::string id = d.id;
        items.push_back({d.name, hint, [this, id] {
            std::string error;
            if (!device_->SelectInputDevice(id, error)) pluginNote_ = error;
            DamageAll();
        }});
    }
    if (items.empty()) items.push_back({"No input devices found", "", nullptr});
    picker_.Open("Choose an audio input device", std::move(items));
    pluginPickerTrack_.reset();
    SDL_StartTextInput(window_);
}

bool DawApp::InputMetersActive() const {
    for (const model::Track& t : undo_.Document().tracks) {
        if (t.source == model::TrackSource::Input && (t.armed || t.monitoring)) return true;
    }
    return false;
}

void DawApp::WakeUi() {
    // Called from background threads; SDL_PushEvent is thread-safe.
    SDL_Event e{};
    e.type = wakeEvent_;
    SDL_PushEvent(&e);
}

#if RGSDAW_HAVE_PLUGINS

void DawApp::StartPluginScan() {
    const char* base = SDL_GetBasePath();
    pluginHostPath_ = (std::filesystem::path(base != nullptr ? base : "") / "plughost").string();
    scanThread_ = std::thread([this] {
        const auto files = plugins::FindPluginFiles(plugins::DefaultSearchPaths());
        auto result = plugins::ScanPlugins(pluginHostPath_, files, plugins::DefaultCacheFile(), 10000,
                                           [this](const plugins::ScanResult& soFar) {
                                               {
                                                   std::lock_guard lock(scanMutex_);
                                                   scanResult_ = soFar;
                                               }
                                               WakeUi();
                                           });
        {
            std::lock_guard lock(scanMutex_);
            scanResult_ = std::move(result);
            scanDone_ = true;
        }
        WakeUi();
    });
}

bool DawApp::CanChoosePlugin() const { return true; }

std::vector<PickerItem> DawApp::PluginPickerItems(std::uint32_t trackId) {
    std::vector<PickerItem> items;
    {
        std::lock_guard lock(scanMutex_);
        {
            for (const plugins::PluginInfo& p : scanResult_.plugins) {
                model::PluginRef ref{p.path, p.id, p.name};
                const std::string detail = p.vendor.empty() ? plugins::FormatOf(p.path) : p.vendor + "  " + plugins::FormatOf(p.path);
                items.push_back({p.name, detail, [this, trackId, ref] {
                    controller_.Select(trackId);
                    controller_.SetPluginForSelected(ref);
                }});
            }
            for (const plugins::ScanFailure& f : scanResult_.failures) {
                items.push_back({std::filesystem::path(f.path).filename().string() + " (unavailable)", f.reason, nullptr});
            }
            if (!scanDone_) {
                items.push_back({"Still scanning for plugins...", "", nullptr});
            } else if (items.empty()) {
                items.push_back({"No plugins found (CLAP in ~/.clap, VST3 in ~/.vst3)", "", nullptr});
            }
        }
    }
    return items;
}

void DawApp::ChoosePlugin(std::uint32_t trackId) {
    picker_.Open("Choose a plugin", PluginPickerItems(trackId));
    pluginPickerTrack_ = trackId;
    SDL_StartTextInput(window_);
}

void DawApp::OpenPluginEditor(std::uint32_t trackId) {
    if (auto it = pluginSlots_.find(trackId); it != pluginSlots_.end()) {
        it->second.remote->ShowEditor();
    }
}

void DawApp::ReloadPlugin(std::uint32_t trackId) {
    if (auto it = pluginSlots_.find(trackId); it != pluginSlots_.end()) {
        const model::PluginRef ref = it->second.ref;
        LaunchPlugin(trackId, ref);
        PushGraph();
        DamageAll();
    }
}

bool DawApp::PluginNeedsReload(std::uint32_t trackId) const {
    const auto it = pluginSlots_.find(trackId);
    if (it == pluginSlots_.end()) return false;
    const auto state = it->second.remote->GetState();
    return state == plugins::RemotePlugin::State::Crashed || state == plugins::RemotePlugin::State::Failed;
}

void DawApp::LaunchPlugin(std::uint32_t trackId, const model::PluginRef& ref) {
    plugins::LaunchInfo info{pluginHostPath_, ref.path, ref.pluginId, device_ ? device_->SampleRate() : 48000.0, 2048};
    std::string error;
    auto remote = plugins::RemotePlugin::Launch(info, [this] { WakeUi(); }, error);
    if (!remote) {
        pluginNote_ = error;
        pluginSlots_.erase(trackId);
        return;
    }
    // The old host (if any) shuts down when the last graph using it is freed.
    pluginSlots_[trackId] = {ref, std::move(remote)};
}

// Starts or stops plugin hosts so they match the document.
void DawApp::SyncPlugins() {
    for (auto it = pluginSlots_.begin(); it != pluginSlots_.end();) {
        const model::Track* t = undo_.Document().FindTrack(it->first);
        it = (t == nullptr || !t->plugin) ? pluginSlots_.erase(it) : std::next(it);
    }
    for (const model::Track& t : undo_.Document().tracks) {
        if (!t.plugin) continue;
        const auto it = pluginSlots_.find(t.id);
        if (it == pluginSlots_.end() || !(it->second.ref == *t.plugin)) {
            LaunchPlugin(t.id, *t.plugin);
        }
    }
}

#else

std::vector<PickerItem> DawApp::PluginPickerItems(std::uint32_t) { return {}; }
void DawApp::StartPluginScan() {}
bool DawApp::CanChoosePlugin() const { return false; }
void DawApp::ChoosePlugin(std::uint32_t) {}
void DawApp::OpenPluginEditor(std::uint32_t) {}
void DawApp::ReloadPlugin(std::uint32_t) {}
bool DawApp::PluginNeedsReload(std::uint32_t) const { return false; }
void DawApp::SyncPlugins() {}

#endif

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
    small_ = text_.LoadFont(fonts / "Inter-Regular.ttf", error);
    smallBold_ = text_.LoadFont(fonts / "Inter-SemiBold.ttf", error);
    time_ = text_.LoadFont(fonts / "Inter-SemiBold.ttf", error);
    if (!regular_ || !bold_ || !small_ || !smallBold_ || !time_) {
        return false;
    }

    wakeEvent_ = SDL_RegisterEvents(1);
    StartPluginScan();

    // A new project starts with one track, and that isn't an undo step.
    controller_.AddTrack();
    undo_ = model::UndoStack(undo_.Document());
    savedProject_ = undo_.Document();
    StartUntitledProject();
    controller_.FixSelection();

    if (!options_.noAudio) {
        StartAudio();
    }
    SyncWithDocument();
    settingsFile_ = model::DefaultUserSettingsFile();
    {
        auto loaded = model::LoadUserSettings(settingsFile_);
        settings_ = loaded.settings;
        if (!loaded.problems.empty()) settingsNote_ = "Settings: " + loaded.problems.front();
    }
    UpdateScale();
    SDL_StopTextInput(window_);
    SDL_ShowWindow(window_);
    return true;
}

void DawApp::StartAudio() {
    std::string error;
    device_ = audio::OpenBestDevice(engine_, "RGS-DAW", error);
    if (!device_) {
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
    SyncPlugins();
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
        node.source = track.source == model::TrackSource::Input ? audio::SourceKind::Input : audio::SourceKind::TestTone;
        node.toneHz = track.toneHz;
        node.toneLevel = 0.2f;
        node.stereo = track.stereo;
        node.inputLeft = track.stereo ? 0 : track.inputChannel; // stereo = inputs 1+2
        node.inputRight = 1;
        node.monitor = track.monitoring;
        node.armed = track.armed;
        if (track.take && !track.armed) node.take = TakeClip(*track.take);
        if (recorder_.IsRecording()) node.record = recorder_.StreamFor(track.id);
        node.gain = DbToLinear(track.gainDb);
        node.pan = track.pan;
        node.muted = track.muted;
#if RGSDAW_HAVE_PLUGINS
        if (auto it = pluginSlots_.find(track.id); it != pluginSlots_.end()) {
            node.insert = it->second.remote;
        }
#endif
        node.meterSlot = static_cast<std::uint32_t>(graph->tracks.size()); // = row index
        graph->tracks.push_back(node);
    }
    graph->Prepare();
    engine_.SetGraph(std::move(graph));
}

void DawApp::UpdateScale() {
    SDL_GetWindowSizeInPixels(window_, &pixelWidth_, &pixelHeight_);
    const float scale = SDL_GetWindowDisplayScale(window_);
    displayScale_ = scale > 0.0f ? scale : 1.0f;
    scale_ = displayScale_ * settings_.uiZoom; // the UI zoom multiplies the display scale everywhere
    pointer_.dragThreshold = std::round(3.0f * scale_);
    DamageAll();
}

void DawApp::SetZoom(float zoom) {
    const float z = std::clamp(zoom, model::kMinUiZoom, model::kMaxUiZoom);
    if (z == settings_.uiZoom) return;
    settings_.uiZoom = z;
    std::string error;
    if (!model::SaveUserSettings(settingsFile_, settings_, error)) settingsNote_ = "Settings not saved: " + error;
    char note[48];
    std::snprintf(note, sizeof(note), "Zoom %d%%", static_cast<int>(std::lround(z * 100.0f)));
    pluginNote_ = note;
    UpdateScale();
}

void DawApp::ZoomIn() { SetZoom(model::NextUiZoom(settings_.uiZoom)); }
void DawApp::ZoomOut() { SetZoom(model::PreviousUiZoom(settings_.uiZoom)); }
void DawApp::ZoomReset() { SetZoom(1.0f); }

// --- Mouse -------------------------------------------------------------------

ui::Point DawApp::ToPixels(float x, float y) const {
    int w = 0;
    int h = 0;
    SDL_GetWindowSize(window_, &w, &h);
    const float sx = w > 0 ? static_cast<float>(pixelWidth_) / static_cast<float>(w) : 1.0f;
    const float sy = h > 0 ? static_cast<float>(pixelHeight_) / static_cast<float>(h) : 1.0f;
    return {x * sx, y * sy};
}

void DawApp::Interact(ui::WidgetId id, const ui::Rect& r, Handler handler) {
    hits_.Add(id, hitClip_ ? ui::Intersect(r, *hitClip_) : r); // clipped like the drawing
    handlers_[id] = std::move(handler);
}

void DawApp::SetClip(const ui::Rect& r) {
    list_.SetClip(r);
    hitClip_ = r;
}

void DawApp::ClearClip() {
    list_.ClearClip();
    hitClip_.reset();
}

void DawApp::Dispatch(const std::vector<ui::PointerEvent>& events) {
    for (const ui::PointerEvent& e : events) {
        // Copy: a handler may run a command that redraws and rebuilds handlers_.
        const auto it = handlers_.find(e.id);
        if (it == handlers_.end()) continue;
        const Handler h = it->second;
        h(e);
    }
}

void DawApp::HandleMouse(const SDL_Event& event) {
    std::vector<ui::PointerEvent> events;
    const SDL_Keymod km = SDL_GetModState();
    const std::uint8_t mods = static_cast<std::uint8_t>(((km & SDL_KMOD_SHIFT) ? model::kModShift : 0) |
                                                        ((km & SDL_KMOD_CTRL) ? model::kModCtrl : 0) |
                                                        ((km & SDL_KMOD_ALT) ? model::kModAlt : 0));
    bool changed = false;
    switch (event.type) {
    case SDL_EVENT_MOUSE_MOTION:
        changed = pointer_.Move(ToPixels(event.motion.x, event.motion.y), hits_, events, mods);
        break;
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
        if (event.button.button != SDL_BUTTON_LEFT) return;
        changed = pointer_.Down(ToPixels(event.button.x, event.button.y), SDL_GetTicks(), hits_, events, mods);
        break;
    case SDL_EVENT_MOUSE_BUTTON_UP:
        if (event.button.button != SDL_BUTTON_LEFT) return;
        changed = pointer_.Up(ToPixels(event.button.x, event.button.y), hits_, events, mods);
        break;
    case SDL_EVENT_MOUSE_WHEEL: {
        const float dir = event.wheel.direction == SDL_MOUSEWHEEL_FLIPPED ? -1.0f : 1.0f;
        pointer_.Wheel(ToPixels(event.wheel.mouse_x, event.wheel.mouse_y), event.wheel.y * dir, hits_, events, mods);
        break;
    }
    case SDL_EVENT_WINDOW_MOUSE_LEAVE:
        changed = pointer_.Leave();
        break;
    default:
        return;
    }
    Dispatch(events);
    if (changed || !events.empty()) DamageAll();
}

void DawApp::RunControl(std::string_view control, std::optional<std::uint32_t> trackId) {
    const std::string_view command = model::CommandForControl(control);
    if (command.empty()) return;
    if (trackId) {
        controller_.RunOn(*trackId, command);
    } else {
        controller_.Commands().Run(command);
    }
}

ui::ControlStyle DawApp::Style() const {
    ui::ControlStyle st;
    st.well = theme::kWell;
    st.wellHover = theme::kWellHover;
    st.wellPressed = theme::kWellPressed;
    st.face = theme::kFace;
    st.faceHover = theme::kFaceHover;
    st.facePressed = theme::kFacePressed;
    st.textOn = theme::kTextOnColor;
    st.textDim = theme::kTextDim;
    st.textOff = theme::kTextOffControl;
    st.tick = theme::kTick;
    st.meterLow = theme::kMeterLow;
    st.meterMid = theme::kMeterHigh;
    st.meterHigh = theme::kMeterClip;
    st.meterPeak = theme::kMeterPeakLine;
    st.meterBack = theme::kMeterBack;
    st.scrollThumb = theme::kScrollThumb;
    st.scrollThumbHover = theme::kScrollThumbHover;
    st.scrollThumbPressed = theme::kScrollThumbPressed;
    st.radius = std::round(theme::kControlRadius * scale_);
    st.lineWidth = std::max(1.0f, std::round(scale_));
    return st;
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
        pluginPickerTrack_.reset();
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
        running_ = false; // e.g. SIGTERM: the session is ending anyway
        break;
    case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
        Quit(); // close button: same as Ctrl+Q, asks twice if unsaved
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
    case SDL_EVENT_MOUSE_MOTION:
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
    case SDL_EVENT_MOUSE_BUTTON_UP:
    case SDL_EVENT_MOUSE_WHEEL:
    case SDL_EVENT_WINDOW_MOUSE_LEAVE:
        HandleMouse(event);
        break;
    case SDL_EVENT_TEXT_INPUT:
        if (picker_.IsOpen()) {
            picker_.Type(event.text.text);
            DamageAll();
        }
        break;
    default:
        if (event.type == wakeEvent_) {
            // A plugin loaded or crashed, or the scan found more plugins.
            if (picker_.IsOpen() && pluginPickerTrack_) {
                picker_.ReplaceItems(PluginPickerItems(*pluginPickerTrack_));
            }
            DamageAll();
        }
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
    if (newLeft != meterLeft_ || newRight != meterRight_ || masterPeakL_.Value() > 0.0f || masterPeakR_.Value() > 0.0f) {
        meterLeft_ = newLeft;
        meterRight_ = newRight;
        damage_.Add(ComputeLayout().meter);
    }
    // Master peak hold.
    masterPeakL_.Update(meterLeft_, static_cast<float>(dt));
    masterPeakR_.Update(meterRight_, static_cast<float>(dt));
    // Track meters (same fall-off) and their peak holds, redrawn with the rows.
    bool tracksChanged = false;
    const std::size_t trackCount = std::min<std::size_t>(undo_.Document().tracks.size(), audio::kMaxTrackMeters);
    for (std::size_t i = 0; i < trackCount; ++i) {
        const audio::MeterReading r = engine_.ReadTrackMeter(static_cast<std::uint32_t>(i));
        for (std::size_t c = 0; c < 2; ++c) {
            const float in = c == 0 ? r.peakLeft : r.peakRight;
            const float level = std::max(in, trackLevels_[i * 2 + c] * fall);
            const float shown = level < 0.001f ? 0.0f : level;
            tracksChanged = tracksChanged || shown != trackLevels_[i * 2 + c];
            trackLevels_[i * 2 + c] = shown;
        }
        const float before = trackPeaks_[i].Value();
        trackPeaks_[i].Update(std::max(trackLevels_[i * 2], trackLevels_[i * 2 + 1]), static_cast<float>(dt));
        tracksChanged = tracksChanged || before != trackPeaks_[i].Value();
    }
    if (tracksChanged) damage_.Add(ComputeLayout().tracks);
    // Input meters (same fall-off), redrawn with the track rows.
    bool inputsChanged = false;
    for (std::uint32_t c = 0; c < audio::kMaxInputChannels; ++c) {
        const float level = std::max(engine_.ReadInputPeak(c), inputMeters_[c] * fall);
        const float shown = level < 0.001f ? 0.0f : level;
        inputsChanged = inputsChanged || shown != inputMeters_[c];
        inputMeters_[c] = shown;
    }
    if (inputsChanged) {
        damage_.Add(ComputeLayout().tracks);
    }
    // Transport clock: redraw when its tenths digit changes (only while moving).
    const double rate = device_ ? device_->SampleRate() : 48000.0;
    const auto tenths = static_cast<std::uint64_t>(static_cast<double>(engine_.PositionFrames()) * 30.0 / rate);
    if (tenths != shownClockTenths_) {
        damage_.Add(ComputeLayout().transport);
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
    // Transport cluster in the middle of the header: 3 buttons and the clock.
    const float clusterH = std::round(38 * s);
    const float buttonW = std::round(36 * s);
    const float timeW = std::round(124 * s);
    const float tempoW = std::round(96 * s);
    const float clusterW = 3 * buttonW + timeW + tempoW + std::round(4 * s) * 2 + std::round(20 * s);
    l.transport = {std::round((w - clusterW) * 0.5f), std::round((l.header.h - clusterH) * 0.5f), clusterW, clusterH};
    l.time = {l.transport.Right() - std::round(4 * s) - tempoW - std::round(10 * s) - timeW, l.transport.y, timeW, clusterH};
    l.tempo = {l.transport.Right() - std::round(4 * s) - tempoW, l.transport.y + std::round(4 * s), tempoW,
               clusterH - std::round(8 * s)};
    // Narrow windows: the transport never covers the logo and app name.
    const float leftReserve = std::round(150 * s);
    if (l.transport.x < pad + leftReserve) {
        l.transport.x = pad + leftReserve;
        l.time.x = l.transport.Right() - std::round(4 * s) - tempoW - std::round(10 * s) - timeW;
        l.tempo.x = l.transport.Right() - std::round(4 * s) - tempoW;
    }
    // Master meter on the right; it shrinks, then hides, before it would
    // touch the transport (room for its label included).
    const float meterH = std::round(18 * s);
    const float labelRoom = std::round(66 * s);
    const float meterW = std::min(std::round(168 * s), w - pad - (l.transport.Right() + pad + labelRoom));
    l.meter = meterW >= std::round(60 * s)
                  ? ui::Rect{w - pad - meterW, std::round((l.header.h - meterH) * 0.5f), meterW, meterH}
                  : ui::Rect{};
    l.tracks = {pad, l.header.Bottom() + pad, w - 2 * pad, l.status.y - l.header.Bottom() - 2 * pad};
    l.trackHeight = std::round(theme::kTrackHeight * s);
    l.trackGap = std::round(theme::kTrackGap * s);
    return l;
}

namespace {

float CentredY(const ui::Rect& r, const ui::Font& f) { return std::round(r.y + (r.h - f.LineHeight()) * 0.5f); }

} // namespace

float DawApp::DrawKeycap(ui::Painter& p, float x, float centreY, const std::string& key) {
    const float s = scale_;
    const float h = std::round(18 * s);
    const float w = std::round(smallBold_->Measure(key) + 12 * s);
    const ui::Rect box{x, std::round(centreY - h * 0.5f), w, h};
    p.FillRound(box, 4 * s, theme::kWell);
    p.StrokeRound(box, 4 * s, std::max(1.0f, std::round(s)), theme::kBorder);
    smallBold_->Draw(list_, {std::round(box.x + 6 * s), CentredY(box, *smallBold_)}, key, theme::kTextDim);
    return w;
}


namespace {
// Widget kinds for ui::MakeWidgetId.
enum : std::uint32_t {
    kWRow = 1, kWVolume, kWPan, kWMute, kWArm, kWMonitor, kWPlugin, kWPlay, kWStop, kWRecord, kWTracks,
    kWScroll, kWPalette, kWPickerRow, kWPickerBox, kWScrim, kWClock, kWTempo,
};

std::string PanText(float pan) {
    const int pct = static_cast<int>(std::lround(std::fabs(pan) * 100.0f));
    return pct == 0 ? std::string("C") : (pan < 0 ? "L" : "R") + std::to_string(pct);
}

std::string GainText(float db) {
    char t[32];
    if (db <= model::kMinGainDb + 0.05f) return "-inf dB";
    std::snprintf(t, sizeof(t), "%+.1f dB", static_cast<double>(db));
    return t;
}
} // namespace

void DawApp::DrawTooltip(ui::Painter&, const ui::Rect& anchor, const std::string& text) {
    tooltip_ = {anchor, text}; // drawn last, above everything and unclipped
}

void DawApp::FlushTooltip(ui::Painter& p) {
    if (!tooltip_) return;
    const ui::Rect anchor = tooltip_->first;
    const std::string text = tooltip_->second;
    tooltip_.reset();
    const float s = scale_;
    const float padX = std::round(8 * s);
    const float h = std::round(22 * s);
    const float w = std::round(small_->Measure(text) + 2 * padX);
    float x = std::round(anchor.x + (anchor.w - w) * 0.5f);
    x = std::clamp(x, 0.0f, std::max(0.0f, static_cast<float>(pixelWidth_) - w));
    float y = std::round(anchor.y - h - 6 * s);
    if (y < 0) y = std::round(anchor.Bottom() + 6 * s);
    const ui::Rect box{x, y, w, h};
    p.Shadow(box, 5 * s, std::round(8 * s), theme::kShadow, std::round(2 * s));
    p.FillRound(box, 5 * s, theme::kTooltip);
    small_->Draw(list_, {x + padX, CentredY(box, *small_)}, text, theme::kText);
}

void DawApp::DrawTrackRow(ui::Painter& p, const model::Track& track, const ui::Rect& row) {
    const float s = scale_;
    const float pad = std::round(theme::kPadding * s);
    const float line = std::max(1.0f, std::round(s));
    const bool selected = controller_.SelectedTrack() == track.id;
    const ui::Color trackColor = theme::TrackColor(track.id);
    const bool isInput = track.source == model::TrackSource::Input;
    const ui::ControlStyle st = Style();
    const std::uint32_t id = track.id;
    const int rowIndex = undo_.Document().IndexOf(id);
    const std::size_t slot = static_cast<std::size_t>(std::max(0, rowIndex));

    // The row: click selects it; the wheel scrolls the list.
    const ui::WidgetId rowId = ui::MakeWidgetId(kWRow, id);
    Interact(rowId, row, [this, id](const ui::PointerEvent& e) {
        if (e.kind == ui::PointerEventKind::Click) controller_.Select(id);
        if (e.kind == ui::PointerEventKind::Wheel) trackScroll_ -= e.wheel * std::round(48 * scale_);
    });
    const bool rowHover = pointer_.Hovered() == rowId;
    p.FillRound(row, theme::kCardRadius * s,
                selected ? theme::kCardSelected : (rowHover ? theme::kCardHover : theme::kCard));
    if (selected) {
        // Selected: a lighter row and a 2 px accent bar on its left edge.
        p.FillRound({row.x, row.y + std::round(6 * s), std::round(2 * s), row.h - std::round(12 * s)}, s, theme::kAccent);
    }
    // Channel colour strip.
    p.FillRound({row.x + std::round(9 * s), row.y + std::round(12 * s), std::round(4 * s), row.h - std::round(24 * s)},
                2 * s, track.muted ? theme::WithAlpha(trackColor, 80) : trackColor);

    // Columns that fit, dropped in order when the row is narrow.
    const float gap = pad;
    const float nameMax = std::round(170 * s);
    const float volW = std::round(120 * s);
    const float knobR = std::round(13 * s);
    const float panW = 2 * knobR + std::round(8 * s);
    const float btn = std::round(28 * s);
    const float btnGap = std::round(5 * s);
    const float buttonsW = 3 * btn + 2 * btnGap;
    const float meterW = std::round(14 * s);
    const float inputW = std::round(96 * s);
    const float pluginMin = std::round(170 * s);
    const float avail = row.w - std::round(26 * s) - pad;
    float nameW = nameMax;
    auto need = [&](bool in, bool vol, float nw) {
        return nw + gap + (vol ? volW + gap : 0) + panW + gap + buttonsW + gap + meterW + gap + (in ? inputW + gap : 0) +
               pluginMin;
    };
    bool showInput = true, showVol = true;
    if (need(showInput, showVol, nameW) > avail) showInput = false;
    if (need(showInput, showVol, nameW) > avail) showVol = false;
    if (need(showInput, showVol, nameW) > avail) nameW = std::max(std::round(80 * s), avail - need(false, false, 0.0f));

    // Name and source.
    float x = row.x + std::round(26 * s);
    const float nameBlockY = std::round(row.y + (row.h - bold_->LineHeight() - small_->LineHeight()) * 0.5f);
    bold_->Draw(list_, {x, nameBlockY}, FitText(*bold_, track.name, nameW), track.muted ? theme::kTextDim : theme::kText);
    std::string source = track.SourceLabel();
    if (track.take) source += track.armed ? "  -  take hidden while armed" : "  -  take";
    small_->Draw(list_, {x, nameBlockY + bold_->LineHeight()}, FitText(*small_, source, nameW), theme::kTextDim);
    x += nameW + gap;

    // Volume fader (horizontal): drag, double-click resets to 0 dB, wheel nudges.
    if (showVol) {
        const ui::Rect fader{x, std::round(row.y + (row.h - 18 * s) * 0.5f), volW, std::round(18 * s)};
        const ui::WidgetId wid = ui::MakeWidgetId(kWVolume, id);
        const float cap = ui::FaderCapHeight(fader, false);
        Interact(wid, fader.Inset(-std::round(4 * s)), [this, id, fader, cap](const ui::PointerEvent& e) {
            const model::Track* t = undo_.Document().FindTrack(id);
            if (t == nullptr) return;
            switch (e.kind) {
            case ui::PointerEventKind::DragStart:
                controller_.Select(id);
                dragStartValue_ = ui::GainDbToFader(t->gainDb);
                break;
            case ui::PointerEventKind::Drag: {
                const float travel = std::max(1.0f, fader.w - cap);
                const float fine = (e.mods & model::kModShift) ? 0.1f : 1.0f;
                const float v = std::clamp(dragStartValue_ + e.dx / travel * fine, 0.0f, 1.0f);
                controller_.SetGain(id, std::round(ui::FaderToGainDb(v) * 10.0f) / 10.0f);
                break;
            }
            case ui::PointerEventKind::DoubleClick: RunControl("channel.volume_reset", id); break;
            case ui::PointerEventKind::Wheel:
                RunControl(e.wheel > 0 ? "channel.volume_wheel_up" : "channel.volume_wheel_down", id);
                break;
            case ui::PointerEventKind::Click: controller_.Select(id); break;
            default: break;
            }
        });
        const ui::ControlState cs = pointer_.StateOf(wid);
        ui::DrawFader(p, fader, ui::GainDbToFader(track.gainDb), trackColor, cs, st, false);
        if (cs != ui::ControlState::Normal) DrawTooltip(p, fader, "Volume " + GainText(track.gainDb));
        x += volW + gap;
    }

    // Pan knob: drag up/down, double-click centres, wheel nudges.
    {
        const ui::Point centre{std::round(x + panW * 0.5f), std::round(row.y + row.h * 0.5f)};
        const ui::Rect hit{centre.x - knobR - std::round(3 * s), centre.y - knobR - std::round(3 * s),
                           2 * knobR + std::round(6 * s), 2 * knobR + std::round(6 * s)};
        const ui::WidgetId wid = ui::MakeWidgetId(kWPan, id);
        Interact(wid, hit, [this, id](const ui::PointerEvent& e) {
            const model::Track* t = undo_.Document().FindTrack(id);
            if (t == nullptr) return;
            switch (e.kind) {
            case ui::PointerEventKind::DragStart:
                controller_.Select(id);
                dragStartValue_ = (t->pan + 1.0f) * 0.5f;
                break;
            case ui::PointerEventKind::Drag: {
                const float v = ui::KnobDragValue(dragStartValue_, e.dy, std::round(160 * scale_), (e.mods & model::kModShift) != 0);
                float pan = v * 2.0f - 1.0f;
                if (std::fabs(pan) < 0.02f) pan = 0.0f; // a little detent at centre
                controller_.SetPan(id, std::round(pan * 100.0f) / 100.0f);
                break;
            }
            case ui::PointerEventKind::DoubleClick: RunControl("channel.pan_reset", id); break;
            case ui::PointerEventKind::Wheel:
                RunControl(e.wheel > 0 ? "channel.pan_wheel_right" : "channel.pan_wheel_left", id);
                break;
            case ui::PointerEventKind::Click: controller_.Select(id); break;
            default: break;
            }
        });
        const ui::ControlState cs = pointer_.StateOf(wid);
        ui::DrawKnob(p, centre, knobR, (track.pan + 1.0f) * 0.5f, true, trackColor, cs, st);
        if (cs != ui::ControlState::Normal) DrawTooltip(p, hit, "Pan " + PanText(track.pan));
        x += panW + gap;
    }

    // Toggle buttons: Mute, Arm (red), Monitor. Same commands as M, A, I.
    {
        const float by = std::round(row.y + (row.h - btn) * 0.5f);
        auto toggle = [&](std::uint32_t kind, const char* label, bool on, ui::Color onColor, bool enabled,
                          std::string_view control, const char* tip) {
            const ui::Rect box{x, by, btn, btn};
            const ui::WidgetId wid = ui::MakeWidgetId(kind, id);
            if (enabled) {
                Interact(wid, box, [this, id, control](const ui::PointerEvent& e) {
                    if (e.kind == ui::PointerEventKind::Click) RunControl(control, id);
                });
            }
            const ui::ControlState cs = enabled ? pointer_.StateOf(wid) : ui::ControlState::Normal;
            ui::DrawToggle(p, *bold_, box, label, on, onColor, cs, enabled, st);
            if (cs == ui::ControlState::Hover) DrawTooltip(p, box, tip);
            x = box.Right() + btnGap;
        };
        toggle(kWMute, "M", track.muted, theme::kWarning, true, "channel.mute_button", "Mute (M)");
        toggle(kWArm, "A", track.armed, theme::kDanger, isInput, "channel.arm_button", "Arm for recording (A)");
        toggle(kWMonitor, "I", track.monitoring, theme::kGood, isInput, "channel.monitor_button", "Input monitoring (I)");
        x += gap - btnGap;
    }

    // Channel meter: stereo, post-fader, with peak hold.
    {
        const float mh = row.h - std::round(20 * s);
        const float barW = std::floor((meterW - line) * 0.5f);
        const float my = std::round(row.y + (row.h - mh) * 0.5f);
        const float peak = slot < trackPeaks_.size() ? trackPeaks_[slot].Value() : 0.0f;
        const float l = slot * 2 + 1 < trackLevels_.size() ? trackLevels_[slot * 2] : 0.0f;
        const float r = slot * 2 + 1 < trackLevels_.size() ? trackLevels_[slot * 2 + 1] : 0.0f;
        ui::DrawMeter(p, {x, my, barW, mh}, l, peak, st);
        ui::DrawMeter(p, {x + barW + line, my, barW, mh}, r, peak, st);
        x += meterW + gap;
    }

    // Input meter for armed or monitored input tracks.
    if (showInput && isInput) {
        const float caption = std::round(row.y + 13 * s);
        smallBold_->Draw(list_, {x, caption}, "INPUT", theme::kTextFaint);
        const ui::Rect well{x, std::round(row.y + 35 * s), inputW, std::round(10 * s)};
        if (isInput && (track.armed || track.monitoring)) {
            const std::uint32_t first = track.stereo ? 0 : track.inputChannel;
            const std::uint32_t count = track.stereo ? 2 : 1;
            const float barH = std::floor((well.h - line * static_cast<float>(count - 1)) / static_cast<float>(count));
            for (std::uint32_t c = 0; c < count; ++c) {
                ui::DrawMeter(p, {well.x, well.y + static_cast<float>(c) * (barH + line), well.w, barH}, inputMeters_[first + c],
                              0.0f, st, false);
            }
        } else {
            p.FillRound(well, 3 * s, theme::kWell);
            const char* hint = "arm or monitor";
            small_->Draw(list_, {std::round(x + inputW - small_->Measure(hint)), caption}, hint, theme::kTextFaint);
        }
        x += inputW + gap;
    } else if (showInput) {
        x += inputW + gap; // keep the plugin slots lined up
    }

    // Plugin slot: click to add, open the window, or reload after a crash.
    const float chipH = std::round(36 * s);
    const ui::Rect chip{x, std::round(row.y + (row.h - chipH) * 0.5f), std::max(std::round(110 * s), row.Right() - pad - x), chipH};
    std::string chipText = track.plugin ? track.plugin->name : "Add plugin";
    std::string chipNote;
    ui::Color dot = theme::kTextFaint;
    ui::Color textColor = track.plugin ? theme::kText : theme::kTextDim;
    std::vector<std::pair<std::string, std::string>> keys;
    std::string_view clickControl = "channel.plugin_slot";
    bool failed = false;
    if (!track.plugin) keys.push_back({"P", "add"});
#if RGSDAW_HAVE_PLUGINS
    if (auto it = pluginSlots_.find(track.id); track.plugin && it != pluginSlots_.end()) {
        using State = plugins::RemotePlugin::State;
        switch (it->second.remote->GetState()) {
        case State::Starting:
            chipNote = "loading";
            dot = theme::kWarning;
            break;
        case State::Running:
            dot = theme::kGood;
            keys.push_back({"E", "window"});
            keys.push_back({"P", "change"});
            clickControl = "channel.plugin_window";
            break;
        case State::Crashed:
            chipNote = it->second.remote->Message();
            dot = theme::kDanger;
            failed = true;
            keys.push_back({"R", "reload"});
            clickControl = "channel.plugin_reload";
            break;
        case State::Failed:
            chipNote = "failed: " + it->second.remote->Message();
            dot = theme::kDanger;
            failed = true;
            keys.push_back({"P", "change"});
            break;
        }
    }
#endif
    const ui::WidgetId chipId = ui::MakeWidgetId(kWPlugin, id);
    Interact(chipId, chip, [this, id, clickControl](const ui::PointerEvent& e) {
        if (e.kind == ui::PointerEventKind::Click) RunControl(clickControl, id);
    });
    const ui::ControlState chipState = pointer_.StateOf(chipId);
    const ui::Color chipBack = failed ? theme::kDangerSoft
                                      : (chipState == ui::ControlState::Pressed ? st.wellPressed
                                                                                : (chipState == ui::ControlState::Hover ? st.wellHover : st.well));
    p.FillRound(chip, 6 * s, chipBack);
    if (failed) p.StrokeRound(chip, 6 * s, line, theme::WithAlpha(theme::kDanger, 140));
    const float dotSize = std::round(8 * s);
    float cx = chip.x + std::round(12 * s);
    p.Circle({cx + dotSize * 0.5f, chip.y + chip.h * 0.5f}, dotSize * 0.5f, dot);
    cx += dotSize + std::round(10 * s);
    float kx = chip.Right() - std::round(10 * s);
    const float midY = chip.y + chip.h * 0.5f;
    for (auto k = keys.rbegin(); k != keys.rend(); ++k) {
        const float labelW = small_->Measure(k->second);
        const float capW = smallBold_->Measure(k->first) + std::round(12 * s);
        const float total = capW + std::round(5 * s) + labelW;
        if (kx - total < cx + std::round(110 * s)) break;
        kx -= total;
        DrawKeycap(p, kx, midY, k->first);
        small_->Draw(list_, {kx + capW + std::round(5 * s), CentredY(chip, *small_)}, k->second, theme::kTextDim);
        kx -= std::round(12 * s);
    }
    const float room = kx - cx - std::round(8 * s);
    const float nameDrawn = regular_->Draw(list_, {cx, CentredY(chip, *regular_)}, FitText(*regular_, chipText, room), textColor);
    if (!chipNote.empty()) {
        const float noteX = cx + nameDrawn + std::round(10 * s);
        small_->Draw(list_, {noteX, CentredY(chip, *small_)}, FitText(*small_, chipNote, kx - noteX - std::round(8 * s)),
                     failed ? theme::kDanger : theme::kTextDim);
    }
}

void DawApp::DrawFrame() {
    const float s = scale_;
    const Layout l = ComputeLayout();
    const ui::Point white = text_.Atlas().WhiteUv();
    regular_->SetPixelSize(theme::kFontSize * s);
    bold_->SetPixelSize(theme::kTitleFontSize * s);
    small_->SetPixelSize(theme::kSmallFontSize * s);
    smallBold_->SetPixelSize(theme::kSmallFontSize * s);
    time_->SetPixelSize(theme::kTimeFontSize * s);
    const float pad = std::round(theme::kPadding * s);
    const float line = std::max(1.0f, std::round(s));

    list_.Clear();
    hits_.Clear();
    handlers_.clear();
    ui::Painter p(list_, sprites_, white);
    p.Fill({0, 0, static_cast<float>(pixelWidth_), static_cast<float>(pixelHeight_)}, theme::kBackground);

    // --- Header ------------------------------------------------------------------
    p.Fill(l.header, theme::kSurface);
    p.Fill({0, l.header.Bottom() - line, l.header.w, line}, theme::kBorderSoft);
    {
        // Logo mark, name, project.
        const float mark = std::round(26 * s);
        const ui::Rect logo{pad, std::round((l.header.h - mark) * 0.5f), mark, mark};
        p.FillRound(logo, 7 * s, theme::kAccent);
        const float rw = bold_->Measure("R");
        bold_->Draw(list_, {std::round(logo.x + (logo.w - rw) * 0.5f), CentredY(logo, *bold_)}, "R", theme::kTextOnColor);
        float x = logo.Right() + std::round(10 * s);
        // The wordmark and divider go when they'd squeeze the project name.
        const float wordW = bold_->Measure("RGS-DAW") + std::round(28 * s);
        if (l.transport.x - pad - x - wordW >= std::round(140 * s)) {
            x += bold_->Draw(list_, {x, CentredY(l.header, *bold_)}, "RGS-DAW", theme::kText) + std::round(14 * s);
            p.Fill({x, std::round(l.header.h * 0.5f - 9 * s), line, std::round(18 * s)}, theme::kBorder);
            x += std::round(14 * s);
        } else {
            x += std::round(4 * s);
        }
        const float room = l.transport.x - pad - x;
        const std::string& name = undo_.Document().name;
        const bool showEdited = IsDirty() && room > std::round(150 * s);   // dot + "edited"
        const bool showDot = IsDirty() && !showEdited && room > std::round(40 * s); // dot only
        const float nameRoom = room - (showEdited ? std::round(70 * s) : (showDot ? std::round(20 * s) : 0.0f));
        const float drawn = regular_->Draw(list_, {x, CentredY(l.header, *regular_)}, FitText(*regular_, name, nameRoom),
                                           theme::kTextDim);
        if (showEdited || showDot) {
            const float dotSize = std::round(6 * s);
            const float dx = x + drawn + std::round(10 * s);
            p.DrawIcon(ui::Icon::Dot, {dx, std::round(l.header.h * 0.5f - dotSize * 0.5f), dotSize, dotSize}, theme::kAccent);
        }
        if (showEdited) {
            const float dotSize = std::round(6 * s);
            const float dx = x + drawn + std::round(10 * s);
            small_->Draw(list_, {dx + dotSize + std::round(6 * s), CentredY(l.header, *small_)}, "edited", theme::kTextFaint);
        }
    }
    {
        // Transport: stop, play, record, clock.
        const bool playing = engine_.IsPlaying();
        const bool recordingNow = engine_.IsRecording();
        p.FillRound(l.transport, 10 * s, theme::kWell);
        p.StrokeRound(l.transport, 10 * s, line, theme::kBorderSoft);
        const float inset = std::round(4 * s);
        const float bw = std::round(36 * s);
        const float bh = l.transport.h - 2 * inset;
        const float icon = std::round(16 * s);
        float bx = l.transport.x + inset;
        auto button = [&](std::uint32_t kind, ui::Icon ic, bool active, ui::Color activeColor, ui::Color idleColor,
                          std::function<void()> action, const char* tip) {
            const ui::Rect b{bx, l.transport.y + inset, bw, bh};
            const ui::WidgetId wid = ui::MakeWidgetId(kind);
            Interact(wid, b, [action](const ui::PointerEvent& e) {
                if (e.kind == ui::PointerEventKind::Click) action();
            });
            const ui::ControlState cs = pointer_.StateOf(wid);
            if (active) {
                p.FillRound(b, 7 * s, theme::WithAlpha(activeColor, cs == ui::ControlState::Pressed ? 70 : 44));
            } else if (cs != ui::ControlState::Normal) {
                p.FillRound(b, 7 * s, cs == ui::ControlState::Pressed ? theme::kWellPressed : theme::kCardHover);
            }
            const float off = cs == ui::ControlState::Pressed ? std::round(s) : 0.0f;
            p.DrawIcon(ic, {std::round(b.x + (b.w - icon) * 0.5f), std::round(b.y + (b.h - icon) * 0.5f + off), icon, icon},
                       active ? activeColor : (cs == ui::ControlState::Hover ? theme::kText : idleColor));
            if (cs == ui::ControlState::Hover) DrawTooltip(p, b, tip);
            bx += bw;
        };
        button(kWStop, ui::Icon::Stop, !playing, theme::kText, theme::kTextDim,
               [this] { if (engine_.IsPlaying()) RunControl("transport.play_button"); }, "Stop (Space)");
        button(kWPlay, ui::Icon::Play, playing && !recordingNow, theme::kGood, theme::kTextDim,
               [this] { if (!engine_.IsPlaying()) RunControl("transport.play_button"); }, "Play (Space)");
        button(kWRecord, ui::Icon::Record, recordingNow, theme::kDanger,
               CanRecord() ? theme::WithAlpha(theme::kDanger, 210) : theme::kTextFaint,
               [this] { RunControl("transport.record_button"); }, "Record armed tracks (Ctrl+R)");
        p.Fill({bx + std::round(5 * s), l.transport.y + std::round(10 * s), line, l.transport.h - std::round(20 * s)},
               theme::kBorder);
        // Clock: bars:beats:ticks or min:sec; click to switch.
        const model::Project& doc = undo_.Document();
        const double rate = device_ ? device_->SampleRate() : 48000.0;
        const std::uint64_t frames = engine_.PositionFrames();
        const double seconds = static_cast<double>(frames) / rate;
        const std::string clock =
            clockShowsBars_ ? model::FormatBarsBeatsTicks(model::ToBarsBeatsTicks(model::FramesToBeats(frames, doc.tempo, rate),
                                                                                  doc.timeSignature))
                            : model::FormatMinutesSeconds(seconds).substr(0, model::FormatMinutesSeconds(seconds).size() - 1);
        const ui::WidgetId clockId = ui::MakeWidgetId(kWClock);
        Interact(clockId, l.time, [this](const ui::PointerEvent& e) {
            if (e.kind == ui::PointerEventKind::Click) clockShowsBars_ = !clockShowsBars_;
        });
        const ui::ControlState clockState = pointer_.StateOf(clockId);
        if (clockState != ui::ControlState::Normal) {
            p.FillRound(l.time.Inset(std::round(4 * s)), 6 * s, clockState == ui::ControlState::Pressed ? theme::kWellPressed : theme::kCardHover);
            DrawTooltip(p, l.time, clockShowsBars_ ? "Bars:beats:ticks - click for min:sec" : "Min:sec - click for bars:beats:ticks");
        }
        const float cw = time_->Measure(clock);
        time_->Draw(list_, {std::round(l.time.x + (l.time.w - cw) * 0.5f), CentredY(l.time, *time_)}, clock,
                    recordingNow ? theme::kDanger : (playing ? theme::kText : theme::kTextDim));
        shownClockTenths_ = static_cast<std::uint64_t>(seconds * 30.0);

        // Tempo: drag up or down (Shift for 0.1 BPM), wheel nudges, double-click resets.
        p.Fill({l.tempo.x - std::round(6 * s), l.transport.y + std::round(10 * s), line, l.transport.h - std::round(20 * s)},
               theme::kBorder);
        const ui::WidgetId tempoId = ui::MakeWidgetId(kWTempo);
        Interact(tempoId, l.tempo, [this](const ui::PointerEvent& e) {
            switch (e.kind) {
            case ui::PointerEventKind::DragStart: dragStartValue_ = static_cast<float>(undo_.Document().tempo); break;
            case ui::PointerEventKind::Drag: {
                const bool fine = (e.mods & model::kModShift) != 0;
                const double step = fine ? 0.1 : 1.0;
                const double bpm = static_cast<double>(dragStartValue_) - static_cast<double>(e.dy) / (4.0 * static_cast<double>(scale_)) * step;
                controller_.SetTempo(std::round(bpm / step) * step);
                break;
            }
            case ui::PointerEventKind::Wheel: RunControl(e.wheel > 0 ? "song.tempo_wheel_up" : "song.tempo_wheel_down"); break;
            case ui::PointerEventKind::DoubleClick: controller_.Commands().Run("song.tempo_reset"); break;
            default: break;
            }
        });
        const ui::ControlState tempoState = pointer_.StateOf(tempoId);
        p.FillRound(l.tempo, 6 * s,
                    tempoState == ui::ControlState::Pressed ? theme::kWellPressed
                                                            : (tempoState == ui::ControlState::Hover ? theme::kCardHover : theme::kWell));
        char bpm[32];
        const double t = doc.tempo;
        if (std::fabs(t - std::round(t)) < 0.001) std::snprintf(bpm, sizeof(bpm), "%.0f", t);
        else std::snprintf(bpm, sizeof(bpm), "%.1f", t);
        const std::string sig = std::to_string(doc.timeSignature.beatsPerBar) + "/" + std::to_string(doc.timeSignature.beatUnit);
        const float bw2 = bold_->Measure(bpm);
        const float unitW = small_->Measure("BPM");
        const float total = bw2 + std::round(5 * s) + unitW;
        const float tx = std::round(l.tempo.x + (l.tempo.w - total) * 0.5f);
        const float rowY = std::round(l.tempo.y + (l.tempo.h - bold_->LineHeight() - small_->LineHeight() * 0.85f) * 0.5f);
        bold_->Draw(list_, {tx, rowY}, bpm, theme::kText);
        small_->Draw(list_, {tx + bw2 + std::round(5 * s), rowY + std::round(2 * s)}, "BPM", theme::kTextDim);
        const float sw = small_->Measure(sig);
        small_->Draw(list_, {std::round(l.tempo.x + (l.tempo.w - sw) * 0.5f), rowY + bold_->LineHeight() - std::round(3 * s)}, sig,
                     theme::kTextFaint);
        if (tempoState != ui::ControlState::Normal) DrawTooltip(p, l.tempo, "Tempo: drag, wheel or Alt+Up/Down; double-click for 120");
    }
    {
        // Master meter (hidden on very narrow windows).
        if (!l.meter.Empty()) {
        const float labelW = smallBold_->Measure("MASTER");
        smallBold_->Draw(list_, {l.meter.x - labelW - std::round(10 * s), CentredY(l.meter, *smallBold_)}, "MASTER",
                         theme::kTextFaint);
        const ui::ControlStyle st = Style();
        const float barH = std::floor((l.meter.h - line) * 0.5f);
        ui::DrawMeter(p, {l.meter.x, l.meter.y, l.meter.w, barH}, meterLeft_, masterPeakL_.Value(), st, false);
        ui::DrawMeter(p, {l.meter.x, l.meter.y + barH + line, l.meter.w, barH}, meterRight_, masterPeakR_.Value(), st, false);
        }
    }

    // --- Tracks ------------------------------------------------------------------
    const auto& tracks = undo_.Document().tracks;
    {
        // The list scrolls smoothly when it doesn't fit; rows are clipped to the list area.
        const float rowStep = l.trackHeight + l.trackGap;
        const float content = static_cast<float>(tracks.size()) * rowStep - (tracks.empty() ? 0.0f : l.trackGap);
        trackScroll_ = ui::ClampScroll(trackScroll_, content, l.tracks.h);
        const bool scrolls = content > l.tracks.h;
        const float barW = std::round(8 * s);
        const ui::Rect listArea{l.tracks.x, l.tracks.y, l.tracks.w - (scrolls ? barW + std::round(6 * s) : 0.0f), l.tracks.h};
        Interact(ui::MakeWidgetId(kWTracks), l.tracks, [this](const ui::PointerEvent& e) {
            if (e.kind == ui::PointerEventKind::Wheel) trackScroll_ -= e.wheel * std::round(48 * scale_);
        });
        // Keep the selected row in view after keyboard moves.
        if (const auto sel = controller_.SelectedTrack(); sel && pointer_.Pressed() == ui::kNoWidget) {
            const int idx = undo_.Document().IndexOf(*sel);
            if (idx >= 0 && idx != lastSelectedIndex_) {
                const float top = static_cast<float>(idx) * rowStep;
                if (top < trackScroll_) trackScroll_ = top;
                if (top + l.trackHeight > trackScroll_ + l.tracks.h) trackScroll_ = top + l.trackHeight - l.tracks.h;
                trackScroll_ = ui::ClampScroll(trackScroll_, content, l.tracks.h);
            }
            lastSelectedIndex_ = idx;
        }
        float y = std::round(listArea.y - trackScroll_);
        SetClip(listArea);
        for (const model::Track& track : tracks) {
            const ui::Rect row{listArea.x, y, listArea.w, l.trackHeight};
            y += rowStep;
            if (row.Bottom() <= listArea.y || row.y >= listArea.Bottom()) continue; // off screen
            DrawTrackRow(p, track, row);
        }
        ClearClip();
        if (scrolls) {
            const ui::Rect bar{l.tracks.Right() - barW, l.tracks.y, barW, l.tracks.h};
            const ui::WidgetId wid = ui::MakeWidgetId(kWScroll);
            const float contentH = content;
            Interact(wid, bar.Inset(-std::round(3 * s)), [this, bar, contentH, l](const ui::PointerEvent& e) {
                if (e.kind == ui::PointerEventKind::DragStart) dragStartValue_ = trackScroll_;
                if (e.kind == ui::PointerEventKind::Drag) {
                    trackScroll_ = ui::ScrollOffsetFromDrag(dragStartValue_, e.dy, bar, contentH, l.tracks.h, bar.w * 2.0f);
                }
                if (e.kind == ui::PointerEventKind::Wheel) trackScroll_ -= e.wheel * std::round(48 * scale_);
            });
            ui::DrawScrollbar(p, bar, content, l.tracks.h, trackScroll_, pointer_.StateOf(wid), Style());
        }
    }
    if (tracks.empty()) {
        const float cy = std::round(l.tracks.y + l.tracks.h * 0.4f);
        const char* msg = "No tracks yet";
        const float mw = bold_->Measure(msg);
        bold_->Draw(list_, {std::round(l.tracks.x + (l.tracks.w - mw) * 0.5f), cy}, msg, theme::kTextDim);
        const float hintW = smallBold_->Measure("Ctrl T") + 12 * s + 8 * s + small_->Measure("adds one");
        float hx = std::round(l.tracks.x + (l.tracks.w - hintW) * 0.5f);
        const float hy = cy + bold_->LineHeight() + std::round(18 * s);
        hx += DrawKeycap(p, hx, hy, "Ctrl T") + std::round(8 * s);
        small_->Draw(list_, {hx, std::round(hy - small_->LineHeight() * 0.5f)}, "adds one", theme::kTextFaint);
    }

    // --- Status bar ----------------------------------------------------------------
    p.Fill(l.status, theme::kSurface);
    p.Fill({0, l.status.y, l.status.w, line}, theme::kBorderSoft);
    {
        const float midY = l.status.y + l.status.h * 0.5f;
        const float textY = CentredY(l.status, *small_);
        // Right side: audio, input, GPU.
        std::string input = "No input";
        if (device_) {
            const std::string selected = device_->SelectedInputDevice();
            input = "In: " + (selected.empty() ? std::string("none") : selected) + " (" +
                    std::to_string(device_->InputChannels()) + ")";
        }
        const std::string sep = "   \xC2\xB7   "; // middle dot
        const std::string right = input + sep + "GPU " + renderer_->DriverName();
        float rx = l.status.Right() - pad - small_->Measure(right);
        small_->Draw(list_, {rx, textY}, right, theme::kTextFaint);
        rx -= small_->Measure(sep);
        small_->Draw(list_, {rx, textY}, sep, theme::kTextFaint);
        const float audioW = small_->Measure(audioStatus_);
        rx -= audioW;
        const float dotSize = std::round(6 * s);
        small_->Draw(list_, {rx, textY}, audioStatus_, audioRunning_ ? theme::kTextDim : theme::kWarning);
        p.DrawIcon(ui::Icon::Dot, {rx - dotSize - std::round(7 * s), std::round(midY - dotSize * 0.5f), dotSize, dotSize},
                   audioRunning_ ? theme::kGood : theme::kWarning);
        const float rightEdge = rx - dotSize - std::round(20 * s);

        // Left side: commands, undo, notes.
        float x = pad;
        x += DrawKeycap(p, x, midY, "Ctrl K") + std::round(7 * s);
        x += small_->Draw(list_, {x, textY}, "Commands", theme::kTextDim) + std::round(18 * s);
        std::string undoText = undo_.CanUndo() ? undo_.UndoName() : "Nothing to undo";
#if RGSDAW_HAVE_PLUGINS
        if (const auto sel = controller_.SelectedTrack()) {
            if (auto it = pluginSlots_.find(*sel); it != pluginSlots_.end() &&
                it->second.remote->GetState() == plugins::RemotePlugin::State::Running &&
                it->second.remote->Message() != it->second.remote->PluginName()) {
                undoText += sep + it->second.remote->Message();
            }
        }
#endif
        if (!pluginNote_.empty()) undoText += sep + pluginNote_;
        if (undo_.CanUndo()) x += DrawKeycap(p, x, midY, "Ctrl Z") + std::round(7 * s);
        small_->Draw(list_, {x, textY}, FitText(*small_, undoText, rightEdge - x),
                     undo_.CanUndo() ? theme::kTextDim : theme::kTextFaint);
    }

    FlushTooltip(p);
    if (picker_.IsOpen()) {
        DrawPicker(s, pad);
        FlushTooltip(p);
    }

    if (renderer_->Render(list_, text_.Atlas(), damage_.Bounds(), pixelWidth_, pixelHeight_)) {
        ++framesDrawn_;
    }
    damage_.Clear();
}

void DawApp::DrawPicker(float s, float pad) {
    ui::Painter p(list_, sprites_, text_.Atlas().WhiteUv());
    const float w = static_cast<float>(pixelWidth_);
    const float h = static_cast<float>(pixelHeight_);
    const float line = std::max(1.0f, std::round(s));
    p.Fill({0, 0, w, h}, theme::kScrim);
    // Modal: the scrim covers everything behind the popup; clicking it closes the popup.
    Interact(ui::MakeWidgetId(kWScrim), {0, 0, w, h}, [this](const ui::PointerEvent& e) {
        if (e.kind != ui::PointerEventKind::Click) return;
        picker_.Close();
        SDL_StopTextInput(window_);
        pluginPickerTrack_.reset();
    });

    const float rowH = std::round(34 * s);
    const float inputH = std::round(42 * s);
    const float footerH = std::round(34 * s);
    const float boxW = std::min(w - 2 * pad, std::round(600 * s));
    const std::size_t rows = std::min<std::size_t>(picker_.VisibleCount(), kPickerRows);
    const float listH = rowH * static_cast<float>(std::max<std::size_t>(rows, 1));
    const float boxH = std::round(8 * s) + inputH + std::round(8 * s) + listH + std::round(8 * s) + footerH;
    const ui::Rect box{std::round((w - boxW) * 0.5f), std::round(h * 0.12f), boxW, boxH};
    const float radius = 12 * s;
    p.Shadow(box, radius, std::round(24 * s), theme::kShadow, std::round(8 * s));
    p.FillRound(box, radius, theme::kCard);
    Interact(ui::MakeWidgetId(kWPickerBox), box, [this](const ui::PointerEvent& e) {
        if (e.kind == ui::PointerEventKind::Wheel) picker_.Move(e.wheel > 0 ? -1 : 1);
    });
    p.StrokeRound(box, radius, line, theme::kBorder);

    // Search field.
    const ui::Rect input{box.x + std::round(8 * s), box.y + std::round(8 * s), box.w - std::round(16 * s), inputH};
    p.FillRound(input, 8 * s, theme::kWell);
    p.StrokeRound(input, 8 * s, line, theme::kAccentSoft);
    const float textY = CentredY(input, *regular_);
    const std::string& query = picker_.Query();
    const float textX = input.x + std::round(14 * s);
    const float typed = query.empty() ? 0.0f : regular_->Draw(list_, {textX, textY}, query, theme::kText);
    if (query.empty()) regular_->Draw(list_, {textX, textY}, picker_.Prompt() + "...", theme::kTextFaint);
    p.Fill({textX + typed + 1, input.y + std::round(11 * s), std::max(1.0f, std::round(1.5f * s)), input.h - std::round(22 * s)},
           theme::kAccent); // caret

    // Rows; scroll so the selected one is visible.
    const auto selected = static_cast<std::size_t>(picker_.Selected());
    const std::size_t first = selected >= rows ? selected - rows + 1 : 0;
    float y = input.Bottom() + std::round(8 * s);
    for (std::size_t i = first; i < first + rows; ++i) {
        const PickerItem& item = picker_.Visible(i);
        const ui::Rect row{box.x + std::round(8 * s), y, box.w - std::round(16 * s), rowH};
        const bool isSel = static_cast<int>(i) == picker_.Selected();
        const ui::WidgetId rowId = ui::MakeWidgetId(kWPickerRow, static_cast<std::uint32_t>(i));
        if (item.choose) {
            Interact(rowId, row, [this, i](const ui::PointerEvent& e) {
                if (e.kind == ui::PointerEventKind::Wheel) picker_.Move(e.wheel > 0 ? -1 : 1);
                if (e.kind != ui::PointerEventKind::Click) return;
                picker_.SelectVisible(static_cast<int>(i));
                picker_.Choose();
                if (!picker_.IsOpen()) {
                    SDL_StopTextInput(window_);
                    pluginPickerTrack_.reset();
                }
            });
        }
        const ui::ControlState rs = pointer_.StateOf(rowId);
        if (isSel) {
            p.FillRound(row, 6 * s, rs == ui::ControlState::Pressed ? theme::WithAlpha(theme::kAccent, 90) : theme::kSelection);
        } else if (rs != ui::ControlState::Normal) {
            p.FillRound(row, 6 * s, rs == ui::ControlState::Pressed ? theme::kWellPressed : theme::kCardHover);
        }
        const float rowTextY = CentredY(row, *regular_);
        const std::string hint = item.hint.empty() ? std::string() : FitText(*small_, item.hint, row.w * 0.42f);
        const float hintW = hint.empty() ? 0.0f : small_->Measure(hint);
        const float titleRoom = row.w - 2 * pad - (hint.empty() ? 0.0f : hintW + 2 * pad);
        regular_->Draw(list_, {row.x + pad, rowTextY}, FitText(*regular_, item.title, titleRoom),
                       item.choose || isSel ? theme::kText : theme::kTextDim);
        if (!hint.empty()) {
            small_->Draw(list_, {row.Right() - pad - hintW, CentredY(row, *small_)}, hint,
                         isSel ? theme::kTextDim : theme::kTextFaint);
        }
        y += rowH;
    }
    if (rows == 0) {
        const char* hint = picker_.IsTextPrompt() ? "Type a name" : "No matches";
        regular_->Draw(list_, {box.x + pad + std::round(8 * s), CentredY({box.x, y, box.w, rowH}, *regular_)}, hint,
                       theme::kTextFaint);
        y += rowH;
    }

    // Footer: key hints.
    y += std::round(8 * s);
    p.Fill({box.x, y, box.w, line}, theme::kBorderSoft);
    const float midY = y + footerH * 0.5f;
    float x = box.x + pad + std::round(4 * s);
    const float textY2 = std::round(midY - small_->LineHeight() * 0.5f);
    auto hintPair = [&](const char* key, const char* label) {
        x += DrawKeycap(p, x, midY, key) + std::round(6 * s);
        x += small_->Draw(list_, {x, textY2}, label, theme::kTextFaint) + std::round(16 * s);
    };
    if (!picker_.IsTextPrompt()) hintPair("Up/Down", "move");
    hintPair("Enter", picker_.IsTextPrompt() ? "confirm" : "choose");
    hintPair("Esc", "close");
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
        const bool inputsShown = std::any_of(inputMeters_.begin(), inputMeters_.end(), [](float v) { return v > 0.0f; });
        const bool tracksShown = std::any_of(trackLevels_.begin(), trackLevels_.end(), [](float v) { return v > 0.0f; }) ||
                                 std::any_of(trackPeaks_.begin(), trackPeaks_.end(), [](const ui::PeakHold& h) { return h.Value() > 0.0f; });
        const bool animating = engine_.IsPlaying() || meterLeft_ > 0.0f || meterRight_ > 0.0f || inputsShown ||
                               tracksShown || masterPeakL_.Value() > 0.0f || masterPeakR_.Value() > 0.0f ||
                               InputMetersActive();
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
        UpdateWindowTitle();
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
