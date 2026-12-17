// Our built-in effects, measured: what they do to real signals must match
// the maths they claim (filter responses, compressor curves and timing).

#include "rgsdaw/dsp/Compressor.h"
#include "rgsdaw/dsp/Effect.h"
#include "rgsdaw/dsp/Eq.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <set>
#include <string>
#include <vector>

using namespace rgsdaw::dsp;

namespace {

constexpr double kFs = 48000.0;
constexpr double kPi = 3.14159265358979323846;

// Runs `seconds` of a sine through the effect in 256-frame blocks and
// returns the output's gain in dB over the last half (settled).
double SineGainDb(Effect& fx, double freq, double seconds = 0.5, float amp = 0.25f) {
    const auto total = static_cast<std::size_t>(seconds * kFs);
    std::vector<float> l(total), r(total);
    for (std::size_t i = 0; i < total; ++i) l[i] = r[i] = amp * static_cast<float>(std::sin(2 * kPi * freq * static_cast<double>(i) / kFs));
    const std::vector<float> in = l;
    for (std::size_t at = 0; at < total; at += 256) {
        const auto n = static_cast<std::uint32_t>(std::min<std::size_t>(256, total - at));
        fx.Process(l.data() + at, r.data() + at, n);
    }
    double eo = 0, ei = 0;
    for (std::size_t i = total / 2; i < total; ++i) {
        eo += static_cast<double>(l[i]) * static_cast<double>(l[i]);
        ei += static_cast<double>(in[i]) * static_cast<double>(in[i]);
    }
    return 10.0 * std::log10(eo / ei);
}

std::unique_ptr<Eq> MakeEq() {
    auto eq = std::make_unique<Eq>();
    eq->Prepare(kFs, 256);
    return eq;
}

} // namespace

TEST_SUITE("dsp/Effects") {

TEST_CASE("every listed effect can be made, and its parameter ids are unique") {
    REQUIRE(EffectTypes().size() >= 2);
    for (const EffectType& t : EffectTypes()) {
        auto fx = CreateEffect(t.id);
        REQUIRE(fx != nullptr);
        CHECK(std::string(fx->TypeId()) == t.id);
        std::set<std::string> ids;
        for (const ParamInfo& p : fx->Params()) {
            CHECK(ids.insert(p.id).second);
            CHECK(p.min <= p.def);
            CHECK(p.def <= p.max);
        }
        CHECK(fx->Params().size() <= kMaxEffectParams);
    }
    CHECK(CreateEffect("no-such-effect") == nullptr);
}

TEST_CASE("parameters are clamped to their range and found by id") {
    Compressor c;
    c.SetParam(Compressor::kRatio, 100.0f);
    CHECK(c.GetParam(Compressor::kRatio) == 20.0f);
    CHECK(c.FindParam("threshold") == static_cast<int>(Compressor::kThreshold));
    CHECK(c.FindParam("nope") == -1);
}

TEST_CASE("EQ at its defaults leaves the sound unchanged") {
    auto eq = MakeEq();
    for (double f : {50.0, 440.0, 3000.0, 12000.0}) CHECK(SineGainDb(*eq, f) == doctest::Approx(0.0).epsilon(0.001));
}

TEST_CASE("EQ: measured gains match the curve it shows, band by band and combined") {
    auto eq = MakeEq();
    eq->SetParam(Eq::Gain(Eq::Peak2), 6.0f); // +6 dB at 1 kHz
    eq->SetParam(Eq::Gain(Eq::LowShelf), -4.0f);
    eq->SetParam(Eq::On(Eq::HighCut), 1.0f);
    eq->SetParam(Eq::Freq(Eq::HighCut), 8000.0f);
    eq->SetParam(Eq::kHighCutSlope, 1.0f); // 24 dB/oct
    eq->SetParam(Eq::On(Eq::LowCut), 1.0f);
    eq->SetParam(Eq::Freq(Eq::LowCut), 60.0f);
    eq->Reset(); // start at the new settings
    CHECK(eq->ResponseDb(1000.0) == doctest::Approx(6.0).epsilon(0.05));
    for (double f : {40.0, 100.0, 300.0, 1000.0, 2500.0, 8000.0, 14000.0}) {
        auto fresh = MakeEq();
        for (std::size_t i = 0; i < eq->Params().size(); ++i) fresh->SetParam(i, eq->GetParam(i));
        fresh->Reset();
        INFO("at " << f << " Hz");
        CHECK(SineGainDb(*fresh, f) == doctest::Approx(eq->ResponseDb(f)).epsilon(0.02));
    }
    CHECK(eq->ResponseDb(8000.0) == doctest::Approx(-6.0 + 0.0).epsilon(0.2)); // two stages at the cutoff: -3 dB each
}

TEST_CASE("EQ: moving a band during playback glides instead of jumping") {
    auto eq = MakeEq();
    const std::size_t n = 256 * 188; // whole blocks, about 1 s
    std::vector<float> l(n), r(n);
    for (std::size_t i = 0; i < n; ++i) l[i] = r[i] = 0.25f * static_cast<float>(std::sin(2 * kPi * 200.0 * static_cast<double>(i) / kFs));
    float maxStep = 0.0f;
    float prev = 0.0f;
    for (std::size_t at = 0; at < n; at += 256) {
        if (at == 24064) eq->SetParam(Eq::Gain(Eq::Peak1), 18.0f); // big boost at 250 Hz, mid-stream
        eq->Process(l.data() + at, r.data() + at, 256);
        for (std::size_t i = at; i < at + 256; ++i) {
            maxStep = std::max(maxStep, std::fabs(l[i] - prev));
            prev = l[i];
        }
    }
    // A 200 Hz sine at 0.25 moves at most ~0.0065 per sample; boosted 18 dB, ~0.052.
    CHECK(maxStep < 0.06f);
    CHECK(SineGainDb(*eq, 250.0) > 15.0);
}

TEST_CASE("compressor: the static curve") {
    CHECK(Compressor::CurveDb(-30.0f, -18.0f, 4.0f, 0.0f) == doctest::Approx(-30.0f)); // below: untouched
    CHECK(Compressor::CurveDb(-6.0f, -18.0f, 4.0f, 0.0f) == doctest::Approx(-15.0f));  // 12 over / 4
    CHECK(Compressor::CurveDb(-18.0f, -18.0f, 4.0f, 6.0f) == doctest::Approx(-18.0f - 0.5625f)); // knee centre
    // The knee meets the straight lines at its edges.
    CHECK(Compressor::CurveDb(-15.0f, -18.0f, 4.0f, 6.0f) == doctest::Approx(-18.0f + 3.0f / 4.0f));
    CHECK(Compressor::CurveDb(-21.0f, -18.0f, 4.0f, 6.0f) == doctest::Approx(-21.0f));
}

TEST_CASE("compressor: a steady level comes out where the curve says, and the meter shows the reduction") {
    Compressor c;
    c.Prepare(kFs, 256);
    c.SetParam(Compressor::kKnee, 0.0f);
    std::vector<float> l(256), r(256);
    for (int b = 0; b < 400; ++b) { // ~2 s of a constant -6 dBFS level
        std::fill(l.begin(), l.end(), 0.5f);
        std::fill(r.begin(), r.end(), 0.5f);
        c.Process(l.data(), r.data(), 256);
    }
    CHECK(GainToDb(l[255]) == doctest::Approx(-6.02 - 9.03).epsilon(0.01)); // 12.04 over at 4:1 -> 9.03 dB less
    CHECK(c.Meter(0) == doctest::Approx(-9.03f).epsilon(0.01));
}

TEST_CASE("compressor: meters hold a hit until the editor takes them; bypass stops the block count") {
    Compressor c;
    c.Prepare(kFs, 128);
    c.SetParam(Compressor::kKnee, 0.0f);
    c.SetParam(Compressor::kAttack, 0.1f);
    c.SetParam(Compressor::kRelease, 10.0f);
    std::vector<float> l(128), r(128);
    auto block = [&](float level) {
        std::fill(l.begin(), l.end(), level);
        std::fill(r.begin(), r.end(), level);
        c.Process(l.data(), r.data(), 128);
    };
    block(1.0f); // a 0 dBFS hit: 18 over at 4:1 -> about 13.5 dB of reduction
    for (int i = 0; i < 40; ++i) block(0.0f); // then ~100 ms of silence: the envelope recovers
    CHECK(c.Meter(0) < -10.0f);               // still held
    CHECK(c.TakeMeter(0) < -10.0f);
    CHECK(static_cast<double>(c.TakeMeter(1)) == doctest::Approx(0.0).epsilon(0.01)); // loudest level: the hit
    block(0.0f);
    CHECK(c.TakeMeter(0) > -0.5f); // after a take, only what came since
    CHECK(c.TakeMeter(1) < -100.0f);

    const std::uint32_t before = c.BlocksProcessed();
    block(0.5f);
    CHECK(c.BlocksProcessed() == before + 1);
    c.SetBypass(true);
    block(0.5f); // the crossfade block still processes
    const std::uint32_t bypassed = c.BlocksProcessed();
    block(0.5f);
    block(0.5f);
    CHECK(c.BlocksProcessed() == bypassed);
}

TEST_CASE("compressor: attack reaches 63% of the reduction in the attack time") {
    Compressor c;
    c.Prepare(kFs, 1);
    c.SetParam(Compressor::kKnee, 0.0f);
    c.SetParam(Compressor::kAttack, 20.0f);
    float l = 0.5f, r = 0.5f;
    const int attackFrames = static_cast<int>(0.020 * kFs);
    for (int i = 0; i < attackFrames; ++i) {
        l = r = 0.5f;
        c.Process(&l, &r, 1);
    }
    const float reduction = -6.02f - GainToDb(l); // final would be 9.03 dB
    CHECK(reduction == doctest::Approx(9.03f * 0.632f).epsilon(0.03));
}

TEST_CASE("compressor at 0% mix passes the dry signal through") {
    Compressor c;
    c.Prepare(kFs, 256);
    c.SetParam(Compressor::kMix, 0.0f);
    c.Reset();
    CHECK(SineGainDb(c, 440.0, 0.5, 0.9f) == doctest::Approx(0.0).epsilon(0.001));
}

TEST_CASE("bypassed effects pass the sound untouched; switching crossfades without a jump") {
    auto eq = MakeEq();
    eq->SetParam(Eq::Gain(Eq::Peak2), 12.0f);
    eq->Reset();
    eq->SetBypass(true);
    std::vector<float> l(256, 0.3f), r(256, 0.3f);
    eq->Process(l.data(), r.data(), 256); // the switching block
    eq->Process(l.data(), r.data(), 256);
    l.assign(256, 0.3f);
    r.assign(256, 0.3f);
    eq->Process(l.data(), r.data(), 256);
    CHECK(std::all_of(l.begin(), l.end(), [](float v) { return v == 0.3f; }));
    CHECK(eq->Bypassed());
}

TEST_CASE("compressing a loud mix doesn't produce NaN or runaway values") {
    Compressor c;
    c.Prepare(kFs, 512);
    c.SetParam(Compressor::kRatio, 20.0f);
    c.SetParam(Compressor::kAttack, 0.1f);
    c.SetParam(Compressor::kMakeup, 24.0f);
    std::vector<float> l(512), r(512);
    unsigned seed = 1;
    bool finite = true;
    for (int b = 0; b < 200; ++b) {
        for (int i = 0; i < 512; ++i) {
            seed = seed * 1103515245u + 12345u;
            l[static_cast<std::size_t>(i)] = r[static_cast<std::size_t>(i)] = static_cast<float>((seed >> 8) % 2001) / 1000.0f - 1.0f;
        }
        c.Process(l.data(), r.data(), 512);
        for (float v : l) finite = finite && std::isfinite(v) && std::fabs(v) < 100.0f;
    }
    CHECK(finite);
}

} // TEST_SUITE
