#pragma once
// An immutable snapshot of what the audio thread should play.
//
// The UI thread builds a RenderGraph (allocating whatever it needs), hands it
// to the engine, and never touches it again. The audio thread swaps it in on
// the next block and hands the old one back to be freed on the UI thread.
// Nothing here is allocated or freed on the audio thread.

#include "rgsdaw/core/AudioRingBuffer.h"
#include "rgsdaw/core/Realtime.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <memory>
#include <limits>
#include <string_view>
#include <vector>

namespace rgsdaw::audio {

inline constexpr std::uint32_t kMaxInputChannels = 8;

// An insert effect in a track's chain, e.g. a sandboxed plugin slot.
// Process runs on the audio thread and must never block.
class InsertProcessor {
public:
    virtual ~InsertProcessor() = default;
    virtual void Process(float* left, float* right, std::uint32_t frames) noexcept RGSDAW_NONBLOCKING = 0;
    // How long it keeps sounding after its input goes silent (a reverb's or
    // delay's tail). A channel keeps running its chain on silence that long
    // after its source stops, so tails ring out instead of being cut.
    virtual std::uint32_t TailFrames() const noexcept { return 0; }
    // Automation sets a parameter (by its index) from the audio thread; an
    // effect that has parameters does it lock-free. Others ignore it.
    virtual void SetAutomatedParam(std::uint32_t /*index*/, float /*value*/) noexcept {}
    // UI thread: a plugin parameter's index by its id (0..1 values), or -1.
    // Our built-in effects are found through dsp::Effect instead.
    virtual int AutomatedParamIndex(std::string_view /*paramId*/) const { return -1; }
    // How late its output is relative to its input, when the graph runs in
    // blocks of `blockFrames` (a lookahead limiter's lookahead; a sandboxed
    // plugin's one block plus what the plugin reports). The graph delays
    // parallel paths to match (plugin delay compensation). UI thread.
    virtual std::uint32_t LatencyAt(std::uint32_t blockFrames) const noexcept {
        (void)blockFrames;
        return 0;
    }
};

// A note event for an instrument, at a frame inside the block it is sent with.
// Note-offs at a frame come before note-ons at the same frame.
enum class NoteEventKind : std::uint8_t { On, Off };
struct NoteEvent {
    std::uint32_t frame = 0;
    NoteEventKind kind = NoteEventKind::On;
    std::uint8_t key = 60;   // MIDI note number
    float velocity = 0.8f;   // 0..1
};
inline constexpr std::uint32_t kMaxBlockEvents = 512; // per block and instrument; more are dropped (offs never)

// A plugin parameter change (automation) at a frame inside its block: the
// parameter by its place in the plugin's list, the value normalized 0..1.
struct ParamEvent {
    std::uint32_t frame = 0;
    std::uint32_t index = 0;
    float value = 0.0f;
};
inline constexpr std::uint32_t kMaxBlockParamEvents = 64; // per block and plugin; the newest value per parameter wins

// An instrument in a channel (a sandboxed plugin slot): makes the channel's
// sound from note events. Render runs on the audio thread every block while
// the instrument is loaded, so tails ring out after the transport stops.
class InstrumentProcessor {
public:
    virtual ~InstrumentProcessor() = default;
    virtual void Render(const NoteEvent* events, std::uint32_t count, float* left, float* right,
                        std::uint32_t frames) noexcept RGSDAW_NONBLOCKING = 0;
    // As InsertProcessor::LatencyAt: how late its sound is after its notes.
    virtual std::uint32_t LatencyAt(std::uint32_t blockFrames) const noexcept {
        (void)blockFrames;
        return 0;
    }
    // Multi-output instruments (a drum kit's kick, snare, overheads...): the
    // outputs beyond the main one. After Render, each one's block for the
    // same frames, sample-aligned with the main output; channel 1 of a mono
    // output repeats channel 0. Null means silence.
    virtual std::uint32_t ExtraOutputCount() const noexcept { return 0; }
    // Automation (audio thread): a parameter's value (by its index, 0..1) for
    // the next Render. UI thread: a parameter's index by its id, or -1.
    virtual void SetAutomatedParam(std::uint32_t /*index*/, float /*value*/) noexcept {}
    virtual int AutomatedParamIndex(std::string_view /*paramId*/) const { return -1; }
    virtual const float* ExtraOutput(std::uint32_t output, std::uint32_t channel) const noexcept {
        (void)output;
        (void)channel;
        return nullptr;
    }
};

// The most outputs beyond the main one an instrument can have (16 in all).
inline constexpr std::uint32_t kMaxExtraOutputs = 15;

// A stereo delay of a fixed length, for plugin delay compensation. Sized on
// the UI thread; Tick runs on the audio thread.
struct DelayLine {
    std::vector<float> left, right;
    std::uint32_t pos = 0;
    std::uint32_t Length() const noexcept { return static_cast<std::uint32_t>(left.size()); }
    void Resize(std::uint32_t frames) {
        left.assign(frames, 0.0f);
        right.assign(frames, 0.0f);
        pos = 0;
    }
    // Writes one frame and returns (in place) the frame from Length() ago.
    void Tick(float& l, float& r) noexcept RGSDAW_NONBLOCKING {
        if (left.empty()) return;
        const float dl = left[pos];
        const float dr = right[pos];
        left[pos] = l;
        right[pos] = r;
        l = dl;
        r = dr;
        if (++pos == left.size()) pos = 0;
    }
    // Keeps the audio already in `old` when the length is the same (graph swaps).
    void TakeOver(DelayLine& old) noexcept {
        if (old.Length() != Length()) return;
        left.swap(old.left);
        right.swap(old.right);
        pos = old.pos;
    }
};

// A recorded take loaded in memory for playback. Mono takes have no right channel.
class TakeStream;

struct Clip {
    std::vector<float> left;
    std::vector<float> right; // empty for mono
    bool IsMono() const noexcept { return right.empty(); }
    std::size_t Frames() const noexcept { return left.size(); }
};

// What a sequenced track plays, worked out on the UI thread from the song:
// notes for its built-in voice and regions of its take. Times are frames on
// the transport. Sorted by start.
struct ScheduledNote {
    std::uint64_t start = 0;
    std::uint64_t end = 0;  // the release follows
    float hz = 440.0f;
    float level = 0.2f;     // linear, built-in voice
    std::uint8_t key = 60;  // for instruments
    float velocity = 0.8f;  // for instruments, 0..1
};
struct ScheduledAudio {
    std::uint64_t start = 0;
    std::uint64_t end = 0;
    std::uint64_t sourceOffset = 0; // frame of the take heard at `start`
    std::uint32_t source = 0;       // which take: 0 = the track's take, n = its moreTakes[n - 1] (comping)
};
struct TrackSchedule {
    std::vector<ScheduledNote> notes;
    std::vector<ScheduledAudio> audio;
    std::uint64_t longestNote = 0; // frames, release included: bounds the search for sounding notes
};
// The built-in voice's release after a note ends.
inline constexpr double kVoiceReleaseSeconds = 0.04;

// Where recorded samples go: the audio thread writes them into lock-free
// rings, a disk thread drains them into a file. Created and destroyed on the
// UI thread; shared with the graph while recording.
struct RecordStream {
    RecordStream(std::uint32_t channelCount, std::size_t ringFrames)
        : channels(channelCount), left(ringFrames), right(channelCount > 1 ? ringFrames : 2) {}
    std::uint32_t channels;
    core::AudioRingBuffer left;
    core::AudioRingBuffer right;
    std::atomic<std::uint64_t> droppedFrames{0}; // ring was full: disk too slow
};

enum class SourceKind : std::uint8_t {
    TestTone, // sine, for testing without hardware
    Input,    // live audio input (mono: one channel, stereo: two)
};

// Pan law for mono sources: constant power, so a sound keeps the same
// loudness as it moves. Centre puts the source equally on both speakers at
// -3 dB each (0.7071). pan is -1 (left) .. 0 (centre) .. +1 (right).
struct PanGains {
    float left;
    float right;
};
PanGains MonoPanGains(float pan) noexcept;
// Stereo sources use balance instead: centre leaves both channels at unity,
// moving right turns the left channel down (and the other way round).
PanGains StereoBalanceGains(float pan) noexcept;

inline constexpr std::uint32_t kMaxTrackMeters = 256;

// A channel's send to a bus.
struct SendNode {
    std::int32_t busIndex = -1;  // index into RenderGraph::buses
    float gain = 1.0f;           // linear send level
    bool preFader = false;       // before the channel's fader and mute (pan still applies)
    float appliedGain = -1.0f;   // audio thread: ramp state, carried over by track id and bus index
    DelayLine delay{};           // compensation, sized by Prepare()
};

// An instrument's extra output routed somewhere other than the channel's
// main output: straight to a bus (or Master), skipping the channel's inserts
// and fader; the channel's mute still applies. Extra outputs not listed are
// mixed into the main output, so nothing goes silent.
struct ExtraOutputNode {
    std::uint32_t output = 0;     // index into the instrument's extra outputs
    std::int32_t busIndex = -1;   // index into RenderGraph::buses; -1 = Master
    bool silent = false;          // goes nowhere (a stem export of another stem)
    DelayLine delay{};            // compensation, sized by Prepare()
};

struct TrackNode {
    std::uint32_t id = 0;          // stable across graphs: carries state over on swap
    SourceKind source = SourceKind::TestTone;
    float toneHz = 220.0f;
    float toneLevel = 0.2f;        // linear amplitude
    bool stereo = false;           // Input: two channels (inputLeft, inputRight) or one (inputLeft)
    std::uint32_t inputLeft = 0;   // 0-based device input channel
    std::uint32_t inputRight = 1;
    bool monitor = false;          // Input: hear the live input through the track
    bool armed = false;            // Input: record while the transport records
    std::shared_ptr<const Clip> take;          // played when not armed (in memory)
    std::shared_ptr<TakeStream> takeStream;    // or streamed from disk (TakeStream.h)
    // The channel's other takes its scheduled regions play (ScheduledAudio::source
    // 1, 2, ...): in memory, or streamed. An entry may be null (not loaded).
    std::vector<std::shared_ptr<const Clip>> moreTakes;
    std::vector<std::shared_ptr<TakeStream>> moreStreams;
    // Prepare(): every take by source index, as plain pointers for the audio thread.
    std::vector<const Clip*> takeTable;
    std::vector<const TakeStream*> streamTable;
    std::shared_ptr<RecordStream> record;      // set while this track records
    float gain = 1.0f;             // linear fader gain
    float pan = 0.0f;              // -1 .. +1
    // The source already has its pan in it (a frozen channel's audio): no pan
    // law or balance, so it sounds as it did when it was frozen.
    bool panBaked = false;
    bool muted = false;
    // The Mixer insert chain, top to bottom (our effects and plugin slots);
    // released on the UI thread with the graph.
    std::vector<std::shared_ptr<InsertProcessor>> inserts;
    std::uint32_t tailLeft = 0; // audio thread: frames of chain tail still to run on silence
    bool lastMono = true;       // audio thread: the source was mono when it last sounded (pan law for its tail)
    // Optional: makes the channel's sound from its scheduled notes (and the
    // preview note), in place of the built-in voice and the source.
    std::shared_ptr<InstrumentProcessor> instrument;
    std::vector<ExtraOutputNode> extraOutputs; // the instrument's routed extra outputs
    bool mainSilent = false; // the main output (and unrouted extras) is silent, the routed extras still play (stem export)
    // Prepare(): for each of the instrument's first kMaxExtraOutputs extra
    // outputs, its entry in extraOutputs, or -1 (mixed into the main output).
    std::vector<std::int32_t> extraRoute;
    std::uint32_t meterSlot = 0xFFFFFFFFu;   // Engine::ReadTrackMeter slot (< kMaxTrackMeters), or none
    // Sequenced: the tone plays only these notes and the take only in these
    // regions. Null: the tone plays all the time and the take from frame 0.
    std::shared_ptr<const TrackSchedule> schedule;
    // Where the post-fader output goes: -1 = Master, else an index into buses.
    std::int32_t outputIndex = -1;
    std::vector<SendNode> sends;
    // Plugin delay compensation (Prepare): how late the chain is, and the
    // delay on the way to the output so it lines up with the other paths.
    std::uint32_t latency = 0;
    DelayLine outputDelay{};
    bool HasDelay() const noexcept {
        if (outputDelay.Length() > 0 || latency > 0) return true;
        for (const SendNode& s : sends) {
            if (s.delay.Length() > 0) return true;
        }
        return false;
    }
    std::uint32_t LongestDelay() const noexcept {
        std::uint32_t d = outputDelay.Length();
        for (const SendNode& s : sends) d = std::max(d, s.delay.Length());
        return d;
    }

    // Audio-thread state, carried over from the previous graph by id.
    double phase = 0.0;
    float appliedGain = -1.0f;     // gain actually applied last block (-1 = not yet)
    PanGains appliedPan{-1.0f, -1.0f};
    // Instrument state: how many times each key is held (so stop, loop wraps,
    // seeks and edits can release exactly what is sounding), and where the
    // transport is expected next (kNotPlaying when stopped).
    std::array<std::uint8_t, 128> held{};
    std::uint64_t instrumentNext = kNotPlaying;
    bool scheduleChanged = false; // set on a graph swap that changed the schedule
    static constexpr std::uint64_t kNotPlaying = ~std::uint64_t{0};
};

// A mixer bus: sums what is routed and sent to it, then fader, pan, mute and
// meter, then feeds Master or another bus that comes later in `buses`.
struct BusNode {
    std::uint32_t id = 0;
    float gain = 1.0f;
    float pan = 0.0f;              // balance
    bool muted = false;
    std::int32_t outputIndex = -1; // -1 = Master, else a LATER index into buses
    std::uint32_t meterSlot = 0xFFFFFFFFu;
    std::vector<std::shared_ptr<InsertProcessor>> inserts; // on the bus's sum, before its fader
    std::vector<float> left, right; // sized maxBlockFrames by Prepare()
    DelayLine outputDelay{};        // compensation on the way to its output (Prepare)
    std::uint32_t latency = 0;      // of its output, after its inserts (Prepare)
    // Audio-thread state, carried over by id.
    PanGains appliedPan{-1.0f, -1.0f};
};

struct RenderGraph {
    double sampleRate = 48000.0;
    float masterGain = 1.0f;             // linear, applied after the track mix (ramped)
    std::vector<std::shared_ptr<InsertProcessor>> masterInserts; // on the mix, before the master volume
    // Previews (the browser's sample preview): rendered every block, with no
    // notes, straight into the mix before Master's inserts.
    std::vector<std::shared_ptr<InstrumentProcessor>> auditions;
    std::uint32_t maxBlockFrames = 1024; // scratch size; longer device blocks are split
    // The block size the graph will run in (the device's), which a sandboxed
    // plugin's latency depends on. 0: maxBlockFrames.
    std::uint32_t blockFrames = 0;
    // Set by Prepare(): how late the whole mix is (every path lined up), at
    // the output of Master's inserts.
    std::uint32_t latencyFrames = 0;
    // Transport for a sequenced song (frames). Play starts at startFrame; with
    // loop on, playback wraps from loopEnd to loopStart; otherwise it stops at
    // endFrame and goes back to startFrame.
    bool sequenced = false;
    std::uint64_t startFrame = 0;
    std::uint64_t endFrame = ~std::uint64_t{0};
    bool loop = false;
    std::uint64_t loopStart = 0;
    std::uint64_t loopEnd = 0;
    // Automation: what each lane moves, and its points (song frames, the
    // target's own values: linear gain, pan -1..1, a parameter's value). The
    // engine sets the value at the playhead every block: straight between
    // points, the first value before them and the last after them.
    struct AutomationLane {
        enum class Kind : std::uint8_t { TrackGain, TrackPan, BusGain, BusPan, MasterGain, InsertParam, InstrumentParam };
        Kind kind = Kind::TrackGain;
        std::uint32_t index = 0;                  // the track's or bus's place in tracks/buses
        std::shared_ptr<InsertProcessor> insert;  // InsertParam
        std::shared_ptr<InstrumentProcessor> instrument; // InstrumentParam
        std::uint32_t param = 0;                  // InsertParam, InstrumentParam: the parameter's index
        std::vector<std::pair<std::uint64_t, float>> points; // sorted by frame
        // Before this frame the lane leaves its target alone (a plugin's
        // parameter keeps the plugin's own value until the first clip).
        std::uint64_t activeFrom = 0;
        // Audio thread: the parameter value last set (parameters are only set
        // when it changes, so a knob turned in a plugin's window stays put
        // until the automation moves again). NaN: none yet.
        float lastSent = std::numeric_limits<float>::quiet_NaN();
        float ValueAt(std::uint64_t frame) const noexcept;
    };
    std::vector<AutomationLane> automation;
    // The metronome: a click on every beat while a sequenced song plays (an
    // accented one on each bar's first beat), lined up with what's heard (after
    // the mix's latency). Live playback only: renders leave it off. The clicks
    // aren't in the loudness meter or the master volume.
    bool metronome = false;
    double framesPerBeat = 0.0;     // 60 / tempo * sample rate
    std::uint32_t beatsPerBar = 4;
    float metronomeLevel = 0.5f;    // linear
    std::vector<float> clickAccent; // the click sounds, built by Prepare()
    std::vector<float> clickBeat;
    std::vector<TrackNode> tracks;
    std::vector<BusNode> buses;          // mixing order: each bus before any bus it feeds
    std::vector<float> scratchLeft;      // sized maxBlockFrames by Prepare()
    std::vector<float> scratchRight;
    std::vector<NoteEvent> events;       // kMaxBlockEvents, sized by Prepare()
    std::vector<float> streamLeft;       // streamed take audio before fades; sized by Prepare()
    std::vector<float> streamRight;

    // The metronome's two clicks: short sine blips with a fast decay, a higher
    // one for the bar's first beat.
    void BuildClicks() {
        auto make = [this](std::vector<float>& out, double hz) {
            const auto n = static_cast<std::size_t>(0.03 * sampleRate);
            out.assign(n, 0.0f);
            for (std::size_t i = 0; i < n; ++i) {
                const double t = static_cast<double>(i) / sampleRate;
                const double attack = std::min(1.0, t / 0.0008); // no click from the click's own start
                out[i] = static_cast<float>(attack * std::exp(-t / 0.006) * std::sin(2.0 * 3.14159265358979323846 * hz * t));
            }
        };
        make(clickAccent, 1600.0);
        make(clickBeat, 1000.0);
    }

    // Call on the UI thread after filling tracks, before handing to the engine.
    void Prepare() {
        CompensateLatency();
        scratchLeft.assign(maxBlockFrames, 0.0f);
        scratchRight.assign(maxBlockFrames, 0.0f);
        events.assign(kMaxBlockEvents, NoteEvent{});
        streamLeft.assign(maxBlockFrames, 0.0f);
        streamRight.assign(maxBlockFrames, 0.0f);
        if (metronome) BuildClicks();
        for (TrackNode& t : tracks) {
            t.extraRoute.assign(kMaxExtraOutputs, -1);
            for (std::size_t i = 0; i < t.extraOutputs.size(); ++i) {
                if (t.extraOutputs[i].output < kMaxExtraOutputs) t.extraRoute[t.extraOutputs[i].output] = static_cast<std::int32_t>(i);
            }
            t.takeTable.assign(1, t.take.get());
            for (const auto& c : t.moreTakes) t.takeTable.push_back(c.get());
            t.streamTable.assign(1, t.takeStream.get());
            for (const auto& s : t.moreStreams) t.streamTable.push_back(s.get());
        }
        for (BusNode& b : buses) {
            b.left.assign(maxBlockFrames, 0.0f);
            b.right.assign(maxBlockFrames, 0.0f);
        }
    }

    // Plugin delay compensation: works out each path's latency and sizes the
    // delays that line them up where they meet (each bus's input, and Master).
    void CompensateLatency();
};

} // namespace rgsdaw::audio
