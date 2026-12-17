#include "rgsdaw/model/Timing.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace rgsdaw::model {

double SecondsPerBeat(double tempo) noexcept { return 60.0 / std::max(1.0, tempo); }
double BeatsToSeconds(double beats, double tempo) noexcept { return beats * SecondsPerBeat(tempo); }
double SecondsToBeats(double seconds, double tempo) noexcept { return seconds / SecondsPerBeat(tempo); }

std::uint64_t BeatsToFrames(double beats, double tempo, double sampleRate) noexcept {
    return static_cast<std::uint64_t>(std::llround(std::max(0.0, BeatsToSeconds(beats, tempo) * sampleRate)));
}

double FramesToBeats(std::uint64_t frames, double tempo, double sampleRate) noexcept {
    return SecondsToBeats(static_cast<double>(frames) / std::max(1.0, sampleRate), tempo);
}

double BarToBeats(double bar, const TimeSignature& ts) noexcept {
    return (bar - 1.0) * static_cast<double>(std::max<std::uint32_t>(1, ts.beatsPerBar));
}

BarsBeatsTicks ToBarsBeatsTicks(double beats, const TimeSignature& ts) noexcept {
    const std::uint32_t perBar = std::max<std::uint32_t>(1, ts.beatsPerBar);
    // Work in whole ticks so 1.9999999 beats doesn't show as beat 1, tick 96.
    const auto ticks = static_cast<std::uint64_t>(std::llround(std::max(0.0, beats) * kTicksPerBeat));
    const std::uint64_t wholeBeats = ticks / kTicksPerBeat;
    BarsBeatsTicks out;
    out.bar = wholeBeats / perBar + 1;
    out.beat = static_cast<std::uint32_t>(wholeBeats % perBar) + 1;
    out.tick = static_cast<std::uint32_t>(ticks % kTicksPerBeat);
    return out;
}

std::string FormatBarsBeatsTicks(const BarsBeatsTicks& bbt) {
    char text[48];
    std::snprintf(text, sizeof(text), "%llu:%u:%03u", static_cast<unsigned long long>(bbt.bar), bbt.beat, bbt.tick);
    return text;
}

std::string FormatMinutesSeconds(double seconds) {
    const auto ms = static_cast<std::uint64_t>(std::llround(std::max(0.0, seconds) * 1000.0));
    char text[48];
    std::snprintf(text, sizeof(text), "%llu:%02u.%03u", static_cast<unsigned long long>(ms / 60000),
                  static_cast<unsigned>((ms / 1000) % 60), static_cast<unsigned>(ms % 1000));
    return text;
}

} // namespace rgsdaw::model
