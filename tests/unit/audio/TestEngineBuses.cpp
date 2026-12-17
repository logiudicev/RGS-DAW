// Mixer buses in the engine: channel outputs into buses, sends (pre and post
// fader), bus fader/mute/pan, chains of buses, bus meters, smooth changes.

#include "rgsdaw/audio/Engine.h"

#include <doctest/doctest.h>

#include <cmath>
#include <memory>
#include <vector>

using namespace rgsdaw::audio;

namespace {

constexpr double kRate = 48000.0;
constexpr float kCentre = 0.70710678f; // a centred mono source at -3 dB each side

// One tone channel (level 0.5, 1 kHz) and the given buses.
std::unique_ptr<RenderGraph> Graph(std::vector<BusNode> buses, std::int32_t output, std::vector<SendNode> sends = {},
                                   float fader = 1.0f, bool muted = false) {
    auto g = std::make_unique<RenderGraph>();
    g->sampleRate = kRate;
    g->maxBlockFrames = 256;
    TrackNode t;
    t.id = 1;
    t.toneHz = 1000.0f;
    t.toneLevel = 0.5f;
    t.gain = fader;
    t.muted = muted;
    t.outputIndex = output;
    t.sends = std::move(sends);
    g->tracks.push_back(t);
    g->buses = std::move(buses);
    g->Prepare();
    return g;
}

BusNode Bus(std::uint32_t id, float gain = 1.0f, std::int32_t output = -1, bool muted = false) {
    BusNode b;
    b.id = id;
    b.gain = gain;
    b.outputIndex = output;
    b.muted = muted;
    return b;
}

float PeakOf(Engine& e, int blocks = 40) {
    std::vector<float> l(256), r(256);
    float peak = 0.0f;
    for (int b = 0; b < blocks; ++b) {
        e.Process(l.data(), r.data(), 256);
        if (b < 4) continue; // past the first ramps
        for (float v : l) peak = std::max(peak, std::fabs(v));
    }
    return peak;
}

float Run(std::unique_ptr<RenderGraph> g) {
    Engine e;
    e.SetGraph(std::move(g));
    e.Play();
    return PeakOf(e);
}

} // namespace

TEST_SUITE("audio/Buses") {

TEST_CASE("a channel routed into a bus reaches Master through the bus fader") {
    const float direct = Run(Graph({}, -1));
    CHECK(direct == doctest::Approx(0.5f * kCentre).epsilon(0.01));
    CHECK(Run(Graph({Bus(1)}, 0)) == doctest::Approx(direct).epsilon(0.01));       // unity bus: same
    CHECK(Run(Graph({Bus(1, 0.5f)}, 0)) == doctest::Approx(direct * 0.5f).epsilon(0.01));
    CHECK(Run(Graph({Bus(1, 1.0f, -1, true)}, 0)) == 0.0f);                          // muted bus: silent
}

TEST_CASE("buses chain: a bus can feed a later bus") {
    // Channel -> bus A (x0.5) -> bus B (x0.5) -> Master.
    const float direct = Run(Graph({}, -1));
    CHECK(Run(Graph({Bus(1, 0.5f, 1), Bus(2, 0.5f)}, 0)) == doctest::Approx(direct * 0.25f).epsilon(0.01));
}

TEST_CASE("sends add a copy at their level; post-fader follows the fader, pre-fader doesn't") {
    const float direct = Run(Graph({}, -1));
    // Main output to Master plus a unity post-fader send to a unity bus: twice as loud.
    CHECK(Run(Graph({Bus(1)}, -1, {{0, 1.0f, false}})) == doctest::Approx(direct * 2.0f).epsilon(0.01));
    CHECK(Run(Graph({Bus(1)}, -1, {{0, 0.25f, false}})) == doctest::Approx(direct * 1.25f).epsilon(0.01));
    // Fader at 0.5: the main output halves and so does a post-fader send...
    CHECK(Run(Graph({Bus(1)}, -1, {{0, 1.0f, false}}, 0.5f)) == doctest::Approx(direct).epsilon(0.01));
    // ...but a pre-fader send stays at full level.
    CHECK(Run(Graph({Bus(1)}, -1, {{0, 1.0f, true}}, 0.5f)) == doctest::Approx(direct * 1.5f).epsilon(0.01));
    // Muting the channel silences post-fader sends, not pre-fader ones.
    CHECK(Run(Graph({Bus(1)}, -1, {{0, 1.0f, false}}, 1.0f, true)) == 0.0f);
    CHECK(Run(Graph({Bus(1)}, -1, {{0, 1.0f, true}}, 1.0f, true)) == doctest::Approx(direct).epsilon(0.01));
}

TEST_CASE("bus pan moves the bus between the speakers") {
    auto g = Graph({Bus(1)}, 0);
    g->buses[0].pan = -1.0f;
    Engine e;
    e.SetGraph(std::move(g));
    e.Play();
    std::vector<float> l(256), r(256);
    float peakR = 0.0f;
    for (int b = 0; b < 20; ++b) {
        e.Process(l.data(), r.data(), 256);
        if (b < 4) continue;
        for (float v : r) peakR = std::max(peakR, std::fabs(v));
    }
    CHECK(peakR < 1e-6f); // hard left: nothing on the right
}

TEST_CASE("a bus meters its own output in its slot") {
    auto g = Graph({Bus(1, 0.5f)}, 0);
    g->buses[0].meterSlot = 5;
    Engine e;
    e.SetGraph(std::move(g));
    e.Play();
    PeakOf(e, 10);
    const MeterReading m = e.ReadTrackMeter(5);
    CHECK(m.peakLeft == doctest::Approx(0.5f * kCentre * 0.5f).epsilon(0.02));
}

TEST_CASE("changing a send level ramps smoothly across a graph swap") {
    Engine e;
    e.SetGraph(Graph({Bus(1)}, -1, {{0, 0.0f, false}}));
    e.Play();
    std::vector<float> out, l(256), r(256);
    for (int b = 0; b < 8; ++b) {
        e.Process(l.data(), r.data(), 256);
        out.insert(out.end(), l.begin(), l.end());
    }
    e.SetGraph(Graph({Bus(1)}, -1, {{0, 1.0f, false}})); // the send knob turned up
    for (int b = 0; b < 8; ++b) {
        e.Process(l.data(), r.data(), 256);
        out.insert(out.end(), l.begin(), l.end());
    }
    float step = 0.0f;
    for (std::size_t i = 1; i < out.size(); ++i) step = std::max(step, std::fabs(out[i] - out[i - 1]));
    // A 1 kHz sine at these levels moves at most ~0.1 per sample; a jump would be far more.
    CHECK(step < 0.12f);
}

} // TEST_SUITE
