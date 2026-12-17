#pragma once
// Reverb: an 8-line feedback delay network (Householder mixing) fed through
// input diffusers, with pre-delay, decay time (RT60), high-frequency damping,
// a low cut and width on the wet signal. The lines' read points drift slowly
// so long tails don't ring metallic.

#include "rgsdaw/dsp/Biquad.h"
#include "rgsdaw/dsp/Effect.h"

#include <array>
#include <vector>

namespace rgsdaw::dsp {

class Reverb final : public Effect {
public:
    enum Param : std::size_t { kPreDelay, kDecay, kDamping, kLowCut, kDiffusion, kWidth, kMix, kCount };
    static constexpr int kLines = 8;
    static constexpr int kDiffusers = 4;

    Reverb();
    const char* TypeId() const noexcept override { return "reverb"; }
    const char* Name() const noexcept override { return "Reverb"; }
    std::span<const ParamInfo> Params() const noexcept override;
    void Reset() noexcept override;
    std::uint32_t TailFrames() const noexcept override;

protected:
    void OnPrepare(double sampleRate, std::uint32_t maxFrames) override;
    void ProcessBlock(float* left, float* right, std::uint32_t frames) noexcept override;

private:
    struct Line {
        std::vector<float> buf;
        std::size_t pos = 0;
        double length = 0.0;   // samples (centre of the drift)
        double lp = 0.0;       // damping filter state
        double phase = 0.0;    // drift LFO
        double rate = 0.0;     // radians per sample
    };
    struct Diffuser {
        std::vector<float> buf;
        std::size_t pos = 0;
    };
    std::array<Line, kLines> lines_;
    std::array<Diffuser, kDiffusers> diffusers_;
    std::vector<float> pre_;
    std::size_t prePos_ = 0;
    double depth_ = 0.0;       // drift depth in samples
    double mix_ = 0.0;         // smoothed
    BiquadState lcL_, lcR_;
    float lastLow_ = -1.0f;
    BiquadCoefs lc_{};
};

} // namespace rgsdaw::dsp
