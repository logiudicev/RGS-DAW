// Plugin delay compensation: paths with latency (a lookahead limiter, a
// sandboxed plugin) are lined up with faster ones where they meet.

#include "rgsdaw/audio/Engine.h"

#include <doctest/doctest.h>

#include <cmath>
#include <memory>
#include <vector>

using namespace rgsdaw::audio;

namespace {

constexpr double kRate = 48000.0;
constexpr std::uint32_t kBlock = 64;

// Delays its input by a fixed number of frames and says so.
class DelayInsert final : public InsertProcessor {
public:
    explicit DelayInsert(std::uint32_t frames) : ringL_(frames, 0.0f), ringR_(frames, 0.0f) {}
    void Process(float* left, float* right, std::uint32_t frames) noexcept override {
        for (std::uint32_t i = 0; i < frames; ++i) {
            std::swap(left[i], ringL_[pos_]);
            std::swap(right[i], ringR_[pos_]);
            pos_ = (pos_ + 1) % ringL_.size();
        }
    }
    std::uint32_t LatencyAt(std::uint32_t) const noexcept override { return static_cast<std::uint32_t>(ringL_.size()); }

private:
    std::vector<float> ringL_, ringR_;
    std::size_t pos_ = 0;
};

// A stereo take with a single click at `at`.
std::shared_ptr<const Clip> Click(std::size_t at, std::size_t length = 48000) {
    auto c = std::make_shared<Clip>();
    c->left.assign(length, 0.0f);
    c->right.assign(length, 0.0f);
    c->left[at] = 1.0f;
    c->right[at] = 1.0f;
    return c;
}

TrackNode ClickTrack(std::uint32_t id, std::size_t at, std::uint32_t delay = 0, std::int32_t output = -1) {
    TrackNode t;
    t.id = id;
    t.source = SourceKind::Input;
    t.stereo = true;
    t.take = Click(at);
    t.outputIndex = output;
    if (delay > 0) t.inserts.push_back(std::make_shared<DelayInsert>(delay));
    return t;
}

BusNode Bus(std::uint32_t id, std::int32_t output = -1, std::uint32_t delay = 0) {
    BusNode b;
    b.id = id;
    b.outputIndex = output;
    if (delay > 0) b.inserts.push_back(std::make_shared<DelayInsert>(delay));
    return b;
}

std::unique_ptr<RenderGraph> Graph(std::vector<TrackNode> tracks, std::vector<BusNode> buses = {}) {
    auto g = std::make_unique<RenderGraph>();
    g->sampleRate = kRate;
    g->maxBlockFrames = kBlock;
    g->tracks = std::move(tracks);
    g->buses = std::move(buses);
    g->Prepare();
    return g;
}

std::vector<float> Render(Engine& e, std::size_t frames) {
    std::vector<float> out;
    std::vector<float> l(kBlock), r(kBlock);
    while (out.size() < frames) {
        e.Process(l.data(), r.data(), kBlock);
        out.insert(out.end(), l.begin(), l.end());
    }
    out.resize(frames);
    return out;
}

// Frames where the output isn't silent, with their values.
std::vector<std::pair<std::size_t, float>> Clicks(const std::vector<float>& s) {
    std::vector<std::pair<std::size_t, float>> found;
    for (std::size_t i = 0; i < s.size(); ++i) {
        if (std::fabs(s[i]) > 1e-6f) found.emplace_back(i, s[i]);
    }
    return found;
}

using Found = std::vector<std::pair<std::size_t, float>>;

} // namespace

TEST_SUITE("audio/Latency") {

TEST_CASE("channels with and without latency line up at Master") {
    auto g = Graph({ClickTrack(1, 10, 100), ClickTrack(2, 10)});
    CHECK(g->tracks[0].latency == 100);
    CHECK(g->tracks[0].outputDelay.Length() == 0);
    CHECK(g->tracks[1].outputDelay.Length() == 100);
    CHECK(g->latencyFrames == 100);
    Engine e;
    e.SetGraph(std::move(g));
    e.Play();
    CHECK(Clicks(Render(e, 400)) == Found{{110, 2.0f}}); // one click, both together
}

TEST_CASE("without latency anywhere nothing is delayed") {
    auto g = Graph({ClickTrack(1, 10), ClickTrack(2, 10)});
    CHECK(g->latencyFrames == 0);
    CHECK(!g->tracks[0].HasDelay());
    Engine e;
    e.SetGraph(std::move(g));
    e.Play();
    CHECK(Clicks(Render(e, 200)) == Found{{10, 2.0f}});
}

TEST_CASE("a bus with latency: what goes around it waits for it") {
    // Channel 1 -> bus (delays 50) -> Master; channel 2 -> Master directly.
    auto g = Graph({ClickTrack(1, 10, 0, 0), ClickTrack(2, 10)}, {Bus(1, -1, 50)});
    CHECK(g->buses[0].latency == 50);
    CHECK(g->tracks[1].outputDelay.Length() == 50);
    Engine e;
    e.SetGraph(std::move(g));
    e.Play();
    CHECK(Clicks(Render(e, 300)) == Found{{60, 2.0f}});
}

TEST_CASE("a send and the direct path of the same channel line up") {
    // Channel (latency 30) -> Master, and a post-fader send to a bus with 40 more.
    TrackNode t = ClickTrack(1, 10, 30);
    SendNode send;
    send.busIndex = 0;
    t.sends.push_back(send);
    auto g = Graph({t}, {Bus(1, -1, 40)});
    CHECK(g->tracks[0].outputDelay.Length() == 40);   // direct waits for the bus
    CHECK(g->tracks[0].sends[0].delay.Length() == 0); // the bus is the latest at its own input
    CHECK(g->latencyFrames == 70);
    Engine e;
    e.SetGraph(std::move(g));
    e.Play();
    CHECK(Clicks(Render(e, 300)) == Found{{80, 2.0f}});
}

TEST_CASE("channels of different latency meet inside a bus, which feeds another bus") {
    // Ch1 (latency 20) and ch2 (none) -> bus A -> bus B (latency 10) -> Master;
    // ch3 (latency 5) -> Master.
    auto g = Graph({ClickTrack(1, 0, 20, 0), ClickTrack(2, 0, 0, 0), ClickTrack(3, 0, 5)}, {Bus(1, 1), Bus(2, -1, 10)});
    CHECK(g->tracks[1].outputDelay.Length() == 20);
    CHECK(g->tracks[2].outputDelay.Length() == 25);
    CHECK(g->latencyFrames == 30);
    Engine e;
    e.SetGraph(std::move(g));
    e.Play();
    CHECK(Clicks(Render(e, 200)) == Found{{30, 3.0f}});
}

TEST_CASE("a graph swap keeps audio that is on its way through a compensation delay") {
    Engine e;
    e.SetGraph(Graph({ClickTrack(1, 10, 100), ClickTrack(2, 10)}));
    e.Play();
    std::vector<float> out = Render(e, kBlock); // both clicks are inside their delays now
    e.SetGraph(Graph({ClickTrack(1, 10, 100), ClickTrack(2, 10)}));
    // The new graph's DelayInsert is a fresh object with nothing in it, so
    // channel 1's click is lost (as a real reloaded plugin would lose it);
    // channel 2's compensation delay carries over.
    const std::vector<float> more = Render(e, 300);
    out.insert(out.end(), more.begin(), more.end());
    CHECK(Clicks(out) == Found{{110, 1.0f}});
}

TEST_CASE("after the transport stops, what is in the delays still comes out, and nothing stale later") {
    Engine e;
    e.SetGraph(Graph({ClickTrack(1, 10, 100), ClickTrack(2, 10)}));
    e.Play();
    std::vector<float> out = Render(e, kBlock);
    e.Stop();
    const std::vector<float> after = Render(e, 400);
    out.insert(out.end(), after.begin(), after.end());
    CHECK(Clicks(out) == Found{{110, 2.0f}});
    // Playing again from the start: exactly one click again, at the same place.
    e.Play();
    CHECK(Clicks(Render(e, 400)) == Found{{110, 2.0f}});
}

TEST_CASE("a mono source's tail keeps its pan law after it stops (no 3 dB jump)") {
    TrackNode t = ClickTrack(1, 10, 100);
    t.stereo = false;
    auto mono = std::make_shared<Clip>();
    mono->left.assign(48000, 0.0f);
    mono->left[10] = 1.0f;
    t.take = mono;
    Engine e;
    e.SetGraph(Graph({t}));
    e.Play();
    std::vector<float> out = Render(e, kBlock); // the click is inside the delay
    e.Stop();
    const std::vector<float> after = Render(e, 300);
    out.insert(out.end(), after.begin(), after.end());
    const Found clicks = Clicks(out);
    REQUIRE(clicks.size() == 1);
    CHECK(clicks[0].first == 110);
    CHECK(clicks[0].second == doctest::Approx(0.70710678f)); // centred mono: -3 dB, as while playing
}

TEST_CASE("an instrument's latency counts toward its channel") {
    class LateInstrument final : public InstrumentProcessor {
    public:
        void Render(const NoteEvent*, std::uint32_t, float* l, float* r, std::uint32_t frames) noexcept override {
            for (std::uint32_t i = 0; i < frames; ++i) l[i] = r[i] = 0.0f;
        }
        std::uint32_t LatencyAt(std::uint32_t block) const noexcept override { return block + 7; }
    };
    TrackNode synth;
    synth.id = 1;
    synth.instrument = std::make_shared<LateInstrument>();
    auto g = Graph({synth, ClickTrack(2, 10)});
    CHECK(g->tracks[0].latency == kBlock + 7);
    CHECK(g->tracks[1].outputDelay.Length() == kBlock + 7);
    g->blockFrames = 32; // a device running in smaller blocks
    g->Prepare();
    CHECK(g->tracks[0].latency == 39);
}

} // TEST_SUITE
