// The analyser behind the EQ window: tap, FFT, levels.

#include "rgsdaw/dsp/Eq.h"
#include "rgsdaw/dsp/Spectrum.h"

#include <doctest/doctest.h>

#include <cmath>
#include <vector>

using namespace rgsdaw::dsp;

namespace {
constexpr double kFs = 48000.0;
constexpr double kPi = 3.14159265358979323846;

void Feed(SpectrumTap& tap, double hz, float amp, std::uint32_t frames, std::uint32_t offset = 0) {
    std::vector<float> l(frames);
    for (std::uint32_t i = 0; i < frames; ++i) l[i] = amp * static_cast<float>(std::sin(2.0 * kPi * hz * (i + offset) / kFs));
    tap.Write(l.data(), l.data(), frames);
}
} // namespace

TEST_SUITE("dsp/Spectrum") {

TEST_CASE("the FFT of a sine has one peak at its bin") {
    std::vector<std::complex<float>> a(64);
    for (std::size_t i = 0; i < 64; ++i) a[i] = {static_cast<float>(std::cos(2.0 * kPi * 5.0 * static_cast<double>(i) / 64.0)), 0.0f};
    Fft(a);
    CHECK(std::abs(a[5]) == doctest::Approx(32.0f).epsilon(0.001));
    CHECK(std::abs(a[59]) == doctest::Approx(32.0f).epsilon(0.001));
    CHECK(std::abs(a[6]) < 1e-3f);
    CHECK(std::abs(a[0]) < 1e-3f);
}

TEST_CASE("the tap keeps the latest audio, oldest first") {
    SpectrumTap tap;
    std::vector<float> out(4);
    CHECK(!tap.Latest(out.data(), 4));
    for (int block = 0; block < 5; ++block) {
        std::vector<float> l(3000), r(3000);
        for (int i = 0; i < 3000; ++i) l[static_cast<std::size_t>(i)] = r[static_cast<std::size_t>(i)] = static_cast<float>(block * 3000 + i);
        tap.Write(l.data(), r.data(), 3000);
    }
    REQUIRE(tap.Latest(out.data(), 4));
    CHECK(out == std::vector<float>{14996.0f, 14997.0f, 14998.0f, 14999.0f});
    CHECK(tap.Written() == 15000);
}

TEST_CASE("a sine shows at its frequency and level, then falls away") {
    SpectrumTap tap;
    SpectrumView view;
    Feed(tap, 1000.0, 0.5f, 8192);
    CHECK(view.Update(tap, kFs, 0.0));
    CHECK(view.LevelDb(1000.0) <= -6.0f + 0.05f); // 0.5: -6 dB, less up to 1.5 dB between bins
    CHECK(view.LevelDb(1000.0) >= -7.5f);
    CHECK(view.LevelDb(200.0) < -40.0f);
    CHECK(view.LevelDb(5000.0) < -40.0f);
    // Nothing new: it falls at 24 dB/s.
    view.Update(tap, kFs, 0.5);
    CHECK(view.LevelDb(1000.0) <= -18.0f + 0.05f);
    CHECK(view.LevelDb(1000.0) >= -19.5f);
    for (int i = 0; i < 10; ++i) view.Update(tap, kFs, 0.5);
    CHECK(!view.Update(tap, kFs, 0.5)); // all at the floor: nothing to draw
}

TEST_CASE("low notes read right too, where points are closer than bins") {
    SpectrumTap tap;
    SpectrumView view;
    Feed(tap, 60.0, 0.5f, 8192);
    view.Update(tap, kFs, 0.0);
    CHECK(view.LevelDb(60.0) <= -6.0f + 0.05f);
    CHECK(view.LevelDb(60.0) >= -7.5f);
    CHECK(view.LevelDb(30.0) < -20.0f);
}

TEST_CASE("the EQ feeds its output to the tap: a cut band shows as a dip") {
    Eq eq;
    eq.Prepare(kFs, 512);
    eq.SetParam(Eq::On(Eq::Peak2), 1.0f);
    eq.SetParam(Eq::Freq(Eq::Peak2), 1000.0f);
    eq.SetParam(Eq::Gain(Eq::Peak2), -12.0f);
    eq.Reset();
    std::vector<float> l(512), r(512);
    std::uint32_t at = 0;
    SpectrumView view;
    for (int block = 0; block < 40; ++block) {
        for (std::uint32_t i = 0; i < 512; ++i) {
            const double t = (at + i) / kFs;
            l[i] = r[i] = static_cast<float>(0.25 * std::sin(2.0 * kPi * 1000.0 * t) + 0.25 * std::sin(2.0 * kPi * 8000.0 * t));
        }
        at += 512;
        eq.Process(l.data(), r.data(), 512);
    }
    view.Update(eq.Tap(), kFs, 0.0);
    const float high = view.LevelDb(8000.0), low = view.LevelDb(1000.0);
    CHECK(high <= -12.0f + 0.3f); // 0.25: -12 dB, untouched (less up to 1.5 dB between bins)
    CHECK(high >= -13.6f);
    CHECK(low <= -24.0f + 0.3f);  // cut 12 dB more
    CHECK(low >= -25.6f);
}

} // TEST_SUITE
