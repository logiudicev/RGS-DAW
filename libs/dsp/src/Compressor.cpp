#include "rgsdaw/dsp/Compressor.h"

#include <algorithm>
#include <cmath>

namespace rgsdaw::dsp {

namespace {
const char* const kDetectors[] = {"Peak", "RMS"};
const ParamInfo kParams[] = {
    {"threshold", "Threshold", -60.0f, 0.0f, -18.0f, ParamUnit::Db},
    {"ratio", "Ratio", 1.0f, 20.0f, 4.0f, ParamUnit::Ratio, true},
    {"attack", "Attack", 0.1f, 100.0f, 10.0f, ParamUnit::Ms, true},
    {"release", "Release", 10.0f, 1000.0f, 120.0f, ParamUnit::Ms, true},
    {"knee", "Knee", 0.0f, 24.0f, 6.0f, ParamUnit::Db},
    {"makeup", "Makeup", 0.0f, 24.0f, 0.0f, ParamUnit::Db},
    {"mix", "Mix", 0.0f, 100.0f, 100.0f, ParamUnit::Percent},
    {"detector", "Detector", 0.0f, 1.0f, 0.0f, ParamUnit::Choice, false, kDetectors},
};
} // namespace

Compressor::Compressor() { InitParams(); }

std::span<const ParamInfo> Compressor::Params() const noexcept { return kParams; }

void Compressor::OnPrepare(double, std::uint32_t) {}

void Compressor::Reset() noexcept {
    env_ = 0.0;
    rms_ = 0.0;
    makeup_ = static_cast<double>(DbToGain(GetParam(kMakeup)));
    mix_ = ParamD(kMix) / 100.0;
    gr_.store(0.0f);
    in_.store(-180.0f);
}

float Compressor::CurveDb(float x, float t, float r, float w) noexcept {
    const float over = x - t;
    if (w > 0.0f && 2.0f * std::fabs(over) <= w) { // inside the knee: a smooth bend
        const float d = over + w * 0.5f;
        return x + (1.0f / r - 1.0f) * d * d / (2.0f * w);
    }
    return over <= 0.0f ? x : t + over / r;
}

void Compressor::ProcessBlock(float* left, float* right, std::uint32_t frames) noexcept {
    const double fs = SampleRate();
    const float threshold = GetParam(kThreshold);
    const float ratio = GetParam(kRatio);
    const float knee = GetParam(kKnee);
    const bool rms = GetParam(kDetector) >= 0.5f;
    // Time constants: the envelope gets 63% of the way in `attack` / `release`.
    const double att = std::exp(-1.0 / (ParamD(kAttack) * 0.001 * fs));
    const double rel = std::exp(-1.0 / (ParamD(kRelease) * 0.001 * fs));
    const double rmsCoef = std::exp(-1.0 / (0.010 * fs)); // 10 ms RMS window
    const double glide = 1.0 - std::exp(-1.0 / (0.02 * fs));
    const auto makeupTarget = static_cast<double>(DbToGain(GetParam(kMakeup)));
    const double mixTarget = ParamD(kMix) / 100.0;
    double minEnv = 0.0;
    float maxIn = -180.0f;
    for (std::uint32_t i = 0; i < frames; ++i) {
        const double peak = std::max(std::fabs(static_cast<double>(left[i])), std::fabs(static_cast<double>(right[i])));
        double level;
        if (rms) {
            rms_ = rmsCoef * rms_ + (1.0 - rmsCoef) * peak * peak;
            level = std::sqrt(rms_);
        } else {
            level = peak;
        }
        const float inDb = level > 1e-9 ? 20.0f * static_cast<float>(std::log10(level)) : -180.0f;
        maxIn = std::max(maxIn, inDb);
        const auto target = static_cast<double>(CurveDb(inDb, threshold, ratio, knee) - inDb); // <= 0
        env_ = target < env_ ? att * env_ + (1.0 - att) * target : rel * env_ + (1.0 - rel) * target;
        minEnv = std::min(minEnv, env_);
        makeup_ += (makeupTarget - makeup_) * glide;
        mix_ += (mixTarget - mix_) * glide;
        const double gain = std::pow(10.0, env_ / 20.0) * makeup_;
        const auto wet = static_cast<float>(mix_ * gain + (1.0 - mix_)); // parallel: dry stays at unity
        left[i] *= wet;
        right[i] *= wet;
    }
    // Held until the editor takes them (a take racing this only loses one block's hold).
    if (static_cast<float>(minEnv) < gr_.load(std::memory_order_relaxed)) gr_.store(static_cast<float>(minEnv), std::memory_order_relaxed);
    if (maxIn > in_.load(std::memory_order_relaxed)) in_.store(maxIn, std::memory_order_relaxed);
}

} // namespace rgsdaw::dsp
