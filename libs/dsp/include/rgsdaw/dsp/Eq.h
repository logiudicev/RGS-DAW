#pragma once
// EQ: low cut, low shelf, three peaks, high shelf, high cut. Bands fade in
// and out when switched, and frequency, gain and width glide (frequency in
// log steps), so moving a band during playback is smooth.

#include "rgsdaw/dsp/Biquad.h"
#include "rgsdaw/dsp/Effect.h"
#include "rgsdaw/dsp/Spectrum.h"

namespace rgsdaw::dsp {

class Eq final : public Effect {
public:
    static constexpr int kBands = 7;
    enum Band { LowCut, LowShelf, Peak1, Peak2, Peak3, HighShelf, HighCut };
    // Parameter index of a band's on/freq/gain/q, and the extras after them.
    static constexpr std::size_t On(int band) { return static_cast<std::size_t>(band) * 4; }
    static constexpr std::size_t Freq(int band) { return static_cast<std::size_t>(band) * 4 + 1; }
    static constexpr std::size_t Gain(int band) { return static_cast<std::size_t>(band) * 4 + 2; }
    static constexpr std::size_t Q(int band) { return static_cast<std::size_t>(band) * 4 + 3; }
    static constexpr std::size_t kLowCutSlope = 28; // 0: 12 dB/oct, 1: 24 dB/oct
    static constexpr std::size_t kHighCutSlope = 29;
    static constexpr std::size_t kOutput = 30;      // dB

    Eq();
    const char* TypeId() const noexcept override { return "eq"; }
    const char* Name() const noexcept override { return "EQ"; }
    std::span<const ParamInfo> Params() const noexcept override;
    void Reset() noexcept override;

    // The curve the parameters describe, in dB at `freq` (for drawing).
    double ResponseDb(double freq) const noexcept;
    static FilterType TypeOf(int band) noexcept;
    // Its output, for the editor's spectrum analyser.
    const SpectrumTap& Tap() const noexcept { return tap_; }

protected:
    void OnPrepare(double sampleRate, std::uint32_t maxFrames) override;
    void ProcessBlock(float* left, float* right, std::uint32_t frames) noexcept override;

private:
    struct BandState {
        double freq = 1000.0, gain = 0.0, q = 0.707, amount = 0.0; // smoothed
        BiquadCoefs coefs;
        BiquadState l[2], r[2]; // two stages for 24 dB/oct cuts
        bool designed = false;
    };
    void Smooth(bool snap) noexcept;
    BandState bands_[kBands];
    double output_ = 1.0;
    SpectrumTap tap_;
};

} // namespace rgsdaw::dsp
