#include "Print.h"

#include "SongSchedule.h"

#include "rgsdaw/audio/Engine.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <optional>

namespace rgsdaw::app {

namespace {
constexpr std::uint32_t kBlock = kStemExportBlockFrames;
constexpr double kSettleSeconds = 0.2;   // the tail must stay below the silence level this long
constexpr double kEndFadeSeconds = 0.005;
constexpr double kLeadInSeconds = 0.05; // freezing: silence before the first event
} // namespace

PrintResult PrintTrack(const model::Project& project, std::uint32_t trackId, const PrintSettings& settings,
                       const StemExportSources& sources, const std::function<bool(double)>& progress) {
    PrintResult result;
    // However this ends, plugins switched by section get their settings back.
    struct After {
        const std::function<void()>& call;
        ~After() {
            if (call) call();
        }
    } after{sources.afterExport};
    const model::Track* track = project.FindTrack(trackId);
    if (track == nullptr) {
        result.error = "That channel is gone";
        return result;
    }
    const double fs = settings.sampleRate;
    const SongSchedule whole = BuildSchedule(project, fs, PlayMode::Song, 0);
    const auto scheduled = whole.tracks.find(trackId);
    // What to render: the channel's audio clips, or (freezing) everything it plays.
    double first = std::numeric_limits<double>::max(), last = 0.0;
    if (settings.wholeChannel) {
        if (!track->outputRoutes.empty()) {
            result.error = track->name + " sends plugin outputs to their own inserts; freezing would lose them";
            return result;
        }
        if (scheduled != whole.tracks.end() && scheduled->second) {
            std::uint64_t a = std::numeric_limits<std::uint64_t>::max(), b = 0;
            for (const audio::ScheduledNote& n : scheduled->second->notes) {
                a = std::min(a, n.start);
                b = std::max(b, n.end);
            }
            for (const audio::ScheduledAudio& r : scheduled->second->audio) {
                a = std::min(a, r.start);
                b = std::max(b, r.end);
            }
            if (b > a) {
                // A moment of silence first: playback fades a clip in over its
                // first few milliseconds, and that should land on silence, not
                // on the first note's attack.
                const auto lead = static_cast<std::uint64_t>(kLeadInSeconds * fs);
                first = FrameToBeat(project, a > lead ? a - lead : 0, fs);
                last = FrameToBeat(project, b, fs);
            }
        }
        if (last <= 0.0 || first >= last) {
            result.error = "Nothing plays on " + track->name + " in the song";
            return result;
        }
    } else {
        for (const model::Clip& c : project.clips) {
            if (c.kind != model::ClipKind::Audio || c.trackId != trackId || c.muted) continue;
            first = std::min(first, c.startBeat);
            last = std::max(last, c.startBeat + c.lengthBeats);
        }
        if (last <= 0.0 || first >= last) {
            result.error = track->name + " has no audio clips to print";
            return result;
        }
    }
    const float silence = static_cast<float>(std::pow(10.0, settings.silenceDb / 20.0));
    const std::uint64_t startF = BeatToFrame(project, first, fs);
    const std::uint64_t endF = BeatToFrame(project, last, fs);
    const auto bodyFrames = static_cast<std::size_t>(endF - startF);
    const auto maxTail = static_cast<std::size_t>(settings.maxTailSeconds * fs);
    const auto settle = static_cast<std::size_t>(kSettleSeconds * fs);

    MixProcessors procs = sources.processors ? sources.processors() : MixProcessors{};
    // Which processor each of the channel's insert slots got (to time snapshot switches).
    auto made = std::make_shared<std::map<std::uint32_t, std::shared_ptr<audio::InsertProcessor>>>();
    if (procs.insert) {
        auto inner = procs.insert;
        procs.insert = [inner, made, trackId](model::InsertOwner owner, const model::InsertSlot& slot) {
            auto p = inner(owner, slot);
            if (p && owner == model::InsertOwner::ForTrack(trackId)) (*made)[slot.id] = p;
            return p;
        };
    }
    InsertsBySlot slots;
    auto graph = BuildMixGraph(project, fs, 2048, procs, &slots);
    std::erase_if(graph->tracks, [&](const audio::TrackNode& n) { return n.id != trackId; });
    if (graph->tracks.empty()) {
        result.error = track->name + " can't be rendered";
        return result;
    }
    // Just the chain: no fader, pan, sends, buses or Master.
    audio::TrackNode& node = graph->tracks.front();
    node.gain = 1.0f;
    node.pan = settings.bakePan ? track->pan : 0.0f;
    node.muted = false; // a muted DI still prints (printing it is the point)
    node.sends.clear();
    node.outputIndex = -1;
    node.monitor = false;
    node.armed = false;
    node.mainSilent = false;
    for (audio::ExtraOutputNode& x : node.extraOutputs) x.silent = true;
    graph->buses.clear();
    graph->masterInserts.clear();
    graph->masterGain = 1.0f;
    // The channel's effect and instrument automation plays into the print; its fader doesn't
    // (pre-fader), and its pan only when the pan is baked in.
    AddAutomationLanes(*graph, project, slots);
    std::erase_if(graph->automation, [&](const audio::RenderGraph::AutomationLane& l) {
        using K = audio::RenderGraph::AutomationLane::Kind;
        return l.kind != K::InsertParam && l.kind != K::InstrumentParam && !(l.kind == K::TrackPan && settings.bakePan);
    });
    if (sources.take) {
        const std::vector<std::string> takes = project.TakesOf(trackId);
        for (std::size_t i = 0; i < takes.size(); ++i) {
            auto clip = sources.take(takes[i]);
            if (i == 0) node.take = std::move(clip);
            else node.moreTakes.push_back(std::move(clip));
        }
    }
    if (scheduled != whole.tracks.end() && scheduled->second) {
        node.schedule = std::make_shared<audio::TrackSchedule>(CutSchedule(*scheduled->second, startF, endF));
    } else {
        node.schedule = std::make_shared<audio::TrackSchedule>();
    }
    graph->sequenced = true;
    graph->startFrame = startF;
    // The transport keeps going through the tail, so the last note's release
    // plays out (the schedule has nothing after endF anyway).
    graph->endFrame = endF + maxTail + settle; // (quiet is at most maxTail)
    graph->loop = false;
    graph->blockFrames = kBlock;
    graph->Prepare();
    std::size_t skip = graph->latencyFrames;
    const std::size_t quiet = QuietFrames(*graph, settle, maxTail);

    audio::Engine engine;
    engine.SetGraph(std::move(graph));
    std::vector<float> l(kBlock), r(kBlock);
    const auto preRoll = static_cast<std::size_t>(settings.preRollSeconds * fs);
    for (std::size_t pre = 0; pre < preRoll; pre += kBlock) {
        if (sources.beforeBlock) sources.beforeBlock();
        engine.Process(l.data(), r.data(), kBlock);
    }
    engine.Play(startF);
    // Per-section plugin snapshots: each plugin switches when its own input
    // crosses a section line. An instrument switches at the line; an effect
    // when the sound feeding it gets there, after the latency before it.
    auto sectionAt = [&](std::uint64_t frame) -> const model::SongSection* {
        const model::SongSection* found = nullptr;
        for (const model::SongSection& sec : project.sections) {
            if (frame >= BeatToFrame(project, sec.startBeat, fs) && frame < BeatToFrame(project, sec.endBeat, fs) &&
                (found == nullptr || sec.startBeat > found->startBeat)) {
                found = &sec;
            }
        }
        return found;
    };
    struct SwitchingSlot {
        model::SectionSnapshot slot;
        std::uint64_t upstream = 0; // frames of latency before it
        std::optional<const model::SongSection*> shown;
    };
    std::vector<SwitchingSlot> switching;
    if (sources.beforeSectionSlot) {
        std::uint64_t upstream = 0;
        if (track->instrument && node.instrument) {
            switching.push_back({model::SectionSnapshot{true, trackId}, 0, std::nullopt});
            upstream += node.instrument->LatencyAt(kBlock);
        }
        for (const model::InsertSlot& slot : track->inserts) {
            const auto it = made->find(slot.id);
            if (it == made->end()) continue; // not running: nothing to switch, no latency
            if (slot.IsPlugin()) switching.push_back({model::SectionSnapshot{false, slot.id}, upstream, std::nullopt});
            upstream += it->second->LatencyAt(kBlock);
        }
    }
    std::uint64_t transport = startF;
    std::size_t lastLoud = 0;
    result.left.reserve(bodyFrames + settle);
    result.right.reserve(bodyFrames + settle);
    for (;;) {
        const std::size_t at = result.left.size();
        if (at >= bodyFrames) {
            if (at - bodyFrames >= maxTail) break;
            if (at >= std::max(lastLoud, bodyFrames) + quiet) break;
        }
        for (SwitchingSlot& sw : switching) {
            // Blocks can't be split (a bridged plugin needs every block the same
            // size), so a switch goes at the block nearest the line: within
            // half a block of it.
            const std::uint64_t heard = transport + kBlock / 2;
            const model::SongSection* now = sectionAt(heard >= sw.upstream ? heard - sw.upstream : 0);
            if (!sw.shown || *sw.shown != now) {
                if (sources.beforeBlock) sources.beforeBlock(); // the plugins are idle before their settings change
                sources.beforeSectionSlot(now, sw.slot);
                sw.shown = now;
            }
        }
        if (sources.beforeBlock) sources.beforeBlock();
        engine.Process(l.data(), r.data(), kBlock);
        transport += kBlock;
        const auto from = static_cast<std::uint32_t>(std::min<std::size_t>(skip, kBlock));
        skip -= from;
        for (std::uint32_t i = from; i < kBlock; ++i) {
            if (std::fabs(l[i]) > silence || std::fabs(r[i]) > silence) lastLoud = at + (i - from) + 1;
        }
        result.left.insert(result.left.end(), l.begin() + from, l.end());
        result.right.insert(result.right.end(), r.begin() + from, r.end());
        if (progress && !progress(std::min(1.0, static_cast<double>(result.left.size()) / static_cast<double>(bodyFrames + settle)))) {
            result.cancelled = true;
            result.error = "Cancelled";
            result.left.clear();
            result.right.clear();
            return result;
        }
    }
    engine.Stop();
    engine.CollectGarbage();
    // The body, then the tail up to where it died away; a short fade at the end.
    const std::size_t length = std::max(bodyFrames, std::min(result.left.size(), lastLoud));
    result.left.resize(length, 0.0f);
    result.right.resize(length, 0.0f);
    const auto fade = std::min(length, static_cast<std::size_t>(kEndFadeSeconds * fs));
    for (std::size_t i = 0; i < fade; ++i) {
        const float g = static_cast<float>(i) / static_cast<float>(fade);
        result.left[length - 1 - i] *= g;
        result.right[length - 1 - i] *= g;
    }
    if (lastLoud == 0) {
        result.error = track->name + " is silent through its effects";
        return result;
    }
    result.ok = true;
    result.startBeat = first;
    result.partBeats = last - first;
    // The clip plays the tail too (an amp's room, a delay), as the live chain would.
    result.lengthBeats = std::max(result.partBeats, FrameToBeat(project, startF + length, fs) - first);
    return result;
}

} // namespace rgsdaw::app
