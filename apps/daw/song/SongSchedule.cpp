#include "SongSchedule.h"

#include "rgsdaw/model/Timing.h"

#include <algorithm>
#include <cmath>

namespace rgsdaw::app {

namespace {

// Adds one pattern's events for `track` between [fromBeat, toBeat) of the
// transport, the pattern starting (beat 0 of it) at `originBeat` and
// repeating every pattern length.
void AddPatternEvents(const model::Project& project, const model::Pattern& pattern, const model::Track& track,
                      double originBeat, double fromBeat, double toBeat, double sampleRate, audio::TrackSchedule& out) {
    const model::PatternChannel* pc = pattern.Find(track.id);
    if (pc == nullptr || !track.PlaysNotes()) return; // the built-in voice or an instrument plays notes
    const double patternBeats = project.PatternBeats(pattern);
    if (patternBeats <= 0.0 || toBeat <= fromBeat) return;
    const double stepBeats = 1.0 / model::kStepsPerBeat;
    // First repeat that can reach fromBeat.
    double repeat = std::floor((fromBeat - originBeat) / patternBeats);
    for (double base = originBeat + repeat * patternBeats; base < toBeat; base += patternBeats) {
        auto add = [&](double startInPattern, double lengthBeats, float hz, int key, float velocity) {
            const double s = base + startInPattern;
            double e = s + lengthBeats;
            if (s < fromBeat - 1e-9 || s >= toBeat) return; // notes start inside the clip
            e = std::min(e, toBeat);                       // and are cut at its end
            audio::ScheduledNote n;
            n.start = BeatToFrame(project, s, sampleRate);
            n.end = std::max(n.start + 1, BeatToFrame(project, e, sampleRate));
            n.hz = hz;
            n.level = kVoiceLevel * velocity;
            n.key = static_cast<std::uint8_t>(std::clamp(key, 0, 127));
            n.velocity = velocity;
            out.notes.push_back(n);
        };
        // Swing (FL Studio's): every second step a third of a step late at
        // 100%, times the channel's swing mix; it still ends where the step does.
        const double swingBeats = static_cast<double>(std::clamp(project.swing * track.swingMix, 0.0f, 1.0f)) * stepBeats / 3.0;
        for (std::size_t i = 0; i < pc->steps.size() && i < pattern.lengthSteps; ++i) {
            // Steps play the channel's tone on the built-in voice, and C5 (MIDI 60) on an instrument, as in FL Studio.
            if (!pc->steps[i]) continue;
            const double late = (i % 2 == 1) ? swingBeats : 0.0;
            add(static_cast<double>(i) * stepBeats + late, stepBeats - late, track.toneHz, kStepKey, 0.8f);
        }
        for (const model::Note& note : pc->notes) {
            if (note.start >= static_cast<double>(pattern.lengthSteps)) continue;
            add(note.start * stepBeats, note.length * stepBeats, NoteHz(note.key), note.key, note.velocity);
        }
    }
}

void Finish(audio::TrackSchedule& s, double sampleRate) {
    std::sort(s.notes.begin(), s.notes.end(), [](const audio::ScheduledNote& a, const audio::ScheduledNote& b) { return a.start < b.start; });
    std::sort(s.audio.begin(), s.audio.end(), [](const audio::ScheduledAudio& a, const audio::ScheduledAudio& b) { return a.start < b.start; });
    const auto release = static_cast<std::uint64_t>(audio::kVoiceReleaseSeconds * sampleRate) + 1;
    for (const audio::ScheduledNote& n : s.notes) s.longestNote = std::max(s.longestNote, n.end - n.start + release);
}

} // namespace

float NoteHz(int key) { return 440.0f * std::pow(2.0f, static_cast<float>(key - 69) / 12.0f); }

std::uint64_t BeatToFrame(const model::Project& project, double beat, double sampleRate) {
    const double seconds = std::max(0.0, beat) * 60.0 / project.tempo;
    return static_cast<std::uint64_t>(std::llround(seconds * sampleRate));
}

double FrameToBeat(const model::Project& project, std::uint64_t frame, double sampleRate) {
    return static_cast<double>(frame) / sampleRate * project.tempo / 60.0;
}

SongSchedule BuildSchedule(const model::Project& project, double sampleRate, PlayMode mode, std::uint32_t patternId) {
    SongSchedule out;
    for (const model::Track& t : project.tracks) out.tracks[t.id] = std::make_shared<audio::TrackSchedule>();

    if (mode == PlayMode::Pattern) {
        const model::Pattern* p = project.FindPattern(patternId);
        if (p == nullptr && !project.patterns.empty()) p = &project.patterns.front();
        if (p != nullptr) {
            const double beats = project.PatternBeats(*p);
            for (const model::Track& t : project.tracks) AddPatternEvents(project, *p, t, 0.0, 0.0, beats, sampleRate, *out.tracks[t.id]);
            out.loop = true;
            out.loopStart = 0;
            out.loopEnd = std::max<std::uint64_t>(1, BeatToFrame(project, beats, sampleRate));
            out.endFrame = out.loopEnd;
        }
    } else {
        for (const model::Clip& clip : project.clips) {
            if (!project.ClipAudible(clip)) continue;
            const double from = clip.startBeat, to = clip.startBeat + clip.lengthBeats;
            if (clip.kind == model::ClipKind::Pattern) {
                const model::Pattern* p = project.FindPattern(clip.patternId);
                if (p == nullptr) continue;
                for (const model::Track& t : project.tracks) {
                    AddPatternEvents(project, *p, t, from - clip.offsetBeats, from, to, sampleRate, *out.tracks[t.id]);
                }
            } else {
                const model::Track* t = project.FindTrack(clip.trackId);
                const std::string* take = project.TakeOf(clip);
                if (t == nullptr || take == nullptr) continue;
                // Which of the channel's takes (comping): its index in TakesOf,
                // the same order the graph lists the channel's takes in.
                const std::vector<std::string> takes = project.TakesOf(t->id);
                const auto found = std::find(takes.begin(), takes.end(), *take);
                if (found == takes.end()) continue;
                audio::ScheduledAudio a;
                a.start = BeatToFrame(project, from, sampleRate);
                a.end = BeatToFrame(project, to, sampleRate);
                a.sourceOffset = BeatToFrame(project, clip.offsetBeats, sampleRate);
                a.source = static_cast<std::uint32_t>(found - takes.begin());
                out.tracks[t->id]->audio.push_back(a);
            }
        }
        const model::SongMarkers& m = project.markers;
        out.startFrame = BeatToFrame(project, m.startBeat, sampleRate);
        const double endBeat = project.SongEndBeat();
        out.endFrame = std::max(out.startFrame + 1, BeatToFrame(project, endBeat, sampleRate));
        out.loop = m.loop && m.loopEndBeat > m.loopStartBeat;
        out.loopStart = BeatToFrame(project, m.loopStartBeat, sampleRate);
        out.loopEnd = BeatToFrame(project, m.loopEndBeat, sampleRate);
    }
    // A frozen channel plays its frozen audio, once, where it was rendered
    // from (song mode). Pattern mode has nothing of it to play: the freeze is
    // of the arrangement.
    for (const model::Track& t : project.tracks) {
        if (!t.frozen) continue;
        auto frozen = std::make_shared<audio::TrackSchedule>();
        if (mode == PlayMode::Song) {
            audio::ScheduledAudio a;
            a.start = BeatToFrame(project, t.frozen->startBeat, sampleRate);
            a.end = BeatToFrame(project, t.frozen->startBeat + t.frozen->lengthBeats, sampleRate);
            frozen->audio.push_back(a);
        }
        out.tracks[t.id] = std::move(frozen);
    }
    for (auto& [id, s] : out.tracks) Finish(*s, sampleRate);
    return out;
}

} // namespace rgsdaw::app
