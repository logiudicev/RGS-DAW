#pragma once
// Takes on the Playlist: how a finished recording becomes clips (one per loop
// pass, stacked on free lanes), and comping (which take plays a phrase).

#include "rgsdaw/model/Project.h"

#include <cstdint>
#include <vector>

namespace rgsdaw::app {

// The clips for a take that starts at `startBeat` and lasts `takeBeats`.
// Recording with the loop on (and starting inside it) wraps the transport,
// so the file holds pass after pass: each pass becomes a clip at the loop,
// offset into the file, and every pass but the newest is muted. If the
// newest pass stops short of the loop end, the pass before it plays the
// rest (it is cut where the newest ends, so it's two clips, the first
// muted). Otherwise one clip. A last pass shorter than kMinPassBeats is
// dropped. Lanes are left at 0: PlaceOnFreeLanes assigns them.
inline constexpr double kMinPassBeats = 0.25;
std::vector<model::Clip> TakePassClips(double startBeat, double takeBeats, const model::SongMarkers& markers);

// Puts each clip on the first lane, from the top, that is free across the
// clip's span and not already given to an earlier clip in the list: passes
// stack downwards as takes.
void PlaceOnFreeLanes(const model::Project& project, std::vector<model::Clip>& clips);

} // namespace rgsdaw::app
