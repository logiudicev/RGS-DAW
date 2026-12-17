#include "rgsdaw/dsp/Delay.h"

#include <algorithm>
#include <cmath>

namespace rgsdaw::dsp {

namespace {

// Shortest to longest. T = triplet, D = dotted.
const char* const kDivisions[] = {"1/32", "1/16T", "1/16", "1/8T", "1/16D", "1/8", "1/4T", "1/8D", "1/4", "1/2T", "1/4D", "1/2", "1 bar"};
constexpr double kDivisionBeats[] = {0.125, 1.0 / 6.0, 0.25, 1.0 / 3.0, 0.375, 0.5, 2.0 / 3.0, 0.75, 1.0, 4.0 / 3.0, 1.5, 2.0, 4.0};
constexpr int kDivisionCount = static_cast<int>(sizeof(kDivisionBeats) / sizeof(kDivisionBeats[0]));

const ParamInfo kParams[] = {
    {"sync", "Sync", 0.0f, 1.0f, 1.0f, ParamUnit::Toggle},
    {"division", "Time", 0.0f, static_cast<float>(kDivisionCount - 1), 8.0f, ParamUnit::Choice, false, kDivisions},
    {"time", "Time", 1.0f, 2000.0f, 375.0f, ParamUnit::Ms, true},
    {"feedback", "Feedback", 0.0f, 95.0f, 35.0f, ParamUnit::Percent},
    {"pingpong", "Ping-pong", 0.0f, 1.0f, 0.0f, ParamUnit::Toggle},
    {"lowcut", "Low cut", 20.0f, 2000.0f, 120.0f, ParamUnit::Hz, true},
    {"highcut", "High cut", 1000.0f, 20000.0f, 8000.0f, ParamUnit::Hz, true},
    {"mix", "Mix", 0.0f, 100.0f, 25.0f, ParamUnit::Percent},
};

float Interp(const std::vector<float>& line, double at) {
    const std::size_t size = line.size();
    const auto i = static_cast<std::size_t>(at);
    const double frac = at - static_cast<double>(i);
    const float a = line[i % size];
    const float b = line[(i + 1) % size];
    return a + static_cast<float>(frac) * (b - a);
}

} // namespace

Delay::Delay() { InitParams(); }
std::span<const ParamInfo> Delay::Params() const noexcept { return kParams; }

double Delay::DivisionBeats(int division) noexcept { return kDivisionBeats[std::clamp(division, 0, kDivisionCount - 1)]; }

double Delay::DelaySeconds() const noexcept {
    double sec = ParamD(kTime) * 0.001;
    if (GetParam(kSync) >= 0.5f) sec = 60.0 / Tempo() * DivisionBeats(static_cast<int>(std::lround(ParamD(kDivision))));
    return std::clamp(sec, 0.001, kMaxSeconds);
}

std::uint32_t Delay::TailFrames() const noexcept {
    // Echoes until they're 60 dB down (the filters only shorten that).
    const double fb = ParamD(kFeedback) / 100.0;
    const double repeats = fb < 0.01 ? 1.0 : 1.0 + std::ceil(60.0 / (-20.0 * std::log10(fb)));
    return static_cast<std::uint32_t>(std::min(30.0, repeats * DelaySeconds()) * SampleRate());
}

void Delay::OnPrepare(double sampleRate, std::uint32_t) {
    const auto size = static_cast<std::size_t>(kMaxSeconds * sampleRate) + 8;
    lineL_.assign(size, 0.0f);
    lineR_.assign(size, 0.0f);
}

void Delay::Reset() noexcept {
    std::fill(lineL_.begin(), lineL_.end(), 0.0f);
    std::fill(lineR_.begin(), lineR_.end(), 0.0f);
    write_ = 0;
    delay_ = DelaySeconds() * SampleRate();
    mix_ = ParamD(kMix) / 100.0;
    lcL_.Reset();
    lcR_.Reset();
    hcL_.Reset();
    hcR_.Reset();
    lastLow_ = lastHigh_ = -1.0f;
}

void Delay::ProcessBlock(float* left, float* right, std::uint32_t frames) noexcept {
    const double fs = SampleRate();
    if (GetParam(kLowCut) != lastLow_) {
        lastLow_ = GetParam(kLowCut);
        lc_ = DesignBiquad(FilterType::LowCut, fs, static_cast<double>(lastLow_), 0.0, 0.707);
    }
    if (GetParam(kHighCut) != lastHigh_) {
        lastHigh_ = GetParam(kHighCut);
        hc_ = DesignBiquad(FilterType::HighCut, fs, static_cast<double>(lastHigh_), 0.0, 0.707);
    }
    const double target = DelaySeconds() * fs;
    const double fb = ParamD(kFeedback) / 100.0;
    const bool pingPong = GetParam(kPingPong) >= 0.5f;
    const double timeGlide = 1.0 - std::exp(-1.0 / (0.08 * fs)); // ~80 ms: a time change bends, never clicks
    const double mixGlide = 1.0 - std::exp(-1.0 / (0.02 * fs));
    const double mixTarget = ParamD(kMix) / 100.0;
    const auto size = static_cast<double>(lineL_.size());
    for (std::uint32_t i = 0; i < frames; ++i) {
        // At most half a sample per sample: the pitch bends between 0.5x and
        // 1.5x while the time moves, like tape speeding up or slowing down.
        delay_ += std::clamp((target - delay_) * timeGlide, -0.5, 0.5);
        mix_ += (mixTarget - mix_) * mixGlide;
        double at = static_cast<double>(write_) - delay_;
        if (at < 0.0) at += size;
        // Echo = the line, darkened and thinned by the cuts.
        const float echoL = hcL_.Process(lcL_.Process(Interp(lineL_, at), lc_), hc_);
        const float echoR = hcR_.Process(lcR_.Process(Interp(lineR_, at), lc_), hc_);
        const float inL = left[i], inR = right[i];
        if (pingPong) {
            // The input goes into the left line; each line feeds the other, so echoes bounce L, R, L...
            lineL_[write_] = 0.5f * (inL + inR) + static_cast<float>(fb) * echoR;
            lineR_[write_] = static_cast<float>(fb) * echoL;
        } else {
            lineL_[write_] = inL + static_cast<float>(fb) * echoL;
            lineR_[write_] = inR + static_cast<float>(fb) * echoR;
        }
        write_ = write_ + 1 == lineL_.size() ? 0 : write_ + 1;
        double dry = 1.0, wet = 0.0;
        MixGains(mix_, dry, wet);
        left[i] = static_cast<float>(dry) * inL + static_cast<float>(wet) * echoL;
        right[i] = static_cast<float>(dry) * inR + static_cast<float>(wet) * echoR;
    }
}

} // namespace rgsdaw::dsp
