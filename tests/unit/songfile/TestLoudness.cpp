// BS.1770 loudness and true peak, checked against EBU Tech 3341 style
// signals, and vocal phrase detection.

#include "rgsdaw/songfile/Loudness.h"

#include <doctest/doctest.h>

#include <cmath>
#include <vector>

using namespace rgsdaw::songfile;

namespace {

constexpr double kRate = 48000.0;
constexpr double kPi = 3.14159265358979323846;

// Stereo sine, the same in both channels, peak level in dBFS.
void AddSine(std::vector<float>& l, std::vector<float>& r, double seconds, double hz, double dbfs, double phase = 0.0) {
    const double amp = std::pow(10.0, dbfs / 20.0);
    const auto n = static_cast<std::size_t>(seconds * kRate);
    for (std::size_t i = 0; i < n; ++i) {
        const auto v = static_cast<float>(amp * std::sin(2.0 * kPi * hz * static_cast<double>(i) / kRate + phase));
        l.push_back(v);
        r.push_back(v);
    }
}

void AddSilence(std::vector<float>& l, std::vector<float>& r, double seconds) {
    const auto n = static_cast<std::size_t>(seconds * kRate);
    l.insert(l.end(), n, 0.0f);
    r.insert(r.end(), n, 0.0f);
}

LoudnessMeter Measure(const std::vector<float>& l, const std::vector<float>& r, double rate = kRate) {
    LoudnessMeter m(rate);
    // In uneven pieces, as a renderer would feed it.
    std::size_t at = 0, piece = 1;
    while (at < l.size()) {
        const std::size_t n = std::min(piece, l.size() - at);
        m.Add(l.data() + at, r.data() + at, n);
        at += n;
        piece = piece * 3 % 4097 + 1;
    }
    return m;
}

} // namespace

TEST_SUITE("songfile/Loudness") {

TEST_CASE("a 1 kHz stereo sine at -23 dBFS reads -23 LUFS (EBU 3341 case 1)") {
    std::vector<float> l, r;
    AddSine(l, r, 20.0, 1000.0, -23.0);
    const auto lufs = Measure(l, r).IntegratedLufs();
    REQUIRE(lufs);
    CHECK(*lufs == doctest::Approx(-23.0).epsilon(0.004)); // within 0.1 LU
    AddSine(l, r, 20.0, 1000.0, -10.0);                     // louder after: the gate keeps the quiet part
    CHECK(*Measure(l, r).IntegratedLufs() > -23.0);
}

TEST_CASE("the same at 44.1 kHz: the filters follow the sample rate") {
    std::vector<float> l, r;
    const double amp = std::pow(10.0, -23.0 / 20.0);
    for (int i = 0; i < 44100 * 20; ++i) {
        const auto v = static_cast<float>(amp * std::sin(2.0 * kPi * 1000.0 * i / 44100.0));
        l.push_back(v);
        r.push_back(v);
    }
    CHECK(*Measure(l, r, 44100.0).IntegratedLufs() == doctest::Approx(-23.0).epsilon(0.004));
}

TEST_CASE("silence is gated out; two levels average by energy (EBU 3341 cases 3 and 4 style)") {
    std::vector<float> l, r;
    AddSilence(l, r, 10.0);
    AddSine(l, r, 10.0, 1000.0, -23.0);
    AddSilence(l, r, 10.0);
    // The six blocks straddling the edges are part tone and pass the gates,
    // pulling the result down slightly, as BS.1770 has it.
    CHECK(*Measure(l, r).IntegratedLufs() == doctest::Approx(-23.0).epsilon(0.008));
    CHECK(*Measure(l, r).IntegratedLufs() < -23.0);

    std::vector<float> l2, r2;
    AddSine(l2, r2, 10.0, 1000.0, -20.0);
    AddSine(l2, r2, 10.0, 1000.0, -30.0);
    // Both parts pass the relative gate (-30 > -22.6 - 10): energy mean.
    const double expected = 10.0 * std::log10((std::pow(10.0, -2.0) + std::pow(10.0, -3.0)) / 2.0);
    CHECK(*Measure(l2, r2).IntegratedLufs() == doctest::Approx(expected).epsilon(0.005));

    std::vector<float> l3, r3;
    AddSine(l3, r3, 10.0, 1000.0, -20.0);
    AddSine(l3, r3, 10.0, 1000.0, -40.0); // 20 dB down: below the relative gate, left out
    CHECK(*Measure(l3, r3).IntegratedLufs() == doctest::Approx(-20.0).epsilon(0.005));
}

TEST_CASE("momentary and short-term follow the last 400 ms and 3 s; reset starts over") {
    std::vector<float> l, r;
    AddSine(l, r, 5.0, 1000.0, -23.0);
    AddSine(l, r, 1.0, 1000.0, -13.0);
    LoudnessMeter m = Measure(l, r);
    REQUIRE(m.MomentaryLufs());
    REQUIRE(m.ShortTermLufs());
    CHECK(*m.MomentaryLufs() == doctest::Approx(-13.0).epsilon(0.01));
    // 1 s at -13 and 2 s at -23 over the last 3 s.
    const double st = 10.0 * std::log10((1.0 * std::pow(10.0, -1.3) + 2.0 * std::pow(10.0, -2.3)) / 3.0);
    CHECK(*m.ShortTermLufs() == doctest::Approx(st).epsilon(0.01));
    m.Reset();
    CHECK(!m.MomentaryLufs());
    CHECK(!m.ShortTermLufs());
    CHECK(!m.IntegratedLufs());
    CHECK(!m.TruePeakDbtp());
    std::vector<float> l2, r2;
    AddSine(l2, r2, 4.0, 1000.0, -30.0);
    m.Add(l2.data(), r2.data(), l2.size());
    CHECK(*m.IntegratedLufs() == doctest::Approx(-30.0).epsilon(0.005));
}

TEST_CASE("pure silence has no loudness and no peak") {
    std::vector<float> l, r;
    AddSilence(l, r, 5.0);
    const LoudnessMeter m = Measure(l, r);
    CHECK(!m.IntegratedLufs());
    CHECK(!m.TruePeakDbtp());
}

TEST_CASE("true peak finds the peak between samples") {
    // A full-scale sine at a quarter of the sample rate, 45 degrees off: every
    // sample is at 0.707, but the waveform reaches 1.0 between them.
    std::vector<float> l, r;
    AddSine(l, r, 1.0, kRate / 4.0, 0.0, kPi / 4.0);
    float samplePeak = 0.0f;
    for (float v : l) samplePeak = std::max(samplePeak, std::fabs(v));
    CHECK(20.0 * std::log10(static_cast<double>(samplePeak)) == doctest::Approx(-3.01).epsilon(0.01));
    const auto tp = Measure(l, r).TruePeakDbtp();
    REQUIRE(tp);
    CHECK(*tp == doctest::Approx(0.0).epsilon(0.5)); // within half a dB
    CHECK(*tp > -0.5);
    // A low sine's true peak is its sample peak.
    std::vector<float> l2, r2;
    AddSine(l2, r2, 1.0, 100.0, -6.0);
    CHECK(*Measure(l2, r2).TruePeakDbtp() == doctest::Approx(-6.0).epsilon(0.01));
}

TEST_CASE("a section's loudness is that of its stems summed") {
    std::vector<float> a, ar, b, br;
    AddSine(a, ar, 10.0, 1000.0, -29.0);
    AddSine(b, br, 10.0, 1000.0, -29.0); // the same signal: sums to +6 dB
    const auto both = MeasureLoudness({&a, &b}, {&ar, &br}, a.size(), kRate);
    REQUIRE(both);
    CHECK(both->integratedLufs == doctest::Approx(-23.0).epsilon(0.005));
    CHECK(both->truePeakDbtp == doctest::Approx(-23.0).epsilon(0.01));
    std::vector<float> s(48000, 0.0f);
    CHECK(!MeasureLoudness({&s}, {&s}, s.size(), kRate));
}

TEST_CASE("vocal phrases are runs of sung bars") {
    // 8 bars of 1 s: sung in bars 1-2 and 5, a quiet reverb-like tail in bar 3,
    // a breath gap inside bar 2.
    const double bar = kRate;
    std::vector<float> l, r;
    AddSilence(l, r, 1.0);                       // bar 0
    AddSine(l, r, 1.4, 300.0, -12.0);            // bar 1, into bar 2
    AddSilence(l, r, 0.1);                       // breath
    AddSine(l, r, 0.5, 300.0, -12.0);            // rest of bar 2
    AddSine(l, r, 1.0, 300.0, -50.0);            // bar 3: tail, 38 dB down
    AddSilence(l, r, 1.0);                       // bar 4
    AddSine(l, r, 0.5, 300.0, -15.0);            // bar 5, half sung
    AddSilence(l, r, 2.5);                       // bars 6-7 and past the end
    const auto phrases = DetectVocalPhrases(l, r, kRate, bar, 8);
    REQUIRE(phrases.size() == 2);
    CHECK(phrases[0] == VocalPhrase{1, 2});
    CHECK(phrases[1] == VocalPhrase{5, 1});
    // Only bars inside the section count.
    CHECK(DetectVocalPhrases(l, r, kRate, bar, 2) == std::vector<VocalPhrase>{{1, 1}});
    // Silence: no phrases.
    std::vector<float> z(48000 * 4, 0.0f);
    CHECK(DetectVocalPhrases(z, z, kRate, bar, 4).empty());
}

} // TEST_SUITE
