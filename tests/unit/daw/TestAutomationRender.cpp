// Automation clips as sound: the lanes the graph gets from the song's clips,
// and what comes out of the engine, a print and the fader law they share
// with the Mixer.

#include "MixGraph.h"
#include "Print.h"
#include "SongSchedule.h"

#include "rgsdaw/audio/Engine.h"
#include "rgsdaw/dsp/Effect.h"
#include "rgsdaw/model/Edits.h"
#include "rgsdaw/model/FaderLaw.h"
#include "rgsdaw/ui/Controls.h"

#include <doctest/doctest.h>

#include <atomic>
#include <cmath>
#include <map>
#include <memory>

using namespace rgsdaw;
using namespace rgsdaw::app;

namespace {

constexpr double kRate = 48000.0;
constexpr std::size_t kBeat = 24000; // 120 BPM
constexpr std::size_t kBlock = 256;

MixProcessors Processors() {
    MixProcessors m;
    m.insert = [](model::InsertOwner, const model::InsertSlot& slot) -> std::shared_ptr<audio::InsertProcessor> {
        auto fx = dsp::CreateEffect(slot.effect);
        if (!fx) return nullptr;
        const auto params = fx->Params();
        for (std::size_t i = 0; i < params.size(); ++i) fx->SetParam(i, slot.Param(params[i].id, params[i].def));
        fx->Prepare(kRate, 2048);
        return std::shared_ptr<audio::InsertProcessor>(std::move(fx));
    };
    return m;
}

// A steady 440 Hz take, 16 beats, on one mono channel at 0 dB, centred.
std::shared_ptr<const audio::Clip> Tone() {
    auto c = std::make_shared<audio::Clip>();
    c->left.resize(16 * kBeat);
    for (std::size_t i = 0; i < c->left.size(); ++i) c->left[i] = 0.5f * static_cast<float>(std::sin(2.0 * 3.14159265358979 * 440.0 * static_cast<double>(i) / kRate));
    return c;
}

model::Project Song() {
    model::Project p;
    p.tempo = 120.0;
    model::Track t;
    t.id = 1;
    t.name = "Tone";
    t.source = model::TrackSource::Input;
    t.stereo = false;
    t.take = "takes/tone.wav";
    p.tracks = {t};
    p.nextTrackId = 2;
    p.nextInsertId = 10;
    model::Clip a;
    a.id = 1;
    a.kind = model::ClipKind::Audio;
    a.trackId = 1;
    a.startBeat = 0.0;
    a.lengthBeats = 16.0;
    p.clips = {a};
    p.nextClipId = 2;
    p.markers.endBeat = 16.0;
    return p;
}

model::Clip AutomationClip(std::uint32_t id, model::AutomationTarget target, std::uint32_t targetId, double start, double length,
                           std::vector<model::AutomationPoint> points, std::string param = {}) {
    model::Clip c;
    c.id = id;
    c.lane = 1;
    c.kind = model::ClipKind::Automation;
    c.startBeat = start;
    c.lengthBeats = length;
    c.automation = model::Automation{target, targetId, std::move(param), std::move(points)};
    return c;
}

struct Rendered {
    std::vector<float> left, right;
};

// The song as playback sounds, with its automation (song mode).
Rendered Render(const model::Project& p, bool automation = true) {
    InsertsBySlot slots;
    auto graph = BuildMixGraph(p, kRate, 2048, Processors(), &slots);
    const SongSchedule s = BuildSchedule(p, kRate, PlayMode::Song, 0);
    auto tone = Tone();
    for (audio::TrackNode& node : graph->tracks) {
        node.take = tone;
        node.schedule = s.tracks.at(node.id);
    }
    if (automation) AddAutomationLanes(*graph, p, slots);
    graph->sequenced = true;
    graph->startFrame = 0;
    graph->endFrame = 16 * kBeat;
    graph->loop = false;
    graph->Prepare();
    audio::Engine engine;
    engine.SetGraph(std::move(graph));
    engine.Play(0);
    Rendered out;
    std::vector<float> l(kBlock), r(kBlock);
    while (out.left.size() < 16 * kBeat) {
        engine.Process(l.data(), r.data(), kBlock);
        out.left.insert(out.left.end(), l.begin(), l.end());
        out.right.insert(out.right.end(), r.begin(), r.end());
    }
    engine.Stop();
    engine.CollectGarbage();
    return out;
}

// RMS in dB over 20 ms around `beat`.
double LevelDb(const std::vector<float>& x, double beat) {
    const auto mid = static_cast<std::size_t>(beat * static_cast<double>(kBeat));
    const std::size_t half = 480;
    double sum = 0.0;
    for (std::size_t i = mid - half; i < mid + half; ++i) sum += static_cast<double>(x[i]) * static_cast<double>(x[i]);
    return 10.0 * std::log10(sum / static_cast<double>(2 * half) + 1e-20);
}

} // namespace

TEST_CASE("fader law: automation's copy matches the Mixer fader everywhere") {
    for (int i = 0; i <= 1000; ++i) {
        const float v = static_cast<float>(i) / 1000.0f;
        CHECK(model::FaderPositionToDb(v) == doctest::Approx(ui::FaderToGainDb(v)).epsilon(1e-6));
    }
    for (int db = -60; db <= 6; ++db) {
        CHECK(model::DbToFaderPosition(static_cast<float>(db)) == doctest::Approx(ui::GainDbToFader(static_cast<float>(db))).epsilon(1e-6));
    }
    CHECK(model::kFaderZeroDbAt == ui::kMeterZeroAt);
    CHECK(model::PanPositionToPan(0.0f) == -1.0f);
    CHECK(model::PanPositionToPan(0.5f) == 0.0f);
    CHECK(model::PanToPanPosition(1.0f) == 1.0f);
}

TEST_CASE("channel volume clip: rises along the fader's travel, holds either side") {
    model::Project p = Song();
    const float low = model::DbToFaderPosition(-24.0f), unity = model::DbToFaderPosition(0.0f);
    p.clips.push_back(AutomationClip(2, model::AutomationTarget::ChannelVolume, 1, 4.0, 4.0, {{0.0, low}, {4.0, unity}}));
    const Rendered plain = Render(Song());
    const Rendered moved = Render(p);
    const double ref = LevelDb(plain.left, 2.0);
    CHECK(LevelDb(moved.left, 2.0) - ref == doctest::Approx(0.0).epsilon(0.01)); // before the clip: the fader's own level
    CHECK(LevelDb(moved.left, 4.05) - ref == doctest::Approx(-24.0 + 0.0125 * 24.0).epsilon(0.02));
    const float mid = 0.5f * (low + unity);
    CHECK(LevelDb(moved.left, 6.0) - ref == doctest::Approx(model::FaderPositionToDb(mid)).epsilon(0.02)); // halfway: the fader's halfway
    CHECK(LevelDb(moved.left, 10.0) - ref == doctest::Approx(0.0).epsilon(0.01));  // after: held
    // Without lanes (a looped pattern), the fader's own level plays.
    const Rendered noLanes = Render(p, false);
    CHECK(LevelDb(noLanes.left, 2.0) - ref == doctest::Approx(0.0).epsilon(0.01));
}

TEST_CASE("between two clips the first one's last value holds, then steps") {
    model::Project p = Song();
    p.clips.push_back(AutomationClip(2, model::AutomationTarget::ChannelVolume, 1, 2.0, 2.0, {{0.0, model::DbToFaderPosition(-12.0f)}}));
    p.clips.push_back(AutomationClip(3, model::AutomationTarget::ChannelVolume, 1, 8.0, 2.0, {{0.0, model::DbToFaderPosition(-6.0f)}}));
    const Rendered plain = Render(Song());
    const Rendered r = Render(p);
    const double ref = LevelDb(plain.left, 1.0);
    CHECK(LevelDb(r.left, 1.0) - ref == doctest::Approx(0.0).epsilon(0.01));
    CHECK(LevelDb(r.left, 3.0) - ref == doctest::Approx(-12.0).epsilon(0.02));
    CHECK(LevelDb(r.left, 7.5) - ref == doctest::Approx(-12.0).epsilon(0.02)); // held, no glide toward -6
    CHECK(LevelDb(r.left, 8.5) - ref == doctest::Approx(-6.0).epsilon(0.02));
    CHECK(LevelDb(r.left, 14.0) - ref == doctest::Approx(-6.0).epsilon(0.02));
}

TEST_CASE("a later clip inside an earlier one: the earlier carries on after it") {
    model::Project p = Song();
    p.clips.push_back(AutomationClip(2, model::AutomationTarget::ChannelVolume, 1, 0.0, 16.0, {{0.0, model::DbToFaderPosition(-12.0f)}}));
    p.clips.push_back(AutomationClip(3, model::AutomationTarget::ChannelVolume, 1, 6.0, 2.0, {{0.0, model::DbToFaderPosition(-3.0f)}}));
    const Rendered plain = Render(Song());
    const Rendered r = Render(p);
    const double ref = LevelDb(plain.left, 1.0);
    CHECK(LevelDb(r.left, 4.0) - ref == doctest::Approx(-12.0).epsilon(0.02));
    CHECK(LevelDb(r.left, 7.0) - ref == doctest::Approx(-3.0).epsilon(0.02));
    CHECK(LevelDb(r.left, 10.0) - ref == doctest::Approx(-12.0).epsilon(0.02));
}

TEST_CASE("channel pan clip: left to right") {
    model::Project p = Song();
    p.clips.push_back(AutomationClip(2, model::AutomationTarget::ChannelPan, 1, 0.0, 16.0, {{2.0, 0.0f}, {14.0, 1.0f}}));
    const Rendered r = Render(p);
    CHECK(LevelDb(r.left, 1.0) - LevelDb(r.right, 1.0) > 30.0);  // hard left
    CHECK(LevelDb(r.left, 8.0) == doctest::Approx(LevelDb(r.right, 8.0)).epsilon(0.01)); // centre
    CHECK(LevelDb(r.right, 15.0) - LevelDb(r.left, 15.0) > 30.0); // hard right
}

TEST_CASE("Master and effect clips; muted clips don't move; a later clip wins where it covers") {
    model::Project p = Song();
    model::InsertSlot eq;
    eq.id = 5;
    eq.effect = "eq";
    p.tracks[0].inserts = {eq};
    const Rendered plain = Render(p);
    const double ref = LevelDb(plain.left, 2.0);
    // EQ output: 0..1 over -24..+24 dB; 0.25 = -12 dB, from beat 0 to 8.
    p.clips.push_back(AutomationClip(2, model::AutomationTarget::EffectParam, 5, 0.0, 8.0, {{0.0, 0.25f}}, "output"));
    // Master -6 dB from beat 8 on; a later clip at beat 12 takes it back to 0 dB.
    p.clips.push_back(AutomationClip(3, model::AutomationTarget::MasterVolume, 0, 8.0, 8.0, {{0.0, model::DbToFaderPosition(-6.0f)}}));
    p.clips.push_back(AutomationClip(4, model::AutomationTarget::MasterVolume, 0, 12.0, 4.0, {{0.0, model::DbToFaderPosition(0.0f)}}));
    // A muted clip that would silence the channel.
    model::Clip muted = AutomationClip(5, model::AutomationTarget::ChannelVolume, 1, 0.0, 16.0, {{0.0, 0.0f}});
    muted.muted = true;
    p.clips.push_back(muted);
    const Rendered r = Render(p);
    CHECK(LevelDb(r.left, 4.0) - ref == doctest::Approx(-12.0).epsilon(0.02));
    // After the EQ clip its last value holds (-12), and Master adds -6.
    CHECK(LevelDb(r.left, 10.0) - ref == doctest::Approx(-18.0).epsilon(0.02));
    CHECK(LevelDb(r.left, 14.0) - ref == doctest::Approx(-12.0).epsilon(0.02));
}

TEST_CASE("lanes skip what isn't in the graph, and a frozen channel's pan") {
    model::Project p = Song();
    p.clips.push_back(AutomationClip(2, model::AutomationTarget::ChannelPan, 1, 0.0, 4.0, {{0.0, 0.0f}}));
    p.clips.push_back(AutomationClip(3, model::AutomationTarget::ChannelVolume, 1, 0.0, 4.0, {{0.0, 0.5f}}));
    p.clips.push_back(AutomationClip(4, model::AutomationTarget::EffectParam, 99, 0.0, 4.0, {{0.0, 0.5f}}, "output"));
    {
        auto g = BuildMixGraph(p, kRate, 2048, Processors());
        AddAutomationLanes(*g, p, {});
        CHECK(g->automation.size() == 2); // the effect slot isn't there
        g->tracks.clear();
        g->automation.clear();
        AddAutomationLanes(*g, p, {});
        CHECK(g->automation.empty()); // the channel was taken out
    }
    p.tracks[0].frozen = model::FrozenAudio{"takes/f.wav", 0.0, 16.0};
    auto g = BuildMixGraph(p, kRate, 2048, Processors());
    AddAutomationLanes(*g, p, {});
    REQUIRE(g->automation.size() == 1);
    CHECK(g->automation[0].kind == audio::RenderGraph::AutomationLane::Kind::TrackGain);
}

TEST_CASE("print: the channel's effect automation is in it, its fader's isn't") {
    model::Project p = Song();
    model::InsertSlot eq;
    eq.id = 5;
    eq.effect = "eq";
    p.tracks[0].inserts = {eq};
    StemExportSources sources;
    sources.processors = [] { return Processors(); };
    sources.take = [](const std::string&) { return Tone(); };
    PrintSettings settings;
    const PrintResult plain = PrintTrack(p, 1, settings, sources);
    REQUIRE_MESSAGE(plain.ok, plain.error);
    p.clips.push_back(AutomationClip(2, model::AutomationTarget::EffectParam, 5, 0.0, 16.0, {{0.0, 0.25f}}, "output"));
    p.clips.push_back(AutomationClip(3, model::AutomationTarget::ChannelVolume, 1, 0.0, 16.0, {{0.0, 0.0f}}));
    p.clips.push_back(AutomationClip(4, model::AutomationTarget::ChannelPan, 1, 0.0, 16.0, {{0.0, 0.0f}}));
    const PrintResult moved = PrintTrack(p, 1, settings, sources);
    REQUIRE_MESSAGE(moved.ok, moved.error);
    CHECK(LevelDb(moved.left, 8.0) - LevelDb(plain.left, 8.0) == doctest::Approx(-12.0).epsilon(0.02));
    CHECK(LevelDb(moved.right, 8.0) - LevelDb(plain.right, 8.0) == doctest::Approx(-12.0).epsilon(0.02)); // pan not baked
}

namespace {

// Stands in for a sandboxed plugin effect: one parameter, id "42" (0..1),
// which is the gain x2. Counts how often it's set.
class FakePluginEffect final : public audio::InsertProcessor {
public:
    void Process(float* left, float* right, std::uint32_t frames) noexcept override {
        const float g = 2.0f * value.load();
        for (std::uint32_t i = 0; i < frames; ++i) {
            left[i] *= g;
            right[i] *= g;
        }
    }
    void SetAutomatedParam(std::uint32_t index, float v) noexcept override {
        if (index == 0) value.store(v);
        sets.fetch_add(1);
    }
    int AutomatedParamIndex(std::string_view id) const override { return id == "42" ? 0 : -1; }
    std::atomic<float> value{0.5f}; // the plugin's own setting: gain 1
    std::atomic<int> sets{0};
};

// Stands in for a plugin instrument: DC at its "level" parameter (id "9").
class FakePluginInstrument final : public audio::InstrumentProcessor {
public:
    void Render(const audio::NoteEvent*, std::uint32_t, float* left, float* right, std::uint32_t frames) noexcept override {
        for (std::uint32_t i = 0; i < frames; ++i) left[i] = right[i] = level.load();
    }
    void SetAutomatedParam(std::uint32_t index, float v) noexcept override {
        if (index == 0) level.store(v);
    }
    int AutomatedParamIndex(std::string_view id) const override { return id == "9" ? 0 : -1; }
    std::atomic<float> level{0.1f};
};

} // namespace

TEST_CASE("a plugin effect's parameter: left alone until its clip, then set only when it changes") {
    model::Project p = Song();
    model::InsertSlot plug;
    plug.id = 6;
    plug.plugin = model::PluginRef{"/x/a.clap", "com.x.fx", "Fx"};
    p.tracks[0].inserts = {plug};
    p.clips.push_back(AutomationClip(2, model::AutomationTarget::EffectParam, 6, 8.0, 4.0, {{0.0, 0.25f}}, "42"));
    auto fake = std::make_shared<FakePluginEffect>();
    MixProcessors procs;
    procs.insert = [fake](model::InsertOwner, const model::InsertSlot&) -> std::shared_ptr<audio::InsertProcessor> { return fake; };
    InsertsBySlot slots;
    auto graph = BuildMixGraph(p, kRate, 2048, procs, &slots);
    AddAutomationLanes(*graph, p, slots);
    REQUIRE(graph->automation.size() == 1);
    CHECK(graph->automation[0].kind == audio::RenderGraph::AutomationLane::Kind::InsertParam);
    CHECK(graph->automation[0].activeFrom == 8 * kBeat);
    const SongSchedule sch = BuildSchedule(p, kRate, PlayMode::Song, 0);
    auto tone = Tone();
    graph->tracks[0].take = tone;
    graph->tracks[0].schedule = sch.tracks.at(1);
    graph->sequenced = true;
    graph->endFrame = 16 * kBeat;
    graph->Prepare();
    audio::Engine engine;
    engine.SetGraph(std::move(graph));
    engine.Play(0);
    std::vector<float> l(kBlock), r(kBlock), out;
    while (out.size() < 16 * kBeat) {
        engine.Process(l.data(), r.data(), kBlock);
        out.insert(out.end(), l.begin(), l.end());
        if (out.size() == 4 * kBeat) CHECK(fake->sets.load() == 0); // before the clip: the plugin's own value
    }
    engine.Stop();
    engine.CollectGarbage();
    const Rendered plain = Render(Song());
    CHECK(LevelDb(out, 4.0) - LevelDb(plain.left, 4.0) == doctest::Approx(0.0).epsilon(0.01));
    CHECK(LevelDb(out, 10.0) - LevelDb(plain.left, 10.0) == doctest::Approx(-6.02).epsilon(0.01)); // gain 0.5
    CHECK(LevelDb(out, 14.0) - LevelDb(plain.left, 14.0) == doctest::Approx(-6.02).epsilon(0.01)); // held after
    CHECK(fake->sets.load() == 1); // a flat clip: set once
}

TEST_CASE("a plugin instrument's parameter automates through its lane; unknown ids are skipped") {
    model::Project p = Song();
    p.tracks[0].source = model::TrackSource::TestTone;
    p.tracks[0].instrument = model::PluginRef{"/x/s.clap", "com.x.synth", "Synth"};
    p.clips.push_back(AutomationClip(2, model::AutomationTarget::InstrumentParam, 1, 0.0, 16.0, {{0.0, 0.2f}, {16.0, 0.6f}}, "9"));
    p.clips.push_back(AutomationClip(3, model::AutomationTarget::InstrumentParam, 1, 0.0, 16.0, {{0.0, 0.9f}}, "77"));
    auto fake = std::make_shared<FakePluginInstrument>();
    MixProcessors procs;
    procs.instrument = [fake](const model::Track&) -> std::shared_ptr<audio::InstrumentProcessor> { return fake; };
    auto graph = BuildMixGraph(p, kRate, 2048, procs);
    AddAutomationLanes(*graph, p, {});
    REQUIRE(graph->automation.size() == 1); // "77" isn't one of its parameters
    CHECK(graph->automation[0].kind == audio::RenderGraph::AutomationLane::Kind::InstrumentParam);
    graph->sequenced = true;
    graph->endFrame = 16 * kBeat;
    graph->Prepare();
    audio::Engine engine;
    engine.SetGraph(std::move(graph));
    engine.Play(0);
    std::vector<float> l(kBlock), r(kBlock), out;
    while (out.size() < 16 * kBeat) {
        engine.Process(l.data(), r.data(), kBlock);
        out.insert(out.end(), l.begin(), l.end());
    }
    engine.Stop();
    engine.CollectGarbage();
    // DC at the level, through the centred channel's pan law: compare ratios.
    const double at4 = static_cast<double>(out[4 * kBeat]), at12 = static_cast<double>(out[12 * kBeat]);
    CHECK(at12 / at4 == doctest::Approx(0.5 / 0.3).epsilon(0.01)); // 0.3 at beat 4, 0.5 at beat 12
}

