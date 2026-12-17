#pragma once
// Delay: stereo or ping-pong echoes, in time with the song (1/8, 1/4 dotted,
// ...) or in milliseconds, with low and high cut in the feedback so repeats
// darken and thin out like tape. Changing the time glides (a pitch bend, as
// on a hardware delay) rather than clicking.

#include "rgsdaw/dsp/Biquad.h"
#include "rgsdaw/dsp/Effect.h"

#include <vector>

namespace rgsdaw::dsp {

class Delay final : public Effect {
public:
    enum Param : std::size_t { kSync, kDivision, kTime, kFeedback, kPingPong, kLowCut, kHighCut, kMix, kCount };
    static constexpr double kMaxSeconds = 4.0;

    Delay();
    const char* TypeId() const noexcept override { return "delay"; }
    const char* Name() const noexcept override { return "Delay"; }
    std::span<const ParamInfo> Params() const noexcept override;
    void Reset() noexcept override;
    std::uint32_t TailFrames() const noexcept override;

    // The delay time in seconds the parameters ask for now (synced: from the tempo).
    double DelaySeconds() const noexcept;
    // Length of a division in beats (quarter notes): 1/8 = 0.5, 1/4 dotted = 1.5.
    static double DivisionBeats(int division) noexcept;

protected:
    void OnPrepare(double sampleRate, std::uint32_t maxFrames) override;
    void ProcessBlock(float* left, float* right, std::uint32_t frames) noexcept override;

private:
    std::vector<float> lineL_, lineR_;
    std::size_t write_ = 0;
    double delay_ = 0.0;   // smoothed, in samples
    double mix_ = 0.0;     // smoothed
    BiquadState lcL_, lcR_, hcL_, hcR_;
    float lastLow_ = -1.0f, lastHigh_ = -1.0f;
    BiquadCoefs lc_{}, hc_{};
};

} // namespace rgsdaw::dsp
