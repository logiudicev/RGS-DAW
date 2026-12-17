#include "DawApp.h"
#include "DrawUtil.h"
#include "WidgetIds.h"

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

model::KeyChord ToChord(const SDL_KeyboardEvent& key) {
    std::uint8_t mods = model::kModNone;
    if (key.mod & (SDL_KMOD_CTRL | SDL_KMOD_GUI)) mods |= model::kModCtrl; // Cmd on macOS
    if (key.mod & SDL_KMOD_SHIFT) mods |= model::kModShift;
    if (key.mod & SDL_KMOD_ALT) mods |= model::kModAlt;
    return {static_cast<std::uint32_t>(key.key), mods};
}

} // namespace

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
    projectListStale_ = true;
    char stamp[32];
    const std::time_t now = std::time(nullptr);
    std::strftime(stamp, sizeof(stamp), "%Y%m%d-%H%M%S", std::localtime(&now));
    projectDir_ = model::DefaultProjectsRoot() / (std::string("Untitled-") + stamp);
    projectNamed_ = false;
}

bool DawApp::SaveTo(const std::filesystem::path& folder, const std::string& name) {
    projectListStale_ = true;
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
    projectListStale_ = true;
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
    waveforms_.clear();
    selectedClip_.reset();
    controller_.Select(std::nullopt);
    controller_.FixSelection();
    // A new history can have the same version number as the old one, so
    // force a full sync (graph, plugins, redraw).
    syncedVersion_ = ~0ull;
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
    waveforms_.clear();
    selectedClip_.reset();
    StartUntitledProject();
    controller_.FixSelection();
    syncedVersion_ = ~0ull; // same reason as LoadFrom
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
        if (event.button.button == SDL_BUTTON_RIGHT) {
            pointer_.RightClick(ToPixels(event.button.x, event.button.y), hits_, events, mods);
            break;
        }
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
        damage_.Add(CurrentLayout().tools.meter);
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
    if (tracksChanged) if (const PanelRect* mx = CurrentLayout().Find(PanelId::Mixer)) damage_.Add(mx->body); // meters live in the Mixer
    // Input meters (same fall-off), redrawn with the track rows.
    bool inputsChanged = false;
    for (std::uint32_t c = 0; c < audio::kMaxInputChannels; ++c) {
        const float level = std::max(engine_.ReadInputPeak(c), inputMeters_[c] * fall);
        const float shown = level < 0.001f ? 0.0f : level;
        inputsChanged = inputsChanged || shown != inputMeters_[c];
        inputMeters_[c] = shown;
    }
    if (inputsChanged) {
        if (const PanelRect* mx = CurrentLayout().Find(PanelId::Mixer)) damage_.Add(mx->body); // meters live in the Mixer
    }
    // Transport clock: redraw when its tenths digit changes (only while moving).
    const double rate = device_ ? device_->SampleRate() : 48000.0;
    const auto tenths = static_cast<std::uint64_t>(static_cast<double>(engine_.PositionFrames()) * 30.0 / rate);
    if (tenths != shownClockTenths_) {
        damage_.Add(CurrentLayout().tools.transport);
        // Playhead: only the strip between where it was drawn and where it is now.
        if (const PanelRect* pl = layout_.Find(PanelId::Playlist); pl && playheadX_ >= 0.0f) {
            const float headerW = std::min(std::round(theme::kPlaylistHeaderWidth * scale_), std::round(pl->body.w * 0.3f));
            const float ppb = std::max(2.0f, plPixelsPerBeat_ * scale_);
            const float headX = pl->body.x + headerW + static_cast<float>((PlayheadBeats() - plScrollBeats_) * static_cast<double>(ppb));
            const float margin = std::round(8 * scale_);
            const float x0 = std::min(headX, playheadX_) - margin;
            const float x1 = std::max(headX, playheadX_) + margin;
            damage_.Add({x0, pl->body.y, x1 - x0, pl->body.h});
        }
    }
}

// --- Drawing -----------------------------------------------------------------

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
            UpdateCpu(static_cast<double>(SDL_GetTicksNS()) * 1e-9); // only while something animates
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
