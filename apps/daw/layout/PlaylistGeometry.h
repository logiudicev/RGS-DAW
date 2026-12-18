#pragma once
// Playlist geometry with no drawing: snapping, lane positions with per-lane
// heights, and which clips a selection box covers.

#include "rgsdaw/model/Project.h"

#include <cstdint>
#include <optional>
#include <vector>

namespace rgsdaw::app {

// The Playlist's snap grid (FL Studio's "snap" menu).
enum class Snap : std::uint8_t { None, Step, HalfBeat, Beat, Bar };
inline constexpr Snap kAllSnaps[] = {Snap::None, Snap::Step, Snap::HalfBeat, Snap::Beat, Snap::Bar};
const char* SnapName(Snap snap) noexcept;
// Grid size in beats; 0 for None.
double SnapBeats(Snap snap, std::uint32_t beatsPerBar) noexcept;
// Nearest grid line (or the one at or before `beat` when `floor`); unchanged with None.
double SnapBeat(double beat, Snap snap, std::uint32_t beatsPerBar, bool floor = false) noexcept;

// The Playlist tools, in toolbar order (and Controller's SetPlaylistTool order).
// Comp: drag across a take's phrase to hear that phrase from it (vocal comping).
enum class PlaylistTool : std::uint8_t { Draw, Paint, Delete, Mute, Slice, Select, Zoom, Comp };
inline constexpr PlaylistTool kAllTools[] = {PlaylistTool::Draw, PlaylistTool::Paint, PlaylistTool::Delete, PlaylistTool::Mute,
                                             PlaylistTool::Slice, PlaylistTool::Select, PlaylistTool::Zoom, PlaylistTool::Comp};
const char* ToolName(PlaylistTool tool) noexcept;
char ToolKey(PlaylistTool tool) noexcept; // 'P', 'B', ...

// Where lanes sit, in pixels from the top of the lane area (before scrolling).
class LaneLayout {
public:
    // `count` lanes; each lane's height is the project's (logical px) or
    // `defaultHeight`, times `scale`, rounded to whole pixels.
    LaneLayout(const model::Project& project, std::uint32_t count, float defaultHeight, float scale);
    std::uint32_t Count() const noexcept { return static_cast<std::uint32_t>(tops_.size()) - 1; }
    float Top(std::uint32_t lane) const noexcept;    // lanes past the end continue at the default height
    float Height(std::uint32_t lane) const noexcept;
    float Total() const noexcept { return tops_.back(); }
    // The lane at `y` (clamped to 0..kMaxPlaylistLanes-1); below the last lane counts on at the default height.
    std::uint32_t LaneAt(float y) const noexcept;

private:
    std::vector<float> tops_; // count + 1 entries
    float defaultPx_ = 1.0f;
};

// Ids of the clips that overlap beats [beat0, beat1) on lanes lane0..lane1
// (either order).
std::vector<std::uint32_t> ClipsInBox(const model::Project& project, double beat0, double beat1, std::uint32_t lane0,
                                      std::uint32_t lane1);

// An automation clip drawn in a box: clip beat `b` (offsetBeats..offsetBeats
// + lengthBeats) at x = left + (b - offsetBeats) * pxPerBeat; value v at
// y = top + (1 - v) * height.
struct AutomationBox {
    float left = 0.0f, top = 0.0f, height = 1.0f, pxPerBeat = 1.0f;
    double offsetBeats = 0.0, lengthBeats = 0.0;
    float X(double beat) const noexcept { return left + static_cast<float>((beat - offsetBeats) * static_cast<double>(pxPerBeat)); }
    float Y(float value) const noexcept { return top + (1.0f - value) * height; }
    double BeatAt(float x) const noexcept { return offsetBeats + static_cast<double>((x - left) / pxPerBeat); }
    float ValueAt(float y) const noexcept;
};
// The visible point nearest (x, y) within `radius` px, or none.
std::optional<std::size_t> AutomationPointAt(const std::vector<model::AutomationPoint>& points, const AutomationBox& box, float x, float y,
                                             float radius);

} // namespace rgsdaw::app
