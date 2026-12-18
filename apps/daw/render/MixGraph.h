#pragma once
// The mixer as an audio graph: channels with their inserts, instruments,
// faders, pans, routing and sends; buses feeders first; Master's inserts and
// fader. Live playback and stem export both build their graphs here, so an
// export routes exactly as the session sounds. Each caller adds what's its
// own (live: inputs, recording, streamed takes, previews; export: takes in
// memory, one section's notes).

#include "rgsdaw/audio/RenderGraph.h"
#include "rgsdaw/model/Project.h"

#include <cstdint>
#include <functional>
#include <map>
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
// `slots`, if given, gets the processor each insert slot got (by slot id).
using InsertsBySlot = std::map<std::uint32_t, std::shared_ptr<audio::InsertProcessor>>;
std::unique_ptr<audio::RenderGraph> BuildMixGraph(const model::Project& project, double sampleRate, std::uint32_t maxBlockFrames,
                                                  const MixProcessors& processors, InsertsBySlot* slots = nullptr);

// The song's automation clips as the graph's lanes, for the channels, buses
// and slots still in it (call it after removing any). Song playback and
// renders only: a looped pattern has no automation, as in FL Studio. Each
// clip moves its target over its own span; after a clip ends the value holds.
// A frozen channel's pan is in its audio, so its pan clips are left out.
void AddAutomationLanes(audio::RenderGraph& graph, const model::Project& project, const InsertsBySlot& slots);

float DbToLinear(float db);

} // namespace rgsdaw::app
