// Freezing a channel: the model (edits, file, takes), the schedule and the
// mixer graph for a frozen channel, the freeze render, and the end-to-end
// check that a frozen channel sounds the same as it did live.

#include "Print.h"
#include "SongSchedule.h"

#include "rgsdaw/audio/Engine.h"
#include "rgsdaw/dsp/Effect.h"
#include "rgsdaw/model/Edits.h"
#include "rgsdaw/model/ProjectFile.h"

#include <doctest/doctest.h>

#include <atomic>
#include <cmath>
#include <cstdlib>
#include <map>
#include <memory>

using namespace rgsdaw;
using namespace rgsdaw::app;

namespace {

constexpr double kRate = 48000.0;

double Sq(float x) { return static_cast<double>(x) * static_cast<double>(x); }

// Halves the sound: an "amp" whose effect is easy to check.
class Half final : public audio::InsertProcessor {
public:
    void Process(float* left, float* right, std::uint32_t frames) noexcept override {
        for (std::uint32_t i = 0; i < frames; ++i) {
            left[i] *= 0.5f;
            right[i] *= 0.5f;
        }
    }
};

// A sandboxed plugin: exactly one export block late.
class OneBlockLate final : public audio::InsertProcessor {
public:
    void Process(float* left, float* right, std::uint32_t frames) noexcept override {
        for (std::uint32_t i = 0; i < frames; ++i) {
            std::swap(left[i], ringL_[pos_]);
            std::swap(right[i], ringR_[pos_]);
            pos_ = (pos_ + 1) % ringL_.size();
        }
    }
    std::uint32_t LatencyAt(std::uint32_t) const noexcept override { return kStemExportBlockFrames; }

private:
    std::vector<float> ringL_ = std::vector<float>(kStemExportBlockFrames, 0.0f);
    std::vector<float> ringR_ = std::vector<float>(kStemExportBlockFrames, 0.0f);
    std::size_t pos_ = 0;
};

MixProcessors Processors() {
    MixProcessors m;
    m.insert = [](model::InsertOwner, const model::InsertSlot& slot) -> std::shared_ptr<audio::InsertProcessor> {
        if (slot.effect == "half") return std::make_shared<Half>();
        if (slot.effect == "late") return std::make_shared<OneBlockLate>();
        auto fx = dsp::CreateEffect(slot.effect);
        if (!fx) return nullptr;
        const auto params = fx->Params();
        for (std::size_t i = 0; i < params.size(); ++i) fx->SetParam(i, slot.Param(params[i].id, params[i].def));
        fx->Prepare(kRate, 2048);
        return std::shared_ptr<audio::InsertProcessor>(std::move(fx));
    };
    return m;
}

model::InsertSlot Effect(std::uint32_t id, const char* type) {
    model::InsertSlot slot;
    slot.id = id;
    slot.effect = type;
    return slot;
}

// A lead (the built-in voice) playing a pattern twice, from beat 4 to 12,
// through a half-gain "amp", a late plugin and a delay; fader -6 dB, panned
// right. A bass channel plays alongside, unfrozen.
model::Project Song() {
    model::Project p;
    p.tempo = 120.0;
    model::Track lead;
    lead.id = 1;
    lead.name = "Lead";
    lead.toneHz = 440.0f;
    lead.gainDb = -6.0f;
    lead.pan = 0.5f;
    model::InsertSlot delay = Effect(7, "delay");
    lead.inserts = {Effect(5, "half"), Effect(6, "late"), delay};
    model::Track bass;
    bass.id = 2;
    bass.name = "Bass";
    bass.toneHz = 110.0f;
    p.tracks = {lead, bass};
    p.nextTrackId = 3;
    p.nextInsertId = 10;
    model::Pattern pat{1, "Riff", 0, 16, std::nullopt, {}};
    model::PatternChannel& l = pat.Ensure(1);
    l.steps.assign(16, false);
    l.steps[0] = l.steps[6] = l.steps[10] = true;
    pat.Ensure(2).steps.assign(16, false);
    pat.Ensure(2).steps[4] = true;
    p.patterns = {pat};
    p.nextPatternId = 2;
    for (std::uint32_t i = 0; i < 2; ++i) {
        model::Clip c;
        c.id = i + 1;
        c.startBeat = 4.0 + 4.0 * i;
        c.lengthBeats = 4.0;
        c.patternId = 1;
        p.clips.push_back(c);
    }
    p.nextClipId = 3;
    p.markers.endBeat = 20.0;
    return p;
}

// The whole song through the engine, offline, as playback would sound, with
// the mix's delay compensation taken off the front (as export does): a
// song with plugin latency comes out that much late as a whole.
std::pair<std::vector<float>, std::vector<float>> RenderSong(const model::Project& p,
                                                              const std::map<std::string, std::shared_ptr<const audio::Clip>>& files,
                                                              double seconds) {
    auto graph = BuildMixGraph(p, kRate, 2048, Processors());
    const SongSchedule s = BuildSchedule(p, kRate, PlayMode::Song, 0);
    for (audio::TrackNode& node : graph->tracks) {
        const auto takes = p.TakesOf(node.id);
        for (std::size_t i = 0; i < takes.size(); ++i) {
            auto it = files.find(takes[i]);
            auto clip = it == files.end() ? nullptr : it->second;
            if (i == 0) node.take = clip;
            else node.moreTakes.push_back(clip);
        }
        node.schedule = s.tracks.at(node.id);
    }
    graph->sequenced = true;
    graph->startFrame = 0;
    graph->endFrame = static_cast<std::uint64_t>(seconds * kRate);
    graph->loop = false;
    graph->blockFrames = kStemExportBlockFrames;
    graph->Prepare();
    const std::size_t skip = graph->latencyFrames;
    audio::Engine engine;
    engine.SetGraph(std::move(graph));
    engine.Play(0);
    std::vector<float> L, R, l(kStemExportBlockFrames), r(kStemExportBlockFrames);
    const auto want = static_cast<std::size_t>(seconds * kRate);
    while (L.size() < want + skip) {
        engine.Process(l.data(), r.data(), kStemExportBlockFrames);
        L.insert(L.end(), l.begin(), l.end());
        R.insert(R.end(), r.begin(), r.end());
    }
    L.erase(L.begin(), L.begin() + static_cast<std::ptrdiff_t>(skip));
    R.erase(R.begin(), R.begin() + static_cast<std::ptrdiff_t>(skip));
    L.resize(want);
    R.resize(want);
    engine.Stop();
    engine.CollectGarbage();
    return {L, R};
}

StemExportSources Sources() {
    StemExportSources s;
    s.processors = [] { return Processors(); };
    return s;
}

} // namespace

TEST_CASE("freeze edits: frozen plays its audio, disarmed; unfreeze; undo; bad input refused") {
    model::Project p = Song();
    p.tracks[0].source = model::TrackSource::Input;
    p.tracks[0].armed = true;
    p.tracks[0].monitoring = true;
    p.tracks[0].take = "takes/lead.wav";
    const model::Project before = p;
    auto freeze = model::MakeFreezeTrack(p, 1, {"takes/lead-freeze.wav", 4.0, 9.0});
    REQUIRE(freeze != nullptr);
    freeze->Apply(p);
    REQUIRE(p.tracks[0].frozen.has_value());
    CHECK(p.tracks[0].frozen->file == "takes/lead-freeze.wav");
    CHECK_FALSE(p.tracks[0].armed);
    CHECK_FALSE(p.tracks[0].monitoring);
    CHECK(p.tracks[0].inserts.size() == 3); // kept, for unfreezing
    CHECK(p.TakesOf(1) == std::vector<std::string>{"takes/lead-freeze.wav"}); // only the frozen audio plays
    CHECK(model::MakeFreezeTrack(p, 1, {"takes/x.wav", 0.0, 1.0}) == nullptr); // already frozen
    auto unfreeze = model::MakeUnfreezeTrack(p, 1);
    REQUIRE(unfreeze != nullptr);
    unfreeze->Apply(p);
    CHECK_FALSE(p.tracks[0].frozen.has_value());
    CHECK(model::MakeUnfreezeTrack(p, 1) == nullptr);
    unfreeze->Revert(p);
    freeze->Revert(p);
    CHECK(p == before);

    CHECK(model::MakeFreezeTrack(before, 1, {"../out.wav", 0.0, 1.0}) == nullptr);
    CHECK(model::MakeFreezeTrack(before, 1, {"takes/x.wav", 0.0, 0.0}) == nullptr);
    CHECK(model::MakeFreezeTrack(before, 99, {"takes/x.wav", 0.0, 1.0}) == nullptr);
}

TEST_CASE("freeze file: a frozen channel saves and loads; a bad one is reported at its path") {
    model::Project p = Song();
    p.tracks[0].frozen = model::FrozenAudio{"takes/lead-freeze.wav", 4.0, 9.5};
    const auto loaded = model::ParseProjectJson(model::WriteProjectJson(p));
    REQUIRE(loaded.Ok());
    REQUIRE(loaded.project->tracks[0].frozen.has_value());
    CHECK(*loaded.project->tracks[0].frozen == *p.tracks[0].frozen);
    CHECK_FALSE(loaded.project->tracks[1].frozen.has_value());

    std::string text = model::WriteProjectJson(p);
    const auto at = text.find("takes/lead-freeze.wav");
    REQUIRE(at != std::string::npos);
    text.replace(at, std::string("takes/lead-freeze.wav").size(), "/etc/passwd");
    const auto bad = model::ParseProjectJson(text);
    REQUIRE_FALSE(bad.Ok());
    CHECK(bad.errors.front().path == "/tracks/0/frozen/file");
}

TEST_CASE("freeze schedule and graph: one region of the frozen audio in song mode, nothing in pattern mode") {
    model::Project p = Song();
    p.tracks[0].frozen = model::FrozenAudio{"takes/lead-freeze.wav", 4.0, 9.0};
    const SongSchedule song = BuildSchedule(p, kRate, PlayMode::Song, 0);
    const audio::TrackSchedule& lead = *song.tracks.at(1);
    CHECK(lead.notes.empty());
    REQUIRE(lead.audio.size() == 1);
    CHECK(lead.audio[0].start == BeatToFrame(p, 4.0, kRate));
    CHECK(lead.audio[0].end == BeatToFrame(p, 13.0, kRate));
    CHECK(lead.audio[0].sourceOffset == 0);
    CHECK_FALSE(song.tracks.at(2)->notes.empty()); // the bass still plays its notes

    const SongSchedule pattern = BuildSchedule(p, kRate, PlayMode::Pattern, 1);
    CHECK(pattern.tracks.at(1)->notes.empty());
    CHECK(pattern.tracks.at(1)->audio.empty());

    auto graph = BuildMixGraph(p, kRate, 2048, Processors());
    const audio::TrackNode& node = graph->tracks[0];
    CHECK(node.inserts.empty());
    CHECK(node.instrument == nullptr);
    CHECK(node.panBaked);
    CHECK(node.source == audio::SourceKind::Input);
    CHECK(graph->tracks[1].inserts.empty()); // the bass had none
    CHECK_FALSE(graph->tracks[1].panBaked);
}

TEST_CASE("freeze render: everything the channel plays, with its pan, from its first note") {
    const model::Project p = Song();
    PrintSettings settings;
    settings.wholeChannel = true;
    settings.bakePan = true;
    const PrintResult r = PrintTrack(p, 1, settings, Sources());
    REQUIRE(r.ok);
    CHECK(r.startBeat == doctest::Approx(3.9));  // 50 ms of silence before the first note (beat 4)
    CHECK(r.partBeats == doctest::Approx(6.85)); // to the end of the last note (10.75)
    CHECK(r.lengthBeats > r.partBeats); // the delay rings on
    // Panned right: the right side louder.
    double l = 0.0, rr = 0.0;
    for (std::size_t i = 0; i < r.left.size(); ++i) {
        l += Sq(r.left[i]);
        rr += Sq(r.right[i]);
    }
    CHECK(rr > l * 2.0);

    model::Project silent = p;
    silent.patterns[0].channels.clear();
    const PrintResult none = PrintTrack(silent, 1, settings, Sources());
    CHECK_FALSE(none.ok);
    CHECK(none.error.find("Nothing plays") != std::string::npos);

    model::Project routed = p;
    routed.tracks[0].outputRoutes.push_back({0, "Kick", model::kMasterBus});
    CHECK(PrintTrack(routed, 1, settings, Sources()).error.find("own inserts") != std::string::npos);
}

TEST_CASE("freeze end to end: the song sounds the same with the channel frozen") {
    const model::Project live = Song();
    const auto [liveL, liveR] = RenderSong(live, {}, 10.0);

    PrintSettings settings;
    settings.wholeChannel = true;
    settings.bakePan = true;
    const PrintResult r = PrintTrack(live, 1, settings, Sources());
    REQUIRE(r.ok);
    auto clip = std::make_shared<audio::Clip>();
    clip->left = r.left;
    clip->right = r.right;
    model::Project frozen = live;
    model::MakeFreezeTrack(frozen, 1, {"takes/lead-freeze.wav", r.startBeat, r.lengthBeats})->Apply(frozen);
    const auto [frzL, frzR] = RenderSong(frozen, {{"takes/lead-freeze.wav", clip}}, 10.0);

    REQUIRE(frzL.size() == liveL.size());
    double signal = 0.0, diff = 0.0;
    for (std::size_t i = 0; i < liveL.size(); ++i) {
        signal += Sq(liveL[i]) + Sq(liveR[i]);
        const double dl = static_cast<double>(frzL[i] - liveL[i]), dr = static_cast<double>(frzR[i] - liveR[i]);
        diff += dl * dl + dr * dr;
    }
    REQUIRE(signal > 0.0);
    const double nullDb = 10.0 * std::log10(diff / signal + 1e-30);
    MESSAGE("frozen vs live null: " << nullDb << " dB");
    // While the frozen audio plays, it's the live sound exactly; after it, only
    // what was below the renderer's silence level (-80 dBFS) is missing.
    const std::size_t frozenEnd = static_cast<std::size_t>(BeatToFrame(frozen, r.startBeat, kRate)) + r.left.size();
    double bodyDiff = 0.0, maxAfter = 0.0;
    for (std::size_t i = 0; i < liveL.size(); ++i) {
        const double d = Sq(frzL[i] - liveL[i]) + Sq(frzR[i] - liveR[i]);
        if (i < frozenEnd) bodyDiff += d;
        else maxAfter = std::max(maxAfter, static_cast<double>(std::max(std::fabs(liveL[i]), std::fabs(liveR[i]))));
    }
    const double bodyNullDb = 10.0 * std::log10(bodyDiff / signal + 1e-30);
    MESSAGE("while the frozen audio plays: " << bodyNullDb << " dB; loudest live sample after it: " << 20.0 * std::log10(maxAfter + 1e-30) << " dBFS");
    CHECK(bodyNullDb < -90.0); // the 5 ms fade at the file's end, down at -80 dBFS, is all there is
    // After it: the live tail was below the silence level before the fader (-6 dB).
    CHECK(maxAfter < 1e-4 * std::pow(10.0, -6.0 / 20.0));
    if (std::getenv("RGSDAW_FREEZE_DEBUG") != nullptr) {
        for (std::size_t w = 0; w + 4800 <= liveL.size(); w += 4800) {
            double sg = 0.0, df = 0.0;
            std::size_t worst = w;
            float worstD = 0.0f;
            for (std::size_t i = w; i < w + 4800; ++i) {
                sg += Sq(liveL[i]);
                df += Sq(frzL[i] - liveL[i]);
                if (std::fabs(frzL[i] - liveL[i]) > worstD) { worstD = std::fabs(frzL[i] - liveL[i]); worst = i; }
            }
            if (df > 1e-12) MESSAGE("t=" << static_cast<double>(w) / kRate << "s sig " << 10 * std::log10(sg + 1e-30) << " diff " << 10 * std::log10(df + 1e-30) << " worst@" << worst << " " << worstD << " live " << liveL[worst] << " frz " << frzL[worst]);
        }
    }
    CHECK(nullDb < -70.0);

    // The fader still works on the frozen channel.
    model::Project quieter = frozen;
    quieter.tracks[0].gainDb = -12.0f;
    quieter.tracks[1].muted = true;
    model::Project leadOnly = frozen;
    leadOnly.tracks[1].muted = true;
    const auto a = RenderSong(leadOnly, {{"takes/lead-freeze.wav", clip}}, 10.0).first;
    const auto b = RenderSong(quieter, {{"takes/lead-freeze.wav", clip}}, 10.0).first;
    double ea = 0.0, eb = 0.0;
    for (std::size_t i = 0; i < a.size(); ++i) {
        ea += Sq(a[i]);
        eb += Sq(b[i]);
    }
    CHECK(10.0 * std::log10(eb / ea) == doctest::Approx(-6.0).epsilon(0.01));
}

namespace {
// An "amp" whose level the section hook sets (a plugin switching snapshots).
class SwitchableGain final : public audio::InsertProcessor {
public:
    std::atomic<float> gain{1.0f};
    void Process(float* left, float* right, std::uint32_t frames) noexcept override {
        const float g = gain.load();
        for (std::uint32_t i = 0; i < frames; ++i) {
            left[i] *= g;
            right[i] *= g;
        }
    }
};
} // namespace

TEST_CASE("freeze render: plugins switch to each section's snapshot as the render crosses it") {
    model::Project p = Song();
    model::InsertSlot ampSlot = Effect(5, "amp");
    ampSlot.effect.clear();
    ampSlot.plugin = model::PluginRef{"/plugins/amp.clap", "com.test.amp", "Amp"}; // a plugin slot: only plugins have snapshots
    // A late plugin before it: the amp hears the sound one block late, so it
    // must switch one block after the line.
    model::InsertSlot lateSlot = Effect(4, "late");
    p.tracks[0].inserts = {lateSlot, ampSlot};
    p.tracks[0].pan = 0.0f;
    // One note held from beat 4 to 12, across the section line: no note edges
    // near the line to blur where the switch lands.
    p.patterns[0].lengthSteps = 32;
    p.patterns[0].channels[0].steps.assign(32, false);
    p.patterns[0].channels[0].notes = {model::Note{69, 0.0, 32.0, 0.8f}};
    p.patterns[0].channels[1].steps.assign(32, false);
    p.clips.resize(1);
    p.clips[0].lengthBeats = 8.0;
    model::SongSection verse{1, "Verse", songfile::SectionKind::Verse, {}, 4.0, 8.0};
    model::SongSection breakdown{2, "Breakdown", songfile::SectionKind::Breakdown, {}, 8.0, 12.0};
    p.sections = {verse, breakdown};
    auto amp = std::make_shared<SwitchableGain>();
    std::vector<int> seen; // section ids entered, 0 = outside every section
    StemExportSources s;
    s.processors = [amp] {
        MixProcessors m = Processors();
        auto inner = m.insert;
        m.insert = [amp, inner](model::InsertOwner o, const model::InsertSlot& slot) -> std::shared_ptr<audio::InsertProcessor> {
            return slot.plugin && slot.plugin->pluginId == "com.test.amp" ? amp : inner(o, slot);
        };
        return m;
    };
    s.beforeSectionSlot = [&](const model::SongSection* sec, const model::SectionSnapshot& slot) {
        CHECK_FALSE(slot.instrument);
        CHECK(slot.id == 5);
        seen.push_back(sec != nullptr ? static_cast<int>(sec->id) : 0);
        amp->gain.store(sec != nullptr && sec->id == 2 ? 0.25f : 1.0f); // the Breakdown's snapshot: 12 dB down
    };
    bool restored = false;
    s.afterExport = [&] { restored = true; };
    PrintSettings settings;
    settings.wholeChannel = true;
    settings.bakePan = true;
    const PrintResult r = PrintTrack(p, 1, settings, s);
    REQUIRE(r.ok);
    CHECK(seen == std::vector<int>{0, 1, 2, 0}); // lead-in, verse, breakdown, then the tail after it
    CHECK(restored);
    auto rms = [&](double fromBeat, double toBeat) {
        const auto a = static_cast<std::size_t>((fromBeat - r.startBeat) * 0.5 * kRate);
        const auto b = static_cast<std::size_t>((toBeat - r.startBeat) * 0.5 * kRate);
        double e = 0.0;
        for (std::size_t i = a; i < b; ++i) e += Sq(r.left[i]);
        return 10.0 * std::log10(e / static_cast<double>(b - a));
    };
    const double verseDb = rms(5.0, 7.5), breakdownDb = rms(9.0, 11.5);
    MESSAGE("verse " << verseDb << " dB, breakdown " << breakdownDb << " dB");
    CHECK(verseDb - breakdownDb == doctest::Approx(12.04).epsilon(0.02));
    // The switches land within half a block (512 frames, about 11 ms: 0.022
    // beats here) of the lines in the audio, though the amp is fed a block late.
    const double justBefore = rms(7.97, 7.977), justAfter = rms(8.023, 8.03);
    const double endBefore = rms(11.97, 11.995);
    MESSAGE("around the line: " << justBefore << " / " << justAfter << " dB; at the end " << endBefore << " dB");
    CHECK(justBefore - justAfter == doctest::Approx(12.04).epsilon(0.02));
    CHECK(endBefore == doctest::Approx(breakdownDb).epsilon(0.05));
}
