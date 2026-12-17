#pragma once
// The project document: everything that is saved and can be undone.
// UI state (selection, open panels) is not part of it.

#include "rgsdaw/model/Scales.h"
#include "rgsdaw/model/Timing.h"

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
    std::uint8_t color = 0;         // index into the UI's channel palette
    bool operator==(const Track&) const = default;

    // "Mono in 1", "Stereo in 1+2", "Test tone 220 Hz"
    std::string SourceLabel() const;
};

// A note in a pattern's piano roll. Times are in steps (a step is a 16th note).
struct Note {
    int key = 60;          // MIDI note number, 0..127
    double start = 0.0;    // steps from the pattern start
    double length = 1.0;   // steps
    float velocity = 0.8f; // 0..1
    bool operator==(const Note&) const = default;
};

// One channel's part in a pattern: its step sequence and its notes.
struct PatternChannel {
    std::uint32_t trackId = 0;
    std::vector<bool> steps; // lengthSteps entries
    std::vector<Note> notes;
    bool operator==(const PatternChannel&) const = default;
};

struct Pattern {
    std::uint32_t id = 0;
    std::string name;
    std::uint8_t color = 0;
    std::uint32_t lengthSteps = 16;
    std::optional<MusicalKey> key;        // overrides the project key when set
    std::vector<PatternChannel> channels; // only channels with steps or notes
    bool operator==(const Pattern&) const = default;

    const PatternChannel* Find(std::uint32_t trackId) const noexcept;
    PatternChannel& Ensure(std::uint32_t trackId);
    bool StepOn(std::uint32_t trackId, std::uint32_t step) const noexcept;
};

enum class ClipKind : std::uint8_t { Pattern, Audio };

// A block on the playlist: a pattern, or a channel's recorded take.
struct Clip {
    std::uint32_t id = 0;
    std::uint32_t lane = 0;   // playlist track, 0-based (below kMaxPlaylistLanes)
    double startBeat = 0.0;
    double lengthBeats = 4.0;
    ClipKind kind = ClipKind::Pattern;
    std::uint32_t patternId = 0; // Pattern clips
    std::uint32_t trackId = 0;   // Audio clips: the channel whose take this is
    bool operator==(const Clip&) const = default;
};

inline constexpr double kMinTempo = 20.0;
inline constexpr double kMaxTempo = 400.0;
inline constexpr std::uint32_t kMaxPlaylistLanes = 500;
inline constexpr std::uint32_t kMaxPatternSteps = 256;

struct Project {
    std::string name = "Untitled project";
    std::vector<Track> tracks; // the Channel Rack's channels
    std::uint32_t nextTrackId = 1;
    double tempo = 120.0;
    float masterGainDb = 0.0f;
    TimeSignature timeSignature;
    MusicalKey key;
    std::vector<Pattern> patterns{Pattern{1, "Pattern 1", 0, 16, std::nullopt, {}}};
    std::uint32_t nextPatternId = 2;
    std::vector<Clip> clips;
    std::uint32_t nextClipId = 1;
    bool operator==(const Project&) const = default;

    Pattern* FindPattern(std::uint32_t id) noexcept;
    const Pattern* FindPattern(std::uint32_t id) const noexcept;
    Clip* FindClip(std::uint32_t id) noexcept;
    const Clip* FindClip(std::uint32_t id) const noexcept;
    // The key a pattern uses: its own, or the project's.
    MusicalKey KeyFor(std::uint32_t patternId) const noexcept;
    // Where a clip starts and ends, in seconds and in frames, at this tempo.
    double ClipStartSeconds(const Clip& clip) const noexcept;
    double ClipEndSeconds(const Clip& clip) const noexcept;
    std::uint64_t ClipStartFrame(const Clip& clip, double sampleRate) const noexcept;
    // A pattern's length in beats.
    double PatternBeats(const Pattern& pattern) const noexcept;

    Track* FindTrack(std::uint32_t id) noexcept;
    const Track* FindTrack(std::uint32_t id) const noexcept;
    // Index of the track in `tracks`, or -1.
    int IndexOf(std::uint32_t id) const noexcept;
};

inline constexpr float kMinGainDb = -60.0f;
inline constexpr float kMaxGainDb = 6.0f;

} // namespace rgsdaw::model
