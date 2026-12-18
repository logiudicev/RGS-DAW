#include "DawApp.h"
#include "render/MixGraph.h"
#include "song/Takes.h"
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

std::filesystem::path AssetsDir() {
    const char* base = SDL_GetBasePath(); // folder of the executable, owned by SDL
    return std::filesystem::path(base != nullptr ? base : "") / "assets";
}

namespace {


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
    openServer_.reset(); // no more requests calling back into us
    if (exportWin_.worker.joinable()) { // quitting mid-export: stop it, leave the folder as it was
        exportWin_.cancel.store(true);
        exportWin_.worker.join();
    }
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

std::uint64_t DawApp::BeatFrame(double beat) const {
    return BeatToFrame(undo_.Document(), beat, device_ ? device_->SampleRate() : 48000.0);
}

void DawApp::TogglePlay() {
    if (exporting_ && !engine_.IsPlaying()) {
        pluginNote_ = "Exporting stems: playback waits until it's done";
        DamageAll();
        return;
    }
    if (engine_.IsRecording()) {
        StopRecording();
    } else if (engine_.IsPlaying()) {
        // Stop goes back to where playback began (FL's song position).
        engine_.Stop();
        engine_.Seek(songMode_ ? BeatFrame(songPositionBeat_) : 0);
    } else {
        SyncWithDocument(); // the schedule matches the mode and pattern before playing
        // With the loop on, playback starts inside it (at its start if the song position is outside).
        const model::SongMarkers& m = undo_.Document().markers;
        if (songMode_ && m.loop && (songPositionBeat_ < m.loopStartBeat || songPositionBeat_ >= m.loopEndBeat)) {
            songPositionBeat_ = m.loopStartBeat;
        }
        const std::uint64_t from = songMode_ ? BeatFrame(songPositionBeat_) : 0;
        if (streamer_) streamer_->Prime(from); // the takes' first moments are in memory before the transport moves
        DrainLoudness(); // what played before belongs to the last run
        engine_.Play(from);
        ResetLoudness();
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
    pickerRefresh_ = nullptr;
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

bool DawApp::IsDirty() const { return !(undo_.Document() == savedProject_) || pluginStatesDirty_; }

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
    sampleListStale_ = true;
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
        sampleListStale_ = true;
        takeStreams_.clear();
    }
    undo_.SetProjectName(name);
    std::string error;
    if (!model::SaveProject(projectDir_, undo_.Document(), error)) {
        pluginNote_ = "Cannot save: " + error;
        return false;
    }
    projectNamed_ = true;
    savedProject_ = undo_.Document();
    if (!SavePluginStates(error)) {
        pluginNote_ = "Saved the song, but not its plugin settings: " + error;
        return false;
    }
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
    pickerRefresh_ = nullptr;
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
    ResetPlugins();
    undo_ = model::UndoStack(*loaded.project);
    savedProject_ = *loaded.project;
    projectDir_ = folder;
    sampleListStale_ = true;
    projectNamed_ = true;
    takeStreams_.clear();
    waveforms_.clear();
    plSelection_.clear();
    controller_.Select(std::nullopt);
    controller_.FixSelection();
    // A new history can have the same version number as the old one, so
    // force a full sync (graph, plugins, redraw).
    syncedVersion_ = ~0ull;
    songPositionBeat_ = undo_.Document().markers.startBeat;
    pluginNote_ = "Opened " + folder.filename().string();
    pluginCheckPending_ = true;
    pluginCheckAfterMs_ = SDL_GetTicks() + 600;
    // Before the Playlist played clips, a take played from the start by
    // itself. Keep such projects sounding the same: give each take that has
    // no audio clip one at the start, as an undoable step.
    recordStartBeat_ = 0.0;
    std::size_t placed = 0;
    for (const model::Track& t : model::Project(undo_.Document()).tracks) {
        if (!t.take) continue;
        const auto& clips = undo_.Document().clips;
        const bool hasClip = std::any_of(clips.begin(), clips.end(), [&](const model::Clip& c) {
            return c.kind == model::ClipKind::Audio && c.trackId == t.id;
        });
        if (!hasClip) {
            PlaceTakeClip(t.id, *t.take);
            ++placed;
        }
    }
    if (placed > 0) pluginNote_ += " - placed " + std::to_string(placed) + " take(s) on the Playlist";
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
    pickerRefresh_ = nullptr;
    SDL_StartTextInput(window_);
}

void DawApp::NewProject() {
    if (!ConfirmDiscard("file.new", "start a new project")) return;
    if (engine_.IsRecording()) StopRecording();
    engine_.Stop();
    ResetPlugins();
    undo_ = model::UndoStack(model::Project{});
    controller_.AddTrack();
    undo_ = model::UndoStack(undo_.Document());
    savedProject_ = undo_.Document();
    takeStreams_.clear();
    waveforms_.clear();
    plSelection_.clear();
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
        if (t.armed && t.source == model::TrackSource::Input && !t.frozen) return true;
    }
    return CanRecordNotes();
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
        if (!t.armed || t.source != model::TrackSource::Input || t.frozen) continue;
        std::string name = t.name;
        for (char& c : name) if (!std::isalnum(static_cast<unsigned char>(c))) c = '-';
        takes.push_back({t.id, TakesFolder() / (name + "-" + stamp + ".wav"), t.stereo ? 2u : 1u});
    }
    std::string error;
    const std::uint32_t latency = device_->RoundTripLatencyFrames();
    const bool notes = CanRecordNotes();
    if (takes.empty() && !notes) {
        pluginNote_ = "Arm a track with A first (or connect a MIDI keyboard to record notes)";
        DamageAll();
        return;
    }
    if (!takes.empty() && !recorder_.Start(takes, static_cast<std::uint32_t>(device_->SampleRate()), error, latency)) {
        pluginNote_ = "Cannot record: " + error;
        DamageAll();
        return;
    }
    if (notes) StartNoteRecording();
    PushGraph(); // hands the record streams to the audio thread
    engine_.CollectGarbage();
    recordStartBeat_ = songMode_ ? songPositionBeat_ : 0.0;
    if (streamer_) streamer_->Prime(BeatFrame(recordStartBeat_));
    engine_.Record(BeatFrame(recordStartBeat_)); // the take lines up with the song where recording began
    lastMeterTime_ = static_cast<double>(SDL_GetTicksNS()) * 1e-9;
    if (takes.empty()) {
        pluginNote_ = "Recording notes from the keyboard";
    } else {
        char note[112];
        std::snprintf(note, sizeof(note), "Recording%s (latency compensation %u frames, %.1f ms)", notes ? " audio and notes" : "",
                      latency, 1000.0 * latency / device_->SampleRate());
        pluginNote_ = note;
    }
    DamageAll();
}

void DawApp::StopRecording() {
    engine_.Stop();
    const auto finished = recorder_.Stop();
    std::uint64_t dropped = 0;
    // One undoable step for the whole recording: each channel's older clips
    // keep their takes, the new takes go on the Playlist (a clip per loop
    // pass, stacked downwards, the newest pass playing).
    std::vector<model::RecordedTake> recorded;
    model::Project placing = undo_.Document(); // lanes taken by earlier channels' new clips count as busy
    const double rate = device_ ? device_->SampleRate() : 48000.0;
    for (const audio::FinishedTake& take : finished) {
        dropped += take.droppedFrames;
        const std::string relative = std::string(model::kTakesFolderName) + "/" + take.file.filename().string();
        takeStreams_.erase(relative); // a new file: open it again
        model::RecordedTake rt;
        rt.trackId = take.trackId;
        rt.file = relative;
        if (const auto stream = TakeStreamFor(relative); stream && stream->Frames() > 0) {
            rt.clips = TakePassClips(recordStartBeat_, FrameToBeat(placing, stream->Frames(), rate), placing.markers);
            PlaceOnFreeLanes(placing, rt.clips);
            for (model::Clip c : rt.clips) {
                c.trackId = take.trackId;
                placing.clips.push_back(c);
            }
        }
        recorded.push_back(std::move(rt));
    }
    if (!recorded.empty()) {
        if (auto edit = model::MakeRecordTakes(undo_.Document(), recorded)) undo_.Do(std::move(edit));
    }
    if (noteRecording_) FinishNoteRecording();
    engine_.Seek(BeatFrame(recordStartBeat_));
    if (dropped > 0) pluginNote_ = "Recording lost " + std::to_string(dropped) + " samples (disk too slow)";
    else if (!finished.empty()) pluginNote_ = "Recorded " + std::to_string(finished.size()) + " take(s)";
    PushGraph();
    DamageAll();
}

// Take audio the disk didn't deliver in time plays as silence; say so once per
// new batch, so a slow disk is noticed rather than heard as mystery gaps.
void DawApp::ReportStreamMisses() {
    std::uint64_t misses = 0;
    for (const auto& [file, stream] : takeStreams_) misses += stream ? stream->Misses() : 0;
    if (misses > reportedMisses_) {
        pluginNote_ = "The disk couldn't keep up: " + std::to_string(misses - reportedMisses_) + " short gap(s) in takes";
        reportedMisses_ = misses;
        DamageAll();
    }
}

void DawApp::PlaceTakeClip(std::uint32_t trackId, const std::string& take) {
    const auto clip = TakeStreamFor(take);
    const model::Project& doc = undo_.Document();
    if (!clip || clip->Frames() == 0) return;
    const double rate = device_ ? device_->SampleRate() : 48000.0;
    const double beats = FrameToBeat(doc, clip->Frames(), rate);
    // The first lane that is free where the take goes.
    std::uint32_t lane = 0;
    for (;; ++lane) {
        bool busy = false;
        for (const model::Clip& c : doc.clips) {
            if (c.lane == lane && c.startBeat < recordStartBeat_ + beats && recordStartBeat_ < c.startBeat + c.lengthBeats) busy = true;
        }
        if (!busy || lane + 1 >= model::kMaxPlaylistLanes) break;
    }
    model::Clip c;
    c.kind = model::ClipKind::Audio;
    c.trackId = trackId;
    c.take = take;
    c.lane = lane;
    c.startBeat = recordStartBeat_;
    c.lengthBeats = beats;
    undo_.Do(model::MakeAddClip(doc, c));
}

std::shared_ptr<audio::TakeStream> DawApp::TakeStreamFor(const std::string& file) {
    if (auto it = takeStreams_.find(file); it != takeStreams_.end()) return it->second;
    std::string error;
    // Take paths are relative to the project folder. Only the header is read
    // here; the streamer loads the audio as playback needs it.
    std::shared_ptr<audio::TakeStream> stream = audio::TakeStream::Open(projectDir_ / file, error);
    if (!stream) pluginNote_ = error;
    takeStreams_[file] = stream;
    return stream;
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
    pickerRefresh_ = nullptr;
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
    pluginHosts_ = plugins::DefaultPluginHosts(std::filesystem::path(base != nullptr ? base : ""));
    scanThread_ = std::thread([this] {
        auto files = plugins::FindPluginFiles(plugins::DefaultSearchPaths());
        // Windows plugins: set up the DAW's own Wine prefix first (seconds the
        // first time, so outside any one plugin's scan timeout), then look in it.
        std::string windowsProblem;
        if (pluginHosts_.HasBridge()) {
            windowsProblem = plugins::PrepareWinePrefix(pluginHosts_, 180000);
            if (windowsProblem.empty()) {
                for (auto& f : plugins::FindPluginFiles(plugins::WindowsSearchPaths(pluginHosts_))) files.push_back(f);
            }
        }
        auto result = plugins::ScanPlugins(pluginHosts_, files, plugins::DefaultCacheFile(), 15000,
                                           [this](const plugins::ScanResult& soFar) {
                                               {
                                                   std::lock_guard lock(scanMutex_);
                                                   scanResult_ = soFar;
                                               }
                                               WakeUi();
                                           });
        if (!windowsProblem.empty()) result.failures.push_back({"Windows plugins", windowsProblem});
        {
            std::lock_guard lock(scanMutex_);
            scanResult_ = std::move(result);
            scanDone_ = true;
        }
        WakeUi();
    });
}

bool DawApp::CanChoosePlugin() const { return true; }

namespace {
std::string PluginDetail(const plugins::PluginInfo& p, bool sayKind) {
    std::string detail = sayKind ? std::string(plugins::IsInstrument(p) ? "Instrument  " : "Effect  ") : std::string();
    if (!p.vendor.empty()) detail += p.vendor + "  ";
    return detail + plugins::FormatOf(p.path);
}
} // namespace

// The instrument chooser: instruments only. trackId 0: the choice becomes a new channel.
std::vector<PickerItem> DawApp::InstrumentPickerItems(std::uint32_t trackId) {
    std::vector<PickerItem> items;
    std::lock_guard lock(scanMutex_);
    for (const plugins::PluginInfo& p : scanResult_.plugins) {
        if (!plugins::IsInstrument(p)) continue;
        model::PluginRef ref{p.path, p.id, p.name};
        items.push_back({p.name, PluginDetail(p, false), [this, trackId, ref] {
                             if (trackId == 0) {
                                 controller_.AddInstrumentChannel(ref);
                                 return;
                             }
                             controller_.Select(trackId);
                             controller_.SetInstrumentForSelected(ref);
                         }});
    }
    for (const plugins::ScanFailure& f : scanResult_.failures) {
        items.push_back({std::filesystem::path(f.path).filename().string() + " (unavailable)", f.reason, nullptr});
    }
    if (!scanDone_) items.push_back({"Still scanning for plugins...", "", nullptr});
    else if (items.empty()) items.push_back({"No instruments found (CLAP in ~/.clap, VST3 in ~/.vst3)", "", nullptr});
    return items;
}

// The insert chooser: our own effects first, then plugin effects, then
// plugin instruments (some effects list themselves as instruments).
std::vector<PickerItem> DawApp::InsertPickerItems(model::InsertOwner owner) {
    std::vector<PickerItem> items = BuiltInEffectItems(owner);
    std::lock_guard lock(scanMutex_);
    for (int pass = 0; pass < 2; ++pass) {
        for (const plugins::PluginInfo& p : scanResult_.plugins) {
            if (plugins::IsInstrument(p) != (pass == 1)) continue;
            model::InsertSlot slot;
            slot.plugin = model::PluginRef{p.path, p.id, p.name};
            items.push_back({p.name, PluginDetail(p, true), [this, owner, slot] {
                                 controller_.SelectOwner(owner);
                                 controller_.AddInsert(slot);
                             }});
        }
    }
    for (const plugins::ScanFailure& f : scanResult_.failures) {
        items.push_back({std::filesystem::path(f.path).filename().string() + " (unavailable)", f.reason, nullptr});
    }
    if (!scanDone_) items.push_back({"Still scanning for plugins...", "", nullptr});
    return items;
}

void DawApp::ChooseInsert(model::InsertOwner owner) {
    if (undo_.Document().InsertsOf(owner) == nullptr) return;
    picker_.Open("Add an effect to " + undo_.Document().OwnerName(owner), InsertPickerItems(owner));
    pickerRefresh_ = [this, owner] { return InsertPickerItems(owner); };
    SDL_StartTextInput(window_);
}

void DawApp::ChooseInstrument(std::uint32_t trackId) {
    picker_.Open("Choose the channel's instrument", InstrumentPickerItems(trackId));
    pickerRefresh_ = [this, trackId] { return InstrumentPickerItems(trackId); };
    SDL_StartTextInput(window_);
}

void DawApp::ChooseInstrumentForNewChannel() {
    picker_.Open("Add a channel with an instrument", InstrumentPickerItems(0));
    pickerRefresh_ = [this] { return InstrumentPickerItems(0); };
    SDL_StartTextInput(window_);
}

void DawApp::OpenPluginSlotEditor(std::uint64_t key) {
    if (auto it = pluginSlots_.find(key); it != pluginSlots_.end()) it->second.remote->ShowEditor();
}

void DawApp::ReloadPluginSlot(std::uint64_t key) {
    if (auto it = pluginSlots_.find(key); it != pluginSlots_.end()) {
        const model::PluginRef ref = it->second.ref;
        LaunchPlugin(key, ref);
        PushGraph();
        DamageAll();
    }
}

DawApp::SlotState DawApp::PluginSlotState(std::uint64_t key) const {
    const auto it = pluginSlots_.find(key);
    if (it == pluginSlots_.end()) return SlotState::None;
    using State = plugins::RemotePlugin::State;
    switch (it->second.remote->GetState()) {
    case State::Starting: return SlotState::Starting;
    case State::Running: return SlotState::Running;
    case State::Crashed: return SlotState::Crashed;
    case State::Failed: return SlotState::Failed;
    }
    return SlotState::None;
}


// The largest call the live engine makes to a processor: the device's block,
// or the graph's chunk size if that is smaller.
std::uint32_t DawApp::LiveBlockFrames() const {
    const std::uint32_t device = device_ ? device_->BlockFrames() : 0;
    return device > 0 ? std::min<std::uint32_t>(device, 2048) : 2048;
}

std::string DawApp::PluginStateFile(std::uint64_t key) {
    return IsInsertKey(key)
        ? model::PluginStateFileName(model::PluginStateOwner::Insert, static_cast<std::uint32_t>(key & 0xFFFFFFFFu))
        : model::PluginStateFileName(model::PluginStateOwner::Instrument, static_cast<std::uint32_t>(key >> 1));
}

// The plugin's current settings if it can answer, else the last known ones.
std::optional<model::PluginState> DawApp::CaptureState(PluginSlot& slot) {
    if (slot.remote && slot.remote->GetState() == plugins::RemotePlugin::State::Running) {
        std::string bytes;
        std::string error;
        if (slot.remote->SaveState(bytes, error, 3000)) {
            slot.lastState = model::PluginState{slot.ref.pluginId, std::move(bytes)};
        } else {
            pluginNote_ = slot.ref.name + ": " + error;
        }
    }
    return slot.lastState;
}

void DawApp::LaunchPlugin(std::uint64_t key, const model::PluginRef& ref) {
    // Settings to start with: the running host's (a reload), then a stopped
    // host's from this session (undo), then the song folder's.
    std::optional<model::PluginState> state;
    if (auto it = pluginSlots_.find(key); it != pluginSlots_.end() && it->second.ref.pluginId == ref.pluginId) {
        state = CaptureState(it->second);
    }
    if (auto c = pluginStateCache_.find(key); !state && c != pluginStateCache_.end() && c->second.pluginId == ref.pluginId) {
        state = c->second;
    }
    if (!state) state = model::ReadPluginState(projectDir_, PluginStateFile(key), ref.pluginId);
    pluginStateCache_.erase(key);
    if (pluginStatus_.StatusOf(ref.pluginId) == model::PluginStatus::Blocked) {
        // Blocked in the plugin list: never started. Its settings are kept, so
        // unblocking (or another machine) brings it back as it was.
        pluginNote_ = ref.name + (IsInsertKey(key) ? " is blocked in the plugin list, so it's skipped (the sound passes through)"
                                                    : " is blocked in the plugin list, so its channel is silent");
        pluginSlots_.erase(key);
        if (state) pluginStateCache_[key] = *state;
        return;
    }

    plugins::LaunchInfo info{pluginHosts_, ref.path, ref.pluginId, device_ ? device_->SampleRate() : 48000.0, 2048,
                             state ? state->bytes : std::string(), LiveBlockFrames()};
    info.extraOutputs = !IsInsertKey(key); // an instrument slot: room for a drum kit's outputs (effects stay small)
    std::string error;
    auto remote = plugins::RemotePlugin::Launch(info, [this] { WakeUi(); }, error);
    if (!remote) {
        pluginNote_ = error;
        pluginSlots_.erase(key);
        if (state) pluginStateCache_[key] = *state;
        return;
    }
    // The old host (if any) shuts down when the last graph using it is freed.
    pluginSlots_[key] = {ref, std::move(remote), state, false};
}

void DawApp::PollPluginChanges() {
    bool latencyChanged = false;
    bool automationTargets = false;
    for (auto& [key, slot] : pluginSlots_) {
        if (slot.remote->TakeChanged()) pluginStatesDirty_ = true;
        if (slot.remote->TakeLatencyChanged()) latencyChanged = true;
        // Running for the first time: its latency is known now, and its
        // parameters (automation clips on them can play).
        const bool running = slot.remote->GetState() == plugins::RemotePlugin::State::Running;
        if (running != slot.wasRunning) {
            slot.wasRunning = running;
            latencyChanged = latencyChanged || (running && slot.remote->PluginLatency() > 0);
            automationTargets = automationTargets || running;
        }
        // A knob moved in its window: the "last tweaked" parameter.
        const plugins::RemotePlugin::Touch touch = slot.remote->LastTouched();
        if (touch.seq != slot.touchSeq) {
            slot.touchSeq = touch.seq;
            lastTweak_ = LastTweak{key, touch.index};
            const auto params = slot.remote->Params();
            if (touch.index < params.size()) {
                pluginNote_ = "Last tweaked: " + slot.remote->PluginName() + " " + params[touch.index].name +
                              "  -  Ctrl+K \"last tweaked\" makes an automation clip for it";
                DamageAll();
            }
        }
    }
    if (automationTargets) {
        const model::Project& doc = undo_.Document();
        automationTargets = std::any_of(doc.clips.begin(), doc.clips.end(), [](const model::Clip& c) {
            return c.automation && (c.automation->target == model::AutomationTarget::InstrumentParam ||
                                    c.automation->target == model::AutomationTarget::EffectParam);
        });
    }
    if (latencyChanged || automationTargets) PushGraph(); // delay compensation and automation lanes follow
}

bool DawApp::SavePluginStates(std::string& error) {
    // Every plugin slot the song has, running here or not: a plugin that's
    // missing on this machine, blocked or frozen keeps its settings.
    const model::Project& doc = undo_.Document();
    std::vector<model::SlotToSave> slots;
    auto add = [&](std::uint64_t key, const model::PluginRef& ref) {
        model::SlotToSave slot{PluginStateFile(key), ref.pluginId, std::nullopt, std::nullopt};
        if (auto it = pluginSlots_.find(key); it != pluginSlots_.end()) slot.live = CaptureState(it->second);
        if (auto c = pluginStateCache_.find(key); c != pluginStateCache_.end()) slot.remembered = c->second;
        slots.push_back(std::move(slot));
    };
    for (const model::Track& t : doc.tracks) {
        if (t.instrument) add(InstrumentKey(t.id), *t.instrument);
    }
    for (const auto& [chainOwner, chain] : doc.AllInsertChains()) {
        for (const model::InsertSlot& slot : *chain) {
            if (slot.plugin) add(InsertKey(slot.id), *slot.plugin);
        }
    }
    std::map<std::string, model::PluginState> files = model::StatesToSave(projectDir_, slots);
    // Section snapshots, and the base settings of plugins playing one now.
    for (auto& [name, state] : SnapshotFiles()) files[name] = std::move(state);
    if (!model::WritePluginStates(projectDir_, files, error)) return false;
    pluginStatesDirty_ = false;
    return true;
}

void DawApp::ResetPlugins() {
    pluginSlots_.clear();
    pluginStateCache_.clear();
    pluginStatesDirty_ = false;
    snapshots_.Reset();
    snapshotSectionKnown_ = false;
}

// Starts or stops plugin hosts so they match the document: every channel's
// instrument and every plugin in an insert chain.
void DawApp::SyncPlugins() {
    const model::Project& doc = undo_.Document();
    std::map<std::uint64_t, const model::PluginRef*> wanted;
    for (const model::Track& t : doc.tracks) {
        if (t.instrument && !t.frozen) wanted[InstrumentKey(t.id)] = &*t.instrument; // frozen: its hosts stop, settings kept
    }
    for (const auto& [chainOwner, chain] : doc.AllInsertChains()) {
        if (chainOwner.kind == model::InsertOwner::Kind::Track) {
            const model::Track* t = doc.FindTrack(chainOwner.id);
            if (t != nullptr && t->frozen) continue;
        }
        for (const model::InsertSlot& slot : *chain) {
            if (slot.plugin) wanted[InsertKey(slot.id)] = &*slot.plugin;
        }
    }
    for (auto it = pluginSlots_.begin(); it != pluginSlots_.end();) {
        if (wanted.contains(it->first)) {
            ++it;
            continue;
        }
        // Remember its settings in case the slot comes back (undo).
        if (std::optional<model::PluginState> state = CaptureState(it->second)) pluginStateCache_[it->first] = *state;
        it = pluginSlots_.erase(it);
    }
    for (const auto& [key, ref] : wanted) {
        const auto it = pluginSlots_.find(key);
        if (it != pluginSlots_.end() && !(it->second.ref == *ref) && it->second.ref.pluginId != ref->pluginId) {
            // Another plugin in this slot: keep the old one's settings for undo.
            if (std::optional<model::PluginState> state = CaptureState(it->second)) pluginStateCache_[key] = *state;
        }
        if (it == pluginSlots_.end() || !(it->second.ref == *ref)) LaunchPlugin(key, *ref);
    }
}

#else

std::vector<PickerItem> DawApp::InstrumentPickerItems(std::uint32_t) { return {}; }
std::vector<PickerItem> DawApp::InsertPickerItems(model::InsertOwner owner) { return BuiltInEffectItems(owner); }
void DawApp::ChooseInsert(model::InsertOwner owner) {
    if (undo_.Document().InsertsOf(owner) == nullptr) return;
    picker_.Open("Add an effect to " + undo_.Document().OwnerName(owner), InsertPickerItems(owner));
    pickerRefresh_ = nullptr;
    SDL_StartTextInput(window_);
}
void DawApp::ChooseInstrument(std::uint32_t) {}
void DawApp::ChooseInstrumentForNewChannel() {}
void DawApp::OpenPluginSlotEditor(std::uint64_t) {}
void DawApp::ReloadPluginSlot(std::uint64_t) {}
DawApp::SlotState DawApp::PluginSlotState(std::uint64_t) const { return SlotState::None; }
void DawApp::StartPluginScan() {}
bool DawApp::CanChoosePlugin() const { return false; }
void DawApp::SyncPlugins() {}
void DawApp::PollPluginChanges() {}
bool DawApp::SavePluginStates(std::string&) { return true; }
void DawApp::ResetPlugins() {
    pluginStatesDirty_ = false;
    snapshots_.Reset();
    snapshotSectionKnown_ = false;
}
std::string DawApp::PluginStateFile(std::uint64_t) { return {}; }

#endif

// The channel's instrument window: the sampler's, or the plugin's.
void DawApp::OpenInstrumentEditor(std::uint32_t trackId) {
    const model::Track* t = undo_.Document().FindTrack(trackId);
    if (t != nullptr && t->sampler) {
        OpenSamplerEditor(trackId);
        return;
    }
    OpenPluginSlotEditor(InstrumentKey(trackId));
}

// A sampler reloads its sample from disk (it may have been missing); a plugin restarts.
void DawApp::ReloadInstrument(std::uint32_t trackId) {
    const model::Track* t = undo_.Document().FindTrack(trackId);
    if (t != nullptr && t->sampler) {
        sampleCache_.erase(ResolveSample(t->sampler->sample).string());
        samplers_.erase(trackId);
        PushGraph();
        DamageAll();
        return;
    }
    ReloadPluginSlot(InstrumentKey(trackId));
}

bool DawApp::InstrumentNeedsReload(std::uint32_t trackId) const {
    const model::Track* t = undo_.Document().FindTrack(trackId);
    if (t != nullptr && t->sampler) {
        const auto sampler = SamplerFor(trackId);
        return sampler && sampler->Sample() == nullptr;
    }
    const SlotState st = PluginSlotState(InstrumentKey(trackId));
    return st == SlotState::Crashed || st == SlotState::Failed;
}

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
    streamer_ = std::make_unique<audio::TakeStreamer>([this] { return engine_.PositionFrames(); },
                                                      [this] { return engine_.IsPlaying(); },
                                                      [this] { WakeUi(); }); // a waveform is ready: redraw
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
    LoadPluginStatus(); // before the first sync launches any plugin: blocked ones stay off
    if (const char* noIdle = std::getenv("RGSDAW_NO_IDLE"); noIdle != nullptr && *noIdle != '\0' && *noIdle != '0') {
        engine_.SetIdleAllowed(false); // run the graph every block, even stopped and silent
    }
    SyncWithDocument();
    settingsFile_ = model::DefaultUserSettingsFile();
    {
        auto loaded = model::LoadUserSettings(settingsFile_);
        settings_ = loaded.settings;
        if (!loaded.problems.empty()) settingsNote_ = "Settings: " + loaded.problems.front();
    }
    loadedFontRegular_ = DefaultSkin().fontRegular;
    loadedFontBold_ = DefaultSkin().fontBold;
    skinFolder_ = DefaultSkinFolder();
    skins_.Refresh(skinFolder_);
    ApplySkin(settings_.skin, false);
    UpdateScale();
    SDL_StopTextInput(window_);
    SDL_ShowWindow(window_);

    // --open, and requests from the engine while we run.
    if (!options_.openFolder.empty()) {
        std::string why;
        if (auto project = ResolveOpenTarget(options_.openFolder, why)) LoadFrom(*project);
        else pluginNote_ = "Can't open " + options_.openFolder.string() + ": " + why;
    }
    if (!options_.exitAfterFirstFrame) {
        openServer_ = std::make_unique<OpenServer>();
        std::string why;
        const bool listening = openServer_->Start(DefaultOpenSocket(), [this](std::filesystem::path project) {
            {
                std::lock_guard lock(openMutex_);
                openQueue_.push_back(std::move(project));
            }
            WakeUi();
        }, why);
        if (!listening) openServer_.reset(); // another window has it, or no sockets here: --open starts new windows
    }
    return true;
}

void DawApp::HandleOpenRequests() {
    std::vector<std::filesystem::path> requests;
    {
        std::lock_guard lock(openMutex_);
        requests.swap(openQueue_);
    }
    for (const std::filesystem::path& project : requests) OpenRequested(project);
}

// The engine asked for a project: come to the front and open it, unless that
// would throw away unsaved work (then a second request within 3 s opens it).
void DawApp::OpenRequested(const std::filesystem::path& project) {
    SDL_RaiseWindow(window_);
    std::error_code ec;
    if (projectNamed_ && std::filesystem::equivalent(project, projectDir_, ec)) {
        pluginNote_ = "Already open: " + project.filename().string();
        DamageAll();
        return;
    }
    if (ConfirmDiscard("open:" + project.string(), "open it")) {
        LoadFrom(project);
    } else {
        pluginNote_ = "Asked to open " + project.filename().string() +
                      ", but this song has unsaved changes: save it (Ctrl+S), or ask again within 3 s to open it without saving";
    }
    DamageAll();
}

void DawApp::ResetLoudness() {
    loudness_ = std::make_unique<songfile::LoudnessMeter>(device_ ? device_->SampleRate() : 48000.0);
    loudShown_.clear();
    damage_.Add(CurrentLayout().tools.loudness);
}

void DawApp::DrainLoudness() {
    if (!loudness_) ResetLoudness();
    loudL_.resize(4096);
    loudR_.resize(4096);
    for (std::size_t n; (n = engine_.ReadOutput(loudL_.data(), loudR_.data(), loudL_.size())) > 0;) {
        loudness_->Add(loudL_.data(), loudR_.data(), n);
    }
    const std::string shown = LoudnessText(false);
    if (shown != loudShown_) {
        loudShown_ = shown;
        damage_.Add(CurrentLayout().tools.loudness);
    }
}

// The readout: short-term, integrated and true peak; or every value in words.
std::string DawApp::LoudnessText(bool detail) const {
    if (!loudness_) return {};
    auto num = [](std::optional<double> v, const char* unit) {
        if (!v || *v < -70.0) return std::string("-") + unit; // below the gate: silence
        char t[32];
        std::snprintf(t, sizeof t, "%.1f%s", *v, unit);
        return std::string(t);
    };
    if (!detail) {
        return num(loudness_->ShortTermLufs(), "") + "|" + num(loudness_->IntegratedLufs(), "") + "|" + num(loudness_->TruePeakDbtp(), "");
    }
    return "Loudness, measured as the game engine will (EBU R128)\n"
           "Momentary (0.4 s): " + num(loudness_->MomentaryLufs(), " LUFS") + "\n"
           "Short-term (3 s): " + num(loudness_->ShortTermLufs(), " LUFS") + "\n"
           "Integrated (since play): " + num(loudness_->IntegratedLufs(), " LUFS") + "\n"
           "True peak: " + num(loudness_->TruePeakDbtp(), " dBTP") + "\n"
           "Click to start over";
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
    const bool documentChanged = syncedVersion_ != undo_.Version();
    const bool scheduleStale = scheduledSongMode_ != songMode_ || (!songMode_ && scheduledPattern_ != controller_.SelectedPattern());
    if (!documentChanged && !scheduleStale) {
        return;
    }
    if (documentChanged) {
        syncedVersion_ = undo_.Version();
        controller_.FixSelection();
        SyncPlugins();
    }
    PushGraph();
    DamageAll();
}

void DawApp::PushGraph() {
    SyncEffects();
    SyncSamplers();
    const model::Project& doc = undo_.Document();
    MixProcessors processors;
    processors.insert = [this](model::InsertOwner, const model::InsertSlot& slot) -> std::shared_ptr<audio::InsertProcessor> {
        if (slot.IsPlugin()) {
#if RGSDAW_HAVE_PLUGINS
            if (slot.bypass || exporting_) return nullptr; // plugins: bypass takes the slot out; an export has them
            if (auto it = pluginSlots_.find(InsertKey(slot.id)); it != pluginSlots_.end()) return it->second.remote;
#endif
            return nullptr;
        }
        return EffectFor(slot.id); // our effects stay in when bypassed and crossfade
    };
    processors.instrument = [this](const model::Track& track) -> std::shared_ptr<audio::InstrumentProcessor> {
        if (auto sampler = SamplerFor(track.id)) return sampler;
#if RGSDAW_HAVE_PLUGINS
        if (exporting_) return nullptr;
        if (auto it = pluginSlots_.find(InstrumentKey(track.id)); it != pluginSlots_.end()) return it->second.remote;
#endif
        return nullptr;
    };
    InsertsBySlot slots;
    auto graph = BuildMixGraph(doc, device_ ? device_->SampleRate() : 48000.0, 2048, processors, &slots);
    // What's live only: inputs, monitoring, recording, streamed takes, previews.
    for (audio::TrackNode& node : graph->tracks) {
        const model::Track* track = doc.FindTrack(node.id);
        if (track == nullptr) continue;
        node.monitor = track->monitoring && !track->frozen; // a frozen channel plays only its audio
        node.armed = track->armed && !track->frozen;
        if (!track->armed) {
            // Every take its clips play (comping), in the order the schedule indexes them.
            const std::vector<std::string> takes = doc.TakesOf(track->id);
            for (std::size_t i = 0; i < takes.size(); ++i) {
                auto stream = TakeStreamFor(takes[i]);
                if (i == 0) node.takeStream = std::move(stream);
                else node.moreStreams.push_back(std::move(stream));
            }
        }
        if (recorder_.IsRecording()) node.record = recorder_.StreamFor(track->id);
    }
    if (previewSampler_) graph->auditions.push_back(previewSampler_);
    // What plays: the Playlist (song mode) or the selected pattern, looped.
    scheduledSongMode_ = songMode_;
    scheduledPattern_ = controller_.SelectedPattern();
    const SongSchedule schedule = BuildSchedule(undo_.Document(), graph->sampleRate, songMode_ ? PlayMode::Song : PlayMode::Pattern,
                                                scheduledPattern_);
    for (audio::TrackNode& node : graph->tracks) {
        if (auto it = schedule.tracks.find(node.id); it != schedule.tracks.end()) node.schedule = it->second;
    }
    if (songMode_) AddAutomationLanes(*graph, doc, slots);
    graph->sequenced = true;
    graph->startFrame = schedule.startFrame;
    graph->endFrame = schedule.endFrame;
    graph->loop = schedule.loop;
    graph->loopStart = schedule.loopStart;
    graph->loopEnd = schedule.loopEnd;
    // The metronome (live playback only; renders build their own graphs).
    graph->metronome = settings_.metronome;
    graph->framesPerBeat = 60.0 / undo_.Document().tempo * graph->sampleRate;
    graph->beatsPerBar = std::max<std::uint32_t>(1, static_cast<std::uint32_t>(undo_.Document().timeSignature.beatsPerBar));
    graph->metronomeLevel = static_cast<float>(std::pow(10.0, static_cast<double>(settings_.metronomeDb) / 20.0));
    // What the disk thread keeps loaded: every take the song plays, by its
    // clips. Takes that don't play now (an armed track's) are listed too, with
    // nothing to load, so their waveforms still get drawn.
    if (streamer_) {
        std::vector<audio::StreamPlan> plans;
        for (const audio::TrackNode& node : graph->tracks) {
            const model::Track* t = doc.FindTrack(node.id);
            if (t == nullptr) continue;
            const std::vector<std::string> takes = doc.TakesOf(t->id);
            for (std::size_t i = 0; i < takes.size(); ++i) {
                // An armed channel plays none of its takes: listed with nothing to load, for its waveforms.
                std::shared_ptr<audio::TakeStream> playing;
                if (i == 0) playing = node.takeStream;
                else if (i - 1 < node.moreStreams.size()) playing = node.moreStreams[i - 1];
                audio::StreamPlan plan;
                plan.stream = playing ? playing : TakeStreamFor(takes[i]);
                if (!plan.stream) continue;
                if (playing && node.schedule) {
                    // Only the regions that play this take.
                    for (const audio::ScheduledAudio& a : node.schedule->audio) {
                        if (a.source == i) plan.regions.push_back(a);
                    }
                } else if (playing && i == 0) {
                    plan.followsTransport = true;
                }
                plans.push_back(std::move(plan));
            }
        }
        streamer_->SetPlan(std::move(plans), graph->loop, graph->loopStart, graph->loopEnd);
    }
    // A sandboxed plugin's latency is one device block (plugin delay compensation).
    graph->blockFrames = device_ ? device_->BlockFrames() : 0;
#if RGSDAW_HAVE_PLUGINS
    if (!exporting_) {
        for (auto& [key, slot] : pluginSlots_) slot.remote->SetBlockFrames(LiveBlockFrames());
    }
#endif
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

void DawApp::ToggleMetronome() {
    settings_.metronome = !settings_.metronome;
    std::string error;
    if (!model::SaveUserSettings(settingsFile_, settings_, error)) settingsNote_ = "Settings not saved: " + error;
    pluginNote_ = settings_.metronome ? "Metronome on" : "Metronome off";
    PushGraph(); // clicks start or stop now, mid-play too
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

// --- Notes -------------------------------------------------------------------

void DawApp::SelectAllNotes() {
    noteSel_.SelectAll(pianoNoteCount_);
    DamageAll();
}

void DawApp::ClearNoteSelection() {
    noteSel_.Clear();
    DamageAll();
}

// --- Skins -------------------------------------------------------------------

bool DawApp::LoadSkinFonts(const Skin& skin, std::string& error) {
    if (skin.fontRegular == loadedFontRegular_ && skin.fontBold == loadedFontBold_) return true;
    // A skin names font files; look next to the skins first, then in the bundled fonts.
    auto find = [&](const std::string& name) -> std::filesystem::path {
        std::error_code ec;
        if (!skinFolder_.empty() && std::filesystem::exists(skinFolder_ / name, ec)) return skinFolder_ / name;
        return AssetsDir() / "fonts" / name;
    };
    auto regular = text_.LoadFont(find(skin.fontRegular), error);
    auto small = text_.LoadFont(find(skin.fontRegular), error);
    auto bold = text_.LoadFont(find(skin.fontBold), error);
    auto smallBold = text_.LoadFont(find(skin.fontBold), error);
    auto time = text_.LoadFont(find(skin.fontBold), error);
    if (!regular || !small || !bold || !smallBold || !time) return false;
    regular_ = std::move(regular);
    small_ = std::move(small);
    bold_ = std::move(bold);
    smallBold_ = std::move(smallBold);
    time_ = std::move(time);
    loadedFontRegular_ = skin.fontRegular;
    loadedFontBold_ = skin.fontBold;
    return true;
}

void DawApp::ShowSkin(const Skin& skin) {
    Skin shown = skin;
    std::string error;
    if (!LoadSkinFonts(shown, error)) {
        skinNote_ = "Skin fonts not found (" + error + "); keeping the current fonts";
        shown.fontRegular = loadedFontRegular_;
        shown.fontBold = loadedFontBold_;
    }
    theme::SetActive(shown);
    UpdatePanelImages(shown, activeSkinFolder_);
    DamageAll();
}

void DawApp::UpdatePanelImages(const Skin& skin, const std::filesystem::path& folder) {
    for (std::size_t i = 0; i < kSkinImageSlots.size(); ++i) {
        PanelImageState& st = panelImages_[i];
        const auto it = skin.images.find(kSkinImageSlots[i]);
        if (it == skin.images.end() || it->second.source.empty()) {
            st.ready = false;
            st.key.clear();
            continue;
        }
        const std::string key = folder.string() + "|" + it->second.source + "|" + std::to_string(it->second.blur);
        if (key == st.key) continue; // opacity, tint and scale apply at draw time
        if (deferPanelImages_ && st.ready) continue; // rebuilt when the slider is let go
        st.key = key;
        std::string error;
        ImageLayer layer = BuildImageLayer(it->second, folder, ui::kImageLayerSize, error);
        if (layer.rgba.empty()) {
            st.ready = false;
            skinNote_ = std::string("Skin image for ") + kSkinImageSlots[i] + ": " + error;
            continue;
        }
        renderer_->SetImageLayer(static_cast<int>(i), std::move(layer.rgba));
        layer.rgba.clear();
        st.layer = std::move(layer);
        st.ready = true;
    }
}

void DawApp::DrawPanelImage(ui::Painter& p, const char* slot, const ui::Rect& r, float radius, const char* fallback) {
    for (const char* name : {slot, fallback}) {
        if (name == nullptr) continue;
        for (std::size_t i = 0; i < kSkinImageSlots.size(); ++i) {
            if (std::string_view(kSkinImageSlots[i]) != name || !panelImages_[i].ready) continue;
            const auto it = theme::Sk().images.find(name);
            if (it == theme::Sk().images.end()) continue;
            const PanelImage& img = it->second;
            const ImageUv uv = PanelImageUv(panelImages_[i].layer, img, r.x, r.y, r.w, r.h, scale_);
            const auto alpha = static_cast<std::uint8_t>(std::lround(std::clamp(img.opacity, 0.0f, 1.0f) * (img.tint.a / 255.0f) * 255.0f));
            p.Image(r, radius, static_cast<int>(i), {uv.u0, uv.v0}, {uv.u1, uv.v1}, theme::WithAlpha(img.tint, alpha));
            return;
        }
    }
}

void DawApp::ApplySkin(const std::string& name, bool save) {
    skinNote_.clear();
    const SkinLibrary::Entry* entry = skins_.Find(name);
    if (entry == nullptr) {
        if (!name.empty() && name != "Default") skinNote_ = "Skin \"" + name + "\" not found; using Default";
        entry = skins_.Find("Default");
    }
    if (!entry->problems.empty()) {
        skinNote_ = "Skin " + entry->skin.name + ": " + entry->problems.front();
        if (entry->problems.size() > 1) skinNote_ += " (+" + std::to_string(entry->problems.size() - 1) + " more)";
    }
    activeSkinFolder_ = entry->file.empty() ? AssetsDir() / "skins" : entry->file.parent_path();
    ShowSkin(entry->skin);
    if (save && settings_.skin != entry->skin.name) {
        settings_.skin = entry->skin.name;
        std::string error;
        if (!model::SaveUserSettings(settingsFile_, settings_, error)) settingsNote_ = "Settings not saved: " + error;
    }
    if (save) pluginNote_ = "Skin: " + entry->skin.name;
}

void DawApp::StepSkin(int delta) {
    const auto& all = skins_.All();
    if (all.empty()) return;
    int index = 0;
    for (std::size_t i = 0; i < all.size(); ++i) {
        if (all[i].skin.name == theme::Sk().name) index = static_cast<int>(i);
    }
    const int n = static_cast<int>(all.size());
    index = ((index + delta) % n + n) % n;
    ApplySkin(all[static_cast<std::size_t>(index)].skin.name, true);
}

void DawApp::NextSkin() { StepSkin(1); }
void DawApp::PreviousSkin() { StepSkin(-1); }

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
        // The Slice tool's cut line follows the mouse over the grid.
        if (plTool_ == PlaylistTool::Slice && plGridRect_.Contains(pointer_.Position())) damage_.Add(plGridRect_);
        break;
    case SDL_EVENT_MOUSE_BUTTON_DOWN: {
        // The panel clicked last has keyboard focus (its scoped keys apply).
        const ui::Point at = ToPixels(event.button.x, event.button.y);
        focusPanel_.reset();
        for (const PanelRect& panel : CurrentLayout().panels) {
            if (panel.frame.Contains(at)) focusPanel_ = panel.id;
        }
    }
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
    st.well = theme::Sk().well;
    st.wellHover = theme::Sk().wellHover;
    st.wellPressed = theme::Sk().wellPressed;
    st.face = theme::Sk().face;
    st.faceHover = theme::Sk().faceHover;
    st.facePressed = theme::Sk().facePressed;
    st.textOn = theme::Sk().textOnColor;
    st.textDim = theme::Sk().textDim;
    st.textOff = theme::Sk().textOffControl;
    st.tick = theme::Sk().tick;
    st.meterLow = theme::Sk().meterLow;
    st.meterMid = theme::Sk().meterHigh;
    st.meterHigh = theme::Sk().meterClip;
    st.meterPeak = theme::Sk().meterPeakLine;
    st.meterBack = theme::Sk().meterBack;
    st.scrollThumb = theme::Sk().scrollThumb;
    st.scrollThumbHover = theme::Sk().scrollThumbHover;
    st.scrollThumbPressed = theme::Sk().scrollThumbPressed;
    st.capShadow = theme::WithAlpha(theme::Sk().shadow, 120);
    st.radius = std::round((theme::Sk().controlRadius * theme::Sk().radiusScale) * scale_);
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
        pickerRefresh_ = nullptr;
    }
    DamageAll();
}

void DawApp::HandleKey(const SDL_Event& event) {
    if (picker_.IsOpen()) {
        HandlePickerKey(event);
        return;
    }
    if (skinEditor_.open && event.key.key == SDLK_ESCAPE) {
        ToggleSkinEditor();
        return;
    }
    if (exportWin_.open && event.key.key == SDLK_ESCAPE) {
        if (!exportWin_.running) exportWin_.open = false;
        DamageAll();
        return;
    }
    if (effectEditor_.open && event.key.key == SDLK_ESCAPE) {
        CloseEffectEditor();
        DamageAll();
        return;
    }
    const model::KeyChord chord = ToChord(event.key);
    if (event.key.repeat) {
        // Only continuous actions repeat (selection and gain), not toggles.
        const model::Command* c = controller_.Commands().FindByKey(chord, FocusScope());
        if (c == nullptr || (c->id.rfind("track.gain_", 0) != 0 && c->id.rfind("track.select_", 0) != 0)) {
            return;
        }
    }
    const auto selectedBefore = controller_.SelectedTrack();
    const bool wasPlaying = engine_.IsPlaying();
    if (!controller_.Commands().RunKey(chord, FocusScope())) {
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
            PollFileDialog();
            // A plugin loaded or crashed, or the scan found more plugins.
            if (picker_.IsOpen() && pickerRefresh_) picker_.ReplaceItems(pickerRefresh_());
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
    // Slots: channels by row, then buses in Mixer order.
    const std::size_t trackCount = std::min<std::size_t>(undo_.Document().tracks.size() + undo_.Document().buses.size(), audio::kMaxTrackMeters);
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
            const float headerW = std::min(std::round(theme::Sk().playlistHeaderWidth * scale_), std::round(pl->body.w * 0.3f));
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
    p.FillRound(box, 4 * s, theme::Sk().well); // a shade, not an outline
    smallBold_->Draw(list_, {std::round(box.x + 6 * s), CentredY(box, *smallBold_)}, key, theme::Sk().textDim);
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
    // One line per '\n'.
    std::vector<std::string> lines;
    for (std::size_t at = 0;;) {
        const std::size_t nl = text.find('\n', at);
        lines.push_back(text.substr(at, nl == std::string::npos ? std::string::npos : nl - at));
        if (nl == std::string::npos) break;
        at = nl + 1;
    }
    const float lineH = std::round(small_->LineHeight() + 3 * s);
    const float padY = std::round((22 * s - lineH) * 0.5f);
    const float h = std::round(lineH * static_cast<float>(lines.size()) + 2 * padY);
    float widest = 0.0f;
    for (const std::string& l : lines) widest = std::max(widest, small_->Measure(l));
    const float w = std::round(widest + 2 * padX);
    float x = std::round(anchor.x + (anchor.w - w) * 0.5f);
    x = std::clamp(x, 0.0f, std::max(0.0f, static_cast<float>(pixelWidth_) - w));
    float y = std::round(anchor.y - h - 6 * s);
    if (y < 0) y = std::round(anchor.Bottom() + 6 * s);
    const ui::Rect box{x, y, w, h};
    p.Shadow(box, 5 * s, std::round(8 * s), theme::Sk().shadow, std::round(2 * s));
    p.FillRound(box, 5 * s, theme::Sk().tooltip);
    for (std::size_t i = 0; i < lines.size(); ++i) {
        const ui::Rect row{x, y + padY + lineH * static_cast<float>(i), w, lineH};
        small_->Draw(list_, {x + padX, CentredY(row, *small_)}, lines[i], i == 0 || lines.size() == 1 ? theme::Sk().text : theme::Sk().textDim);
    }
}

void DawApp::DrawPicker(float s, float pad) {
    ui::Painter p(list_, sprites_, text_.Atlas().WhiteUv());
    const float w = static_cast<float>(pixelWidth_);
    const float h = static_cast<float>(pixelHeight_);
    const float line = std::max(1.0f, std::round(s));
    p.Fill({0, 0, w, h}, theme::Sk().scrim);
    // Modal: the scrim covers everything behind the popup; clicking it closes the popup.
    Interact(ui::MakeWidgetId(kWScrim), {0, 0, w, h}, [this](const ui::PointerEvent& e) {
        if (e.kind != ui::PointerEventKind::Click) return;
        picker_.Close();
        SDL_StopTextInput(window_);
        pickerRefresh_ = nullptr;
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
    p.Shadow(box, radius, std::round(24 * s), theme::Sk().shadow, std::round(8 * s));
    p.FillRound(box, radius, theme::Sk().card);
    Interact(ui::MakeWidgetId(kWPickerBox), box, [this](const ui::PointerEvent& e) {
        if (e.kind == ui::PointerEventKind::Wheel) picker_.Move(e.wheel > 0 ? -1 : 1);
    });
    p.StrokeRound(box, radius, line, theme::Sk().border);

    // Search field.
    const ui::Rect input{box.x + std::round(8 * s), box.y + std::round(8 * s), box.w - std::round(16 * s), inputH};
    p.FillRound(input, 8 * s, theme::Sk().well);
    p.StrokeRound(input, 8 * s, line, theme::Sk().accentSoft);
    const float textY = CentredY(input, *regular_);
    const std::string& query = picker_.Query();
    const float textX = input.x + std::round(14 * s);
    if (picker_.StartTextSelected() && !query.empty()) {
        // The starting text is selected: typing replaces it.
        p.FillRound({textX - std::round(2 * s), input.y + std::round(9 * s), regular_->Measure(query) + std::round(4 * s), input.h - std::round(18 * s)},
                    3 * s, theme::Sk().selection);
    }
    const float typed = query.empty() ? 0.0f : regular_->Draw(list_, {textX, textY}, query, theme::Sk().text);
    if (query.empty()) regular_->Draw(list_, {textX, textY}, picker_.Prompt() + "...", theme::Sk().textFaint);
    p.Fill({textX + typed + 1, input.y + std::round(11 * s), std::max(1.0f, std::round(1.5f * s)), input.h - std::round(22 * s)},
           theme::Sk().accent); // caret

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
                    pickerRefresh_ = nullptr;
                }
            });
        }
        const ui::ControlState rs = pointer_.StateOf(rowId);
        if (isSel) {
            p.FillRound(row, 6 * s, rs == ui::ControlState::Pressed ? theme::WithAlpha(theme::Sk().accent, 90) : theme::Sk().selection);
        } else if (rs != ui::ControlState::Normal) {
            p.FillRound(row, 6 * s, rs == ui::ControlState::Pressed ? theme::Sk().wellPressed : theme::Sk().cardHover);
        }
        const float rowTextY = CentredY(row, *regular_);
        const std::string hint = item.hint.empty() ? std::string() : FitText(*small_, item.hint, row.w * 0.42f);
        const float hintW = hint.empty() ? 0.0f : small_->Measure(hint);
        const float titleRoom = row.w - 2 * pad - (hint.empty() ? 0.0f : hintW + 2 * pad);
        regular_->Draw(list_, {row.x + pad, rowTextY}, FitText(*regular_, item.title, titleRoom),
                       item.choose || isSel ? theme::Sk().text : theme::Sk().textDim);
        if (!hint.empty()) {
            small_->Draw(list_, {row.Right() - pad - hintW, CentredY(row, *small_)}, hint,
                         isSel ? theme::Sk().textDim : theme::Sk().textFaint);
        }
        y += rowH;
    }
    if (rows == 0) {
        const char* hint = picker_.IsTextPrompt() ? "Type a name" : "No matches";
        regular_->Draw(list_, {box.x + pad + std::round(8 * s), CentredY({box.x, y, box.w, rowH}, *regular_)}, hint,
                       theme::Sk().textFaint);
        y += rowH;
    }

    // Footer: key hints.
    y += std::round(8 * s);
    p.Fill({box.x, y, box.w, line}, theme::Sk().borderSoft);
    const float midY = y + footerH * 0.5f;
    float x = box.x + pad + std::round(4 * s);
    const float textY2 = std::round(midY - small_->LineHeight() * 0.5f);
    auto hintPair = [&](const char* key, const char* label) {
        x += DrawKeycap(p, x, midY, key) + std::round(6 * s);
        x += small_->Draw(list_, {x, textY2}, label, theme::Sk().textFaint) + std::round(16 * s);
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
                               InputMetersActive() || effectMetersLive_ || (previewSampler_ && previewSampler_->Busy()) ||
                               exportWin_.running || printJob_.running || pluginCheckPending_;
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
        HandleOpenRequests();
        DrainLoudness();
        SyncWithDocument();
        effectMetersLive_ = UpdateEffectMeters();
        PollExport();
        PollPrint();
        engine_.SetLiveTarget(controller_.SelectedTrack().value_or(0)); // a MIDI keyboard plays the selected channel
        PollPluginChanges();
        SyncSnapshots();
        if (pluginCheckPending_ && !picker_.IsOpen() && SDL_GetTicks() >= pluginCheckAfterMs_) {
            bool scanned = true;
#if RGSDAW_HAVE_PLUGINS
            {
                std::lock_guard lock(scanMutex_);
                scanned = scanDone_;
            }
#endif
            if (scanned) {
                pluginCheckPending_ = false;
                CheckOpenedProjectPlugins();
            }
        }
        UpdateWindowTitle();
        engine_.CollectGarbage();
        if (engine_.IsPlaying()) ReportStreamMisses();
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
