#pragma once
// Compressor: stereo-linked, feed-forward, soft knee, peak or RMS detection,
// makeup gain and a dry/wet mix for parallel compression. For the editor:
// meter 0 is the deepest gain reduction in dB (0 or negative) and meter 1
// the loudest detector level in dB, both held until TakeMeter.

#include "rgsdaw/dsp/Effect.h"

namespace rgsdaw::dsp {

class Compressor final : public Effect {
public:
    enum Param : std::size_t { kThreshold, kRatio, kAttack, kRelease, kKnee, kMakeup, kMix, kDetector, kCount };
    enum Detector { Peak = 0, Rms = 1 };

    Compressor();
    const char* TypeId() const noexcept override { return "compressor"; }
    const char* Name() const noexcept override { return "Compressor"; }
    std::span<const ParamInfo> Params() const noexcept override;
    void Reset() noexcept override;
    bool HasMeters() const noexcept override { return true; }
    float Meter(int which) const noexcept override {
        return which == 0 ? gr_.load(std::memory_order_relaxed) : (which == 1 ? in_.load(std::memory_order_relaxed) : 0.0f);
    }
    float TakeMeter(int which) noexcept override {
        return which == 0 ? gr_.exchange(0.0f, std::memory_order_relaxed)
                          : (which == 1 ? in_.exchange(-180.0f, std::memory_order_relaxed) : 0.0f);
    }

    // The static curve: output level for a steady input level, in dB (for
    // drawing the transfer curve, and tests).
    static float CurveDb(float inDb, float thresholdDb, float ratio, float kneeDb) noexcept;

protected:
    void OnPrepare(double sampleRate, std::uint32_t maxFrames) override;
    void ProcessBlock(float* left, float* right, std::uint32_t frames) noexcept override;

private:
    double env_ = 0.0;     // smoothed gain reduction, dB (<= 0)
    double rms_ = 0.0;     // mean square for RMS detection
    double makeup_ = 1.0;  // smoothed
    double mix_ = 1.0;     // smoothed
    std::atomic<float> gr_{0.0f};
    std::atomic<float> in_{-180.0f};
};

} // namespace rgsdaw::dsp
