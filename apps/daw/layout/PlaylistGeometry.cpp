#include "PlaylistGeometry.h"

#include "rgsdaw/model/Timing.h"

#include <algorithm>
#include <cmath>

namespace rgsdaw::app {

const char* SnapName(Snap snap) noexcept {
    switch (snap) {
    case Snap::None: return "None";
    case Snap::Step: return "Step";
    case Snap::HalfBeat: return "1/2 beat";
    case Snap::Beat: return "Beat";
    case Snap::Bar: return "Bar";
    }
    return "";
}

double SnapBeats(Snap snap, std::uint32_t beatsPerBar) noexcept {
    switch (snap) {
    case Snap::None: return 0.0;
    case Snap::Step: return 1.0 / model::kStepsPerBeat;
    case Snap::HalfBeat: return 0.5;
    case Snap::Beat: return 1.0;
    case Snap::Bar: return static_cast<double>(std::max<std::uint32_t>(1, beatsPerBar));
    }
    return 0.0;
}

double SnapBeat(double beat, Snap snap, std::uint32_t beatsPerBar, bool floor) noexcept {
    const double g = SnapBeats(snap, beatsPerBar);
    if (g <= 0.0 || !std::isfinite(beat)) return beat;
    return (floor ? std::floor(beat / g + 1e-9) : std::round(beat / g)) * g;
}

const char* ToolName(PlaylistTool tool) noexcept {
    switch (tool) {
    case PlaylistTool::Draw: return "Draw";
    case PlaylistTool::Paint: return "Paint";
    case PlaylistTool::Delete: return "Delete";
    case PlaylistTool::Mute: return "Mute";
    case PlaylistTool::Slice: return "Slice";
    case PlaylistTool::Select: return "Select";
    case PlaylistTool::Zoom: return "Zoom";
    case PlaylistTool::Comp: return "Comp";
    }
    return "";
}

char ToolKey(PlaylistTool tool) noexcept {
    switch (tool) {
    case PlaylistTool::Draw: return 'P';
    case PlaylistTool::Paint: return 'B';
    case PlaylistTool::Delete: return 'D';
    case PlaylistTool::Mute: return 'T';
    case PlaylistTool::Slice: return 'C';
    case PlaylistTool::Select: return 'E';
    case PlaylistTool::Zoom: return 'Z';
    case PlaylistTool::Comp: return 'K';
    }
    return '?';
}

LaneLayout::LaneLayout(const model::Project& project, std::uint32_t count, float defaultHeight, float scale) {
    defaultPx_ = std::max(1.0f, std::round(defaultHeight * scale));
    tops_.reserve(count + 1);
    float y = 0.0f;
    tops_.push_back(y);
    for (std::uint32_t lane = 0; lane < count; ++lane) {
        const float h = project.Lane(lane).height;
        y += h > 0.0f ? std::max(1.0f, std::round(h * scale)) : defaultPx_;
        tops_.push_back(y);
    }
}

float LaneLayout::Top(std::uint32_t lane) const noexcept {
    if (lane < tops_.size()) return tops_[lane];
    return tops_.back() + static_cast<float>(lane - Count()) * defaultPx_;
}

float LaneLayout::Height(std::uint32_t lane) const noexcept {
    if (lane < Count()) return tops_[lane + 1] - tops_[lane];
    return defaultPx_;
}

std::uint32_t LaneLayout::LaneAt(float y) const noexcept {
    if (y <= 0.0f) return 0;
    if (y >= tops_.back()) {
        const auto extra = static_cast<std::uint32_t>((y - tops_.back()) / defaultPx_);
        return std::min(Count() + extra, model::kMaxPlaylistLanes - 1);
    }
    const auto it = std::upper_bound(tops_.begin(), tops_.end(), y);
    return static_cast<std::uint32_t>((it - tops_.begin()) - 1);
}

std::vector<std::uint32_t> ClipsInBox(const model::Project& project, double beat0, double beat1, std::uint32_t lane0,
                                      std::uint32_t lane1) {
    if (beat1 < beat0) std::swap(beat0, beat1);
    if (lane1 < lane0) std::swap(lane0, lane1);
    std::vector<std::uint32_t> ids;
    for (const model::Clip& c : project.clips) {
        if (c.lane < lane0 || c.lane > lane1) continue;
        if (c.startBeat < beat1 && c.startBeat + c.lengthBeats > beat0) ids.push_back(c.id);
    }
    return ids;
}

float AutomationBox::ValueAt(float y) const noexcept {
    if (height <= 0.0f) return 0.5f;
    return std::clamp(1.0f - (y - top) / height, 0.0f, 1.0f);
}

std::optional<std::size_t> AutomationPointAt(const std::vector<model::AutomationPoint>& points, const AutomationBox& box, float x, float y,
                                             float radius) {
    std::optional<std::size_t> best;
    float bestD = radius * radius;
    for (std::size_t i = 0; i < points.size(); ++i) {
        const model::AutomationPoint& pt = points[i];
        if (pt.beat < box.offsetBeats || pt.beat > box.offsetBeats + box.lengthBeats) continue; // sliced off
        const float dx = box.X(pt.beat) - x, dy = box.Y(pt.value) - y;
        const float d = dx * dx + dy * dy;
        if (d <= bestD) { // ties: the later point (the one on top)
            bestD = d;
            best = i;
        }
    }
    return best;
}

} // namespace rgsdaw::app
