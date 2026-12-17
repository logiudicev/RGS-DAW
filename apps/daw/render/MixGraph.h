#pragma once
// The mixer as an audio graph: channels with their inserts, instruments,
// faders, pans, routing and sends; buses feeders first; Master's inserts and
// fader. Live playback and stem export both build their graphs here, so an
// export routes exactly as the session sounds. Each caller adds what's its
// own (live: inputs, recording, streamed takes, previews; export: takes in
// memory, one section's notes).

#include "rgsdaw/audio/RenderGraph.h"
#include "rgsdaw/model/Project.h"

#include <functional>
#include <memory>

namespace rgsdaw::app {

struct MixProcessors {
    // The processor for an insert slot, or null to leave the slot out
    // (a bypassed plugin, a plugin not running, a limiter on an export).
    std::function<std::shared_ptr<audio::InsertProcessor>(model::InsertOwner, const model::InsertSlot&)> insert;
    // The channel's instrument (sampler or plugin), or null for the built-in voice.
    std::function<std::shared_ptr<audio::InstrumentProcessor>(const model::Track&)> instrument;
};

// No schedule, takes or inputs yet: the caller adds those, then Prepare()s.
std::unique_ptr<audio::RenderGraph> BuildMixGraph(const model::Project& project, double sampleRate, std::uint32_t maxBlockFrames,
                                                  const MixProcessors& processors);

float DbToLinear(float db);

} // namespace rgsdaw::app
