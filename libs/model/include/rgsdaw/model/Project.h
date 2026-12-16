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

struct Track {
    std::uint32_t id = 0;
    std::string name;
    float toneHz = 220.0f; // M1 source: test tone
    float gainDb = 0.0f;
    bool muted = false;
    std::optional<PluginRef> plugin;
    bool operator==(const Track&) const = default;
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
