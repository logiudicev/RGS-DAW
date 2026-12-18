#include "MixGraph.h"

#include "SongSchedule.h"
#include "rgsdaw/dsp/Effect.h"
#include "rgsdaw/model/Edits.h"
#include "rgsdaw/model/FaderLaw.h"

#include <algorithm>
#include <cmath>
#include <optional>

namespace rgsdaw::app {

float DbToLinear(float db) { return std::pow(10.0f, db / 20.0f); }

std::unique_ptr<audio::RenderGraph> BuildMixGraph(const model::Project& doc, double sampleRate, std::uint32_t maxBlockFrames,
                                                  const MixProcessors& processors, InsertsBySlot* slotsOut) {
    auto graph = std::make_unique<audio::RenderGraph>();
    graph->sampleRate = sampleRate;
    graph->maxBlockFrames = maxBlockFrames;
    graph->masterGain = DbToLinear(doc.masterGainDb);
    auto chain = [&](model::InsertOwner owner, const std::vector<model::InsertSlot>& slots) {
        std::vector<std::shared_ptr<audio::InsertProcessor>> out;
        for (const model::InsertSlot& slot : slots) {
            if (processors.insert) {
                if (auto p = processors.insert(owner, slot)) {
                    if (slotsOut) (*slotsOut)[slot.id] = p;
                    out.push_back(std::move(p));
                }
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

namespace {

using Lane = audio::RenderGraph::AutomationLane;

// A 0..1 control position in the lane's units (straight for pan and linear
// parameters; curved for volume and log parameters, so those get extra points).
struct LaneMapping {
    enum class Kind : std::uint8_t { Fader, Pan, Linear, Log, Stepped } kind = Kind::Linear;
    float min = 0.0f, max = 1.0f;
    float Map(float n) const {
        n = std::clamp(n, 0.0f, 1.0f);
        switch (kind) {
        case Kind::Fader: return DbToLinear(model::FaderPositionToDb(n));
        case Kind::Pan: return model::PanPositionToPan(n);
        case Kind::Log: return min * std::pow(max / min, n);
        case Kind::Stepped: return std::round(min + n * (max - min));
        case Kind::Linear: break;
        }
        return min + n * (max - min);
    }
    bool Curved() const { return kind == Kind::Fader || kind == Kind::Log; }
};

struct MadeLane {
    Lane lane;
    LaneMapping map;
    // The target's own value (Mixer, knob): what plays before its first clip.
    // None for a plugin's parameter: the plugin keeps its own value until then.
    std::optional<float> rest;
};

std::optional<MadeLane> LaneFor(const audio::RenderGraph& g, const model::Project& project,
                                                     const model::Automation& a, const InsertsBySlot& slots) {
    Lane lane;
    LaneMapping map;
    std::optional<float> rest = 0.0f;
    auto trackIndex = [&](std::uint32_t id) -> std::optional<std::uint32_t> {
        for (std::size_t i = 0; i < g.tracks.size(); ++i) {
            if (g.tracks[i].id == id) return static_cast<std::uint32_t>(i);
        }
        return std::nullopt;
    };
    auto busIndex = [&](std::uint32_t id) -> std::optional<std::uint32_t> {
        for (std::size_t i = 0; i < g.buses.size(); ++i) {
            if (g.buses[i].id == id) return static_cast<std::uint32_t>(i);
        }
        return std::nullopt;
    };
    switch (a.target) {
    case model::AutomationTarget::ChannelVolume:
    case model::AutomationTarget::ChannelPan: {
        const auto at = trackIndex(a.id);
        if (!at) return std::nullopt;
        const bool pan = a.target == model::AutomationTarget::ChannelPan;
        if (pan && g.tracks[*at].panBaked) return std::nullopt;
        lane.kind = pan ? Lane::Kind::TrackPan : Lane::Kind::TrackGain;
        lane.index = *at;
        rest = pan ? g.tracks[*at].pan : g.tracks[*at].gain;
        map.kind = pan ? LaneMapping::Kind::Pan : LaneMapping::Kind::Fader;
        break;
    }
    case model::AutomationTarget::BusVolume:
    case model::AutomationTarget::BusPan: {
        const auto at = busIndex(a.id);
        if (!at) return std::nullopt;
        const bool pan = a.target == model::AutomationTarget::BusPan;
        lane.kind = pan ? Lane::Kind::BusPan : Lane::Kind::BusGain;
        lane.index = *at;
        rest = pan ? g.buses[*at].pan : g.buses[*at].gain;
        map.kind = pan ? LaneMapping::Kind::Pan : LaneMapping::Kind::Fader;
        break;
    }
    case model::AutomationTarget::MasterVolume:
        lane.kind = Lane::Kind::MasterGain;
        rest = g.masterGain;
        map.kind = LaneMapping::Kind::Fader;
        break;
    case model::AutomationTarget::EffectParam: {
        const auto it = slots.find(a.id);
        if (it == slots.end() || !it->second) return std::nullopt;
        const auto* fx = dynamic_cast<const dsp::Effect*>(it->second.get());
        if (fx == nullptr) {
            // A plugin: its parameter by id, values already 0..1.
            const int index = it->second->AutomatedParamIndex(a.param);
            if (index < 0) return std::nullopt;
            lane.kind = Lane::Kind::InsertParam;
            lane.insert = it->second;
            lane.param = static_cast<std::uint32_t>(index);
            map.kind = LaneMapping::Kind::Linear;
            rest = std::nullopt;
            break;
        }
        const auto params = fx->Params();
        std::optional<std::size_t> found;
        for (std::size_t i = 0; i < params.size(); ++i) {
            if (a.param == params[i].id) found = i;
        }
        if (!found) return std::nullopt;
        const dsp::ParamInfo& p = params[*found];
        if (p.max <= p.min) return std::nullopt;
        lane.kind = Lane::Kind::InsertParam;
        lane.insert = it->second;
        lane.param = static_cast<std::uint32_t>(*found);
        rest = fx->GetParam(*found);
        map.min = p.min;
        map.max = p.max;
        if (p.unit == dsp::ParamUnit::Choice || p.unit == dsp::ParamUnit::Toggle) map.kind = LaneMapping::Kind::Stepped;
        else if (p.logScale && p.min > 0.0f) map.kind = LaneMapping::Kind::Log;
        else map.kind = LaneMapping::Kind::Linear;
        break;
    }
    case model::AutomationTarget::InstrumentParam: {
        const auto at = trackIndex(a.id);
        if (!at || !g.tracks[*at].instrument) return std::nullopt;
        const int index = g.tracks[*at].instrument->AutomatedParamIndex(a.param);
        if (index < 0) return std::nullopt;
        lane.kind = Lane::Kind::InstrumentParam;
        lane.instrument = g.tracks[*at].instrument;
        lane.param = static_cast<std::uint32_t>(index);
        map.kind = LaneMapping::Kind::Linear;
        rest = std::nullopt;
        break;
    }
    }
    (void)project;
    return MadeLane{std::move(lane), map, rest};
}

bool SameTarget(const Lane& a, const Lane& b) {
    return a.kind == b.kind && a.index == b.index && a.insert == b.insert && a.param == b.param;
}

} // namespace

void AddAutomationLanes(audio::RenderGraph& graph, const model::Project& project, const InsertsBySlot& slots) {
    const double fs = graph.sampleRate;
    std::vector<std::pair<double, const model::Clip*>> clips; // by start, so a later clip wins where two overlap
    for (const model::Clip& c : project.clips) {
        if (c.kind != model::ClipKind::Automation || !c.automation || c.automation->points.empty()) continue;
        if (!project.ClipAudible(c) || c.lengthBeats <= 0.0) continue;
        clips.emplace_back(c.startBeat, &c);
    }
    std::stable_sort(clips.begin(), clips.end(), [](const auto& x, const auto& y) { return x.first < y.first; });
    for (const auto& [start, clip] : clips) {
        const model::Automation& a = *clip->automation;
        auto made = LaneFor(graph, project, a, slots);
        if (!made) continue;
        auto& [lane, map, rest] = *made;
        // The clip's own span of the curve (clip beats offset..offset+length).
        const double from = clip->offsetBeats, to = clip->offsetBeats + clip->lengthBeats;
        std::vector<std::pair<double, float>> curve; // (clip beat, 0..1)
        curve.emplace_back(from, model::AutomationValueAt(a, from));
        for (const model::AutomationPoint& p : a.points) {
            if (p.beat > from && p.beat < to) curve.emplace_back(p.beat, p.value);
        }
        curve.emplace_back(to, model::AutomationValueAt(a, to));
        std::vector<std::pair<std::uint64_t, float>> points;
        auto songFrame = [&](double clipBeat) { return BeatToFrame(project, clip->startBeat + (clipBeat - from), fs); };
        for (std::size_t i = 0; i < curve.size(); ++i) {
            const std::uint64_t f = songFrame(curve[i].first);
            if (i > 0 && map.Curved() && curve[i].second != curve[i - 1].second) {
                // Points every ~5 ms along a curved stretch (at most 256).
                const std::uint64_t f0 = points.back().first;
                const std::uint64_t span = f > f0 ? f - f0 : 0;
                const auto steps = static_cast<std::size_t>(std::clamp<std::uint64_t>(span / static_cast<std::uint64_t>(std::max(1.0, fs * 0.005)), 1, 256));
                for (std::size_t k = 1; k < steps; ++k) {
                    const double t = static_cast<double>(k) / static_cast<double>(steps);
                    const double beat = curve[i - 1].first + t * (curve[i].first - curve[i - 1].first);
                    const float n = curve[i - 1].second + static_cast<float>(t) * (curve[i].second - curve[i - 1].second);
                    points.emplace_back(songFrame(beat), map.Map(n));
                }
            }
            points.emplace_back(f, map.Map(curve[i].second));
        }
        // One lane per target. Before its first clip the target's own value
        // plays; between clips the last value holds, then steps (equal frames
        // make a step); a later clip replaces what it covers.
        auto existing = std::find_if(graph.automation.begin(), graph.automation.end(), [&](const Lane& l) { return SameTarget(l, lane); });
        const std::uint64_t lo = points.front().first, hi = points.back().first;
        if (existing == graph.automation.end()) {
            if (rest) lane.points.emplace_back(lo, *rest);
            else lane.activeFrom = lo; // leave the plugin's own value alone until the clip starts
            lane.points.insert(lane.points.end(), points.begin(), points.end());
            graph.automation.push_back(std::move(lane));
            continue;
        }
        existing->activeFrom = std::min(existing->activeFrom, lo);
        auto& lp = existing->points;
        const float before = existing->ValueAt(lo);
        const bool more = !lp.empty() && lp.back().first > hi;
        const float after = more ? existing->ValueAt(hi) : 0.0f;
        std::erase_if(lp, [&](const auto& pt) { return pt.first >= lo && pt.first <= hi; });
        std::vector<std::pair<std::uint64_t, float>> add;
        add.emplace_back(lo, before);
        add.insert(add.end(), points.begin(), points.end());
        if (more) add.emplace_back(hi, after); // the earlier clip carries on after this one
        const auto at = std::upper_bound(lp.begin(), lp.end(), lo, [](std::uint64_t f, const auto& pt) { return f < pt.first; });
        lp.insert(at, add.begin(), add.end());
    }
}

} // namespace rgsdaw::app
