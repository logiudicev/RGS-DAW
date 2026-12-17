#include "DawApp.h"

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
    if (newLeft != meterLeft_ || newRight != meterRight_) {
        meterLeft_ = newLeft;
        meterRight_ = newRight;
        damage_.Add(ComputeLayout().meter);
    }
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
    const auto tenths = static_cast<std::uint64_t>(static_cast<double>(engine_.PositionFrames()) * 10.0 / rate);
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
    const float timeW = std::round(112 * s);
    const float clusterW = 3 * buttonW + timeW + std::round(4 * s) * 2 + std::round(10 * s);
    l.transport = {std::round((w - clusterW) * 0.5f), std::round((l.header.h - clusterH) * 0.5f), clusterW, clusterH};
    l.time = {l.transport.Right() - std::round(4 * s) - timeW, l.transport.y, timeW, clusterH};
    // Narrow windows: the transport never covers the logo and app name.
    const float leftReserve = std::round(150 * s);
    if (l.transport.x < pad + leftReserve) {
        l.transport.x = pad + leftReserve;
        l.time.x = l.transport.Right() - std::round(4 * s) - timeW;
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

float LevelToFraction(float level) {
    const float db = level > 0.0f ? 20.0f * std::log10(level) : -60.0f;
    return std::clamp((db + 60.0f) / 60.0f, 0.0f, 1.0f);
}

ui::Color MeterColorAt(float fraction) {
    const float db = -60.0f + 60.0f * fraction;
    return db > -0.5f ? theme::kMeterClip : (db > -12.0f ? theme::kMeterHigh : theme::kMeterLow);
}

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

void DawApp::DrawSegmentMeter(ui::Painter& p, const ui::Rect& r, float level, bool) {
    const float s = scale_;
    const float seg = std::max(2.0f, std::round(3 * s));
    const float gap = std::max(1.0f, std::round(s));
    const int n = std::max(1, static_cast<int>((r.w + gap) / (seg + gap)));
    const int lit = static_cast<int>(std::round(LevelToFraction(level) * static_cast<float>(n)));
    for (int i = 0; i < n; ++i) {
        const ui::Color c = MeterColorAt(static_cast<float>(i + 1) / static_cast<float>(n));
        p.Fill({r.x + static_cast<float>(i) * (seg + gap), r.y, seg, r.h}, i < lit ? c : theme::WithAlpha(c, 26));
    }
}

void DawApp::DrawTrackRow(ui::Painter& p, const model::Track& track, const ui::Rect& row) {
    const float s = scale_;
    const float pad = std::round(theme::kPadding * s);
    const float line = std::max(1.0f, std::round(s));
    const bool selected = controller_.SelectedTrack() == track.id;
    const ui::Color trackColor = theme::TrackColor(track.id);
    const bool isInput = track.source == model::TrackSource::Input;

    // Card.
    p.FillRound(row, theme::kCardRadius * s, selected ? theme::kCardSelected : theme::kCard);
    p.Fill({row.x + theme::kCardRadius * s, row.y + line, row.w - 2 * theme::kCardRadius * s, line}, theme::kHighlight);
    p.StrokeRound(row, theme::kCardRadius * s, selected ? std::round(1.5f * s) : line,
                  selected ? theme::kAccent : theme::kBorderSoft);
    // Colour strip.
    p.FillRound({row.x + std::round(9 * s), row.y + std::round(12 * s), std::round(4 * s), row.h - std::round(24 * s)},
                2 * s, track.muted ? theme::WithAlpha(trackColor, 80) : trackColor);

    // Label/value block helper: a caption on top, content below.
    const float topY = row.y + std::round(13 * s);
    const float contentY = row.y + std::round(37 * s);
    auto caption = [&](float x, const char* text) { smallBold_->Draw(list_, {x, topY}, text, theme::kTextFaint); };
    auto valueRight = [&](float right, const std::string& text, ui::Color c) {
        small_->Draw(list_, {std::round(right - small_->Measure(text)), topY}, text, c);
    };

    // Which columns fit: the plugin chip keeps at least pluginMin; the input
    // meter goes first, then pan, then the gain fader; the name shrinks last.
    const float gap = pad + std::round(6 * s);
    const float gainW = std::round(130 * s);
    const float panW = std::round(80 * s);
    const float buttonsW = 3 * std::round(28 * s) + 2 * std::round(6 * s) + pad;
    const float inputW = std::round(104 * s);
    const float pluginMin = std::round(180 * s);
    float nameW = std::round(176 * s);
    const float avail = row.w - std::round(26 * s) - pad;
    auto need = [&](bool in, bool pn, bool gn, float nw) {
        return nw + pad + (gn ? gainW + gap : 0) + (pn ? panW + gap : 0) + buttonsW + (in ? inputW + gap : 0) + pluginMin;
    };
    bool showInput = true, showPan = true, showGain = true;
    if (need(showInput, showPan, showGain, nameW) > avail) showInput = false;
    if (need(showInput, showPan, showGain, nameW) > avail) showPan = false;
    if (need(showInput, showPan, showGain, nameW) > avail) showGain = false;
    if (need(showInput, showPan, showGain, nameW) > avail) {
        nameW = std::max(std::round(90 * s), avail - need(false, false, false, 0.0f));
    }

    // Name and source.
    float x = row.x + std::round(26 * s);
    const float nameBlockY = std::round(row.y + (row.h - bold_->LineHeight() - small_->LineHeight()) * 0.5f);
    bold_->Draw(list_, {x, nameBlockY}, FitText(*bold_, track.name, nameW), track.muted ? theme::kTextDim : theme::kText);
    std::string source = track.SourceLabel();
    if (track.take) source += track.armed ? "  -  take hidden while armed" : "  -  take";
    small_->Draw(list_, {x, nameBlockY + bold_->LineHeight()}, FitText(*small_, source, nameW),
                 isInput ? theme::kTextDim : theme::kTextFaint);
    x += nameW + pad;

    // Gain fader: -60..+12 dB.
    if (showGain) {
        const float w = gainW;
        caption(x, "GAIN");
        char gain[32];
        std::snprintf(gain, sizeof(gain), "%+.1f dB", static_cast<double>(track.gainDb));
        valueRight(x + w, gain, theme::kTextDim);
        const float trackH = std::round(4 * s);
        const ui::Rect bar{x, contentY, w, trackH};
        p.FillRound(bar, trackH, theme::kWell);
        const float frac = std::clamp((track.gainDb + 60.0f) / 72.0f, 0.0f, 1.0f);
        const float knobX = std::round(bar.x + frac * bar.w);
        p.FillRound({bar.x, bar.y, knobX - bar.x, trackH}, trackH, trackColor);
        const float knob = std::round(12 * s);
        p.DrawIcon(ui::Icon::Dot, {knobX - knob * 0.5f, bar.y + trackH * 0.5f - knob * 0.5f, knob, knob}, theme::kText);
        x += w + gap;
    }
    // Pan: bipolar bar from the centre.
    if (showPan) {
        const float w = panW;
        caption(x, "PAN");
        const int panPercent = static_cast<int>(std::lround(std::fabs(track.pan) * 100.0f));
        const std::string pan = panPercent == 0 ? "C" : (track.pan < 0 ? "L" : "R") + std::to_string(panPercent);
        valueRight(x + w, pan, theme::kTextDim);
        const float trackH = std::round(4 * s);
        const ui::Rect bar{x, contentY, w, trackH};
        p.FillRound(bar, trackH, theme::kWell);
        const float mid = std::round(bar.x + bar.w * 0.5f);
        const float end = std::round(mid + track.pan * bar.w * 0.5f);
        p.Fill({std::min(mid, end), bar.y, std::fabs(end - mid), trackH}, trackColor);
        p.Fill({mid - line * 0.5f, bar.y - std::round(3 * s), line, trackH + std::round(6 * s)}, theme::kTextFaint);
        x += w + pad + std::round(6 * s);
    }
    // Toggle buttons: M(ute), A(rm), I(nput monitoring).
    {
        const float bw = std::round(28 * s);
        const float bh = std::round(26 * s);
        const float by = std::round(row.y + (row.h - bh) * 0.5f);
        auto toggle = [&](const char* label, bool on, ui::Color onColor, bool enabled) {
            const ui::Rect box{x, by, bw, bh};
            if (on) {
                p.FillRound(box, theme::kControlRadius * s, onColor);
            } else {
                p.FillRound(box, theme::kControlRadius * s, theme::kWell);
                p.StrokeRound(box, theme::kControlRadius * s, line, theme::kBorderSoft);
            }
            const float tw = bold_->Measure(label);
            bold_->Draw(list_, {std::round(box.x + (box.w - tw) * 0.5f), CentredY(box, *bold_)}, label,
                        on ? theme::kTextOnColor : (enabled ? theme::kTextDim : theme::kBorder));
            x = box.Right() + std::round(6 * s);
        };
        toggle("M", track.muted, theme::kWarning, true);
        toggle("A", track.armed, theme::kDanger, isInput);
        toggle("I", track.monitoring, theme::kGood, isInput);
        x += pad - std::round(6 * s);
    }
    // Input meter, when there's room.
    if (showInput) {
        caption(x, "INPUT");
        const ui::Rect well{x, contentY - std::round(3 * s), inputW, std::round(12 * s)};
        if (isInput && (track.armed || track.monitoring)) {
            const std::uint32_t first = track.stereo ? 0 : track.inputChannel;
            const std::uint32_t count = track.stereo ? 2 : 1;
            const float barH = std::floor((well.h - line * static_cast<float>(count - 1)) / static_cast<float>(count));
            for (std::uint32_t c = 0; c < count; ++c) {
                DrawSegmentMeter(p, {well.x, well.y + static_cast<float>(c) * (barH + line), well.w, barH},
                                 inputMeters_[first + c]);
            }
        } else {
            p.FillRound(well, 3 * s, theme::kWell);
            if (isInput) valueRight(x + inputW, "A or I", theme::kTextFaint);
        }
        x += inputW + pad + std::round(6 * s);
    }

    // Plugin chip.
    const float chipH = std::round(36 * s);
    const ui::Rect chip{x, std::round(row.y + (row.h - chipH) * 0.5f), std::max(std::round(120 * s), row.Right() - pad - x),
                        chipH};
    std::string chipText = track.plugin ? track.plugin->name : "No plugin";
    std::string chipNote;
    ui::Color dot = theme::kTextFaint;
    ui::Color textColor = track.plugin ? theme::kText : theme::kTextFaint;
    std::vector<std::pair<std::string, std::string>> keys; // keycap, label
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
            break;
        case State::Crashed:
            chipNote = it->second.remote->Message();
            dot = theme::kDanger;
            failed = true;
            keys.push_back({"R", "reload"});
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
    p.FillRound(chip, 8 * s, failed ? theme::kDangerSoft : theme::kWell);
    p.StrokeRound(chip, 8 * s, line, failed ? theme::WithAlpha(theme::kDanger, 140) : theme::kBorderSoft);
    const float dotSize = std::round(8 * s);
    float cx = chip.x + std::round(12 * s);
    p.DrawIcon(ui::Icon::Dot, {cx, std::round(chip.y + (chip.h - dotSize) * 0.5f), dotSize, dotSize}, dot);
    cx += dotSize + std::round(10 * s);
    // Key hints from the right.
    float kx = chip.Right() - std::round(10 * s);
    const float midY = chip.y + chip.h * 0.5f;
    for (auto k = keys.rbegin(); k != keys.rend(); ++k) {
        const float labelW = small_->Measure(k->second);
        const float capW = smallBold_->Measure(k->first) + std::round(12 * s);
        const float total = capW + std::round(5 * s) + labelW;
        if (kx - total < cx + std::round(120 * s)) break;
        kx -= total;
        DrawKeycap(p, kx, midY, k->first);
        small_->Draw(list_, {kx + capW + std::round(5 * s), CentredY(chip, *small_)}, k->second, theme::kTextFaint);
        kx -= std::round(12 * s);
    }
    const float room = kx - cx - std::round(8 * s);
    const float nameDrawn = regular_->Draw(list_, {cx, CentredY(chip, *regular_)}, FitText(*regular_, chipText, room),
                                           textColor);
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
        auto button = [&](ui::Icon ic, bool active, ui::Color activeColor, ui::Color idleColor) {
            const ui::Rect b{bx, l.transport.y + inset, bw, bh};
            if (active) p.FillRound(b, 7 * s, theme::WithAlpha(activeColor, 40));
            p.DrawIcon(ic, {std::round(b.x + (b.w - icon) * 0.5f), std::round(b.y + (b.h - icon) * 0.5f), icon, icon},
                       active ? activeColor : idleColor);
            bx += bw;
        };
        button(ui::Icon::Stop, !playing, theme::kText, theme::kTextDim);
        button(ui::Icon::Play, playing && !recordingNow, theme::kGood, theme::kTextDim);
        button(ui::Icon::Record, recordingNow, theme::kDanger, CanRecord() ? theme::WithAlpha(theme::kDanger, 200)
                                                                            : theme::kTextFaint);
        p.Fill({bx + std::round(5 * s), l.transport.y + std::round(10 * s), line, l.transport.h - std::round(20 * s)},
               theme::kBorder);
        const double rate = device_ ? device_->SampleRate() : 48000.0;
        const auto ms = static_cast<std::uint64_t>(static_cast<double>(engine_.PositionFrames()) * 1000.0 / rate);
        char clock[32];
        std::snprintf(clock, sizeof(clock), "%02u:%02u.%u", static_cast<unsigned>(ms / 60000),
                      static_cast<unsigned>((ms / 1000) % 60), static_cast<unsigned>((ms / 100) % 10));
        const float cw = time_->Measure(clock);
        time_->Draw(list_, {std::round(l.time.x + (l.time.w - cw) * 0.5f), CentredY(l.time, *time_)}, clock,
                    recordingNow ? theme::kDanger : (playing ? theme::kText : theme::kTextDim));
        shownClockTenths_ = ms / 100;
    }
    {
        // Master meter (hidden on very narrow windows).
        if (!l.meter.Empty()) {
        const float labelW = smallBold_->Measure("MASTER");
        smallBold_->Draw(list_, {l.meter.x - labelW - std::round(10 * s), CentredY(l.meter, *smallBold_)}, "MASTER",
                         theme::kTextFaint);
        p.FillRound(l.meter, 5 * s, theme::kWell);
        const ui::Rect inner = l.meter.Inset(std::round(3 * s));
        const float barH = std::floor((inner.h - line) * 0.5f);
        DrawSegmentMeter(p, {inner.x, inner.y, inner.w, barH}, meterLeft_);
        DrawSegmentMeter(p, {inner.x, inner.y + barH + line, inner.w, barH}, meterRight_);
        }
    }

    // --- Tracks ------------------------------------------------------------------
    const auto& tracks = undo_.Document().tracks;
    float y = l.tracks.y;
    for (const model::Track& track : tracks) {
        const ui::Rect row{l.tracks.x, y, l.tracks.w, l.trackHeight};
        if (row.Bottom() > l.tracks.Bottom()) break;
        DrawTrackRow(p, track, row);
        y += l.trackHeight + l.trackGap;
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

    if (picker_.IsOpen()) {
        DrawPicker(s, pad);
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

    const float rowH = std::round(34 * s);
    const float inputH = std::round(42 * s);
    const float footerH = std::round(34 * s);
    const float boxW = std::min(w - 2 * pad, std::round(600 * s));
    const std::size_t rows = std::min<std::size_t>(picker_.VisibleCount(), kPickerRows);
    const float listH = rowH * static_cast<float>(std::max<std::size_t>(rows, 1));
    const float boxH = std::round(8 * s) + inputH + std::round(8 * s) + listH + std::round(8 * s) + footerH;
    const ui::Rect box{std::round((w - boxW) * 0.5f), std::round(h * 0.12f), boxW, boxH};
    const float radius = 12 * s;
    p.Shadow(box, radius, std::round(18 * s), theme::kShadow);
    p.FillRound(box, radius, theme::kCard);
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
        if (isSel) p.FillRound(row, 7 * s, theme::kSelection);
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
        const bool animating = engine_.IsPlaying() || meterLeft_ > 0.0f || meterRight_ > 0.0f || inputsShown ||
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
