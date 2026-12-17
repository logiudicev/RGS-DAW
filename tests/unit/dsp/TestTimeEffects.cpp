// Gate, Limiter, Delay and Reverb, measured on real signals; and every
// built-in effect fuzzed with random settings.

#include "rgsdaw/dsp/Delay.h"
#include "rgsdaw/dsp/Dynamics.h"
#include "rgsdaw/dsp/Effect.h"
#include "rgsdaw/dsp/Reverb.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <random>
#include <vector>

using namespace rgsdaw::dsp;

namespace {

constexpr double kFs = 48000.0;
constexpr double kPi = 3.14159265358979323846;
constexpr std::uint32_t kBlock = 256;

struct Stereo {
    std::vector<float> l, r;
    explicit Stereo(std::size_t n = 0) : l(n, 0.0f), r(n, 0.0f) {}
    std::size_t size() const { return l.size(); }
};

// Runs the whole buffer through in blocks (the last one may be short).
void Run(Effect& fx, Stereo& s, std::uint32_t block = kBlock) {
    for (std::size_t at = 0; at < s.size(); at += block) {
        const auto n = static_cast<std::uint32_t>(std::min<std::size_t>(block, s.size() - at));
        fx.Process(s.l.data() + at, s.r.data() + at, n);
    }
}

Stereo Sine(double freq, double seconds, float amp) {
    Stereo s(static_cast<std::size_t>(seconds * kFs));
    for (std::size_t i = 0; i < s.size(); ++i) s.l[i] = s.r[i] = amp * static_cast<float>(std::sin(2 * kPi * freq * static_cast<double>(i) / kFs));
    return s;
}

float Peak(const std::vector<float>& v, std::size_t from = 0, std::size_t to = SIZE_MAX) {
    float p = 0.0f;
    for (std::size_t i = from; i < std::min(to, v.size()); ++i) p = std::max(p, std::fabs(v[i]));
    return p;
}

std::size_t PeakIndex(const std::vector<float>& v, std::size_t from = 0, std::size_t to = SIZE_MAX) {
    std::size_t at = from;
    for (std::size_t i = from; i < std::min(to, v.size()); ++i) {
        if (std::fabs(v[i]) > std::fabs(v[at])) at = i;
    }
    return at;
}

void Set(Effect& fx, std::string_view id, float v) {
    const int i = fx.FindParam(id);
    REQUIRE(i >= 0);
    fx.SetParam(static_cast<std::size_t>(i), v);
}

} // namespace

TEST_SUITE("dsp/TimeEffects") {

// --- Gate ----------------------------------------------------------------------

TEST_CASE("gate: passes what's over the threshold, closes to the range after hold and release") {
    Gate g;
    g.Prepare(kFs, kBlock);
    Set(g, "threshold", -30.0f);
    Set(g, "range", -60.0f);
    Set(g, "hold", 10.0f);
    Set(g, "release", 20.0f);
    // 0.2 s at -12 dBFS, then 0.5 s at -50 dBFS (under the threshold).
    Stereo s = Sine(1000.0, 0.7, 0.25f);
    const auto loudEnd = static_cast<std::size_t>(0.2 * kFs);
    for (std::size_t i = loudEnd; i < s.size(); ++i) {
        s.l[i] *= 0.0126f;
        s.r[i] *= 0.0126f;
    }
    Run(g, s);
    CHECK(static_cast<double>(Peak(s.l, loudEnd - 4800, loudEnd)) == doctest::Approx(0.25).epsilon(0.02)); // open: unity
    // Quiet part, once hold (10 ms) and release (20 ms, x5 to settle) are over: 60 dB down.
    const float quiet = Peak(s.l, loudEnd + static_cast<std::size_t>(0.2 * kFs));
    CHECK(20.0 * std::log10(static_cast<double>(quiet) / (0.25 * 0.0126)) == doctest::Approx(-60.0).epsilon(0.05));
    CHECK(g.TakeMeter(0) < -55.0f);
}

TEST_CASE("gate: a level between its open and close points keeps it open (no chatter)") {
    Gate g;
    g.Prepare(kFs, kBlock);
    Set(g, "threshold", -20.0f);
    Set(g, "hold", 0.0f);
    Stereo s = Sine(500.0, 0.5, 0.2f); // -14 dBFS: opens
    for (std::size_t i = static_cast<std::size_t>(0.1 * kFs); i < s.size(); ++i) {
        s.l[i] *= 0.6f; // then -18.4 dBFS: under the threshold, over the close point (-23)
        s.r[i] *= 0.6f;
    }
    Run(g, s);
    CHECK(static_cast<double>(Peak(s.l, s.size() - 4800)) == doctest::Approx(0.12).epsilon(0.02));
}

// --- Limiter ---------------------------------------------------------------------

TEST_CASE("limiter: nothing gets over the ceiling, even a hard transient") {
    Limiter lim;
    lim.Prepare(kFs, kBlock);
    Set(lim, "ceiling", -1.0f);
    Set(lim, "input", 6.0f);
    std::mt19937 rng(7);
    std::uniform_real_distribution<float> noise(-1.0f, 1.0f);
    Stereo s(static_cast<std::size_t>(kFs));
    for (std::size_t i = 0; i < s.size(); ++i) {
        s.l[i] = 0.5f * noise(rng);
        s.r[i] = 0.5f * noise(rng);
    }
    s.l[20000] = 4.0f; // +12 dBFS spike
    Run(lim, s);
    const float ceiling = std::pow(10.0f, -1.0f / 20.0f);
    CHECK(Peak(s.l) <= ceiling + 1e-6f);
    CHECK(Peak(s.r) <= ceiling + 1e-6f);
    CHECK(lim.TakeMeter(0) < -10.0f);
}

TEST_CASE("limiter: under the ceiling it only delays, by its reported latency") {
    Limiter lim;
    lim.Prepare(kFs, kBlock);
    Stereo s(4096);
    s.l[100] = s.r[100] = 0.5f;
    Run(lim, s);
    const std::size_t at = PeakIndex(s.l);
    CHECK(at == 100 + lim.LatencyFrames());
    CHECK(static_cast<double>(s.l[at]) == doctest::Approx(0.5).epsilon(0.001));
    CHECK(lim.LatencyFrames() == static_cast<std::uint32_t>(std::lround(Limiter::kLookaheadSeconds * kFs)) - 1);
}

TEST_CASE("limiter: bypassed, it delays just the same, so compensation never shifts") {
    Limiter lim;
    lim.Prepare(kFs, kBlock);
    CHECK(lim.LatencyAt(128) == lim.LatencyFrames());
    // Bypass from the start (one switching block, then fully bypassed).
    lim.SetBypass(true);
    Stereo warm(kBlock);
    Run(lim, warm);
    Stereo s(4096);
    s.l[100] = s.r[100] = 0.5f;
    Run(lim, s);
    CHECK(PeakIndex(s.l) == 100 + lim.LatencyFrames());
    // Switching back in the middle of the signal: still one click, same place.
    Stereo t(4096);
    t.l[1000] = t.r[1000] = 0.5f;
    Stereo first(512);
    std::copy(t.l.begin(), t.l.begin() + 512, first.l.begin());
    std::copy(t.r.begin(), t.r.begin() + 512, first.r.begin());
    Run(lim, first);
    lim.SetBypass(false);
    Stereo rest(4096 - 512);
    std::copy(t.l.begin() + 512, t.l.end(), rest.l.begin());
    std::copy(t.r.begin() + 512, t.r.end(), rest.r.begin());
    Run(lim, rest);
    CHECK(PeakIndex(rest.l) + 512 == 1000 + lim.LatencyFrames());
    CHECK(static_cast<double>(Peak(rest.l)) == doctest::Approx(0.5).epsilon(0.001));
}

TEST_CASE("limiter: the gain comes down before the peak arrives, smoothly") {
    Limiter lim;
    lim.Prepare(kFs, kBlock);
    Set(lim, "ceiling", -6.0f);
    Stereo s = Sine(100.0, 0.3, 0.25f);
    const std::size_t burst = static_cast<std::size_t>(0.15 * kFs);
    for (std::size_t i = burst; i < s.size(); ++i) {
        s.l[i] *= 4.0f; // jumps to 0 dBFS
        s.r[i] *= 4.0f;
    }
    Run(lim, s);
    const float ceiling = std::pow(10.0f, -6.0f / 20.0f);
    CHECK(Peak(s.l) <= ceiling + 1e-6f);
    // A 100 Hz sine stays a sine: no sample-to-sample jump bigger than the
    // sine's own slope allows (a hard clip or a gain step would show).
    float largest = 0.0f;
    for (std::size_t i = 1; i < s.size(); ++i) largest = std::max(largest, std::fabs(s.l[i] - s.l[i - 1]));
    CHECK(largest < static_cast<float>(2 * kPi * 100.0 / kFs) * 1.05f);
}

// --- Delay -----------------------------------------------------------------------

TEST_CASE("delay: an echo at the set time, and the next one at the feedback level") {
    Delay d;
    d.Prepare(kFs, kBlock);
    Set(d, "sync", 0.0f);
    Set(d, "time", 100.0f);
    Set(d, "feedback", 50.0f);
    Set(d, "mix", 100.0f); // echoes only
    Set(d, "lowcut", 20.0f);
    Set(d, "highcut", 20000.0f);
    d.Reset();
    Stereo s(static_cast<std::size_t>(0.35 * kFs));
    s.l[0] = s.r[0] = 1.0f;
    Run(d, s);
    const auto t = static_cast<std::size_t>(0.1 * kFs);
    CHECK(Peak(s.l, 0, t - 50) < 0.01f); // nothing before the first echo
    const std::size_t first = PeakIndex(s.l, t - 50, t + 50);
    const std::size_t second = PeakIndex(s.l, 2 * t - 50, 2 * t + 50);
    CHECK(first >= t - 2);
    CHECK(first <= t + 2);
    CHECK(second >= 2 * t - 4);
    CHECK(second <= 2 * t + 4);
    CHECK(static_cast<double>(std::fabs(s.l[second]) / std::fabs(s.l[first])) == doctest::Approx(0.5).epsilon(0.05));
}

TEST_CASE("delay: synced to the tempo") {
    Delay d;
    d.Prepare(kFs, kBlock);
    d.SetTempo(120.0);
    Set(d, "division", 5.0f); // 1/8
    CHECK(Delay::DivisionBeats(5) == 0.5);
    CHECK(d.DelaySeconds() == doctest::Approx(0.25));
    d.SetTempo(90.0);
    Set(d, "division", 7.0f); // 1/8 dotted
    CHECK(d.DelaySeconds() == doctest::Approx(0.5));
    // Echoes until 60 dB down: at 50% that's 1 + 10 repeats.
    Set(d, "feedback", 50.0f);
    CHECK(d.TailFrames() == static_cast<std::uint32_t>(11 * 0.5 * kFs));
}

TEST_CASE("delay: ping-pong bounces left, right, left") {
    Delay d;
    d.Prepare(kFs, kBlock);
    Set(d, "sync", 0.0f);
    Set(d, "time", 50.0f);
    Set(d, "feedback", 60.0f);
    Set(d, "pingpong", 1.0f);
    Set(d, "mix", 100.0f);
    d.Reset();
    Stereo s(static_cast<std::size_t>(0.2 * kFs));
    s.l[0] = s.r[0] = 1.0f;
    Run(d, s);
    const auto t = static_cast<std::size_t>(0.05 * kFs);
    auto around = [&](const std::vector<float>& v, std::size_t c) { return Peak(v, c - 100, c + 100); };
    CHECK(around(s.l, t) > 0.3f);
    CHECK(around(s.r, t) < 0.01f);
    CHECK(around(s.r, 2 * t) > 0.15f);
    CHECK(around(s.l, 2 * t) < 0.01f);
    CHECK(around(s.l, 3 * t) > 0.08f);
}

TEST_CASE("delay: changing the time glides, it doesn't click") {
    Delay d;
    d.Prepare(kFs, kBlock);
    Set(d, "sync", 0.0f);
    Set(d, "time", 200.0f);
    Set(d, "feedback", 0.0f); // one echo, so the level is the sine's
    Set(d, "mix", 100.0f);
    d.Reset();
    Stereo s = Sine(220.0, 1.0, 0.5f);
    const std::size_t half = s.size() / 2;
    for (std::size_t at = 0; at < s.size(); at += kBlock) {
        if (at == half - half % kBlock) Set(d, "time", 50.0f);
        d.Process(s.l.data() + at, s.r.data() + at, static_cast<std::uint32_t>(std::min<std::size_t>(kBlock, s.size() - at)));
    }
    float largest = 0.0f;
    for (std::size_t i = static_cast<std::size_t>(0.25 * kFs); i < s.size(); ++i) largest = std::max(largest, std::fabs(s.l[i] - s.l[i - 1]));
    // A 220 Hz sine at 0.5 moves at most ~0.0144 per sample; the glide bends
    // the pitch at most 1.5x (~0.0216), a click would jump far more.
    CHECK(largest < 0.023f);
}

// --- Reverb ----------------------------------------------------------------------

TEST_CASE("reverb: the tail decays at the set time (RT60, measured from the impulse response)") {
    for (const float decayMs : {800.0f, 2500.0f}) {
        CAPTURE(decayMs);
        Reverb rv;
        rv.Prepare(kFs, kBlock);
        Set(rv, "decay", decayMs);
        Set(rv, "damping", 20000.0f);
        Set(rv, "lowcut", 20.0f);
        Set(rv, "predelay", 0.0f);
        Set(rv, "mix", 100.0f);
        rv.Reset();
        Stereo s(static_cast<std::size_t>((decayMs / 1000.0f + 0.5f) * static_cast<float>(kFs)));
        s.l[0] = s.r[0] = 1.0f;
        Run(rv, s);
        // Schroeder integration: energy left after each sample, in dB; the
        // time from -5 to -25 dB, times 3, is the RT60.
        std::vector<double> left(s.size() + 1, 0.0);
        for (std::size_t i = s.size(); i-- > 0;) left[i] = left[i + 1] + static_cast<double>(s.l[i] * s.l[i] + s.r[i] * s.r[i]);
        auto timeAt = [&](double db) {
            for (std::size_t i = 0; i < s.size(); ++i) {
                if (10.0 * std::log10(left[i] / left[0]) <= db) return static_cast<double>(i) / kFs;
            }
            return 1e9;
        };
        const double rt60 = (timeAt(-25.0) - timeAt(-5.0)) * 3.0;
        CHECK(rt60 == doctest::Approx(static_cast<double>(decayMs) / 1000.0).epsilon(0.2));
    }
}

TEST_CASE("reverb: after its tail time the tail is gone; width 0 is mono") {
    Reverb rv;
    rv.Prepare(kFs, kBlock);
    Set(rv, "decay", 1000.0f);
    Set(rv, "predelay", 30.0f);
    Set(rv, "width", 0.0f);
    Set(rv, "mix", 100.0f);
    rv.Reset();
    Stereo s(rv.TailFrames() + 4800);
    for (std::size_t i = 0; i < 4800; ++i) s.l[i] = s.r[i] = 0.5f * static_cast<float>(std::sin(2 * kPi * 300.0 * static_cast<double>(i) / kFs));
    Run(rv, s);
    const float loudest = Peak(s.l);
    CHECK(loudest > 0.01f);
    CHECK(Peak(s.l, s.size() - 2400) < loudest * 0.001f); // -60 dB
    CHECK(s.l == s.r);
    // Pre-delay: nothing comes out for the first 30 ms (the diffusers add a little more).
    CHECK(Peak(s.l, 0, static_cast<std::size_t>(0.03 * kFs)) == 0.0f);
}

TEST_CASE("reverb: the longest decay on loud noise stays bounded") {
    Reverb rv;
    rv.Prepare(kFs, kBlock);
    Set(rv, "decay", 20000.0f);
    Set(rv, "diffusion", 100.0f);
    Set(rv, "mix", 100.0f);
    std::mt19937 rng(3);
    std::uniform_real_distribution<float> noise(-1.0f, 1.0f);
    Stereo s(static_cast<std::size_t>(4 * kFs));
    for (std::size_t i = 0; i < s.size(); ++i) {
        s.l[i] = noise(rng);
        s.r[i] = noise(rng);
    }
    Run(rv, s);
    for (float v : s.l) REQUIRE(std::isfinite(v));
    CHECK(Peak(s.l) < 8.0f); // a long reverb builds up, but never runs away
}

// --- All of them -----------------------------------------------------------------

TEST_CASE("every effect: defaults in range, silence stays silent, random settings never blow up") {
    std::mt19937 rng(11);
    std::uniform_real_distribution<float> unit(0.0f, 1.0f);
    std::uniform_real_distribution<float> noise(-1.0f, 1.0f);
    for (const EffectType& type : EffectTypes()) {
        CAPTURE(type.id);
        auto fx = CreateEffect(type.id);
        REQUIRE(fx);
        CHECK(std::string_view(fx->TypeId()) == type.id);
        const auto params = fx->Params();
        REQUIRE(params.size() <= kMaxEffectParams);
        for (std::size_t i = 0; i < params.size(); ++i) {
            CAPTURE(params[i].id);
            CHECK(params[i].def >= params[i].min);
            CHECK(params[i].def <= params[i].max);
            CHECK(fx->GetParam(i) == params[i].def);
            CHECK(fx->FindParam(params[i].id) == static_cast<int>(i));
        }
        fx->Prepare(kFs, kBlock);
        // Silence in, silence out (a gate's or limiter's delay included).
        Stereo quiet(static_cast<std::size_t>(kFs / 2));
        Run(*fx, quiet);
        CHECK(Peak(quiet.l) == 0.0f);
        CHECK(Peak(quiet.r) == 0.0f);
        // Loud noise with every parameter jumping somewhere new each block,
        // blocks of odd sizes, and bypass flicking: finite and sane.
        Stereo s(static_cast<std::size_t>(kFs * 2));
        for (std::size_t i = 0; i < s.size(); ++i) {
            s.l[i] = noise(rng);
            s.r[i] = noise(rng);
        }
        std::size_t at = 0;
        int blockNo = 0;
        while (at < s.size()) {
            for (std::size_t p = 0; p < params.size(); ++p) {
                const ParamInfo& info = params[p];
                fx->SetParam(p, info.min + unit(rng) * (info.max - info.min));
            }
            fx->SetTempo(60.0 + 140.0 * static_cast<double>(unit(rng)));
            fx->SetBypass(blockNo % 7 == 3);
            const auto n = static_cast<std::uint32_t>(std::min<std::size_t>(1 + (rng() % kBlock), s.size() - at));
            fx->Process(s.l.data() + at, s.r.data() + at, n);
            at += n;
            ++blockNo;
        }
        bool finite = true;
        for (std::size_t i = 0; i < s.size(); ++i) finite = finite && std::isfinite(s.l[i]) && std::isfinite(s.r[i]);
        CHECK(finite);
        CHECK(Peak(s.l) < 64.0f); // +36 dBFS: an EQ at +24 dB on noise can get loud, nothing runs away
        CHECK(fx->TailFrames() < static_cast<std::uint32_t>(40 * kFs));
    }
}

} // TEST_SUITE
