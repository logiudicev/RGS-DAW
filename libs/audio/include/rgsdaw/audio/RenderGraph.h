#pragma once
// An immutable snapshot of what the audio thread should play.
//
// The UI thread builds a RenderGraph (allocating whatever it needs), hands it
// to the engine, and never touches it again. The audio thread swaps it in on
// the next block and hands the old one back to be freed on the UI thread.
// Nothing here is allocated or freed on the audio thread.

#include "rgsdaw/core/Realtime.h"

#include <cstdint>
#include <memory>
#include <vector>

namespace rgsdaw::audio {

// An insert effect in a track's chain, e.g. a sandboxed plugin slot.
// Process runs on the audio thread and must never block.
class InsertProcessor {
public:
    virtual ~InsertProcessor() = default;
    virtual void Process(float* left, float* right, std::uint32_t frames) noexcept RGSDAW_NONBLOCKING = 0;
};

struct TrackNode {
    std::uint32_t id = 0;          // stable across graphs: carries state over on swap
    float toneHz = 220.0f;         // M1 source: a sine test tone
    float toneLevel = 0.2f;        // linear amplitude
    float gain = 1.0f;             // linear fader gain
    bool muted = false;
    std::shared_ptr<InsertProcessor> insert; // optional; released on the UI thread with the graph

    // Audio-thread state, carried over from the previous graph by id.
    double phase = 0.0;
    float appliedGain = -1.0f;     // gain actually applied last block (-1 = not yet)
};

struct RenderGraph {
    double sampleRate = 48000.0;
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
