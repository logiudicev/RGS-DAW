#include "rgsdaw/dsp/Reverb.h"

#include <algorithm>
#include <cmath>

namespace rgsdaw::dsp {

namespace {

const ParamInfo kParams[] = {
    {"predelay", "Pre-delay", 0.0f, 250.0f, 10.0f, ParamUnit::Ms},
    {"decay", "Decay", 200.0f, 20000.0f, 2000.0f, ParamUnit::Ms, true}, // RT60
    {"damping", "Damping", 1000.0f, 20000.0f, 6000.0f, ParamUnit::Hz, true},
    {"lowcut", "Low cut", 20.0f, 1000.0f, 150.0f, ParamUnit::Hz, true},
    {"diffusion", "Diffusion", 0.0f, 100.0f, 70.0f, ParamUnit::Percent},
    {"width", "Width", 0.0f, 100.0f, 100.0f, ParamUnit::Percent},
    {"mix", "Mix", 0.0f, 100.0f, 25.0f, ParamUnit::Percent},
};

// Line lengths (ms): no common factors, so echoes don't pile up on each other.
constexpr double kLineMs[Reverb::kLines] = {31.7, 37.3, 41.9, 47.3, 53.1, 59.9, 67.7, 73.9};
constexpr double kDiffuserMs[Reverb::kDiffusers] = {4.77, 3.59, 12.73, 9.31};
constexpr double kDriftMs = 0.35;
// Which lines feed each side (+/-), so left and right are different mixes.
constexpr float kOutL[Reverb::kLines] = {1, -1, 1, -1, 1, -1, 1, -1};
constexpr float kOutR[Reverb::kLines] = {1, 1, -1, -1, 1, 1, -1, -1};
constexpr float kIn[Reverb::kLines] = {1, -1, -1, 1, -1, 1, 1, -1};
constexpr double kTwoPi = 6.283185307179586;

float Interp(const std::vector<float>& buf, double at) {
    const std::size_t size = buf.size();
    const auto i = static_cast<std::size_t>(at);
    const double frac = at - static_cast<double>(i);
    const float a = buf[i % size];
    const float b = buf[(i + 1) % size];
    return a + static_cast<float>(frac) * (b - a);
}

} // namespace

Reverb::Reverb() { InitParams(); }
std::span<const ParamInfo> Reverb::Params() const noexcept { return kParams; }

std::uint32_t Reverb::TailFrames() const noexcept {
    // Pre-delay, then the decay to -60 dB, with room for the last echoes.
    return static_cast<std::uint32_t>((ParamD(kPreDelay) + ParamD(kDecay) * 1.2) * 0.001 * SampleRate()) + 1;
}

void Reverb::OnPrepare(double sampleRate, std::uint32_t) {
    depth_ = kDriftMs * 0.001 * sampleRate;
    for (int i = 0; i < kLines; ++i) {
        Line& l = lines_[static_cast<std::size_t>(i)];
        l.length = kLineMs[i] * 0.001 * sampleRate;
        l.buf.assign(static_cast<std::size_t>(l.length + depth_) + 4, 0.0f);
        l.rate = kTwoPi * (0.31 + 0.11 * i) / sampleRate; // each drifts at its own slow rate
    }
    for (int i = 0; i < kDiffusers; ++i) {
        diffusers_[static_cast<std::size_t>(i)].buf.assign(static_cast<std::size_t>(kDiffuserMs[i] * 0.001 * sampleRate) + 1, 0.0f);
    }
    pre_.assign(static_cast<std::size_t>(0.25 * sampleRate) + 2, 0.0f);
}

void Reverb::Reset() noexcept {
    for (std::size_t i = 0; i < lines_.size(); ++i) {
        Line& l = lines_[i];
        std::fill(l.buf.begin(), l.buf.end(), 0.0f);
        l.pos = 0;
        l.lp = 0.0;
        l.phase = static_cast<double>(i) * 0.7;
    }
    for (Diffuser& d : diffusers_) {
        std::fill(d.buf.begin(), d.buf.end(), 0.0f);
        d.pos = 0;
    }
    std::fill(pre_.begin(), pre_.end(), 0.0f);
    prePos_ = 0;
    mix_ = ParamD(kMix) / 100.0;
    lcL_.Reset();
    lcR_.Reset();
    lastLow_ = -1.0f;
}

void Reverb::ProcessBlock(float* left, float* right, std::uint32_t frames) noexcept {
    const double fs = SampleRate();
    if (GetParam(kLowCut) != lastLow_) {
        lastLow_ = GetParam(kLowCut);
        lc_ = DesignBiquad(FilterType::LowCut, fs, static_cast<double>(lastLow_), 0.0, 0.707);
    }
    const double rt60 = ParamD(kDecay) * 0.001;
    std::array<double, kLines> g{};
    for (int i = 0; i < kLines; ++i) {
        // Each pass through a line loses 60 dB * (its length / RT60).
        g[static_cast<std::size_t>(i)] = std::pow(10.0, -3.0 * lines_[static_cast<std::size_t>(i)].length / (rt60 * fs));
    }
    const double damp = std::exp(-kTwoPi * ParamD(kDamping) / fs); // one-pole low pass in each line
    const double diff = ParamD(kDiffusion) / 100.0 * 0.7;
    const auto preDelay = static_cast<std::size_t>(ParamD(kPreDelay) * 0.001 * fs);
    const double width = ParamD(kWidth) / 100.0;
    const double mixTarget = ParamD(kMix) / 100.0;
    const double mixGlide = 1.0 - std::exp(-1.0 / (0.02 * fs));
    constexpr double kInGain = 0.35355339; // 1/sqrt(8)
    constexpr double kOutGain = 0.5;
    for (std::uint32_t n = 0; n < frames; ++n) {
        mix_ += (mixTarget - mix_) * mixGlide;
        const float inL = left[n], inR = right[n];
        // Pre-delay, then smear the onset through the diffusers.
        pre_[prePos_] = 0.5f * (inL + inR);
        std::size_t readPre = prePos_ + pre_.size() - std::min(preDelay, pre_.size() - 1);
        if (readPre >= pre_.size()) readPre -= pre_.size();
        double x = static_cast<double>(pre_[readPre]);
        prePos_ = prePos_ + 1 == pre_.size() ? 0 : prePos_ + 1;
        for (Diffuser& d : diffusers_) {
            const double delayed = static_cast<double>(d.buf[d.pos]);
            const double w = x + diff * delayed;
            x = delayed - diff * w;
            d.buf[d.pos] = static_cast<float>(w);
            d.pos = d.pos + 1 == d.buf.size() ? 0 : d.pos + 1;
        }
        // The network: read each line (drifting), damp, scale for the decay, mix.
        std::array<double, kLines> o{};
        double sum = 0.0;
        double wetL = 0.0, wetR = 0.0;
        for (std::size_t i = 0; i < kLines; ++i) {
            Line& l = lines_[i];
            l.phase += l.rate;
            if (l.phase > kTwoPi) l.phase -= kTwoPi;
            const double delay = l.length + depth_ * std::sin(l.phase);
            double at = static_cast<double>(l.pos) - delay;
            if (at < 0.0) at += static_cast<double>(l.buf.size());
            const double raw = static_cast<double>(Interp(l.buf, at));
            l.lp = raw + (l.lp - raw) * damp;
            o[i] = l.lp * g[i];
            sum += o[i];
            wetL += static_cast<double>(kOutL[i]) * l.lp;
            wetR += static_cast<double>(kOutR[i]) * l.lp;
        }
        const double house = sum * (2.0 / kLines); // Householder: x - 2/N * sum(x)
        for (std::size_t i = 0; i < kLines; ++i) {
            Line& l = lines_[i];
            l.buf[l.pos] = static_cast<float>(o[i] - house + x * kInGain * static_cast<double>(kIn[i]));
            l.pos = l.pos + 1 == l.buf.size() ? 0 : l.pos + 1;
        }
        // Width on the wet signal, then the low cut.
        wetL *= kOutGain * kInGain;
        wetR *= kOutGain * kInGain;
        const double mid = 0.5 * (wetL + wetR), side = 0.5 * (wetL - wetR) * width;
        const float outL = lcL_.Process(static_cast<float>(mid + side), lc_);
        const float outR = lcR_.Process(static_cast<float>(mid - side), lc_);
        double dry = 1.0, wet = 0.0;
        MixGains(mix_, dry, wet);
        left[n] = static_cast<float>(dry) * inL + static_cast<float>(wet) * outL;
        right[n] = static_cast<float>(dry) * inR + static_cast<float>(wet) * outR;
    }
}

} // namespace rgsdaw::dsp
