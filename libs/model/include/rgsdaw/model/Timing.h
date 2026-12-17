#pragma once
// Musical time. Tempo is in beats per minute, where a beat is one note of
// the time signature's unit (a quarter note in 4/4, an eighth in 6/8).
// A step is a quarter of a beat (a 16th note in 4/4). Positions on the
// playlist are in beats from the song start.

#include <cstdint>
#include <string>

namespace rgsdaw::model {

inline constexpr int kTicksPerBeat = 96;
inline constexpr int kStepsPerBeat = 4;

struct TimeSignature {
    std::uint32_t beatsPerBar = 4;
    std::uint32_t beatUnit = 4;
    bool operator==(const TimeSignature&) const = default;
};

double SecondsPerBeat(double tempo) noexcept;
double BeatsToSeconds(double beats, double tempo) noexcept;
double SecondsToBeats(double seconds, double tempo) noexcept;
std::uint64_t BeatsToFrames(double beats, double tempo, double sampleRate) noexcept;
double FramesToBeats(std::uint64_t frames, double tempo, double sampleRate) noexcept;
// Bar 1 starts at beat 0.
double BarToBeats(double bar, const TimeSignature& ts) noexcept;

struct BarsBeatsTicks {
    std::uint64_t bar = 1;  // 1-based
    std::uint32_t beat = 1; // 1-based
    std::uint32_t tick = 0; // 0..kTicksPerBeat-1
    bool operator==(const BarsBeatsTicks&) const = default;
};
BarsBeatsTicks ToBarsBeatsTicks(double beats, const TimeSignature& ts) noexcept;
// "3:2:048"
std::string FormatBarsBeatsTicks(const BarsBeatsTicks& bbt);
// "1:05.250" (minutes:seconds.milliseconds)
std::string FormatMinutesSeconds(double seconds);

} // namespace rgsdaw::model
