#pragma once
// Showing and editing described parameters (dsp::ParamInfo): knob position,
// rounding a dragged value to what its text shows, and the text itself.

#include "rgsdaw/dsp/Effect.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>

namespace rgsdaw::app {

// Knob position 0..1 for a parameter value, and back.
inline float ToNorm(const dsp::ParamInfo& p, float v) {
    if (p.max <= p.min) return 0.0f;
    if (p.logScale && p.min > 0.0f) return std::clamp(std::log(v / p.min) / std::log(p.max / p.min), 0.0f, 1.0f);
    return std::clamp((v - p.min) / (p.max - p.min), 0.0f, 1.0f);
}
inline float FromNorm(const dsp::ParamInfo& p, float n) {
    n = std::clamp(n, 0.0f, 1.0f);
    if (p.logScale && p.min > 0.0f) return p.min * std::pow(p.max / p.min, n);
    return p.min + n * (p.max - p.min);
}

// Rounds a dragged value to what the knob's text can show, so the file
// stores 1.2 kHz rather than 1203.774 Hz.
inline float SnapParam(const dsp::ParamInfo& p, float v) {
    auto sig3 = [](float x) {
        if (x <= 0.0f) return x;
        const float mag = std::pow(10.0f, std::floor(std::log10(x)) - 2.0f);
        return std::round(x / mag) * mag;
    };
    switch (p.unit) {
    case dsp::ParamUnit::Hz: return std::clamp(sig3(v), p.min, p.max);
    case dsp::ParamUnit::Db: return std::clamp(std::round(v * 10.0f) / 10.0f, p.min, p.max);
    case dsp::ParamUnit::Ms: return std::clamp(v < 10.0f ? std::round(v * 10.0f) / 10.0f : sig3(v), p.min, p.max);
    case dsp::ParamUnit::Ratio: return std::clamp(v < 10.0f ? std::round(v * 10.0f) / 10.0f : std::round(v), p.min, p.max);
    case dsp::ParamUnit::Percent: return std::clamp(std::round(v), p.min, p.max);
    case dsp::ParamUnit::Choice:
    case dsp::ParamUnit::Toggle: return std::clamp(std::round(v), p.min, p.max);
    case dsp::ParamUnit::None: return std::clamp(std::round(v * 100.0f) / 100.0f, p.min, p.max);
    case dsp::ParamUnit::Note: return std::clamp(std::round(v), p.min, p.max);
    case dsp::ParamUnit::Semitones: return std::clamp(std::round(v * 100.0f) / 100.0f, p.min, p.max);
    }
    return v;
}

inline std::string HzText(float hz) {
    char buf[32];
    if (hz >= 1000.0f) std::snprintf(buf, sizeof buf, hz >= 10000.0f ? "%.1f kHz" : "%.2f kHz", static_cast<double>(hz / 1000.0f));
    else std::snprintf(buf, sizeof buf, "%.0f Hz", static_cast<double>(hz));
    return buf;
}

inline std::string ParamText(const dsp::ParamInfo& p, float v) {
    char buf[48];
    switch (p.unit) {
    case dsp::ParamUnit::Hz: return HzText(v);
    case dsp::ParamUnit::Db: std::snprintf(buf, sizeof buf, "%+.1f dB", static_cast<double>(v)); break;
    case dsp::ParamUnit::Ms:
        if (v >= 1000.0f) std::snprintf(buf, sizeof buf, "%.2f s", static_cast<double>(v / 1000.0f));
        else std::snprintf(buf, sizeof buf, v < 10.0f ? "%.1f ms" : "%.0f ms", static_cast<double>(v));
        break;
    case dsp::ParamUnit::Ratio: std::snprintf(buf, sizeof buf, v < 10.0f ? "%.1f:1" : "%.0f:1", static_cast<double>(v)); break;
    case dsp::ParamUnit::Percent: std::snprintf(buf, sizeof buf, "%.0f%%", static_cast<double>(v)); break;
    case dsp::ParamUnit::Choice: {
        const int i = static_cast<int>(std::lround(v - p.min));
        return p.choices != nullptr ? p.choices[std::max(0, i)] : std::to_string(i);
    }
    case dsp::ParamUnit::Toggle: return v >= 0.5f ? "On" : "Off";
    case dsp::ParamUnit::None: std::snprintf(buf, sizeof buf, "%.2f", static_cast<double>(v)); break;
    case dsp::ParamUnit::Note: {
        // MIDI 60 = C4, as FL Studio names it.
        static const char* const kNames[] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
        const int n = static_cast<int>(std::lround(v));
        std::snprintf(buf, sizeof buf, "%s%d", kNames[((n % 12) + 12) % 12], n / 12 - 1);
        break;
    }
    case dsp::ParamUnit::Semitones:
        if (std::fabs(v - std::round(v)) < 0.005f) std::snprintf(buf, sizeof buf, "%+d st", static_cast<int>(std::lround(v)));
        else std::snprintf(buf, sizeof buf, "%+.2f st", static_cast<double>(v));
        break;
    }
    return buf;
}


} // namespace rgsdaw::app
