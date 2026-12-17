#include "rgsdaw/dsp/Dynamics.h"

#include <algorithm>
#include <cmath>

namespace rgsdaw::dsp {

namespace {

const ParamInfo kGateParams[] = {
    {"threshold", "Threshold", -80.0f, 0.0f, -40.0f, ParamUnit::Db},
    {"range", "Range", -80.0f, 0.0f, -80.0f, ParamUnit::Db}, // how far it closes
    {"attack", "Attack", 0.05f, 50.0f, 0.5f, ParamUnit::Ms, true},
    {"hold", "Hold", 0.0f, 500.0f, 20.0f, ParamUnit::Ms},
    {"release", "Release", 5.0f, 2000.0f, 100.0f, ParamUnit::Ms, true},
};

const ParamInfo kLimiterParams[] = {
    {"input", "Input", 0.0f, 24.0f, 0.0f, ParamUnit::Db},
    {"ceiling", "Ceiling", -12.0f, 0.0f, -0.3f, ParamUnit::Db},
    {"release", "Release", 1.0f, 1000.0f, 80.0f, ParamUnit::Ms, true},
};

double Coef(double ms, double fs) { return std::exp(-1.0 / (std::max(ms, 0.01) * 0.001 * fs)); }
double Gain(double db) { return std::pow(10.0, db / 20.0); }
float Db(double gain) { return gain > 1e-9 ? static_cast<float>(20.0 * std::log10(gain)) : -180.0f; }

void HoldMin(std::atomic<float>& a, float v) {
    if (v < a.load(std::memory_order_relaxed)) a.store(v, std::memory_order_relaxed);
}
void HoldMax(std::atomic<float>& a, float v) {
    if (v > a.load(std::memory_order_relaxed)) a.store(v, std::memory_order_relaxed);
}

} // namespace

// --- Gate ------------------------------------------------------------------------

Gate::Gate() { InitParams(); }
std::span<const ParamInfo> Gate::Params() const noexcept { return kGateParams; }
void Gate::OnPrepare(double, std::uint32_t) {}

void Gate::Reset() noexcept {
    open_ = false;
    holdLeft_ = 0.0;
    gain_ = Gain(ParamD(kRange));
    gainDb_.store(0.0f);
    in_.store(-180.0f);
}

float Gate::Meter(int which) const noexcept {
    return which == 0 ? gainDb_.load(std::memory_order_relaxed) : (which == 1 ? in_.load(std::memory_order_relaxed) : 0.0f);
}
float Gate::TakeMeter(int which) noexcept {
    return which == 0 ? gainDb_.exchange(0.0f, std::memory_order_relaxed)
                      : (which == 1 ? in_.exchange(-180.0f, std::memory_order_relaxed) : 0.0f);
}

void Gate::ProcessBlock(float* left, float* right, std::uint32_t frames) noexcept {
    const double fs = SampleRate();
    const double openAt = Gain(ParamD(kThreshold));
    const double closeAt = openAt * 0.7079; // 3 dB below: no chatter on a level sitting at the threshold
    const double closed = Gain(ParamD(kRange));
    const double att = Coef(ParamD(kAttack), fs);
    const double rel = Coef(ParamD(kRelease), fs);
    const double hold = ParamD(kHold) * 0.001 * fs;
    double minGain = 1.0, maxIn = 0.0;
    for (std::uint32_t i = 0; i < frames; ++i) {
        const double level = std::max(std::fabs(static_cast<double>(left[i])), std::fabs(static_cast<double>(right[i])));
        maxIn = std::max(maxIn, level);
        if (level > openAt) {
            open_ = true;
            holdLeft_ = hold;
        } else if (open_) {
            if (level > closeAt) holdLeft_ = hold;
            else if ((holdLeft_ -= 1.0) <= 0.0) open_ = false;
        }
        const double target = open_ ? 1.0 : closed;
        gain_ = target + (gain_ - target) * (target > gain_ ? att : rel);
        minGain = std::min(minGain, gain_);
        left[i] *= static_cast<float>(gain_);
        right[i] *= static_cast<float>(gain_);
    }
    HoldMin(gainDb_, Db(minGain));
    HoldMax(in_, Db(maxIn));
}

// --- Limiter ---------------------------------------------------------------------

Limiter::Limiter() { InitParams(); }
std::span<const ParamInfo> Limiter::Params() const noexcept { return kLimiterParams; }

void Limiter::OnPrepare(double sampleRate, std::uint32_t) {
    lookahead_ = std::max<std::uint32_t>(2, static_cast<std::uint32_t>(std::lround(kLookaheadSeconds * sampleRate)));
    delayL_.assign(lookahead_, 0.0f);
    delayR_.assign(lookahead_, 0.0f);
    need_.assign(lookahead_, 1.0);
    held_.assign(lookahead_, 1.0);
}

void Limiter::Reset() noexcept {
    std::fill(delayL_.begin(), delayL_.end(), 0.0f);
    std::fill(delayR_.begin(), delayR_.end(), 0.0f);
    std::fill(need_.begin(), need_.end(), 1.0);
    std::fill(held_.begin(), held_.end(), 1.0);
    heldSum_ = static_cast<double>(lookahead_);
    pos_ = 0;
    env_ = 1.0;
    inputGain_ = Gain(ParamD(kInput));
    gr_.store(0.0f);
}

float Limiter::Meter(int which) const noexcept { return which == 0 ? gr_.load(std::memory_order_relaxed) : 0.0f; }
float Limiter::TakeMeter(int which) noexcept { return which == 0 ? gr_.exchange(0.0f, std::memory_order_relaxed) : 0.0f; }

// Each sample's needed gain (ceiling / its peak) is held at its minimum over
// the lookahead window, then averaged over the same window: at the moment a
// peak leaves the delay, every value in the average is at most what it needs,
// so the gain is down in time, reached smoothly over the window.
void Limiter::ProcessBlock(float* left, float* right, std::uint32_t frames) noexcept {
    const double fs = SampleRate();
    const double ceiling = Gain(ParamD(kCeiling));
    const double rel = Coef(ParamD(kRelease), fs);
    const double inputTarget = Gain(ParamD(kInput));
    const double glide = 1.0 - std::exp(-1.0 / (0.02 * fs));
    const auto n = static_cast<double>(lookahead_);
    const auto ceilingF = static_cast<float>(ceiling);
    double minEnv = 1.0;
    for (std::uint32_t i = 0; i < frames; ++i) {
        inputGain_ += (inputTarget - inputGain_) * glide;
        const float inL = left[i] * static_cast<float>(inputGain_);
        const float inR = right[i] * static_cast<float>(inputGain_);
        const double peak = std::max(std::fabs(static_cast<double>(inL)), std::fabs(static_cast<double>(inR)));
        need_[pos_] = peak > ceiling ? ceiling / peak : 1.0;
        double held = 1.0;
        for (double v : need_) held = std::min(held, v);
        heldSum_ += held - held_[pos_];
        held_[pos_] = held;
        const double target = std::min(1.0, heldSum_ / n);
        env_ = target < env_ ? target : target + (env_ - target) * rel;
        minEnv = std::min(minEnv, env_);
        delayL_[pos_] = inL;
        delayR_[pos_] = inR;
        pos_ = pos_ + 1 == lookahead_ ? 0 : pos_ + 1;
        // The oldest sample in the ring: lookahead_ - 1 samples ago.
        const auto g = static_cast<float>(env_);
        left[i] = std::clamp(delayL_[pos_] * g, -ceilingF, ceilingF); // the clamp only guards rounding
        right[i] = std::clamp(delayR_[pos_] * g, -ceilingF, ceilingF);
    }
    // The running sum is rebuilt each block so rounding never builds up.
    heldSum_ = 0.0;
    for (double v : held_) heldSum_ += v;
    HoldMin(gr_, Db(minEnv));
}

} // namespace rgsdaw::dsp
