#include "rgsdaw/dsp/Eq.h"

#include <algorithm>
#include <cmath>

namespace rgsdaw::dsp {

namespace {

const char* const kSlopes[] = {"12 dB/oct", "24 dB/oct"};

#define RGSDAW_BAND(prefix, label, fmin, fmax, fdef, on, qmin, qmax, qdef)                      \
    {prefix "_on", label, 0.0f, 1.0f, on, ParamUnit::Toggle},                                    \
    {prefix "_freq", label " freq", fmin, fmax, fdef, ParamUnit::Hz, true},                       \
    {prefix "_gain", label " gain", -24.0f, 24.0f, 0.0f, ParamUnit::Db},                          \
    {prefix "_q", label " Q", qmin, qmax, qdef, ParamUnit::None, true}

const ParamInfo kParams[] = {
    RGSDAW_BAND("lowcut", "Low cut", 20.0f, 2000.0f, 80.0f, 0.0f, 0.3f, 4.0f, 0.707f),
    RGSDAW_BAND("lowshelf", "Low shelf", 20.0f, 1000.0f, 100.0f, 1.0f, 0.3f, 2.0f, 0.707f),
    RGSDAW_BAND("peak1", "Low mid", 20.0f, 20000.0f, 250.0f, 1.0f, 0.1f, 10.0f, 1.0f),
    RGSDAW_BAND("peak2", "Mid", 20.0f, 20000.0f, 1000.0f, 1.0f, 0.1f, 10.0f, 1.0f),
    RGSDAW_BAND("peak3", "High mid", 20.0f, 20000.0f, 4000.0f, 1.0f, 0.1f, 10.0f, 1.0f),
    RGSDAW_BAND("highshelf", "High shelf", 1000.0f, 20000.0f, 8000.0f, 1.0f, 0.3f, 2.0f, 0.707f),
    RGSDAW_BAND("highcut", "High cut", 1000.0f, 20000.0f, 16000.0f, 0.0f, 0.3f, 4.0f, 0.707f),
    {"lowcut_slope", "Low cut slope", 0.0f, 1.0f, 0.0f, ParamUnit::Choice, false, kSlopes},
    {"highcut_slope", "High cut slope", 0.0f, 1.0f, 0.0f, ParamUnit::Choice, false, kSlopes},
    {"output", "Output", -24.0f, 24.0f, 0.0f, ParamUnit::Db},
};
#undef RGSDAW_BAND

constexpr std::uint32_t kSub = 32; // frames between coefficient updates while gliding

} // namespace

Eq::Eq() { InitParams(); }

std::span<const ParamInfo> Eq::Params() const noexcept { return kParams; }

FilterType Eq::TypeOf(int band) noexcept {
    switch (band) {
    case LowCut: return FilterType::LowCut;
    case LowShelf: return FilterType::LowShelf;
    case HighShelf: return FilterType::HighShelf;
    case HighCut: return FilterType::HighCut;
    default: return FilterType::Peak;
    }
}

void Eq::OnPrepare(double, std::uint32_t) {}

void Eq::Reset() noexcept {
    for (BandState& b : bands_) {
        for (int s = 0; s < 2; ++s) {
            b.l[s].Reset();
            b.r[s].Reset();
        }
        b.designed = false;
    }
    Smooth(true);
}

// Moves the smoothed values toward the parameters (snap: at once) and
// redesigns the filters that changed.
void Eq::Smooth(bool snap) noexcept {
    const double fs = SampleRate();
    const double k = snap ? 1.0 : 1.0 - std::exp(-static_cast<double>(kSub) / (0.02 * fs)); // ~20 ms glide
    for (int b = 0; b < kBands; ++b) {
        BandState& s = bands_[b];
        const double tf = ParamD(Freq(b)), tg = ParamD(Gain(b)), tq = ParamD(Q(b));
        const double ta = GetParam(On(b)) >= 0.5f ? 1.0 : 0.0;
        const double f = std::exp(std::log(s.freq) + (std::log(tf) - std::log(s.freq)) * k);
        const double g = s.gain + (tg - s.gain) * k;
        const double q = std::exp(std::log(s.q) + (std::log(tq) - std::log(s.q)) * k);
        double a = s.amount + (ta - s.amount) * k;
        if (std::fabs(a - ta) < 1e-4) a = ta;
        const bool changed = !s.designed || std::fabs(f - s.freq) > 1e-6 * f || std::fabs(g - s.gain) > 1e-6 ||
                             std::fabs(q - s.q) > 1e-6;
        s.freq = f;
        s.gain = g;
        s.q = q;
        s.amount = a;
        if (changed) {
            s.coefs = DesignBiquad(TypeOf(b), fs, f, g, q);
            s.designed = true;
        }
        if (s.amount == 0.0) { // fully off: start clean next time it comes on
            for (int st = 0; st < 2; ++st) {
                s.l[st].Reset();
                s.r[st].Reset();
            }
        }
    }
    const auto to = static_cast<double>(DbToGain(GetParam(kOutput)));
    output_ = snap ? to : output_ + (to - output_) * k;
}

void Eq::ProcessBlock(float* left, float* right, std::uint32_t frames) noexcept {
    for (std::uint32_t start = 0; start < frames; start += kSub) {
        Smooth(false);
        const std::uint32_t end = std::min(frames, start + kSub);
        for (int b = 0; b < kBands; ++b) {
            BandState& s = bands_[b];
            if (s.amount == 0.0) continue;
            const int stages = (b == LowCut && GetParam(kLowCutSlope) >= 0.5f) || (b == HighCut && GetParam(kHighCutSlope) >= 0.5f) ? 2 : 1;
            const auto amt = static_cast<float>(s.amount);
            for (std::uint32_t i = start; i < end; ++i) {
                float yl = left[i], yr = right[i];
                for (int st = 0; st < stages; ++st) {
                    yl = s.l[st].Process(yl, s.coefs);
                    yr = s.r[st].Process(yr, s.coefs);
                }
                left[i] += amt * (yl - left[i]);
                right[i] += amt * (yr - right[i]);
            }
        }
        const auto out = static_cast<float>(output_);
        for (std::uint32_t i = start; i < end; ++i) {
            left[i] *= out;
            right[i] *= out;
        }
    }
    tap_.Write(left, right, frames); // what comes out, for the window's analyser
}

double Eq::ResponseDb(double freq) const noexcept {
    const double fs = SampleRate();
    double db = ParamD(kOutput);
    for (int b = 0; b < kBands; ++b) {
        if (GetParam(On(b)) < 0.5f) continue;
        const BiquadCoefs c = DesignBiquad(TypeOf(b), fs, ParamD(Freq(b)), ParamD(Gain(b)), ParamD(Q(b)));
        const int stages = (b == LowCut && GetParam(kLowCutSlope) >= 0.5f) || (b == HighCut && GetParam(kHighCutSlope) >= 0.5f) ? 2 : 1;
        db += stages * MagnitudeDb(c, fs, freq);
    }
    return db;
}

} // namespace rgsdaw::dsp
