#pragma once
// The project document: everything that is saved and can be undone.
// UI state (selection, open panels) is not part of it.

#include "rgsdaw/model/Scales.h"
#include "rgsdaw/model/Timing.h"
#include "rgsdaw/songfile/Enums.h"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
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

// A send from a channel to a mixer bus, alongside its main output.
struct Send {
    std::uint32_t busId = 0;
    float levelDb = 0.0f;
    bool preFader = false; // taken before the channel's fader and mute
    bool operator==(const Send&) const = default;
};

// A mixer bus (FL Studio's insert): it sums what is routed and sent to it,
// then feeds Master or another bus.
// One slot of a Mixer insert chain (a channel's, a bus's or Master's): one
// of our built-in effects, or a plugin. Slots run top to bottom, before the
// fader, as in FL Studio.
struct InsertSlot {
    std::uint32_t id = 0;            // unique in the project; stable while the slot exists
    std::string effect;              // built-in effect type id ("eq", "compressor"); empty for a plugin
    std::optional<PluginRef> plugin; // set for a plugin slot
    // Built-in effect parameters by id; a parameter not listed has its default.
    std::vector<std::pair<std::string, float>> params;
    bool bypass = false;
    bool operator==(const InsertSlot&) const = default;

    bool IsPlugin() const { return plugin.has_value(); }
    float Param(std::string_view paramId, float fallback) const;
    void SetParam(const std::string& paramId, float value);
};
inline constexpr std::size_t kMaxInserts = 10; // per chain, as FL Studio's Mixer

// Whose insert chain: a channel, a bus, or Master.
struct InsertOwner {
    enum class Kind : std::uint8_t { Track, Bus, Master };
    Kind kind = Kind::Track;
    std::uint32_t id = 0; // track or bus id; 0 for Master
    bool operator==(const InsertOwner&) const = default;
    static InsertOwner ForTrack(std::uint32_t trackId) { return {Kind::Track, trackId}; }
    static InsertOwner ForBus(std::uint32_t busId) { return {Kind::Bus, busId}; }
    static InsertOwner Master() { return {Kind::Master, 0}; }
};

struct MixerBus {
    std::uint32_t id = 0;
    std::string name;
    std::uint8_t color = 0;
    float gainDb = 0.0f;
    float pan = 0.0f;
    bool muted = false;
    std::uint32_t outputBus = 0; // 0 = Master
    std::vector<InsertSlot> inserts;
    // A stem bus: everything routed through it exports as this stem (one of
    // the fixed buses every song uses). Unset: an ordinary bus.
    std::optional<songfile::StemBus> stem;
    bool operator==(const MixerBus&) const = default;
};
inline constexpr std::uint32_t kMasterBus = 0;
inline constexpr std::size_t kMaxBuses = 64;
inline constexpr std::size_t kMaxSendsPerTrack = 8;
// Extra outputs an instrument can route (audio::kMaxExtraOutputs, 16 outputs in all).
inline constexpr std::uint32_t kMaxInstrumentOutputs = 15;

// A channel's built-in sampler: the WAV it plays and its settings.
struct SamplerSettings {
    // Inside the song folder ("samples/kick.wav", the usual case) or an
    // absolute path (a library sample in a song not saved yet).
    std::string sample;
    std::vector<std::pair<std::string, float>> params; // by id; one not listed has its default
    bool operator==(const SamplerSettings&) const = default;
    float Param(std::string_view paramId, float fallback) const;
    void SetParam(const std::string& paramId, float value);
};

// A multi-output instrument's extra output (a drum plugin's "Kick", "Snare",
// "OH"...) routed to a Mixer bus of its own, like FL Studio's plugin outputs
// to Mixer inserts. Outputs with no route play through the channel's main
// output, so nothing goes silent.
struct OutputRoute {
    std::uint32_t output = 0;     // which extra output: 0 = the plugin's second output, and so on
    std::string name;             // the plugin's name for it when it was routed
    std::uint32_t bus = kMasterBus; // where it goes (0 = Master)
    bool operator==(const OutputRoute&) const = default;
};

// A frozen channel: its instrument and effects rendered to audio (with its
// pan, before its fader), played instead of running its plugins. The
// plugins and their settings stay, for unfreezing on a machine that has them.
struct FrozenAudio {
    std::string file;        // project-relative WAV
    double startBeat = 0.0;  // where the audio starts on the timeline
    double lengthBeats = 0.0; // how long it plays (tail included)
    bool operator==(const FrozenAudio&) const = default;
};

struct Track {
    std::uint32_t id = 0;
    std::string name;
    TrackSource source = TrackSource::TestTone;
    float toneHz = 220.0f;
    float swingMix = 1.0f; // how much of the Channel Rack's swing this channel's steps take (FL's Swing mix)
    bool stereo = false;            // Input: stereo uses inputs 1+2
    std::uint32_t inputChannel = 0; // Input, mono: 0 = input 1, 1 = input 2
    float gainDb = 0.0f;
    float pan = 0.0f;               // -1 left .. 0 centre .. +1 right
    bool muted = false;
    bool armed = false;             // records when the transport records
    bool monitoring = false;        // hear the live input
    std::optional<std::string> take; // the newest recorded WAV file: played when not armed, and by audio clips that name no take
    std::vector<InsertSlot> inserts;     // the Mixer insert chain: effects on the channel's sound
    std::optional<PluginRef> instrument; // makes the channel's sound from its steps and notes
    std::vector<OutputRoute> outputRoutes; // the instrument's extra outputs sent to buses (sorted by output)
    std::optional<SamplerSettings> sampler; // or this does (never both)
    std::uint8_t color = 0;         // index into the UI's channel palette
    std::uint32_t outputBus = kMasterBus; // where the channel's fader output goes
    std::vector<Send> sends;
    std::optional<FrozenAudio> frozen = std::nullopt; // set: plays this audio, not its instrument and effects
    bool operator==(const Track&) const = default;

    // "Mono in 1", "Stereo in 1+2", "Test tone 220 Hz", the instrument's name or the sample's
    std::string SourceLabel() const;
    // Something makes the channel's sound from notes: a plugin or the sampler.
    bool HasInstrument() const { return instrument.has_value() || sampler.has_value(); }
    // Steps and notes make sound: the built-in voice or an instrument.
    bool PlaysNotes() const { return source == TrackSource::TestTone || HasInstrument(); }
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

enum class ClipKind : std::uint8_t { Pattern, Audio, Automation };

// What an automation clip moves.
// EffectParam: an insert slot's parameter (a built-in effect's by its id, or
// a plugin's by its CLAP/VST3 parameter id); InstrumentParam: a channel's
// plugin instrument's parameter (id = the channel).
enum class AutomationTarget : std::uint8_t { ChannelVolume, ChannelPan, BusVolume, BusPan, MasterVolume, EffectParam, InstrumentParam };

// A point on an automation clip's curve: how far into the clip (beats) and
// the value there, 0..1 (a fader's or knob's position: volume on the fader
// law, pan left to right, an effect parameter across its range). The curve
// runs straight from point to point.
struct AutomationPoint {
    double beat = 0.0;
    float value = 0.5f;
    bool operator==(const AutomationPoint&) const = default;
};

// The song file's words: "channel-volume", "channel-pan", "bus-volume",
// "bus-pan", "master-volume", "effect-param".
std::string_view AutomationTargetKey(AutomationTarget target);
std::optional<AutomationTarget> AutomationTargetFromKey(std::string_view key);

struct Automation {
    AutomationTarget target = AutomationTarget::ChannelVolume;
    std::uint32_t id = 0;   // the channel, bus or insert slot it moves (none for Master)
    std::string param = {}; // EffectParam, InstrumentParam: the parameter's id
    std::vector<AutomationPoint> points = {}; // sorted by beat
    bool operator==(const Automation&) const = default;
};

// A block on the playlist: a pattern, or a channel's recorded take.
struct Clip {
    std::uint32_t id = 0;
    std::uint32_t lane = 0;   // playlist track, 0-based (below kMaxPlaylistLanes)
    double startBeat = 0.0;
    double lengthBeats = 4.0;
    ClipKind kind = ClipKind::Pattern;
    std::uint32_t patternId = 0; // Pattern clips
    std::uint32_t trackId = 0;   // Audio clips: the channel whose take this is
    std::optional<std::string> take = std::nullopt; // Audio clips: the take file it plays; unset = the channel's newest take
    double offsetBeats = 0.0;    // where in the pattern or take the clip begins (after slicing)
    bool muted = false;
    std::optional<Automation> automation = std::nullopt; // Automation clips: what it moves and its curve
    bool operator==(const Clip&) const = default;
};

inline constexpr std::uint8_t kNoLaneColor = 255;

// A playlist lane's header. Lanes without an entry use the defaults.
struct PlaylistLane {
    std::string name;            // empty: "Track N"
    std::uint8_t color = kNoLaneColor; // index into the channel palette, or none (neutral)
    bool muted = false;
    bool solo = false;
    float height = 0.0f;         // logical px; 0 = the skin's lane height
    bool operator==(const PlaylistLane&) const = default;
};

// Song start/end markers and the loop region, in beats.
struct SongMarkers {
    double startBeat = 0.0;            // playback in song mode starts here
    std::optional<double> endBeat;     // song mode stops here; unset = after the last clip
    bool loop = false;
    double loopStartBeat = 0.0;
    double loopEndBeat = 16.0;
    bool operator==(const SongMarkers&) const = default;
};
inline constexpr float kMinLaneHeight = 24.0f, kMaxLaneHeight = 160.0f;

// A section of the song, marked on the Playlist: what stem export cuts into
// a manifest section (rendered with its tail), with its kind and tags for the
// engine's rules. Sections may overlap (an alternate take of a chorus).
// A plugin slot whose settings a section switches to while it plays (and
// renders with in stem export): a channel's instrument or an insert slot.
// The settings themselves are a file beside project.json
// (plugin-states/section-<section id>-instrument-<id>.state, or -insert-).
struct SectionSnapshot {
    bool instrument = false; // the instrument of track `id`; else insert slot `id`
    std::uint32_t id = 0;
    bool operator==(const SectionSnapshot&) const = default;
    auto operator<=>(const SectionSnapshot&) const = default;
};

struct SongSection {
    std::uint32_t id = 0;
    std::string name;      // "Verse A"; its export id is the kebab-case form ("verse-a")
    songfile::SectionKind kind = songfile::SectionKind::Other;
    std::vector<std::string> tags; // kebab-case ("high-intensity")
    double startBeat = 0.0;
    double endBeat = 16.0;  // > startBeat
    std::vector<SectionSnapshot> snapshots = {}; // sorted, each once
    bool operator==(const SongSection&) const = default;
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
    // The Channel Rack's swing (FL Studio's): 0 straight, 1 = every second
    // step (the offbeat 16ths) at the triplet position, a third of a step late.
    float swing = 0.0f;
    TimeSignature timeSignature;
    MusicalKey key;
    std::vector<Pattern> patterns{Pattern{1, "Pattern 1", 0, 16, std::nullopt, {}}};
    std::uint32_t nextPatternId = 2;
    std::vector<Clip> clips;
    std::uint32_t nextClipId = 1;
    std::vector<PlaylistLane> lanes; // by lane index; may be shorter than the lanes in use
    SongMarkers markers;
    std::vector<MixerBus> buses;      // in Mixer order
    std::uint32_t nextBusId = 1;
    std::vector<InsertSlot> masterInserts;
    std::uint32_t nextInsertId = 1;   // insert slot ids, project-wide
    std::vector<SongSection> sections; // sorted by start
    std::uint32_t nextSectionId = 1;
    std::string songId;               // the manifest's song id; empty: made from the name
    bool operator==(const Project&) const = default;

    const SongSection* FindSection(std::uint32_t id) const noexcept;
    // The song id stem export uses: songId, else the name in kebab-case.
    std::string ExportSongId() const;
    const MixerBus* StemBusFor(songfile::StemBus stem) const noexcept;

    // An owner's insert chain, or nullptr if the owner doesn't exist.
    std::vector<InsertSlot>* InsertsOf(InsertOwner owner) noexcept;
    const std::vector<InsertSlot>* InsertsOf(InsertOwner owner) const noexcept;
    // "Kick", "Drum bus", "Master".
    std::string OwnerName(InsertOwner owner) const;
    // Every chain in the project, with its owner.
    std::vector<std::pair<InsertOwner, const std::vector<InsertSlot>*>> AllInsertChains() const;
    // The plugin a section snapshot is for (null if that slot is gone or
    // holds no plugin: the snapshot then does nothing and isn't saved).
    const PluginRef* SnapshotPlugin(const SectionSnapshot& snapshot) const noexcept;

    // The header for lane `index` (defaults when it has none).
    PlaylistLane Lane(std::uint32_t index) const;
    std::string LaneName(std::uint32_t index) const;
    // Where song mode stops: the end marker, else the end of the last clip.
    double SongEndBeat() const noexcept;
    // True if `clip` should sound: not muted, its lane not muted, and if any
    // lane is soloed, its lane is one of them.
    bool ClipAudible(const Clip& clip) const noexcept;

    MixerBus* FindBus(std::uint32_t id) noexcept;
    const MixerBus* FindBus(std::uint32_t id) const noexcept;
    // "Master" or the bus's name.
    std::string BusName(std::uint32_t id) const;
    // True if audio from bus `from` reaches bus `to` through bus outputs
    // (a bus reaches itself). Routing `to` into `from` would then loop.
    bool BusReaches(std::uint32_t from, std::uint32_t to) const noexcept;
    // Buses in the order the engine mixes them: every bus before the bus it feeds.
    std::vector<std::uint32_t> BusOrder() const;

    Pattern* FindPattern(std::uint32_t id) noexcept;
    const Pattern* FindPattern(std::uint32_t id) const noexcept;
    Clip* FindClip(std::uint32_t id) noexcept;
    const Clip* FindClip(std::uint32_t id) const noexcept;
    // The take file an audio clip plays: its own, else its channel's newest
    // take; nullptr for pattern clips and clips with nothing to play.
    const std::string* TakeOf(const Clip& clip) const noexcept;
    // Every take a channel's audio can come from: its newest take first, then
    // the other takes its clips play, in name order (each once).
    std::vector<std::string> TakesOf(std::uint32_t trackId) const;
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
