// The sampler, measured against its sample: timing, pitch, envelopes,
// one-shot and release, cuts, reverse, start, and events inside a block.

#include "rgsdaw/dsp/Sampler.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <vector>

using namespace rgsdaw;
using namespace rgsdaw::dsp;

namespace {

constexpr double kFs = 48000.0;
constexpr double kPi = 3.14159265358979323846;

// A recognisable sample: a ramp from -1 to 1 on the left, a 1 kHz sine on the right.
std::shared_ptr<audio::Clip> MakeSample(std::size_t frames) {
    auto c = std::make_shared<audio::Clip>();
    c->left.resize(frames);
    c->right.resize(frames);
    for (std::size_t i = 0; i < frames; ++i) {
        c->left[i] = -1.0f + 2.0f * static_cast<float>(i) / static_cast<float>(frames - 1);
        c->right[i] = static_cast<float>(std::sin(2 * kPi * 1000.0 * static_cast<double>(i) / kFs));
    }
    return c;
}

struct Out {
    std::vector<float> l, r;
};

// Renders `frames` in blocks, with `events` (frames on the whole timeline).
Out Play(Sampler& s, std::size_t frames, std::vector<std::pair<std::size_t, audio::NoteEvent>> events = {}, std::uint32_t block = 256) {
    Out o;
    o.l.resize(frames);
    o.r.resize(frames);
    std::vector<audio::NoteEvent> inBlock;
    for (std::size_t at = 0; at < frames; at += block) {
        const auto n = static_cast<std::uint32_t>(std::min<std::size_t>(block, frames - at));
        inBlock.clear();
        for (auto& [when, ev] : events) {
            if (when >= at && when < at + n) {
                audio::NoteEvent e = ev;
                e.frame = static_cast<std::uint32_t>(when - at);
                inBlock.push_back(e);
            }
        }
        s.Render(inBlock.data(), static_cast<std::uint32_t>(inBlock.size()), o.l.data() + at, o.r.data() + at, n);
    }
    return o;
}

audio::NoteEvent On(int key, float vel = 1.0f) { return {0, audio::NoteEventKind::On, static_cast<std::uint8_t>(key), vel}; }
audio::NoteEvent Off(int key) { return {0, audio::NoteEventKind::Off, static_cast<std::uint8_t>(key), 0.0f}; }

std::size_t LastNonZero(const std::vector<float>& v) {
    for (std::size_t i = v.size(); i-- > 0;) {
        if (v[i] != 0.0f) return i;
    }
    return 0;
}

} // namespace

TEST_SUITE("dsp/Sampler") {

TEST_CASE("at the root key it plays the sample as it is, from the note's frame") {
    auto sample = MakeSample(4800);
    Sampler s(sample, kFs);
    s.Prepare(kFs);
    const Out o = Play(s, 6000, {{1000, On(60)}});
    for (std::size_t i = 0; i < 1000; ++i) REQUIRE(o.l[i] == 0.0f);
    // After the 1 ms attack, sample for sample.
    for (std::size_t i = 100; i < 4700; i += 37) {
        CAPTURE(i);
        CHECK(static_cast<double>(o.l[1000 + i]) == doctest::Approx(static_cast<double>(sample->left[i])).epsilon(1e-4));
        CHECK(static_cast<double>(o.r[1000 + i]) == doctest::Approx(static_cast<double>(sample->right[i])).epsilon(1e-4));
    }
    // One-shot: it ends where the sample ends.
    CHECK(LastNonZero(o.l) <= 1000 + 4800);
    CHECK(LastNonZero(o.l) >= 1000 + 4790);
    CHECK(s.ActiveVoices() == 0);
}

TEST_CASE("an octave up plays twice as fast; a sample at 44.1 kHz keeps its length in time") {
    Sampler up(MakeSample(4800), kFs);
    up.Prepare(kFs);
    const Out o = Play(up, 6000, {{0, On(72)}});
    CHECK(LastNonZero(o.l) == doctest::Approx(2400.0).epsilon(0.01));

    Sampler cd(MakeSample(44100), 44100.0); // one second at 44.1 kHz
    cd.Prepare(kFs);
    const Out o2 = Play(cd, 50000, {{0, On(60)}});
    CHECK(static_cast<double>(LastNonZero(o2.l)) == doctest::Approx(kFs).epsilon(0.001));

    // Pitch in semitones adds to the key: +12 at the root is an octave up too.
    Sampler pitched(MakeSample(4800), kFs);
    pitched.SetParam(Sampler::kPitch, 12.0f);
    pitched.Prepare(kFs);
    CHECK(LastNonZero(Play(pitched, 6000, {{0, On(60)}}).l) == doctest::Approx(2400.0).epsilon(0.01));
}

TEST_CASE("one-shot ignores the note's end; otherwise the end starts the release") {
    Sampler shot(MakeSample(48000), kFs);
    shot.Prepare(kFs);
    const Out a = Play(shot, 50000, {{0, On(60)}, {4800, Off(60)}});
    CHECK(LastNonZero(a.l) > 47000);

    Sampler held(MakeSample(48000), kFs);
    held.SetParam(Sampler::kOneShot, 0.0f);
    held.SetParam(Sampler::kRelease, 100.0f);
    held.Prepare(kFs);
    const Out b = Play(held, 50000, {{0, On(60)}, {4800, Off(60)}});
    // 100 ms after the release starts it's 60 dB down, and soon after silent.
    const std::size_t releaseEnd = 4800 + 4800;
    CHECK(std::fabs(b.r[releaseEnd]) < 0.0015f);
    CHECK(LastNonZero(b.l) < releaseEnd + 2400);
    CHECK(held.ActiveVoices() == 0);
}

TEST_CASE("the same key cuts the hit still ringing; other keys play together") {
    Sampler s(MakeSample(48000), kFs);
    s.Prepare(kFs);
    Play(s, 2000, {{0, On(60)}, {1000, On(60)}});
    CHECK(s.ActiveVoices() == 1); // the first was cut within 5 ms
    Sampler poly(MakeSample(48000), kFs);
    poly.Prepare(kFs);
    Play(poly, 2000, {{0, On(60)}, {1000, On(64)}, {1000, On(67)}});
    CHECK(poly.ActiveVoices() == 3);
}

TEST_CASE("reverse plays from the end; start skips into the sample") {
    auto sample = MakeSample(4800);
    Sampler rev(sample, kFs);
    rev.SetParam(Sampler::kReverse, 1.0f);
    rev.Prepare(kFs);
    const Out o = Play(rev, 5000, {{0, On(60)}});
    CHECK(static_cast<double>(o.l[200]) == doctest::Approx(static_cast<double>(sample->left[4799 - 200])).epsilon(1e-3));

    Sampler half(sample, kFs);
    half.SetParam(Sampler::kStart, 50.0f);
    half.Prepare(kFs);
    const Out h = Play(half, 5000, {{0, On(60)}});
    CHECK(static_cast<double>(h.l[200]) == doctest::Approx(static_cast<double>(sample->left[2400 + 200])).epsilon(1e-3));
    CHECK(LastNonZero(h.l) == doctest::Approx(2400.0).epsilon(0.01));
}

TEST_CASE("velocity and gain set the level") {
    Sampler s(MakeSample(4800), kFs);
    s.SetParam(Sampler::kGain, -6.0f);
    s.Prepare(kFs);
    const Out o = Play(s, 4800, {{0, On(60, 0.5f)}});
    // Ramp sample at index 3600 is 0.5; at -6 dB and half velocity: ~0.125.
    CHECK(static_cast<double>(o.l[3600]) == doctest::Approx(0.5 * 0.5 * 0.501).epsilon(0.01));
    Sampler flat(MakeSample(4800), kFs);
    flat.SetParam(Sampler::kVelocity, 0.0f); // velocity ignored
    flat.Prepare(kFs);
    CHECK(static_cast<double>(Play(flat, 4800, {{0, On(60, 0.1f)}}).l[3600]) == doctest::Approx(0.5).epsilon(0.01));
}

TEST_CASE("audition plays the root key once; no sample means silence") {
    Sampler s(MakeSample(4800), kFs);
    s.Prepare(kFs);
    s.Audition();
    const Out o = Play(s, 1000);
    CHECK(std::fabs(o.r[500]) > 0.1f);
    CHECK(s.Playhead() > 0.0f);

    Sampler none(nullptr, kFs);
    none.Prepare(kFs);
    none.Audition();
    const Out n = Play(none, 1000, {{0, On(60)}});
    CHECK(LastNonZero(n.l) == 0);
    CHECK(n.l[0] == 0.0f);
}

} // TEST_SUITE
