#pragma once
// Which command each on-screen control runs. The app looks controls up here
// instead of naming commands inline, and the tests check that every control
// runs a command that also has a key, with the same result as the key.

#include <string_view>

namespace rgsdaw::model {

struct ControlBinding {
    std::string_view control;   // what the app calls the control
    std::string_view commandId; // the command it runs
    bool needsTrack;            // runs on the control's track (selects it)
};

inline constexpr ControlBinding kControlBindings[] = {
    {"transport.play_button", "transport.toggle", false},
    {"transport.record_button", "transport.record", false},
    {"channel.mute_button", "track.mute", true},
    {"channel.arm_button", "track.arm", true},
    {"channel.monitor_button", "track.monitor", true},
    {"channel.volume_reset", "track.gain_reset", true},  // double-click the volume knob or fader
    {"channel.volume_wheel_up", "track.gain_up", true},
    {"channel.volume_wheel_down", "track.gain_down", true},
    {"channel.pan_reset", "track.pan_centre", true},     // double-click the pan knob
    {"channel.pan_wheel_left", "track.pan_left", true},
    {"channel.pan_wheel_right", "track.pan_right", true},
    {"channel.plugin_slot", "plugin.choose", true},
    {"channel.plugin_window", "plugin.open_editor", true},
    {"channel.plugin_reload", "plugin.reload", true},
    {"channel.plugin_remove", "plugin.remove", true},
    {"channel.instrument_slot", "instrument.choose", true},
    {"channel.instrument_window", "instrument.open_editor", true},
    {"channel.instrument_reload", "instrument.reload", true},
    {"channel.instrument_remove", "instrument.remove", true},
    {"app.palette_button", "app.palette", false},
    {"song.tempo_wheel_up", "song.tempo_up", false},
    {"rack.add_channel", "track.add", false},
    {"rack.add_instrument", "track.add_instrument", false},
    {"mixer.master_reset", "song.master_reset", false},
    {"toolbar.mode_toggle", "transport.song_mode", false},
    {"toolbar.pattern_next", "pattern.next", false},
    {"toolbar.pattern_previous", "pattern.previous", false},
    {"toolbar.pattern_new", "pattern.add", false},
    {"toolbar.browser_button", "view.browser", false},
    {"toolbar.channel_rack_button", "view.channel_rack", false},
    {"toolbar.piano_roll_button", "view.piano_roll", false},
    {"toolbar.playlist_button", "view.playlist", false},
    {"toolbar.mixer_button", "view.mixer", false},
    {"song.tempo_wheel_down", "song.tempo_down", false},
};

// The command for a control, or an empty view if there is none.
constexpr std::string_view CommandForControl(std::string_view control) {
    for (const ControlBinding& b : kControlBindings) {
        if (b.control == control) return b.commandId;
    }
    return {};
}

} // namespace rgsdaw::model
