#include "rgsdaw/model/Controller.h"

#include <algorithm>
#include <cstdio>

namespace rgsdaw::model {

namespace {
// SDL keycode values (see Commands.h).
constexpr std::uint32_t kKeySpace = 0x20u;
constexpr std::uint32_t kKeyDelete = 0x7fu;
constexpr std::uint32_t kKeyUp = 0x40000052u;
constexpr std::uint32_t kKeyDown = 0x40000051u;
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

void Controller::AddTrack() {
    const Project& p = undo_.Document();
    Track track;
    track.id = p.nextTrackId;
    track.name = "Track " + std::to_string(track.id);
    track.toneHz = kTones[(track.id - 1) % (sizeof(kTones) / sizeof(kTones[0]))];
    track.gainDb = -6.0f;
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
            undo_.Do(MakeSetGain(undo_.Document(), t->id, t->gainDb + delta), /*allowMerge=*/true);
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

    commands_.Add({"app.palette", "Command palette", {{Letter('k'), kModCtrl}, {Letter('p'), kModCtrl | kModShift}},
                   false, nullptr, [this] { services_.OpenPalette(); }});
    commands_.Add({"app.quit", "Quit RGS-DAW", {{Letter('q'), kModCtrl}}, false, nullptr,
                   [this] { services_.Quit(); }});
}

} // namespace rgsdaw::model
