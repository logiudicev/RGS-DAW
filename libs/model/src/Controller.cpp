#include "rgsdaw/model/Controller.h"

#include <cmath>

#include <algorithm>
#include <cstdio>

namespace rgsdaw::model {

namespace {
// SDL keycode values (see Commands.h).
constexpr std::uint32_t kKeySpace = 0x20u;
constexpr std::uint32_t kKeyDelete = 0x7fu;
constexpr std::uint32_t kKeyUp = 0x40000052u;
constexpr std::uint32_t kKeyDown = 0x40000051u;
constexpr std::uint32_t kKeyLeft = 0x40000050u;
constexpr std::uint32_t kKeyRight = 0x4000004fu;
constexpr float kPanStep = 0.05f;
constexpr std::uint32_t Letter(char c) { return static_cast<std::uint32_t>(c); }

// Test tones for new tracks: an A minor arpeggio, so several tracks sound
// distinct when muting and soloing by ear.
constexpr float kTones[] = {220.0f, 261.63f, 329.63f, 440.0f};
} // namespace

Controller::Controller(UndoStack& undo, AppServices& services) : undo_(undo), services_(services) {
    RegisterAll();
}

const Track* Controller::Selected() const {
    return selected_ ? undo_.Document().FindTrack(*selected_) : nullptr;
}

void Controller::FixSelection() {
    if (undo_.Document().FindPattern(selectedPattern_) == nullptr && !undo_.Document().patterns.empty()) {
        selectedPattern_ = undo_.Document().patterns.front().id;
    }
    const Project& p = undo_.Document();
    if (selected_ && p.FindTrack(*selected_) != nullptr) {
        return;
    }
    selected_ = p.tracks.empty() ? std::nullopt : std::optional<std::uint32_t>(p.tracks.back().id);
}

bool Controller::RunOn(std::uint32_t trackId, std::string_view commandId) {
    if (undo_.Document().FindTrack(trackId) == nullptr) return false;
    selected_ = trackId;
    return commands_.Run(commandId);
}

void Controller::SetGain(std::uint32_t trackId, float gainDb) {
    undo_.Do(MakeSetGain(undo_.Document(), trackId, gainDb), /*allowMerge=*/true);
}

void Controller::SetPan(std::uint32_t trackId, float pan) {
    undo_.Do(MakeSetPan(undo_.Document(), trackId, pan), /*allowMerge=*/true);
}

void Controller::SetMasterGain(float gainDb) {
    undo_.Do(MakeSetMasterGain(undo_.Document(), gainDb), /*allowMerge=*/true);
}

void Controller::SetStep(std::uint32_t trackId, std::uint32_t step, bool on, const std::string& paintKey) {
    undo_.Do(MakeSetStep(undo_.Document(), selectedPattern_, trackId, step, on, paintKey), /*allowMerge=*/!paintKey.empty());
}

void Controller::SetTempo(double bpm) { undo_.Do(MakeSetTempo(undo_.Document(), bpm), /*allowMerge=*/true); }

void Controller::SelectPattern(std::uint32_t patternId) {
    if (undo_.Document().FindPattern(patternId) != nullptr) selectedPattern_ = patternId;
}

void Controller::AddTrack() { AddTrackWith(std::nullopt); }

void Controller::AddInstrumentChannel(const PluginRef& instrument) { AddTrackWith(instrument); }

void Controller::AddSamplerChannel(const std::string& sample) {
    if (sample.empty()) return;
    SamplerSettings settings;
    settings.sample = sample;
    AddTrackWith(std::nullopt, settings);
}

void Controller::AddTrackWith(const std::optional<PluginRef>& instrument, const std::optional<SamplerSettings>& sampler) {
    const Project& p = undo_.Document();
    Track track;
    track.id = p.nextTrackId;
    track.name = "Track " + std::to_string(track.id);
    track.toneHz = kTones[(track.id - 1) % (sizeof(kTones) / sizeof(kTones[0]))];
    track.gainDb = -6.0f;
    track.color = static_cast<std::uint8_t>((track.id - 1) % 8);
    track.instrument = instrument;
    track.sampler = sampler;
    if (track.HasInstrument()) {
        // "Synth", then "Synth 2", ... so channels stay tellable apart.
        const std::string base = track.SourceLabel();
        std::string name = base;
        for (int n = 2; std::any_of(p.tracks.begin(), p.tracks.end(), [&](const Track& t) { return t.name == name; }); ++n) {
            name = base + " " + std::to_string(n);
        }
        track.name = name;
    }
    const int index = selected_ ? p.IndexOf(*selected_) + 1 : static_cast<int>(p.tracks.size());
    undo_.Do(MakeAddTrack(track, index));
    selected_ = track.id;
}

InsertOwner Controller::SelectedOwner() const noexcept {
    if (mixerOwner_ && undo_.Document().InsertsOf(*mixerOwner_) != nullptr) return *mixerOwner_;
    return selected_ ? InsertOwner::ForTrack(*selected_) : InsertOwner::Master();
}

void Controller::SelectOwner(InsertOwner owner) noexcept {
    if (!(mixerOwner_ && *mixerOwner_ == owner)) selectedInsert_.reset();
    mixerOwner_ = owner;
    if (owner.kind == InsertOwner::Kind::Track) selected_ = owner.id;
}

const InsertSlot* Controller::SelectedSlot() const noexcept {
    if (!selectedInsert_) return nullptr;
    const std::vector<InsertSlot>* chain = undo_.Document().InsertsOf(SelectedOwner());
    if (chain == nullptr) return nullptr;
    for (const InsertSlot& s : *chain) {
        if (s.id == *selectedInsert_) return &s;
    }
    return nullptr;
}

std::optional<std::uint32_t> Controller::SelectedInsert() const noexcept {
    const InsertSlot* s = SelectedSlot();
    return s ? std::optional<std::uint32_t>(s->id) : std::nullopt;
}

void Controller::AddInsert(InsertSlot slot) {
    const InsertOwner owner = SelectedOwner();
    const std::vector<InsertSlot>* chain = undo_.Document().InsertsOf(owner);
    if (chain == nullptr) return;
    int index = -1;
    if (const InsertSlot* sel = SelectedSlot()) {
        for (std::size_t i = 0; i < chain->size(); ++i) {
            if ((*chain)[i].id == sel->id) index = static_cast<int>(i) + 1;
        }
    }
    const std::string label = services_.InsertLabel(slot);
    std::uint32_t id = 0;
    if (auto edit = MakeAddInsert(undo_.Document(), owner, std::move(slot), label, index, &id)) {
        undo_.Do(std::move(edit));
        mixerOwner_ = owner;
        selectedInsert_ = id;
    }
}

void Controller::SetInstrumentForSelected(std::optional<PluginRef> instrument) {
    if (const Track* t = Selected()) {
        undo_.Do(MakeSetInstrument(undo_.Document(), t->id, std::move(instrument)));
    }
}

void Controller::RegisterAll() {
    auto hasTrack = [this] { return Selected() != nullptr; };
    auto nudgeGain = [this](float delta) {
        if (const Track* t = Selected()) {
            SetGain(t->id, t->gainDb + delta);
        }
    };
    auto moveSelection = [this](int step) {
        const Project& p = undo_.Document();
        if (p.tracks.empty()) return;
        int i = selected_ ? p.IndexOf(*selected_) : -1;
        i = std::clamp(i + step, 0, static_cast<int>(p.tracks.size()) - 1);
        selected_ = p.tracks[static_cast<std::size_t>(i)].id;
        undo_.BreakMerge();
    };

    commands_.Add({"transport.toggle", "Play / Stop", {{kKeySpace, kModNone}}, false, nullptr,
                   [this] { services_.TogglePlay(); }});

    commands_.Add({"edit.undo", "Undo", {{Letter('z'), kModCtrl}}, false, [this] { return undo_.CanUndo(); },
                   [this] { undo_.Undo(); FixSelection(); }});
    commands_.Add({"edit.redo", "Redo", {{Letter('z'), kModCtrl | kModShift}, {Letter('y'), kModCtrl}}, false,
                   [this] { return undo_.CanRedo(); }, [this] { undo_.Redo(); FixSelection(); }});

    commands_.Add({"track.add", "Add track", {{Letter('t'), kModCtrl}}, false, nullptr, [this] { AddTrack(); }});
    commands_.Add({"track.remove", "Remove selected track", {{kKeyDelete, kModNone}}, false, hasTrack, [this] {
        if (const Track* t = Selected()) {
            const int index = undo_.Document().IndexOf(t->id);
            undo_.Do(MakeRemoveTrack(undo_.Document(), t->id));
            const Project& p = undo_.Document();
            selected_ = p.tracks.empty()
                ? std::nullopt
                : std::optional<std::uint32_t>(p.tracks[static_cast<std::size_t>(std::min(index, static_cast<int>(p.tracks.size()) - 1))].id);
        }
    }});
    commands_.Add({"track.select_previous", "Select previous track", {{kKeyUp, kModNone}}, false, hasTrack,
                   [moveSelection] { moveSelection(-1); }});
    commands_.Add({"track.select_next", "Select next track", {{kKeyDown, kModNone}}, false, hasTrack,
                   [moveSelection] { moveSelection(+1); }});
    commands_.Add({"track.mute", "Mute or unmute track", {{Letter('m'), kModNone}}, false, hasTrack, [this] {
        if (const Track* t = Selected()) undo_.Do(MakeSetMute(undo_.Document(), t->id, !t->muted));
    }});
    commands_.Add({"track.gain_up", "Raise track gain 1 dB", {{kKeyUp, kModShift}}, false, hasTrack,
                   [nudgeGain] { nudgeGain(+1.0f); }});
    commands_.Add({"track.gain_down", "Lower track gain 1 dB", {{kKeyDown, kModShift}}, false, hasTrack,
                   [nudgeGain] { nudgeGain(-1.0f); }});
    commands_.Add({"track.gain_reset", "Reset track gain to 0 dB", {{Letter('0'), kModNone}}, false, hasTrack, [this] {
        if (const Track* t = Selected()) undo_.Do(MakeSetGain(undo_.Document(), t->id, 0.0f));
    }});

    // Inputs, pan and recording.
    auto setSource = [this](TrackSource source, bool stereo, std::uint32_t channel) {
        if (const Track* t = Selected()) undo_.Do(MakeSetSource(undo_.Document(), t->id, source, stereo, channel));
    };
    auto isInput = [this] { const Track* t = Selected(); return t != nullptr && t->source == TrackSource::Input; };
    commands_.Add({"track.input_mono_1", "Track input: mono, input 1", {{Letter('1'), kModAlt}}, false, hasTrack,
                   [setSource] { setSource(TrackSource::Input, false, 0); }});
    commands_.Add({"track.input_mono_2", "Track input: mono, input 2", {{Letter('2'), kModAlt}}, false, hasTrack,
                   [setSource] { setSource(TrackSource::Input, false, 1); }});
    commands_.Add({"track.input_stereo", "Track input: stereo, inputs 1+2", {{Letter('3'), kModAlt}}, false, hasTrack,
                   [setSource] { setSource(TrackSource::Input, true, 0); }});
    commands_.Add({"track.input_tone", "Track input: test tone", {{Letter('0'), kModAlt}}, false, hasTrack,
                   [setSource] { setSource(TrackSource::TestTone, false, 0); }});
    commands_.Add({"track.input_cycle", "Next track input (tone, mono 1, mono 2, stereo)", {{Letter('s'), kModNone}},
                   false, hasTrack, [this, setSource] {
        const Track* t = Selected();
        if (t == nullptr) return;
        if (t->source == TrackSource::TestTone) setSource(TrackSource::Input, false, 0);
        else if (!t->stereo && t->inputChannel == 0) setSource(TrackSource::Input, false, 1);
        else if (!t->stereo) setSource(TrackSource::Input, true, 0);
        else setSource(TrackSource::TestTone, false, 0);
    }});
    auto nudgePan = [this](float delta) {
        if (const Track* t = Selected()) {
            SetPan(t->id, t->pan + delta);
        }
    };
    commands_.Add({"track.pan_left", "Pan track left", {{kKeyLeft, kModShift}}, false, hasTrack,
                   [nudgePan] { nudgePan(-kPanStep); }});
    commands_.Add({"track.pan_right", "Pan track right", {{kKeyRight, kModShift}}, false, hasTrack,
                   [nudgePan] { nudgePan(+kPanStep); }});
    commands_.Add({"track.pan_centre", "Pan track to centre", {{Letter('c'), kModNone}}, false, hasTrack, [this] {
        if (const Track* t = Selected()) undo_.Do(MakeSetPan(undo_.Document(), t->id, 0.0f));
    }});
    commands_.Add({"track.arm", "Arm track for recording", {{Letter('a'), kModNone}}, false, isInput, [this] {
        if (const Track* t = Selected()) undo_.Do(MakeSetArmed(undo_.Document(), t->id, !t->armed));
    }});
    commands_.Add({"track.monitor", "Input monitoring on or off", {{Letter('i'), kModNone}}, false, isInput, [this] {
        if (const Track* t = Selected()) undo_.Do(MakeSetMonitoring(undo_.Document(), t->id, !t->monitoring));
    }});
    commands_.Add({"track.clear_take", "Clear the recorded take", {{kKeyDelete, kModShift}}, false,
                   [this] { const Track* t = Selected(); return t != nullptr && t->take.has_value(); }, [this] {
        if (const Track* t = Selected()) undo_.Do(MakeSetTake(undo_.Document(), t->id, std::nullopt));
    }});
    commands_.Add({"transport.record", "Record armed tracks / stop", {{Letter('r'), kModCtrl}}, false,
                   [this] { return services_.CanRecord(); }, [this] { services_.ToggleRecord(); }});
    commands_.Add({"transport.metronome", "Metronome on or off", {{Letter('m'), kModCtrl}}, false, nullptr,
                   [this] { services_.ToggleMetronome(); }});
    commands_.Add({"automation.last_tweaked", "Create automation clip for the last tweaked plugin parameter", {}, true,
                   [this] { return services_.HasLastTweaked(); }, [this] { services_.AutomateLastTweaked(); }});
    commands_.Add({"audio.choose_input", "Choose audio input device", {{Letter('i'), kModCtrl | kModShift}}, false,
                   [this] { return services_.HasAudioInput(); }, [this] { services_.ChooseInputDevice(); }});

    // Mixer insert chains: act on the selected owner's chain and its selected slot.
    auto hasSlot = [this] { return SelectedSlot() != nullptr; };
    commands_.Add({"plugin.choose", "Add an effect or plugin to the Mixer insert", {{Letter('p'), kModNone}}, false,
                   [this] {
                       const auto* chain = undo_.Document().InsertsOf(SelectedOwner());
                       return chain != nullptr && chain->size() < kMaxInserts;
                   },
                   [this] { services_.ChooseInsert(SelectedOwner()); }});
    commands_.Add({"plugin.remove", "Remove the selected insert", {{Letter('p'), kModShift}}, false, hasSlot, [this] {
        if (const InsertSlot* s = SelectedSlot()) {
            undo_.Do(MakeRemoveInsert(undo_.Document(), SelectedOwner(), s->id, services_.InsertLabel(*s)));
            selectedInsert_.reset();
        }
    }});
    commands_.Add({"plugin.open_editor", "Open the selected insert's window", {{Letter('e'), kModNone}}, false, hasSlot,
                   [this] { if (const InsertSlot* s = SelectedSlot()) services_.OpenInsertEditor(SelectedOwner(), s->id); }});
    commands_.Add({"plugin.reload", "Reload crashed plugin", {{Letter('r'), kModNone}}, false,
                   [this] { const InsertSlot* s = SelectedSlot(); return s != nullptr && services_.InsertNeedsReload(SelectedOwner(), s->id); },
                   [this] { if (const InsertSlot* s = SelectedSlot()) services_.ReloadInsert(SelectedOwner(), s->id); }});
    commands_.Add({"insert.bypass", "Bypass the selected insert / enable it", {{Letter('b'), kModShift}}, false, hasSlot, [this] {
        if (const InsertSlot* s = SelectedSlot()) {
            undo_.Do(MakeSetInsertBypass(undo_.Document(), SelectedOwner(), s->id, !s->bypass, services_.InsertLabel(*s)));
        }
    }});

    // The channel's instrument (FL Studio calls it the channel's generator: G).
    auto hasInstrument = [this] { const Track* t = Selected(); return t != nullptr && t->HasInstrument(); };
    commands_.Add({"instrument.choose", "Choose channel instrument", {{Letter('g'), kModNone}}, false,
                   [this, hasTrack] { return hasTrack() && services_.CanChoosePlugin(); },
                   [this] { if (selected_) services_.ChooseInstrument(*selected_); }});
    commands_.Add({"track.add_instrument", "Add a channel with an instrument", {{Letter('t'), kModCtrl | kModShift}}, false,
                   [this] { return services_.CanChoosePlugin(); }, [this] { services_.ChooseInstrumentForNewChannel(); }});
    commands_.Add({"instrument.remove", "Remove channel instrument", {{Letter('g'), kModShift}}, false, hasInstrument,
                   [this] { SetInstrumentForSelected(std::nullopt); }});
    commands_.Add({"instrument.open_editor", "Open instrument window", {{Letter('e'), kModShift}}, false, hasInstrument,
                   [this] { if (selected_) services_.OpenInstrumentEditor(*selected_); }});
    commands_.Add({"instrument.reload", "Reload crashed instrument", {{Letter('r'), kModShift}}, false,
                   [this] { return selected_ && services_.InstrumentNeedsReload(*selected_); },
                   [this] { if (selected_) services_.ReloadInstrument(*selected_); }});

    commands_.Add({"file.new", "New project", {{Letter('n'), kModCtrl}}, false, nullptr, [this] { services_.NewProject(); }});
    commands_.Add({"file.open", "Open project", {{Letter('o'), kModCtrl}}, false, nullptr, [this] { services_.OpenProject(); }});
    commands_.Add({"file.save", "Save project", {{Letter('s'), kModCtrl}}, false, nullptr, [this] { services_.SaveProject(); }});
    commands_.Add({"file.export_stems", "Export stems for the game", {{Letter('e'), kModCtrl | kModShift}}, false, nullptr,
                   [this] { services_.ExportStems(); }});
    commands_.Add({"mixer.add_stem_buses", "Add the stem buses (Drums, Guitars, Bass, Leads, Vocals)", {}, true, nullptr,
                   [this] { services_.AddStemBuses(); }});
    commands_.Add({"mixer.route_outputs", "Route the selected instrument's outputs to Mixer inserts", {}, true,
                   [this] { const Track* t = Selected(); return t != nullptr && t->instrument.has_value(); },
                   [this] {
                       if (const Track* t = Selected()) services_.RouteOutputsToInserts(t->id);
                   }});
    commands_.Add({"file.save_as", "Save project as", {{Letter('s'), kModCtrl | kModShift}}, false, nullptr,
                   [this] { services_.SaveProjectAs(); }});

    // Panels (FL Studio keys) and patterns.
    constexpr std::uint32_t kF4 = 0x4000003Du, kF5 = 0x4000003Eu, kF6 = 0x4000003Fu, kF7 = 0x40000040u,
                            kF8 = 0x40000041u, kF9 = 0x40000042u, kPageUp = 0x4000004Bu, kPageDown = 0x4000004Eu;
    commands_.Add({"view.playlist", "Show or hide the Playlist", {{kF5, kModNone}}, false, nullptr,
                   [this] { services_.ToggleView(View::Playlist); }});
    commands_.Add({"view.channel_rack", "Show or hide the Channel Rack", {{kF6, kModNone}}, false, nullptr,
                   [this] { services_.ToggleView(View::ChannelRack); }});
    commands_.Add({"view.piano_roll", "Show or hide the Piano Roll", {{kF7, kModNone}}, false, nullptr,
                   [this] { services_.ToggleView(View::PianoRoll); }});
    commands_.Add({"view.browser", "Show or hide the Browser", {{kF8, kModAlt}}, false, nullptr,
                   [this] { services_.ToggleView(View::Browser); }});
    commands_.Add({"view.mixer", "Show or hide the Mixer", {{kF9, kModNone}}, false, nullptr,
                   [this] { services_.ToggleView(View::Mixer); }});
    commands_.Add({"transport.song_mode", "Switch between pattern and song mode", {{Letter('l'), kModNone}}, false,
                   nullptr, [this] { services_.ToggleSongMode(); }});
    auto stepPattern = [this](int dir) {
        const auto& pats = undo_.Document().patterns;
        for (std::size_t i = 0; i < pats.size(); ++i) {
            if (pats[i].id != selectedPattern_) continue;
            const auto n = static_cast<int>(pats.size());
            selectedPattern_ = pats[static_cast<std::size_t>(((static_cast<int>(i) + dir) % n + n) % n)].id;
            return;
        }
    };
    commands_.Add({"pattern.next", "Next pattern", {{kPageDown, kModNone}}, false, nullptr, [stepPattern] { stepPattern(+1); }});
    commands_.Add({"pattern.previous", "Previous pattern", {{kPageUp, kModNone}}, false, nullptr,
                   [stepPattern] { stepPattern(-1); }});
    commands_.Add({"pattern.add", "New pattern", {{kF4, kModNone}}, false, nullptr, [this] {
        const std::uint32_t id = undo_.Document().nextPatternId;
        undo_.Do(MakeAddPattern(undo_.Document()));
        SelectPattern(id);
    }});
    commands_.Add({"song.tempo_up", "Tempo up 1 BPM", {{kKeyUp, kModAlt}}, false, nullptr,
                   [this] { SetTempo(std::floor(undo_.Document().tempo) + 1.0); }});
    commands_.Add({"song.tempo_down", "Tempo down 1 BPM", {{kKeyDown, kModAlt}}, false, nullptr,
                   [this] { SetTempo(std::ceil(undo_.Document().tempo) - 1.0); }});
    commands_.Add({"song.master_reset", "Reset master volume to 0 dB", {{Letter('0'), kModShift}}, false, nullptr,
                   [this] { SetMasterGain(0.0f); }});
    commands_.Add({"song.tempo_reset", "Tempo to 120 BPM", {}, true, nullptr, [this] { SetTempo(120.0); }});
    constexpr std::uint32_t kKeypadPlus = 0x40000057u;
    constexpr std::uint32_t kKeypadMinus = 0x40000056u;
    commands_.Add({"view.zoom_in", "Zoom in (bigger UI)",
                   {{Letter('='), kModCtrl}, {Letter('='), kModCtrl | kModShift}, {kKeypadPlus, kModCtrl}}, false, nullptr,
                   [this] { services_.ZoomIn(); }});
    commands_.Add({"view.zoom_out", "Zoom out (smaller UI)", {{Letter('-'), kModCtrl}, {kKeypadMinus, kModCtrl}}, false,
                   nullptr, [this] { services_.ZoomOut(); }});
    commands_.Add({"view.zoom_reset", "Reset zoom to 100%", {{Letter('0'), kModCtrl}}, false, nullptr,
                   [this] { services_.ZoomReset(); }});
    // Playlist tools and editing: FL Studio's keys, while the Playlist has focus.
    {
        // Comp (K) is ours, not FL's: drag across a take's phrase to comp it.
        const char* names[] = {"Draw", "Paint", "Delete", "Mute", "Slice", "Select", "Zoom", "Comp"};
        const char keys[] = {'p', 'b', 'd', 't', 'c', 'e', 'z', 'k'};
        const char* ids[] = {"playlist.tool_draw", "playlist.tool_paint", "playlist.tool_delete", "playlist.tool_mute",
                             "playlist.tool_slice", "playlist.tool_select", "playlist.tool_zoom", "playlist.tool_comp"};
        for (int i = 0; i < 8; ++i) {
            Command c{ids[i], std::string("Playlist: ") + names[i] + " tool", {{Letter(keys[i]), kModNone}}, false, nullptr,
                      [this, i] { services_.SetPlaylistTool(i); }};
            c.scope = CommandScope::Playlist;
            commands_.Add(std::move(c));
        }
        auto hasSel = [this] { return services_.PlaylistHasSelection(); };
        struct P {
            const char* id;
            const char* title;
            KeyChord key;
            bool needsSelection;
            void (AppServices::*fn)();
        };
        const P edits[] = {
            {"playlist.select_all", "Playlist: select all clips", {Letter('a'), kModCtrl}, false, &AppServices::PlaylistSelectAll},
            {"playlist.copy", "Playlist: copy clips", {Letter('c'), kModCtrl}, true, &AppServices::PlaylistCopy},
            {"playlist.cut", "Playlist: cut clips", {Letter('x'), kModCtrl}, true, &AppServices::PlaylistCut},
            {"playlist.paste", "Playlist: paste clips at the song position", {Letter('v'), kModCtrl}, false, &AppServices::PlaylistPaste},
            {"playlist.duplicate", "Playlist: duplicate clips after themselves", {Letter('b'), kModCtrl}, true, &AppServices::PlaylistDuplicate},
            {"playlist.delete", "Playlist: delete clips", {kKeyDelete, kModNone}, true, &AppServices::PlaylistDelete},
        };
        for (const P& e : edits) {
            auto fn = e.fn;
            Command c{e.id, e.title, {e.key}, false, e.needsSelection ? std::function<bool()>(hasSel) : nullptr,
                      [this, fn] { (services_.*fn)(); }};
            c.scope = CommandScope::Playlist;
            commands_.Add(std::move(c));
        }
    }
    // Piano Roll editing, while it has focus.
    {
        auto hasNotes = [this] { return services_.PianoHasSelection(); };
        struct P {
            const char* id;
            const char* title;
            KeyChord key;
            bool needsSelection;
            void (AppServices::*fn)();
        };
        const P edits[] = {
            {"notes.select_all", "Piano Roll: select all notes", {Letter('a'), kModCtrl}, false, &AppServices::SelectAllNotes},
            {"notes.deselect", "Piano Roll: deselect notes", {0x1Bu /* Escape */, kModNone}, false, &AppServices::ClearNoteSelection},
            {"notes.copy", "Piano Roll: copy notes", {Letter('c'), kModCtrl}, true, &AppServices::PianoCopy},
            {"notes.cut", "Piano Roll: cut notes", {Letter('x'), kModCtrl}, true, &AppServices::PianoCut},
            {"notes.paste", "Piano Roll: paste notes", {Letter('v'), kModCtrl}, false, &AppServices::PianoPaste},
            {"notes.duplicate", "Piano Roll: duplicate notes after themselves", {Letter('b'), kModCtrl}, true, &AppServices::PianoDuplicate},
            {"notes.delete", "Piano Roll: delete notes", {kKeyDelete, kModNone}, true, &AppServices::PianoDelete},
            {"notes.quantize", "Piano Roll: quantize note starts to the grid", {Letter('q'), kModNone}, false, &AppServices::PianoQuantize},
            {"notes.quantize_ends", "Piano Roll: quantize note starts and ends", {Letter('q'), kModShift}, false, &AppServices::PianoQuantizeEnds},
        };
        for (const P& e : edits) {
            auto fn = e.fn;
            Command c{e.id, e.title, {e.key}, false, e.needsSelection ? std::function<bool()>(hasNotes) : nullptr,
                      [this, fn] { (services_.*fn)(); }};
            c.scope = CommandScope::PianoRoll;
            commands_.Add(std::move(c));
        }
    }
    commands_.Add({"view.skin_next", "Next skin", {}, true, nullptr, [this] { services_.NextSkin(); }});
    commands_.Add({"view.skin_previous", "Previous skin", {}, true, nullptr, [this] { services_.PreviousSkin(); }});
    commands_.Add({"view.skin_editor", "Skins: choose and edit", {{0x40000043u /* F10 */, kModNone}}, false, nullptr,
                   [this] { services_.ToggleSkinEditor(); }});
    commands_.Add({"app.palette", "Command palette", {{Letter('k'), kModCtrl}, {Letter('p'), kModCtrl | kModShift}},
                   false, nullptr, [this] { services_.OpenPalette(); }});
    commands_.Add({"app.quit", "Quit RGS-DAW", {{Letter('q'), kModCtrl}}, false, nullptr,
                   [this] { services_.Quit(); }});
}

} // namespace rgsdaw::model
