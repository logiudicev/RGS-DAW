// Multi-output instruments (drum kits): every extra output reaches the mix,
// routed ones go to their own bus, unrouted ones fall back to the main output,
// the channel's mute covers them all, and every output stays sample-aligned
// with the main output and with delay compensation.

#include "rgsdaw/audio/Engine.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <memory>
#include <vector>

using namespace rgsdaw::audio;

namespace {

constexpr double kRate = 48000.0;
constexpr std::uint32_t kBlock = 128;
constexpr std::uint32_t kOutputs = 8; // extra outputs, like a kit's kick, snare, toms, OH...

// Output o (extra) plays the constant Level(o); the main output plays kMain.
// In impulse mode every output (main included) plays one sample at kImpulseAt.
constexpr float kMain = 0.01f;
float Level(std::uint32_t o) { return 0.002f * static_cast<float>(o + 1); }
constexpr std::uint64_t kImpulseAt = 1000;

class Kit final : public InstrumentProcessor {
public:
    explicit Kit(bool impulse = false, std::uint32_t latency = 0) : impulse_(impulse), latency_(latency) {
        for (auto& ch : out_) ch.assign(4096, 0.0f);
    }
    void Render(const NoteEvent*, std::uint32_t, float* left, float* right, std::uint32_t frames) noexcept override {
        for (std::uint32_t i = 0; i < frames; ++i) {
            const bool hit = rendered_ + i == kImpulseAt;
            left[i] = right[i] = impulse_ ? (hit ? kMain : 0.0f) : kMain;
            for (std::uint32_t o = 0; o < kOutputs; ++o) {
                const float v = impulse_ ? (hit ? Level(o) : 0.0f) : Level(o);
                out_[o * 2][i] = v;
                out_[o * 2 + 1][i] = v;
            }
        }
        rendered_ += frames;
    }
    std::uint32_t LatencyAt(std::uint32_t) const noexcept override { return latency_; }
    std::uint32_t ExtraOutputCount() const noexcept override { return kOutputs; }
    const float* ExtraOutput(std::uint32_t output, std::uint32_t channel) const noexcept override {
        return output < kOutputs ? out_[output * 2 + channel].data() : nullptr;
    }

private:
    bool impulse_;
    std::uint32_t latency_;
    std::uint64_t rendered_ = 0;
    std::vector<float> out_[kOutputs * 2];
};

// Delays by a fixed number of frames and says so (like a lookahead plugin).
class LatencyInsert final : public InsertProcessor {
public:
    explicit LatencyInsert(std::uint32_t frames) : buf_(frames * 2, 0.0f), frames_(frames) {}
    void Process(float* left, float* right, std::uint32_t frames) noexcept override {
        for (std::uint32_t i = 0; i < frames; ++i) {
            const float l = buf_[pos_ * 2], r = buf_[pos_ * 2 + 1];
            buf_[pos_ * 2] = left[i];
            buf_[pos_ * 2 + 1] = right[i];
            left[i] = l;
            right[i] = r;
            pos_ = (pos_ + 1) % frames_;
        }
    }
    std::uint32_t LatencyAt(std::uint32_t) const noexcept override { return frames_; }

private:
    std::vector<float> buf_;
    std::uint32_t frames_;
    std::uint32_t pos_ = 0;
};

// The kit's channel to Master; `buses` empty buses to Master; extra output
// routes[i] = {output, bus index (-1 Master)}.
std::unique_ptr<RenderGraph> Graph(std::shared_ptr<Kit> kit, std::size_t buses, std::vector<std::pair<std::uint32_t, std::int32_t>> routes,
                                   bool channelMuted = false, std::shared_ptr<InsertProcessor> channelInsert = nullptr) {
    auto g = std::make_unique<RenderGraph>();
    g->sampleRate = kRate;
    g->maxBlockFrames = 256;
    g->blockFrames = kBlock;
    TrackNode t;
    t.id = 1;
    t.instrument = std::move(kit);
    t.muted = channelMuted;
    if (channelInsert) t.inserts.push_back(std::move(channelInsert));
    for (const auto& [output, bus] : routes) {
        ExtraOutputNode x;
        x.output = output;
        x.busIndex = bus;
        t.extraOutputs.push_back(x);
    }
    g->tracks.push_back(std::move(t));
    for (std::size_t b = 0; b < buses; ++b) {
        BusNode bus;
        bus.id = static_cast<std::uint32_t>(b + 1);
        g->buses.push_back(std::move(bus));
    }
    g->Prepare();
    return g;
}

std::vector<float> RunLeft(Engine& e, std::size_t frames) {
    std::vector<float> all, l(kBlock), r(kBlock);
    for (std::size_t done = 0; done < frames; done += kBlock) {
        e.Process(l.data(), r.data(), kBlock);
        all.insert(all.end(), l.begin(), l.end());
    }
    return all;
}

float SumOfAll() {
    float s = kMain;
    for (std::uint32_t o = 0; o < kOutputs; ++o) s += Level(o);
    return s;
}

} // namespace

TEST_SUITE("audio/MultiOutput") {

TEST_CASE("unrouted extra outputs fall back to the main output: nothing goes silent") {
    Engine e;
    e.SetGraph(Graph(std::make_shared<Kit>(), 0, {}));
    const auto out = RunLeft(e, 4096);
    CHECK(out.back() == doctest::Approx(SumOfAll()).epsilon(1e-4));
}

TEST_CASE("every output routed to its own bus: all of it still reaches Master, none dropped or doubled") {
    std::vector<std::pair<std::uint32_t, std::int32_t>> routes;
    for (std::uint32_t o = 0; o < kOutputs; ++o) routes.emplace_back(o, static_cast<std::int32_t>(o));
    Engine e;
    e.SetGraph(Graph(std::make_shared<Kit>(), kOutputs, routes));
    const auto out = RunLeft(e, 4096);
    CHECK(out.back() == doctest::Approx(SumOfAll()).epsilon(1e-4));
}

TEST_CASE("a routed output goes to its bus: muting that bus removes exactly that output") {
    // Outputs 0-3 to buses 0-3; 4-7 unrouted. Mute bus 2 (output 2's).
    auto g = Graph(std::make_shared<Kit>(), 4, {{0, 0}, {1, 1}, {2, 2}, {3, 3}});
    g->buses[2].muted = true;
    Engine e;
    e.SetGraph(std::move(g));
    const auto out = RunLeft(e, 4096);
    CHECK(out.back() == doctest::Approx(SumOfAll() - Level(2)).epsilon(1e-4));
}

TEST_CASE("muting the channel silences every output, routed or not") {
    Engine e;
    e.SetGraph(Graph(std::make_shared<Kit>(), 2, {{0, 0}, {5, 1}, {6, -1}}, true));
    const auto out = RunLeft(e, 4096);
    CHECK(std::all_of(out.begin() + 2048, out.end(), [](float v) { return std::fabs(v) < 1e-6f; }));
}

TEST_CASE("stem export: the main output can be silent while routed outputs play, and a routed output can go nowhere") {
    // Outputs 0 and 1 to buses 0 and 1; output 1 silent (another stem's); the
    // main output silent (another stem's): only output 0 plays.
    auto g = Graph(std::make_shared<Kit>(), 2, {{0, 0}, {1, 1}});
    g->tracks[0].mainSilent = true;
    g->tracks[0].extraOutputs[1].silent = true;
    Engine e;
    e.SetGraph(std::move(g));
    const auto out = RunLeft(e, 4096);
    CHECK(out.back() == doctest::Approx(Level(0)).epsilon(1e-4));
}

TEST_CASE("all outputs stay sample-aligned: with latency in the channel's inserts, routed outputs wait for it") {
    // An impulse on every output at one frame. The main output goes through a
    // 64-frame insert; outputs 0-3 to their own buses, 4 straight to Master,
    // 5-7 fall back to the main output (so they go through the insert too).
    for (std::uint32_t instLatency : {0u, 32u}) {
        CAPTURE(instLatency);
        Engine e;
        e.SetGraph(Graph(std::make_shared<Kit>(true, instLatency), 4, {{0, 0}, {1, 1}, {2, 2}, {3, 3}, {4, -1}}, false,
                         std::make_shared<LatencyInsert>(64)));
        const auto out = RunLeft(e, 4096);
        std::vector<std::size_t> hits;
        for (std::size_t i = 0; i < out.size(); ++i) {
            if (std::fabs(out[i]) > 1e-7f) hits.push_back(i);
        }
        // One sample, everything together, 64 frames late (the instrument's own
        // latency is in its sound already: the fake reports it but doesn't add it).
        REQUIRE(hits.size() == 1);
        CHECK(hits[0] == kImpulseAt + 64);
        CHECK(out[hits[0]] == doctest::Approx(SumOfAll()).epsilon(1e-4));
    }
}

} // TEST_SUITE
