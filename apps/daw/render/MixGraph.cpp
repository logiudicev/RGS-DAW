#include "MixGraph.h"

#include <cmath>

namespace rgsdaw::app {

float DbToLinear(float db) { return std::pow(10.0f, db / 20.0f); }

std::unique_ptr<audio::RenderGraph> BuildMixGraph(const model::Project& doc, double sampleRate, std::uint32_t maxBlockFrames,
                                                  const MixProcessors& processors) {
    auto graph = std::make_unique<audio::RenderGraph>();
    graph->sampleRate = sampleRate;
    graph->maxBlockFrames = maxBlockFrames;
    graph->masterGain = DbToLinear(doc.masterGainDb);
    auto chain = [&](model::InsertOwner owner, const std::vector<model::InsertSlot>& slots) {
        std::vector<std::shared_ptr<audio::InsertProcessor>> out;
        for (const model::InsertSlot& slot : slots) {
            if (processors.insert) {
                if (auto p = processors.insert(owner, slot)) out.push_back(std::move(p));
            }
        }
        return out;
    };
    // Buses, feeders first; meter slots after the channels, in Mixer order.
    const std::vector<std::uint32_t> order = doc.BusOrder();
    auto indexOf = [&](std::uint32_t busId) -> std::int32_t {
        for (std::size_t i = 0; i < order.size(); ++i) {
            if (order[i] == busId) return static_cast<std::int32_t>(i);
        }
        return -1;
    };
    for (const model::Track& track : doc.tracks) {
        audio::TrackNode node;
        node.id = track.id;
        node.source = track.source == model::TrackSource::Input ? audio::SourceKind::Input : audio::SourceKind::TestTone;
        node.toneHz = track.toneHz;
        node.toneLevel = 0.2f;
        node.stereo = track.stereo;
        node.inputLeft = track.stereo ? 0 : track.inputChannel; // stereo = inputs 1+2
        node.inputRight = 1;
        node.gain = DbToLinear(track.gainDb);
        node.pan = track.pan;
        node.muted = track.muted;
        if (track.frozen) {
            // Frozen: its audio, with the effects and pan in it; only the fader,
            // mute and sends stay live.
            node.source = audio::SourceKind::Input;
            node.panBaked = true;
        } else {
            node.inserts = chain(model::InsertOwner::ForTrack(track.id), track.inserts);
            if (processors.instrument) node.instrument = processors.instrument(track);
        }
        node.meterSlot = static_cast<std::uint32_t>(graph->tracks.size()); // = row index
        node.outputIndex = track.outputBus == model::kMasterBus ? -1 : indexOf(track.outputBus);
        for (const model::Send& send : track.sends) {
            const std::int32_t at = indexOf(send.busId);
            if (at >= 0) node.sends.push_back({at, DbToLinear(send.levelDb), send.preFader, -1.0f, {}});
        }
        // A multi-output instrument's routed outputs: each straight to its bus
        // (or Master). Unrouted ones play through the main output.
        if (node.instrument) {
            for (const model::OutputRoute& route : track.outputRoutes) {
                if (route.output >= audio::kMaxExtraOutputs) continue;
                const std::int32_t at = route.bus == model::kMasterBus ? -1 : indexOf(route.bus);
                if (route.bus != model::kMasterBus && at < 0) continue; // a bus that's gone: back to the main output
                audio::ExtraOutputNode x;
                x.output = route.output;
                x.busIndex = at;
                node.extraOutputs.push_back(std::move(x));
            }
        }
        graph->tracks.push_back(std::move(node));
    }
    for (std::uint32_t busId : order) {
        const model::MixerBus* b = doc.FindBus(busId);
        audio::BusNode bus;
        bus.id = busId;
        bus.gain = DbToLinear(b->gainDb);
        bus.pan = b->pan;
        bus.muted = b->muted;
        bus.outputIndex = b->outputBus == model::kMasterBus ? -1 : indexOf(b->outputBus);
        bus.inserts = chain(model::InsertOwner::ForBus(busId), b->inserts);
        for (std::size_t i = 0; i < doc.buses.size(); ++i) {
            if (doc.buses[i].id == busId) bus.meterSlot = static_cast<std::uint32_t>(doc.tracks.size() + i);
        }
        if (bus.meterSlot >= audio::kMaxTrackMeters) bus.meterSlot = 0xFFFFFFFFu;
        graph->buses.push_back(std::move(bus));
    }
    graph->masterInserts = chain(model::InsertOwner::Master(), doc.masterInserts);
    return graph;
}

} // namespace rgsdaw::app
