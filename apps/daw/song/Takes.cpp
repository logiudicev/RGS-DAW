#include "Takes.h"

#include <algorithm>
#include <cmath>

namespace rgsdaw::app {

namespace {

model::Clip AudioClip(double start, double length, double offset) {
    model::Clip c;
    c.kind = model::ClipKind::Audio;
    c.startBeat = start;
    c.lengthBeats = length;
    c.offsetBeats = offset;
    return c;
}

bool Overlaps(const model::Clip& a, const model::Clip& b) {
    return a.startBeat < b.startBeat + b.lengthBeats && b.startBeat < a.startBeat + a.lengthBeats;
}

} // namespace

std::vector<model::Clip> TakePassClips(double startBeat, double takeBeats, const model::SongMarkers& markers) {
    std::vector<model::Clip> out;
    if (!std::isfinite(startBeat) || !std::isfinite(takeBeats) || takeBeats <= 0.0) return out;
    const double loopLen = markers.loopEndBeat - markers.loopStartBeat;
    const bool looped = markers.loop && loopLen > 0.0 && startBeat >= markers.loopStartBeat &&
                        startBeat < markers.loopEndBeat && startBeat + takeBeats > markers.loopEndBeat;
    if (!looped) {
        out.push_back(AudioClip(startBeat, takeBeats, 0.0));
        return out;
    }
    // The first pass: from where recording began to the loop end.
    const double first = markers.loopEndBeat - startBeat;
    out.push_back(AudioClip(startBeat, first, 0.0));
    // Then whole passes over the loop, and maybe a last, shorter one.
    for (double offset = first; offset < takeBeats; offset += loopLen) {
        const double len = std::min(loopLen, takeBeats - offset);
        if (len < kMinPassBeats) break;
        out.push_back(AudioClip(markers.loopStartBeat, len, offset));
    }
    for (std::size_t i = 0; i + 1 < out.size(); ++i) out[i].muted = true; // the newest pass plays
    // Stopped part-way through the loop: the newest pass doesn't reach the
    // loop end, so the whole pass before it plays the rest (nothing goes
    // silent). That pass is cut where the newest one ends.
    if (out.size() >= 2) {
        const model::Clip last = out.back();
        model::Clip& before = out[out.size() - 2];
        if (last.lengthBeats < loopLen - 1e-9 && before.lengthBeats >= loopLen - 1e-9) {
            model::Clip rest = before;
            rest.startBeat = before.startBeat + last.lengthBeats;
            rest.lengthBeats = before.lengthBeats - last.lengthBeats;
            rest.offsetBeats = before.offsetBeats + last.lengthBeats;
            rest.muted = false;
            before.lengthBeats = last.lengthBeats;
            out.insert(out.end() - 1, rest);
        }
    }
    return out;
}

void PlaceOnFreeLanes(const model::Project& project, std::vector<model::Clip>& clips) {
    std::vector<model::Clip> placed; // clips given a lane so far, as obstacles
    for (model::Clip& c : clips) {
        std::uint32_t lane = 0;
        for (; lane + 1 < model::kMaxPlaylistLanes; ++lane) {
            const auto busy = [&](const model::Clip& other) { return other.lane == lane && Overlaps(c, other); };
            if (std::none_of(project.clips.begin(), project.clips.end(), busy) && std::none_of(placed.begin(), placed.end(), busy)) {
                break;
            }
        }
        c.lane = lane;
        placed.push_back(c);
    }
}

} // namespace rgsdaw::app
