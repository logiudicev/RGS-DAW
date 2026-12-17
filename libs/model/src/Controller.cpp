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

void Controller::SetTempo(double bpm) { undo_.Do(MakeSetTempo(undo_.Document(), bpm), /*allowMerge=*/true); }

void Controller::AddTrack() {
    const Project& p = undo_.Document();
    Track track;
    track.id = p.nextTrackId;
    track.name = "Track " + std::to_string(track.id);
    track.toneHz = kTones[(track.id - 1) % (sizeof(kTones) / sizeof(kTones[0]))];
    track.gainDb = -6.0f;
    track.color = static_cast<std::uint8_t>((track.id - 1) % 8);
    const int index = selected_ ? p.IndexOf(*selected_) + 1 : static_cast<int>(p.tracks.size());
    undo_.Do(MakeAddTrack(track, index));
    selected_ = track.id;
}

void Controller::SetPluginForSelected(std::optional<PluginRef> plugin) {
    if (const Track* t = Selected()) {
        undo_.Do(MakeSetPlugin(undo_.Document(), t->id, std::move(plugin)));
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
    commands_.Add({"audio.choose_input", "Choose audio input device", {{Letter('i'), kModCtrl | kModShift}}, false,
                   [this] { return services_.HasAudioInput(); }, [this] { services_.ChooseInputDevice(); }});

    commands_.Add({"plugin.choose", "Add plugin to track", {{Letter('p'), kModNone}}, false,
                   [this, hasTrack] { return hasTrack() && services_.CanChoosePlugin(); },
                   [this] { if (selected_) services_.ChoosePlugin(*selected_); }});
    commands_.Add({"plugin.remove", "Remove plugin from track", {{Letter('p'), kModShift}}, false,
                   [this] { const Track* t = Selected(); return t != nullptr && t->plugin.has_value(); },
                   [this] { SetPluginForSelected(std::nullopt); }});
    commands_.Add({"plugin.open_editor", "Open plugin window", {{Letter('e'), kModNone}}, false,
                   [this] { const Track* t = Selected(); return t != nullptr && t->plugin.has_value(); },
                   [this] { if (selected_) services_.OpenPluginEditor(*selected_); }});
    commands_.Add({"plugin.reload", "Reload crashed plugin", {{Letter('r'), kModNone}}, false,
                   [this] { return selected_ && services_.PluginNeedsReload(*selected_); },
                   [this] { if (selected_) services_.ReloadPlugin(*selected_); }});

    commands_.Add({"file.new", "New project", {{Letter('n'), kModCtrl}}, false, nullptr, [this] { services_.NewProject(); }});
    commands_.Add({"file.open", "Open project", {{Letter('o'), kModCtrl}}, false, nullptr, [this] { services_.OpenProject(); }});
    commands_.Add({"file.save", "Save project", {{Letter('s'), kModCtrl}}, false, nullptr, [this] { services_.SaveProject(); }});
    commands_.Add({"file.save_as", "Save project as", {{Letter('s'), kModCtrl | kModShift}}, false, nullptr,
                   [this] { services_.SaveProjectAs(); }});

    commands_.Add({"song.tempo_up", "Tempo up 1 BPM", {{kKeyUp, kModAlt}}, false, nullptr,
                   [this] { SetTempo(std::floor(undo_.Document().tempo) + 1.0); }});
    commands_.Add({"song.tempo_down", "Tempo down 1 BPM", {{kKeyDown, kModAlt}}, false, nullptr,
                   [this] { SetTempo(std::ceil(undo_.Document().tempo) - 1.0); }});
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
    commands_.Add({"app.palette", "Command palette", {{Letter('k'), kModCtrl}, {Letter('p'), kModCtrl | kModShift}},
                   false, nullptr, [this] { services_.OpenPalette(); }});
    commands_.Add({"app.quit", "Quit RGS-DAW", {{Letter('q'), kModCtrl}}, false, nullptr,
                   [this] { services_.Quit(); }});
}

} // namespace rgsdaw::model
