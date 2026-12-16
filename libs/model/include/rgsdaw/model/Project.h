#pragma once
// The project document: everything that is saved and can be undone.
// UI state (selection, open panels) is not part of it.

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace rgsdaw::model {

// A plugin chosen for a track's insert slot, as found by the scanner.
struct PluginRef {
    std::string path;     // plugin file (.clap bundle or .so)
    std::string pluginId; // id inside the file (one file can hold several)
    std::string name;     // display name
    bool operator==(const PluginRef&) const = default;
};

enum class TrackSource : std::uint8_t {
    TestTone, // sine, for testing without hardware
    Input,    // a device input: mono (one channel) or stereo (inputs 1+2)
};

struct Track {
    std::uint32_t id = 0;
    std::string name;
    TrackSource source = TrackSource::TestTone;
    float toneHz = 220.0f;
    bool stereo = false;            // Input: stereo uses inputs 1+2
    std::uint32_t inputChannel = 0; // Input, mono: 0 = input 1, 1 = input 2
    float gainDb = 0.0f;
    float pan = 0.0f;               // -1 left .. 0 centre .. +1 right
    bool muted = false;
    bool armed = false;             // records when the transport records
    bool monitoring = false;        // hear the live input
    std::optional<std::string> take; // recorded WAV file, played when not armed
    std::optional<PluginRef> plugin;
    bool operator==(const Track&) const = default;

    // "Mono in 1", "Stereo in 1+2", "Test tone 220 Hz"
    std::string SourceLabel() const;
};

struct Project {
    std::string name = "Untitled project";
    std::vector<Track> tracks;
    std::uint32_t nextTrackId = 1;
    bool operator==(const Project&) const = default;

    Track* FindTrack(std::uint32_t id) noexcept;
    const Track* FindTrack(std::uint32_t id) const noexcept;
    // Index of the track in `tracks`, or -1.
    int IndexOf(std::uint32_t id) const noexcept;
};

inline constexpr float kMinGainDb = -60.0f;
inline constexpr float kMaxGainDb = 6.0f;

} // namespace rgsdaw::model
