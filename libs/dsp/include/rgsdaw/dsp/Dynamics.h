#pragma once
// Gate and Limiter.
//
// Gate: stereo-linked, opens above the threshold and closes 3 dB below it
// (so a level sitting on the threshold doesn't chatter), stays open for the
// hold time, then fades to the range. Meter 0: its gain in dB; meter 1: the
// loudest input level in dB.
//
// Limiter: brickwall with lookahead, so peaks are caught before they arrive
// rather than clipped: output never goes over the ceiling. It delays the
// signal by its lookahead (LatencyFrames). Meter 0: gain reduction in dB.

#include "rgsdaw/dsp/Effect.h"

#include <vector>

namespace rgsdaw::dsp {

class Gate final : public Effect {
public:
    enum Param : std::size_t { kThreshold, kRange, kAttack, kHold, kRelease, kCount };

    Gate();
    const char* TypeId() const noexcept override { return "gate"; }
    const char* Name() const noexcept override { return "Gate"; }
    std::span<const ParamInfo> Params() const noexcept override;
    void Reset() noexcept override;
    bool HasMeters() const noexcept override { return true; }
    float Meter(int which) const noexcept override;
    float TakeMeter(int which) noexcept override;

protected:
    void OnPrepare(double sampleRate, std::uint32_t maxFrames) override;
    void ProcessBlock(float* left, float* right, std::uint32_t frames) noexcept override;

private:
    double gain_ = 1.0;        // current gain, linear
    bool open_ = false;
    double holdLeft_ = 0.0;    // samples the gate stays open after the level drops
    std::atomic<float> gainDb_{0.0f};
    std::atomic<float> in_{-180.0f};
};

class Limiter final : public Effect {
public:
    enum Param : std::size_t { kInput, kCeiling, kRelease, kCount };
    static constexpr double kLookaheadSeconds = 0.0015;

    Limiter();
    const char* TypeId() const noexcept override { return "limiter"; }
    const char* Name() const noexcept override { return "Limiter"; }
    std::span<const ParamInfo> Params() const noexcept override;
    void Reset() noexcept override;
    bool HasMeters() const noexcept override { return true; }
    float Meter(int which) const noexcept override;
    float TakeMeter(int which) noexcept override;
    // The audio comes out lookahead_ - 1 samples late (the window includes the current sample).
    std::uint32_t LatencyFrames() const noexcept override { return lookahead_ - 1; }
    std::uint32_t TailFrames() const noexcept override { return lookahead_; }

protected:
    void OnPrepare(double sampleRate, std::uint32_t maxFrames) override;
    void ProcessBlock(float* left, float* right, std::uint32_t frames) noexcept override;

private:
    std::uint32_t lookahead_ = 72;
    // Ring buffers, all lookahead_ long: the delayed audio, the gain each
    // sample needs, and that gain held at its minimum over the window.
    std::vector<float> delayL_, delayR_;
    std::vector<double> need_, held_;
    std::uint32_t pos_ = 0;
    double heldSum_ = 0.0;     // running sum of held_ for the box smoothing
    double env_ = 1.0;         // output gain after release
    double inputGain_ = 1.0;   // smoothed
    std::atomic<float> gr_{0.0f};
};

} // namespace rgsdaw::dsp
