#include "rgsdaw/dsp/Spectrum.h"

#include <algorithm>
#include <cmath>

namespace rgsdaw::dsp {

namespace {
constexpr double kPi = 3.14159265358979323846;
constexpr double kLowHz = 20.0;
constexpr double kHighHz = 20000.0;
} // namespace

void SpectrumTap::Write(const float* left, const float* right, std::uint32_t frames) noexcept {
    std::uint64_t w = written_.load(std::memory_order_relaxed);
    for (std::uint32_t i = 0; i < frames; ++i) {
        ring_[static_cast<std::size_t>(w & (kSize - 1))] = 0.5f * (left[i] + right[i]);
        ++w;
    }
    written_.store(w, std::memory_order_release);
}

bool SpectrumTap::Latest(float* out, std::uint32_t n) const noexcept {
    const std::uint64_t w = written_.load(std::memory_order_acquire);
    if (w == 0) return false;
    n = std::min(n, kSize / 2);
    for (std::uint32_t i = 0; i < n; ++i) {
        // Before the first n samples arrive, the start reads as silence.
        out[i] = w + i >= n ? ring_[static_cast<std::size_t>((w + i - n) & (kSize - 1))] : 0.0f;
    }
    return true;
}

void Fft(std::vector<std::complex<float>>& a) noexcept {
    const std::size_t n = a.size();
    for (std::size_t i = 1, j = 0; i < n; ++i) {
        std::size_t bit = n >> 1;
        for (; (j & bit) != 0; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) std::swap(a[i], a[j]);
    }
    for (std::size_t len = 2; len <= n; len <<= 1) {
        const double angle = -2.0 * kPi / static_cast<double>(len);
        const std::complex<float> wl(static_cast<float>(std::cos(angle)), static_cast<float>(std::sin(angle)));
        for (std::size_t i = 0; i < n; i += len) {
            std::complex<float> w(1.0f, 0.0f);
            for (std::size_t k = 0; k < len / 2; ++k) {
                const std::complex<float> u = a[i + k];
                const std::complex<float> v = a[i + k + len / 2] * w;
                a[i + k] = u + v;
                a[i + k + len / 2] = u - v;
                w *= wl;
            }
        }
    }
}

SpectrumView::SpectrumView()
    : window_(kFftSize), samples_(kFftSize), bins_(kFftSize), levels_(kPoints, kFloorDb) {
    for (std::uint32_t i = 0; i < kFftSize; ++i) {
        window_[i] = static_cast<float>(0.5 - 0.5 * std::cos(2.0 * kPi * i / (kFftSize - 1)));
    }
}

double SpectrumView::PointHz(std::uint32_t i) noexcept {
    return kLowHz * std::pow(kHighHz / kLowHz, static_cast<double>(i) / static_cast<double>(kPoints - 1));
}

void SpectrumView::Clear() { std::fill(levels_.begin(), levels_.end(), kFloorDb); }

bool SpectrumView::Update(const SpectrumTap& tap, double sampleRate, double dtSeconds) {
    const float fall = static_cast<float>(24.0 * dtSeconds);
    for (float& l : levels_) l = std::max(kFloorDb, l - fall);
    const std::uint64_t written = tap.Written();
    if (written != lastWritten_ && tap.Latest(samples_.data(), kFftSize)) {
        lastWritten_ = written;
        for (std::uint32_t i = 0; i < kFftSize; ++i) bins_[i] = {samples_[i] * window_[i], 0.0f};
        Fft(bins_);
        // A full-scale sine reads 0 dB: |X| = N/4 under a Hann window.
        const float norm = 4.0f / static_cast<float>(kFftSize);
        const double binHz = sampleRate / kFftSize;
        for (std::uint32_t p = 0; p < kPoints; ++p) {
            // The loudest bin between this point and the next (the highest
            // points cover many bins; the lowest share one).
            const double lo = PointHz(p) / std::pow(kHighHz / kLowHz, 0.5 / (kPoints - 1));
            const double hi = PointHz(p) * std::pow(kHighHz / kLowHz, 0.5 / (kPoints - 1));
            float mag = 0.0f;
            if (hi - lo < 2.0 * binHz) {
                // Narrower than two bins (the low end): between the two
                // nearest bins, so the curve is smooth rather than stepped.
                const double f = std::clamp(PointHz(p) / binHz, 1.0, static_cast<double>(kFftSize / 2 - 2));
                const auto b = static_cast<std::uint32_t>(f);
                const auto t = static_cast<float>(f - b);
                mag = (std::abs(bins_[b]) * (1.0f - t) + std::abs(bins_[b + 1]) * t) * norm;
            } else {
                const auto b0 = static_cast<std::uint32_t>(std::max(1.0, std::floor(lo / binHz)));
                const auto b1 = static_cast<std::uint32_t>(std::min(static_cast<double>(kFftSize / 2 - 1), std::ceil(hi / binHz)));
                for (std::uint32_t b = b0; b <= b1; ++b) mag = std::max(mag, std::abs(bins_[b]) * norm);
            }
            const float db = mag > 0.0f ? 20.0f * std::log10(mag) : kFloorDb;
            levels_[p] = std::max(levels_[p], std::max(kFloorDb, db));
        }
    }
    return std::any_of(levels_.begin(), levels_.end(), [](float l) { return l > kFloorDb + 0.01f; });
}

float SpectrumView::LevelDb(double hz) const noexcept {
    // The point whose band holds hz (interpolating in dB would sink a peak
    // that falls between two points).
    const double t = std::log(std::clamp(hz, kLowHz, kHighHz) / kLowHz) / std::log(kHighHz / kLowHz) * (kPoints - 1);
    return levels_[static_cast<std::size_t>(std::lround(t))];
}

} // namespace rgsdaw::dsp
