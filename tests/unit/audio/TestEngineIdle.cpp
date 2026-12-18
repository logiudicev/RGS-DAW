// Idle: stopped and silent for a while, the engine skips its graph, and
// anything that needs it (play, a preview, a sound that keeps going, a live
// input, a new graph) brings it straight back.

#include "rgsdaw/audio/Engine.h"

#include <doctest/doctest.h>

#include <atomic>
#include <cmath>
#include <memory>
#include <vector>

using namespace rgsdaw::audio;

namespace {

constexpr double kRate = 48000.0;
constexpr std::uint32_t kBlock = 128;

// Counts its calls; optionally makes a constant hum (a sound that never
// stops, like a synth effect that runs on its own).
class Counter final : public InsertProcessor {
public:
    explicit Counter(float hum = 0.0f) : hum_(hum) {}
    void Process(float* left, float* right, std::uint32_t frames) noexcept override {
        calls.fetch_add(1);
        for (std::uint32_t i = 0; i < frames; ++i) {
            left[i] += hum_;
            right[i] += hum_;
        }
    }
    std::atomic<int> calls{0};

private:
    float hum_;
};

std::unique_ptr<RenderGraph> Graph(std::shared_ptr<Counter> insert, bool monitor = false) {
    auto g = std::make_unique<RenderGraph>();
    g->sampleRate = kRate;
    g->maxBlockFrames = kBlock;
    g->sequenced = true;
    g->endFrame = static_cast<std::uint64_t>(60 * kRate);
    TrackNode t;
    t.id = 1;
    t.toneHz = 440.0f;
    t.monitor = monitor;
    if (monitor) t.source = SourceKind::Input;
    auto s = std::make_shared<TrackSchedule>();
    ScheduledNote n;
    n.start = 0;
    n.end = static_cast<std::uint64_t>(10 * kRate);
    n.level = 0.5f;
    s->notes.push_back(n);
    t.schedule = s;
    g->tracks.push_back(std::move(t));
    g->masterInserts.push_back(insert); // Master's effects run every block while the graph runs
    g->Prepare();
    return g;
}

float Run(Engine& e, double seconds, const float* const* inputs = nullptr, std::uint32_t inputCount = 0) {
    std::vector<float> l(kBlock), r(kBlock);
    float loudest = 0.0f;
    for (std::size_t done = 0; done < static_cast<std::size_t>(seconds * kRate); done += kBlock) {
        e.Process(inputs, inputCount, l.data(), r.data(), kBlock);
        for (float v : l) loudest = std::max(loudest, std::fabs(v));
    }
    return loudest;
}

} // namespace

TEST_CASE("idle: a second of silence while stopped, then the graph isn't run") {
    auto insert = std::make_shared<Counter>();
    Engine e;
    e.SetGraph(Graph(insert));
    Run(e, 0.5);
    CHECK_FALSE(e.Idling());
    CHECK(insert->calls.load() > 0);
    Run(e, 0.6); // past a second of silence
    CHECK(e.Idling());
    const int before = insert->calls.load();
    CHECK(Run(e, 2.0) == 0.0f);
    CHECK(insert->calls.load() == before); // not called while idle
}

TEST_CASE("idle: play starts the graph again at once, with sound") {
    auto insert = std::make_shared<Counter>();
    Engine e;
    e.SetGraph(Graph(insert));
    Run(e, 1.2);
    REQUIRE(e.Idling());
    e.Play(0);
    std::vector<float> l(kBlock), r(kBlock);
    e.Process(l.data(), r.data(), kBlock); // the very first block after play
    CHECK_FALSE(e.Idling());
    float loudest = 0.0f;
    for (float v : l) loudest = std::max(loudest, std::fabs(v));
    CHECK(loudest > 0.01f);
}

TEST_CASE("idle: a preview note is heard") {
    auto insert = std::make_shared<Counter>();
    Engine e;
    e.SetGraph(Graph(insert));
    Run(e, 1.2);
    REQUIRE(e.Idling());
    e.PreviewNote(440.0f, 0.5f, 0.2);
    CHECK(Run(e, 0.1) > 0.01f);
    CHECK_FALSE(e.Idling());
    Run(e, 1.5); // the note ends, then a second of silence
    CHECK(e.Idling());
}

TEST_CASE("idle: never while something keeps sounding, or with a live input") {
    auto hum = std::make_shared<Counter>(0.01f);
    Engine humming;
    humming.SetGraph(Graph(hum));
    CHECK(Run(humming, 3.0) > 0.0f);
    CHECK_FALSE(humming.Idling());

    auto insert = std::make_shared<Counter>();
    Engine monitoring;
    monitoring.SetGraph(Graph(insert, true));
    std::vector<float> silence(kBlock, 0.0f);
    const float* in[2] = {silence.data(), silence.data()};
    Run(monitoring, 3.0, in, 2);
    CHECK_FALSE(monitoring.Idling()); // a monitored input could start making sound any moment
}

TEST_CASE("idle: a new graph runs until it's been silent a while") {
    auto first = std::make_shared<Counter>();
    auto second = std::make_shared<Counter>();
    Engine e;
    e.SetGraph(Graph(first));
    Run(e, 1.2);
    REQUIRE(e.Idling());
    e.SetGraph(Graph(second));
    Run(e, 0.2);
    CHECK_FALSE(e.Idling());
    CHECK(second->calls.load() > 0);
    e.CollectGarbage();
}

TEST_CASE("idle: the loudness meter still gets the silence") {
    auto insert = std::make_shared<Counter>();
    Engine e;
    e.SetGraph(Graph(insert));
    Run(e, 1.2);
    REQUIRE(e.Idling());
    std::vector<float> l(1u << 17), r(1u << 17);
    e.ReadOutput(l.data(), r.data(), l.size()); // empty what's there
    Run(e, 0.5);
    CHECK(e.ReadOutput(l.data(), r.data(), l.size()) >= static_cast<std::size_t>(0.5 * kRate) - kBlock);
}
