#pragma once
// Turning keys played while recording into pattern notes: each key's press
// and release become one note, placed by where it was played relative to
// where recording began, wrapped by the pattern's length (so passes of a
// looping pattern overdub into it).

#include "rgsdaw/audio/Engine.h"
#include "rgsdaw/model/Project.h"

#include <cstdint>
#include <map>
#include <vector>

namespace rgsdaw::app {

struct NoteCaptureSettings {
    double sampleRate = 48000.0;
    double startBeat = 0.0;       // song position where recording began (0 in pattern mode)
    double stopBeat = 0.0;        // where it stopped: keys still held end here
    double patternSteps = 16.0;   // the pattern's length
    double loopBeats = 0.0;       // playback looping this many beats (0: no loop): a key let go
                                  // after the loop jumped back counts the rest of the loop
};

// Notes per channel, in the order played.
std::map<std::uint32_t, std::vector<model::Note>> NotesFromRecording(const std::vector<audio::RecordedNote>& played,
                                                                     const model::Project& project,
                                                                     const NoteCaptureSettings& settings);

} // namespace rgsdaw::app
