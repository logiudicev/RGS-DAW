#pragma once
// A spectrum analyser for effect windows (the EQ's): the audio thread copies
// what comes out into a tap; the UI takes the latest stretch, runs an FFT,
// and keeps a smoothed level per log-spaced frequency for drawing.

#include "rgsdaw/core/Realtime.h"

#include <array>
#include <atomic>
#include <complex>
#include <cstdint>
#include <vector>

namespace rgsdaw::dsp {

// The latest audio, mono (left and right averaged). One writer (the audio
// thread), any number of readers that only look.
class SpectrumTap {
public:
    static constexpr std::uint32_t kSize = 8192; // power of two
    void Write(const float* left, const float* right, std::uint32_t frames) noexcept RGSDAW_NONBLOCKING;
    // The last `n` (<= kSize / 2) samples, oldest first. False before any audio.
    bool Latest(float* out, std::uint32_t n) const noexcept;
    // Total samples written so far (readers tell whether anything new came).
    std::uint64_t Written() const noexcept { return written_.load(std::memory_order_acquire); }

private:
    std::array<float, kSize> ring_{};
    std::atomic<std::uint64_t> written_{0};
};

// In-place radix-2 FFT; the size must be a power of two.
void Fft(std::vector<std::complex<float>>& data) noexcept;

// UI side: levels in dBFS (of a full-scale sine) at points spaced evenly in
// log frequency from 20 Hz to 20 kHz. Rises at once, falls at 24 dB/s.
class SpectrumView {
public:
    static constexpr std::uint32_t kFftSize = 4096;
    static constexpr std::uint32_t kPoints = 400;
    static constexpr float kFloorDb = -96.0f;
    SpectrumView();
    // Takes the tap's latest audio (if any came since last time) and moves
    // the levels on by dtSeconds. True while anything is above the floor.
    bool Update(const SpectrumTap& tap, double sampleRate, double dtSeconds);
    // Level at a frequency (of the point whose band holds it), dBFS.
    float LevelDb(double hz) const noexcept;
    static double PointHz(std::uint32_t i) noexcept;
    void Clear();

private:
    std::vector<float> window_;
    std::vector<float> samples_;
    std::vector<std::complex<float>> bins_;
    std::vector<float> levels_; // kPoints
    std::uint64_t lastWritten_ = 0;
};

} // namespace rgsdaw::dsp
