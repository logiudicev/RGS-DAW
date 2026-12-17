#include "rgsdaw/songfile/Loudness.h"

#include <algorithm>
#include <cmath>

namespace rgsdaw::songfile {

namespace {

constexpr double kPi = 3.14159265358979323846;

double EnergyToLufs(double meanSquare) { return -0.691 + 10.0 * std::log10(meanSquare); }

} // namespace

LoudnessMeter::LoudnessMeter(double sampleRate)
    : step_(static_cast<std::size_t>(std::lround(sampleRate * 0.1))) {
    // K-weighting for any sample rate (the BS.1770 filters, as derived for
    // libebur128): a high shelf, then a high pass.
    {
        const double f0 = 1681.974450955533, g = 3.999843853973347, q = 0.7071752369554196;
        const double k = std::tan(kPi * f0 / sampleRate);
        const double vh = std::pow(10.0, g / 20.0);
        const double vb = std::pow(vh, 0.4996667741545416);
        const double a0 = 1.0 + k / q + k * k;
        Biquad b{(vh + vb * k / q + k * k) / a0, 2.0 * (k * k - vh) / a0, (vh - vb * k / q + k * k) / a0,
                 2.0 * (k * k - 1.0) / a0, (1.0 - k / q + k * k) / a0};
        shelf_ = {b, b};
    }
    {
        const double f0 = 38.13547087602444, q = 0.5003270373238773;
        const double k = std::tan(kPi * f0 / sampleRate);
        const double a0 = 1.0 + k / q + k * k;
        Biquad b{1.0, -2.0, 1.0, 2.0 * (k * k - 1.0) / a0, (1.0 - k / q + k * k) / a0};
        highPass_ = {b, b};
    }
    // 4x interpolation filter: a Blackman-windowed sinc, 48 taps, split into
    // four phases, each normalised to unity gain at DC.
    constexpr std::size_t kLength = kTaps * 4;
    for (std::size_t n = 0; n < kLength; ++n) {
        const double t = (static_cast<double>(n) - static_cast<double>(kLength - 1) / 2.0) / 4.0;
        const double sinc = std::fabs(t) < 1e-12 ? 1.0 : std::sin(kPi * t) / (kPi * t);
        const double w = 0.42 - 0.5 * std::cos(2.0 * kPi * static_cast<double>(n) / static_cast<double>(kLength - 1)) +
                         0.08 * std::cos(4.0 * kPi * static_cast<double>(n) / static_cast<double>(kLength - 1));
        phases_[n % 4][n / 4] = sinc * w;
    }
    for (auto& phase : phases_) {
        double sum = 0.0;
        for (double c : phase) sum += c;
        for (double& c : phase) c /= sum;
    }
}

void LoudnessMeter::Add(const float* left, const float* right, std::size_t frames) {
    for (std::size_t i = 0; i < frames; ++i) {
        const double in[2] = {static_cast<double>(left[i]), static_cast<double>(right[i])};
        for (std::size_t c = 0; c < 2; ++c) {
            const double k = highPass_[c].Run(shelf_[c].Run(in[c]));
            stepEnergy_ += k * k;
            // True peak over the interpolated signal (the samples themselves too).
            history_[c][historyAt_] = in[c];
            for (const auto& phase : phases_) {
                double y = 0.0;
                for (std::size_t t = 0; t < kTaps; ++t) y += phase[t] * history_[c][(historyAt_ + kTaps - t) % kTaps];
                truePeak_ = std::max(truePeak_, std::fabs(y));
            }
            truePeak_ = std::max(truePeak_, std::fabs(in[c]));
        }
        historyAt_ = (historyAt_ + 1) % kTaps;
        if (++inStep_ == step_) {
            steps_.push_back(stepEnergy_);
            stepEnergy_ = 0.0;
            inStep_ = 0;
            if (steps_.size() >= 4) {
                const std::size_t n = steps_.size();
                const double sum = steps_[n - 1] + steps_[n - 2] + steps_[n - 3] + steps_[n - 4];
                blocks_.push_back(sum / static_cast<double>(4 * step_));
            }
        }
    }
}

std::optional<double> LoudnessMeter::IntegratedLufs() const {
    double sum = 0.0;
    std::size_t count = 0;
    for (double b : blocks_) {
        if (b > 0.0 && EnergyToLufs(b) > -70.0) {
            sum += b;
            ++count;
        }
    }
    if (count == 0) return std::nullopt;
    const double relativeGate = EnergyToLufs(sum / static_cast<double>(count)) - 10.0;
    sum = 0.0;
    count = 0;
    for (double b : blocks_) {
        if (b > 0.0) {
            const double l = EnergyToLufs(b);
            if (l > -70.0 && l > relativeGate) {
                sum += b;
                ++count;
            }
        }
    }
    if (count == 0) return std::nullopt;
    return EnergyToLufs(sum / static_cast<double>(count));
}

std::optional<double> LoudnessMeter::MomentaryLufs() const {
    if (blocks_.empty() || blocks_.back() <= 0.0) return std::nullopt;
    return EnergyToLufs(blocks_.back());
}

std::optional<double> LoudnessMeter::ShortTermLufs() const {
    constexpr std::size_t kSteps = 30; // 3 s
    if (steps_.size() < kSteps) return std::nullopt;
    double sum = 0.0;
    for (std::size_t i = steps_.size() - kSteps; i < steps_.size(); ++i) sum += steps_[i];
    if (sum <= 0.0) return std::nullopt;
    return EnergyToLufs(sum / static_cast<double>(kSteps * step_));
}

void LoudnessMeter::Reset() {
    for (auto* filters : {&shelf_, &highPass_}) {
        for (Biquad& b : *filters) b.z1 = b.z2 = 0.0;
    }
    inStep_ = 0;
    stepEnergy_ = 0.0;
    steps_.clear();
    blocks_.clear();
    for (auto& h : history_) h.fill(0.0);
    truePeak_ = 0.0;
}

std::optional<double> LoudnessMeter::TruePeakDbtp() const {
    if (truePeak_ <= 0.0) return std::nullopt;
    return 20.0 * std::log10(truePeak_);
}

std::optional<Loudness> MeasureLoudness(const std::vector<const std::vector<float>*>& lefts,
                                        const std::vector<const std::vector<float>*>& rights, std::size_t frames,
                                        double sampleRate) {
    LoudnessMeter meter(sampleRate);
    constexpr std::size_t kChunk = 4096;
    std::vector<float> l(kChunk), r(kChunk);
    for (std::size_t at = 0; at < frames; at += kChunk) {
        const std::size_t n = std::min(kChunk, frames - at);
        std::fill(l.begin(), l.begin() + static_cast<std::ptrdiff_t>(n), 0.0f);
        std::fill(r.begin(), r.begin() + static_cast<std::ptrdiff_t>(n), 0.0f);
        for (std::size_t s = 0; s < lefts.size(); ++s) {
            for (std::size_t i = 0; i < n && at + i < lefts[s]->size(); ++i) {
                l[i] += (*lefts[s])[at + i];
                r[i] += (*rights[s])[at + i];
            }
        }
        meter.Add(l.data(), r.data(), n);
    }
    const std::optional<double> lufs = meter.IntegratedLufs();
    const std::optional<double> peak = meter.TruePeakDbtp();
    if (!lufs || !peak) return std::nullopt;
    // The manifest's ranges; a section this quiet is as good as silent.
    return Loudness{std::clamp(*lufs, -70.0, 0.0), std::clamp(*peak, -70.0, 6.0)};
}

std::vector<VocalPhrase> DetectVocalPhrases(const std::vector<float>& left, const std::vector<float>& right,
                                            double sampleRate, double framesPerBar, std::uint32_t barCount,
                                            double rangeDb, double floorDbfs, double minSungFraction) {
    const auto window = static_cast<std::size_t>(std::max(1.0, sampleRate * 0.05));
    const std::size_t frames = std::min({left.size(), right.size(), static_cast<std::size_t>(framesPerBar * barCount)});
    std::vector<double> levels; // dBFS (RMS, both channels) per window
    for (std::size_t at = 0; at + window <= frames; at += window) {
        double sum = 0.0;
        for (std::size_t i = at; i < at + window; ++i) {
            sum += static_cast<double>(left[i]) * static_cast<double>(left[i]) +
                   static_cast<double>(right[i]) * static_cast<double>(right[i]);
        }
        const double rms = std::sqrt(sum / static_cast<double>(2 * window));
        levels.push_back(rms > 0.0 ? 20.0 * std::log10(rms) : -200.0);
    }
    if (levels.empty()) return {};
    const double loudest = *std::max_element(levels.begin(), levels.end());
    const double threshold = std::max(loudest - rangeDb, floorDbfs);
    std::vector<VocalPhrase> phrases;
    for (std::uint32_t bar = 0; bar < barCount; ++bar) {
        const auto from = static_cast<std::size_t>(std::floor(bar * framesPerBar / static_cast<double>(window)));
        const auto to = std::min(levels.size(), static_cast<std::size_t>(std::floor((bar + 1) * framesPerBar / static_cast<double>(window))));
        if (from >= to) break;
        std::size_t sung = 0;
        for (std::size_t w = from; w < to; ++w) if (levels[w] >= threshold) ++sung;
        if (static_cast<double>(sung) < minSungFraction * static_cast<double>(to - from)) continue;
        if (!phrases.empty() && phrases.back().startBar + phrases.back().barCount == bar) {
            ++phrases.back().barCount;
        } else {
            phrases.push_back({bar, 1});
        }
    }
    return phrases;
}

} // namespace rgsdaw::songfile
