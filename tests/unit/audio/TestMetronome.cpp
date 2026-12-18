// The metronome: a click on each beat while a sequenced song plays, the
// bar's first beat accented, lined up with the mix's latency, and kept out
// of the meters.

#include "rgsdaw/audio/Engine.h"

#include <doctest/doctest.h>

#include <cmath>
#include <memory>
#include <vector>

using namespace rgsdaw::audio;

namespace {

constexpr double kRate = 48000.0;
constexpr std::uint32_t kBlock = 64;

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

// 120 BPM, 4/4, a sequenced song with one silent channel (optionally late).
std::unique_ptr<RenderGraph> Song(bool metronome, std::uint32_t lateFrames = 0) {
    auto g = std::make_unique<RenderGraph>();
    g->sampleRate = kRate;
    g->maxBlockFrames = kBlock;
    g->blockFrames = kBlock;
    g->sequenced = true;
    g->startFrame = 0;
    g->endFrame = static_cast<std::uint64_t>(10 * kRate);
    g->metronome = metronome;
    g->framesPerBeat = 60.0 / 120.0 * kRate; // 24000
    g->beatsPerBar = 4;
    TrackNode t;
    t.id = 1;
    t.schedule = std::make_shared<TrackSchedule>();
    if (lateFrames > 0) t.inserts.push_back(std::make_shared<DelayInsert>(lateFrames));
    g->tracks.push_back(std::move(t));
    g->Prepare();
    return g;
}

std::vector<float> Run(Engine& e, double seconds) {
    std::vector<float> out;
    std::vector<float> l(kBlock), r(kBlock);
    while (out.size() < static_cast<std::size_t>(seconds * kRate)) {
        e.Process(l.data(), r.data(), kBlock);
        out.insert(out.end(), l.begin(), l.end());
    }
    return out;
}

// Where each click starts: the first non-zero sample after silence.
std::vector<std::size_t> Onsets(const std::vector<float>& x) {
    std::vector<std::size_t> out;
    std::size_t quiet = 1000;
    for (std::size_t i = 0; i < x.size(); ++i) {
        if (std::fabs(x[i]) > 1e-6f) {
            if (quiet >= 1000) out.push_back(i);
            quiet = 0;
        } else {
            ++quiet;
        }
    }
    return out;
}

// Zero crossings over a click's first 20 ms: its pitch.
double Hz(const std::vector<float>& x, std::size_t at) {
    int crossings = 0;
    const auto n = static_cast<std::size_t>(0.02 * kRate);
    for (std::size_t i = at + 1; i < at + n; ++i) {
        if ((x[i - 1] < 0.0f) != (x[i] < 0.0f)) ++crossings;
    }
    return crossings / 2.0 / 0.02;
}

} // namespace

TEST_CASE("metronome: a click on every beat, the bar's first one higher") {
    Engine e;
    e.SetGraph(Song(true));
    e.Play(0);
    const auto out = Run(e, 2.6);
    const auto at = Onsets(out);
    // 24000 frames a beat: beats 0..5 in 2.6 s. The click's first sample is
    // silent (its sine starts at 0), so it shows one frame later.
    REQUIRE(at.size() == 6);
    for (std::size_t i = 0; i < at.size(); ++i) CHECK(at[i] == i * 24000 + 1);
    CHECK(Hz(out, at[0]) == doctest::Approx(1600.0).epsilon(0.05)); // bar 1, beat 1
    CHECK(Hz(out, at[1]) == doctest::Approx(1000.0).epsilon(0.05));
    CHECK(Hz(out, at[3]) == doctest::Approx(1000.0).epsilon(0.05));
    CHECK(Hz(out, at[4]) == doctest::Approx(1600.0).epsilon(0.05)); // bar 2, beat 1
}

TEST_CASE("metronome: off, or stopped, makes no sound") {
    Engine off;
    off.SetGraph(Song(false));
    off.Play(0);
    for (float v : Run(off, 1.1)) REQUIRE(v == 0.0f);

    Engine stopped;
    stopped.SetGraph(Song(true));
    for (float v : Run(stopped, 1.1)) REQUIRE(v == 0.0f);
}

TEST_CASE("metronome: lined up with what's heard when the mix is late") {
    Engine e;
    e.SetGraph(Song(true, 300)); // a plugin 300 frames late: everything heard is 300 frames late
    e.Play(0);
    const auto at = Onsets(Run(e, 1.1));
    REQUIRE(at.size() == 3);
    CHECK(at[0] == 300 + 1);
    CHECK(at[1] == 24000 + 300 + 1);
    CHECK(at[2] == 48000 + 300 + 1);
}

TEST_CASE("metronome: starting mid-bar counts beats from the song's start") {
    Engine e;
    e.SetGraph(Song(true));
    e.Play(36000); // beat 1.5
    const auto out = Run(e, 1.1);
    const auto at = Onsets(out);
    REQUIRE(at.size() == 2);
    CHECK(at[0] == 12000 + 1); // beat 2
    CHECK(Hz(out, at[0]) == doctest::Approx(1000.0).epsilon(0.05));
    CHECK(at[1] == 36000 + 1); // beat 3
}

TEST_CASE("metronome: not in the master meter or the loudness meter's copy") {
    Engine e;
    e.SetGraph(Song(true));
    e.Play(0);
    const auto out = Run(e, 0.5);
    float loudest = 0.0f;
    for (float v : out) loudest = std::max(loudest, std::fabs(v));
    CHECK(loudest > 0.1f); // it's heard
    const MeterReading m = e.ReadMeter();
    CHECK(m.peakLeft == 0.0f);
    CHECK(m.peakRight == 0.0f);
    std::vector<float> l(1u << 16), r(1u << 16);
    const std::size_t n = e.ReadOutput(l.data(), r.data(), l.size());
    REQUIRE(n > 0);
    for (std::size_t i = 0; i < n; ++i) REQUIRE(l[i] == 0.0f);
}
