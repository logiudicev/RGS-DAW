#pragma once
// Second-order filters from Robert Bristow-Johnson's Audio EQ Cookbook, in
// transposed direct form II with double state.

#include <cstdint>

namespace rgsdaw::dsp {

enum class FilterType : std::uint8_t { LowCut, LowShelf, Peak, HighShelf, HighCut };

struct BiquadCoefs {
    double b0 = 1.0, b1 = 0.0, b2 = 0.0, a1 = 0.0, a2 = 0.0; // a0 normalised to 1
};

// gainDb is used by shelves and peaks; q by all (shelves: slope-like width).
BiquadCoefs DesignBiquad(FilterType type, double sampleRate, double freq, double gainDb, double q) noexcept;

// The filter's exact gain at `freq`, in dB (for drawing curves and for tests).
double MagnitudeDb(const BiquadCoefs& c, double sampleRate, double freq) noexcept;

struct BiquadState {
    double z1 = 0.0, z2 = 0.0;
    float Process(float x, const BiquadCoefs& c) noexcept {
        const auto in = static_cast<double>(x);
        const double out = c.b0 * in + z1;
        z1 = c.b1 * in - c.a1 * out + z2;
        z2 = c.b2 * in - c.a2 * out;
        return static_cast<float>(out);
    }
    void Reset() noexcept { z1 = z2 = 0.0; }
};

} // namespace rgsdaw::dsp
