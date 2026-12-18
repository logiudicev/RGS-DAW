#include "NoteCapture.h"

#include "SongSchedule.h"

#include <algorithm>
#include <cmath>
#include <optional>

namespace rgsdaw::app {

namespace {
constexpr double kShortest = 0.05; // steps: a tap is still a note
}

std::map<std::uint32_t, std::vector<model::Note>> NotesFromRecording(const std::vector<audio::RecordedNote>& played,
                                                                     const model::Project& project,
                                                                     const NoteCaptureSettings& settings) {
    std::map<std::uint32_t, std::vector<model::Note>> out;
    const double patSteps = std::max(1.0, settings.patternSteps);
    struct Held {
        double beat = 0.0;
        float velocity = 0.8f;
    };
    std::map<std::uint32_t, std::map<int, Held>> held; // channel -> key -> when it went down
    auto place = [&](std::uint32_t track, int key, const Held& h, double endBeat) {
        const double rel = h.beat - settings.startBeat;
        double start = std::fmod(rel * model::kStepsPerBeat, patSteps);
        if (start < 0.0) start += patSteps;
        double span = endBeat - h.beat;
        if (span < 0.0 && settings.loopBeats > 0.0) span += settings.loopBeats; // held across the loop point
        const double length = std::clamp(span * model::kStepsPerBeat, kShortest, patSteps);
        out[track].push_back(model::Note{key, start, length, std::clamp(h.velocity, 0.01f, 1.0f)});
    };
    for (const audio::RecordedNote& n : played) {
        const double beat = FrameToBeat(project, n.frame, settings.sampleRate);
        auto& keys = held[n.track];
        if (n.on) {
            if (auto it = keys.find(n.key); it != keys.end()) place(n.track, n.key, it->second, beat); // pressed again: end the first
            keys[n.key] = Held{beat, n.velocity};
        } else if (auto it = keys.find(n.key); it != keys.end()) {
            place(n.track, n.key, it->second, beat);
            keys.erase(it);
        }
    }
    for (const auto& [track, keys] : held) {
        for (const auto& [key, h] : keys) place(track, key, h, settings.stopBeat);
    }
    return out;
}

} // namespace rgsdaw::app
