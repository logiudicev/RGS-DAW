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
    if (!regular_ || !bold_) {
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
    const float transportW = std::round(130 * s);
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
    const std::string projectLabel = undo_.Document().name + (IsDirty() ? "  (unsaved)" : "");
    regular_->Draw(list_, {pad + nameW + pad, centredY(l.header, *regular_)}, projectLabel, theme::kText);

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
    const bool recordingNow = engine_.IsRecording();
    const char* transport = recordingNow ? "RECORDING" : (playing ? "PLAYING" : "STOPPED");
    const float transportW = bold_->Measure(transport);
    const float dot = std::round(10 * s);
    const float transportX = l.header.Right() - pad - transportW;
    list_.AddRect({transportX - dot - std::round(8 * s), std::round(l.header.y + (l.header.h - dot) * 0.5f), dot, dot},
                  recordingNow ? theme::kDanger : (playing ? theme::kGood : theme::kTextDim), white);
    bold_->Draw(list_, {transportX, centredY(l.header, *bold_)}, transport,
                recordingNow ? theme::kDanger : (playing ? theme::kGood : theme::kTextDim));

    // Tracks.
    const auto& tracks = undo_.Document().tracks;
    float y = l.tracks.y;
    for (const model::Track& track : tracks) {
        const ui::Rect row{l.tracks.x, y, l.tracks.w, l.trackHeight};
        if (row.Bottom() > l.tracks.Bottom()) break;
        const bool selected = controller_.SelectedTrack() == track.id;
        list_.AddRect(row, theme::kPanelRaised, white);
        list_.AddFrame(row, selected ? std::round(2 * s) : line, selected ? theme::kAccent : theme::kBorder, white);
        // Columns: name | source (+ take) | gain | pan | M A I | input meter | plugin slot.
        float x = row.x + pad;
        bold_->Draw(list_, {x, centredY(row, *bold_)}, FitText(*bold_, track.name, std::round(80 * s)), theme::kText);
        x += std::round(80 * s) + pad;
        const bool isInput = track.source == model::TrackSource::Input;
        std::string source = track.SourceLabel();
        if (track.take) source += track.armed ? "  (take hidden while armed)" : "  + take";
        const float sourceW = std::round(190 * s);
        regular_->Draw(list_, {x, centredY(row, *regular_)}, FitText(*regular_, source, sourceW),
                       isInput ? theme::kText : theme::kTextDim);
        x += sourceW + pad;
        char gain[32];
        std::snprintf(gain, sizeof(gain), "%+.1f dB", static_cast<double>(track.gainDb));
        regular_->Draw(list_, {x, centredY(row, *regular_)}, gain, theme::kText);
        x += regular_->Measure("-60.0 dB") + pad;
        const int panPercent = static_cast<int>(std::lround(std::fabs(track.pan) * 100.0f));
        const std::string pan = panPercent == 0 ? "C" : (track.pan < 0 ? "L" : "R") + std::to_string(panPercent);
        regular_->Draw(list_, {x, centredY(row, *regular_)}, pan, theme::kText);
        x += regular_->Measure("R100") + pad;

        // Toggle boxes: M(ute), A(rm), I(nput monitoring).
        auto toggle = [&](const char* label, bool on, ui::Color onColor, bool enabled) {
            const ui::Rect box{x, row.y + pad, std::round(26 * s), row.h - 2 * pad};
            list_.AddRect(box, on ? onColor : theme::kPanel, white);
            const float w = bold_->Measure(label);
            bold_->Draw(list_, {std::round(box.x + (box.w - w) * 0.5f), centredY(box, *bold_)}, label,
                        on ? theme::kBackground : (enabled ? theme::kTextDim : theme::kBorder));
            x = box.Right() + std::round(4 * s);
        };
        toggle("M", track.muted, theme::kWarning, true);
        toggle("A", track.armed, theme::kDanger, isInput);
        toggle("I", track.monitoring, theme::kGood, isInput);
        x += pad;

        // Input meter: the track's input channel(s), while armed or monitoring.
        const ui::Rect meter{x, row.y + pad, std::round(90 * s), row.h - 2 * pad};
        list_.AddRect(meter, theme::kBackground, white);
        if (isInput && (track.armed || track.monitoring)) {
            const std::uint32_t first = track.stereo ? 0 : track.inputChannel;
            const std::uint32_t count = track.stereo ? 2 : 1;
            const float inBarH = std::floor((meter.h - line * static_cast<float>(count - 1)) / static_cast<float>(count));
            for (std::uint32_t c = 0; c < count; ++c) {
                const float level = inputMeters_[first + c];
                const float db = level > 0.0f ? 20.0f * std::log10(level) : -60.0f;
                const float fraction = std::clamp((db + 60.0f) / 60.0f, 0.0f, 1.0f);
                const ui::Color color = db > -0.5f ? theme::kMeterClip : (db > -12.0f ? theme::kMeterHigh : theme::kMeterLow);
                list_.AddRect({meter.x, meter.y + static_cast<float>(c) * (inBarH + line), std::round(meter.w * fraction), inBarH},
                              color, white);
            }
        } else if (isInput) {
            regular_->Draw(list_, {meter.x + std::round(4 * s), centredY(meter, *regular_)}, "A or I: level",
                           theme::kBorder);
        }
        x = meter.Right() + pad;
        const ui::Rect slot{x, row.y + pad, std::max(std::round(120 * s), row.Right() - pad - x), row.h - 2 * pad};
        std::string slotText = track.plugin ? track.plugin->name : "No plugin (P)";
        ui::Color slotColor = track.plugin ? theme::kText : theme::kTextDim;
        ui::Color slotBack = theme::kPanel;
#if RGSDAW_HAVE_PLUGINS
        if (auto it = pluginSlots_.find(track.id); track.plugin && it != pluginSlots_.end()) {
            using State = plugins::RemotePlugin::State;
            switch (it->second.remote->GetState()) {
            case State::Starting: slotText += "   loading..."; slotColor = theme::kTextDim; break;
            case State::Running: slotText += "   (E window)"; break;
            case State::Crashed:
                slotText += "   " + it->second.remote->Message() + "   R to reload";
                slotColor = theme::kText;
                slotBack = {110, 30, 30, 255};
                break;
            case State::Failed:
                slotText += "   failed: " + it->second.remote->Message();
                slotColor = theme::kText;
                slotBack = {110, 30, 30, 255};
                break;
            }
        }
#endif
        list_.AddRect(slot, slotBack, white);
        regular_->Draw(list_, {slot.x + pad, centredY(slot, *regular_)}, slotText, slotColor);
        y += l.trackHeight + l.trackGap;
    }
    if (tracks.empty()) {
        const char* empty = "No tracks. Ctrl+T adds one.";
        regular_->Draw(list_, {l.tracks.x, l.tracks.y}, empty, theme::kTextDim);
    }

    // Status bar: last undoable action, audio, GPU.
    list_.AddRect(l.status, theme::kPanel, white);
    list_.AddRect({0, l.status.y, l.status.w, line}, theme::kBorder, white);
    std::string undoHint = undo_.CanUndo() ? "Ctrl+Z: " + undo_.UndoName() : "Nothing to undo";
#if RGSDAW_HAVE_PLUGINS
    if (const auto sel = controller_.SelectedTrack()) {
        if (auto it = pluginSlots_.find(*sel); it != pluginSlots_.end() &&
            it->second.remote->GetState() == plugins::RemotePlugin::State::Running &&
            it->second.remote->Message() != it->second.remote->PluginName()) {
            undoHint += "   |   " + it->second.remote->Message();
        }
    }
#endif
    if (!pluginNote_.empty()) undoHint += "   |   " + pluginNote_;
    char status[384];
    std::string input = "No input";
    if (device_) {
        const std::string selected = device_->SelectedInputDevice();
        input = "In: " + (selected.empty() ? std::string("none") : selected) + " (" +
                std::to_string(device_->InputChannels()) + ")";
    }
    std::snprintf(status, sizeof(status), "Ctrl+K commands   |   %s   |   %s   |   %s   |   GPU: %s", undoHint.c_str(),
                  audioStatus_.c_str(), input.c_str(), renderer_->DriverName().c_str());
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
        // The hint gets up to 40% of the row; the title gets the rest.
        const std::string hint = item.hint.empty() ? std::string() : FitText(*regular_, item.hint, row.w * 0.4f);
        const float hintW = hint.empty() ? 0.0f : regular_->Measure(hint);
        const float titleRoom = row.w - 2 * pad - (hint.empty() ? 0.0f : hintW + 2 * pad);
        regular_->Draw(list_, {row.x + pad, rowTextY}, FitText(*regular_, item.title, titleRoom), theme::kText);
        if (!hint.empty()) {
            regular_->Draw(list_, {row.Right() - pad - hintW, rowTextY}, hint, theme::kTextDim);
        }
        y += rowH;
    }
    if (rows == 0) {
        const char* hint = picker_.IsTextPrompt() ? "Enter to confirm, Esc to cancel" : "No matches";
        regular_->Draw(list_, {box.x + 2 * pad, y + std::round(6 * s)}, hint, theme::kTextDim);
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
