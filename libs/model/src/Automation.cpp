// Automation clips: target names, the curve, and the edit that changes points.

#include "rgsdaw/model/Edits.h"
#include "rgsdaw/model/Project.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <utility>

namespace rgsdaw::model {

namespace {
struct TargetName {
    AutomationTarget target;
    std::string_view key;
};
constexpr std::array<TargetName, 7> kTargets{{
    {AutomationTarget::ChannelVolume, "channel-volume"},
    {AutomationTarget::ChannelPan, "channel-pan"},
    {AutomationTarget::BusVolume, "bus-volume"},
    {AutomationTarget::BusPan, "bus-pan"},
    {AutomationTarget::MasterVolume, "master-volume"},
    {AutomationTarget::EffectParam, "effect-param"},
    {AutomationTarget::InstrumentParam, "instrument-param"},
}};
} // namespace

std::string_view AutomationTargetKey(AutomationTarget target) {
    for (const TargetName& t : kTargets) {
        if (t.target == target) return t.key;
    }
    return kTargets[0].key;
}

std::optional<AutomationTarget> AutomationTargetFromKey(std::string_view key) {
    for (const TargetName& t : kTargets) {
        if (t.key == key) return t.target;
    }
    return std::nullopt;
}

float AutomationValueAt(const Automation& a, double beat) {
    if (a.points.empty()) return 0.5f;
    if (beat <= a.points.front().beat) return a.points.front().value;
    if (beat >= a.points.back().beat) return a.points.back().value;
    const auto next = std::upper_bound(a.points.begin(), a.points.end(), beat,
                                       [](double b, const AutomationPoint& p) { return b < p.beat; });
    const AutomationPoint& hi = *next;
    const AutomationPoint& lo = *(next - 1);
    const double span = hi.beat - lo.beat;
    if (span <= 0.0) return hi.value;
    const double t = (beat - lo.beat) / span;
    return static_cast<float>(static_cast<double>(lo.value) + t * static_cast<double>(hi.value - lo.value));
}

bool AutomationTargetExists(const Project& project, const Automation& a) {
    switch (a.target) {
    case AutomationTarget::ChannelVolume:
    case AutomationTarget::ChannelPan: return project.FindTrack(a.id) != nullptr;
    case AutomationTarget::BusVolume:
    case AutomationTarget::BusPan: return project.FindBus(a.id) != nullptr;
    case AutomationTarget::MasterVolume: return true;
    case AutomationTarget::EffectParam:
        for (const auto& [owner, chain] : project.AllInsertChains()) {
            for (const InsertSlot& s : *chain) {
                if (s.id == a.id) return !a.param.empty(); // a built-in effect's or a plugin's parameter
            }
        }
        return false;
    case AutomationTarget::InstrumentParam: {
        const Track* t = project.FindTrack(a.id);
        return t != nullptr && t->instrument.has_value() && !a.param.empty();
    }
    }
    return false;
}

bool ValidAutomationPoints(const std::vector<AutomationPoint>& points) {
    if (points.empty()) return false;
    for (std::size_t i = 0; i < points.size(); ++i) {
        const AutomationPoint& p = points[i];
        if (!std::isfinite(p.beat) || p.beat < 0.0 || !std::isfinite(p.value) || p.value < 0.0f || p.value > 1.0f) return false;
        if (i > 0 && p.beat < points[i - 1].beat) return false;
    }
    return true;
}

std::unique_ptr<Edit> MakeSetAutomationPoints(const Project& project, std::uint32_t clipId, std::vector<AutomationPoint> points,
                                              std::string mergeKey) {
    const Clip* c = project.FindClip(clipId);
    if (c == nullptr || c->kind != ClipKind::Automation || !c->automation || !ValidAutomationPoints(points)) return nullptr;
    if (c->automation->points == points) return nullptr;
    Project after = project;
    for (Clip& clip : after.clips) {
        if (clip.id == clipId) clip.automation->points = std::move(points);
    }
    return MakeSnapshotEdit(project, std::move(after), "Edit automation", std::move(mergeKey));
}

std::unique_ptr<Edit> MakeAddAutomationClip(const Project& project, AutomationTarget target, std::uint32_t id, std::string param,
                                            float value, double startBeat, double lengthBeats) {
    if (!std::isfinite(value) || !std::isfinite(lengthBeats) || lengthBeats <= 0.0) return nullptr;
    value = std::clamp(value, 0.0f, 1.0f);
    Clip c;
    c.kind = ClipKind::Automation;
    c.startBeat = startBeat;
    c.lengthBeats = lengthBeats;
    std::uint32_t lane = 0;
    bool any = false;
    for (const Clip& other : project.clips) {
        lane = std::max(lane, other.lane);
        any = true;
    }
    c.lane = any ? lane + 1 : 0;
    if (c.lane >= kMaxPlaylistLanes) return nullptr;
    c.automation = Automation{target, target == AutomationTarget::MasterVolume ? 0u : id, std::move(param),
                              {{0.0, value}, {lengthBeats, value}}};
    if (!AutomationTargetExists(project, *c.automation)) return nullptr;
    auto edit = MakeAddClip(project, std::move(c));
    if (!edit) return nullptr;
    Project after = project;
    edit->Apply(after);
    return MakeSnapshotEdit(project, std::move(after), "Create automation clip");
}

std::pair<double, double> AutomationClipSpan(const Project& project) {
    const SongMarkers& m = project.markers;
    if (m.loop && m.loopEndBeat > m.loopStartBeat) return {m.loopStartBeat, m.loopEndBeat - m.loopStartBeat};
    const double end = project.SongEndBeat();
    const double start = std::max(0.0, m.startBeat);
    return {start, end > start ? end - start : 16.0};
}

std::vector<AutomationPoint> MoveAutomationPoint(std::vector<AutomationPoint> points, std::size_t index, double beat, float value) {
    if (index >= points.size() || !std::isfinite(beat) || !std::isfinite(value)) return points;
    const double lo = index > 0 ? points[index - 1].beat : 0.0;
    const double hi = index + 1 < points.size() ? points[index + 1].beat : std::max(beat, lo);
    points[index].beat = std::clamp(beat, lo, std::max(lo, hi));
    points[index].value = std::clamp(value, 0.0f, 1.0f);
    return points;
}

std::pair<std::vector<AutomationPoint>, std::size_t> InsertAutomationPoint(std::vector<AutomationPoint> points, double beat, float value) {
    if (!std::isfinite(beat) || !std::isfinite(value)) return {std::move(points), 0};
    beat = std::max(0.0, beat);
    // After any points at the same beat, so a new point there makes a step.
    const auto at = std::upper_bound(points.begin(), points.end(), beat, [](double b, const AutomationPoint& p) { return b < p.beat; });
    const auto index = static_cast<std::size_t>(at - points.begin());
    points.insert(at, AutomationPoint{beat, std::clamp(value, 0.0f, 1.0f)});
    return {std::move(points), index};
}

std::vector<AutomationPoint> RemoveAutomationPoint(std::vector<AutomationPoint> points, std::size_t index) {
    if (points.size() > 1 && index < points.size()) points.erase(points.begin() + static_cast<std::ptrdiff_t>(index));
    return points;
}

} // namespace rgsdaw::model
