#pragma once
// Loudness measurement for song sections (ITU-R BS.1770-4 / EBU R 128):
// integrated loudness in LUFS (K-weighted, 400 ms blocks with 75% overlap,
// gated at -70 LUFS and 10 LU below the ungated mean) and true peak in dBTP
// (4x oversampled). Shared with the engine (ADR 0002), so both ends measure
// the same way. No dependencies.
//
// And vocal phrase detection: which bars of a section's vocal stem are sung,
// grouped into phrases the engine must play whole.

#include "rgsdaw/songfile/SongManifest.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

namespace rgsdaw::songfile {

class LoudnessMeter {
public:
    explicit LoudnessMeter(double sampleRate);
    // Stereo audio, any number of frames per call.
    void Add(const float* left, const float* right, std::size_t frames);
    // -inf (std::nullopt) while nothing passes the gates.
    std::optional<double> IntegratedLufs() const;
    // Ungated, over the last 400 ms and the last 3 s (EBU R128 momentary and
    // short-term); nullopt before that much audio, or for silence.
    std::optional<double> MomentaryLufs() const;
    std::optional<double> ShortTermLufs() const;
    // Starts over (integrated, momentary, short-term and true peak).
    void Reset();
    // Highest true peak so far, in dBTP; nullopt for digital silence.
    std::optional<double> TruePeakDbtp() const;

private:
    struct Biquad {
        double b0, b1, b2, a1, a2;
        double z1 = 0.0, z2 = 0.0;
        double Run(double x) {
            const double y = b0 * x + z1;
            z1 = b1 * x - a1 * y + z2;
            z2 = b2 * x - a2 * y;
            return y;
        }
    };
    std::array<Biquad, 2> shelf_{};
    std::array<Biquad, 2> highPass_{};
    std::size_t step_;         // 100 ms of frames
    std::size_t inStep_ = 0;   // frames into the current step
    double stepEnergy_ = 0.0;  // sum of K-weighted squares, both channels, this step
    std::vector<double> steps_; // energy per 100 ms step
    std::vector<double> blocks_; // mean square per 400 ms block
    // True peak: 4x polyphase interpolation over the last kTaps samples.
    static constexpr std::size_t kTaps = 12;
    std::array<std::array<double, kTaps>, 4> phases_{};
    std::array<std::array<double, kTaps>, 2> history_{};
    std::size_t historyAt_ = 0;
    double truePeak_ = 0.0;
};

// Loudness of a whole section as it plays: all its stems summed.
std::optional<Loudness> MeasureLoudness(const std::vector<const std::vector<float>*>& lefts,
                                        const std::vector<const std::vector<float>*>& rights, std::size_t frames,
                                        double sampleRate);

// Bars (from 0) of a vocal stem that are sung, as phrases of consecutive
// bars. A bar counts as sung when at least `minSungFraction` of its 50 ms
// windows are within `rangeDb` of the stem's loudest window and above
// `floorDbfs`. Only the first `barCount` bars are looked at (the tail isn't
// part of the section).
std::vector<VocalPhrase> DetectVocalPhrases(const std::vector<float>& left, const std::vector<float>& right,
                                            double sampleRate, double framesPerBar, std::uint32_t barCount,
                                            double rangeDb = 30.0, double floorDbfs = -50.0,
                                            double minSungFraction = 0.15);

} // namespace rgsdaw::songfile
