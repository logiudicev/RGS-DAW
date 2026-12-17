#pragma once
// The arrangement as timed events for the audio engine: each channel's notes
// (steps and piano-roll notes from the pattern clips that play it) and the
// regions of its take (audio clips), plus where the transport starts, stops
// and loops. Built on the UI thread whenever the song or the mode changes.

#include "rgsdaw/audio/RenderGraph.h"
#include "rgsdaw/model/Project.h"

#include <cstdint>
#include <map>
#include <memory>

namespace rgsdaw::app {

enum class PlayMode { Song, Pattern };

struct SongSchedule {
    std::map<std::uint32_t, std::shared_ptr<audio::TrackSchedule>> tracks; // every channel, possibly empty
    std::uint64_t startFrame = 0;
    std::uint64_t endFrame = 0;
    bool loop = false;
    std::uint64_t loopStart = 0;
    std::uint64_t loopEnd = 0;
};

// Song: every audible clip on the playlist, between the song markers.
// Pattern: `patternId` alone, looped.
SongSchedule BuildSchedule(const model::Project& project, double sampleRate, PlayMode mode, std::uint32_t patternId);

// Beats on the transport to frames, and back, at the project's tempo.
std::uint64_t BeatToFrame(const model::Project& project, double beat, double sampleRate);
double FrameToBeat(const model::Project& project, std::uint64_t frame, double sampleRate);

// The pitch of a MIDI note, and the level of the built-in voice at a velocity.
float NoteHz(int key);
inline constexpr float kVoiceLevel = 0.25f;
// The key a step plays on an instrument: MIDI 60, as in FL Studio (it names it C5; we say C4).
inline constexpr int kStepKey = 60;

} // namespace rgsdaw::app
