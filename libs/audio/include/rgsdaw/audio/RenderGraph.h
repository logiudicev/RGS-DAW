#pragma once
// An immutable snapshot of what the audio thread should play.
//
// The UI thread builds a RenderGraph (allocating whatever it needs), hands it
// to the engine, and never touches it again. The audio thread swaps it in on
// the next block and hands the old one back to be freed on the UI thread.
// Nothing here is allocated or freed on the audio thread.

#include "rgsdaw/core/AudioRingBuffer.h"
#include "rgsdaw/core/Realtime.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <vector>

namespace rgsdaw::audio {

inline constexpr std::uint32_t kMaxInputChannels = 8;

// An insert effect in a track's chain, e.g. a sandboxed plugin slot.
// Process runs on the audio thread and must never block.
class InsertProcessor {
public:
    virtual ~InsertProcessor() = default;
    virtual void Process(float* left, float* right, std::uint32_t frames) noexcept RGSDAW_NONBLOCKING = 0;
};

// A recorded take loaded in memory for playback. Mono takes have no right channel.
struct Clip {
    std::vector<float> left;
    std::vector<float> right; // empty for mono
    bool IsMono() const noexcept { return right.empty(); }
    std::size_t Frames() const noexcept { return left.size(); }
};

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
    std::shared_ptr<const Clip> take;          // played when not armed
    std::shared_ptr<RecordStream> record;      // set while this track records
    float gain = 1.0f;             // linear fader gain
    float pan = 0.0f;              // -1 .. +1
    bool muted = false;
    std::shared_ptr<InsertProcessor> insert; // optional; released on the UI thread with the graph
    std::uint32_t meterSlot = 0xFFFFFFFFu;   // Engine::ReadTrackMeter slot (< kMaxTrackMeters), or none

    // Audio-thread state, carried over from the previous graph by id.
    double phase = 0.0;
    float appliedGain = -1.0f;     // gain actually applied last block (-1 = not yet)
    PanGains appliedPan{-1.0f, -1.0f};
};

struct RenderGraph {
    double sampleRate = 48000.0;
    float masterGain = 1.0f;             // linear, applied after the track mix (ramped)
    std::uint32_t maxBlockFrames = 1024; // scratch size; longer device blocks are split
    std::vector<TrackNode> tracks;
    std::vector<float> scratchLeft;      // sized maxBlockFrames by Prepare()
    std::vector<float> scratchRight;

    // Call on the UI thread after filling tracks, before handing to the engine.
    void Prepare() {
        scratchLeft.assign(maxBlockFrames, 0.0f);
        scratchRight.assign(maxBlockFrames, 0.0f);
    }
};

} // namespace rgsdaw::audio
