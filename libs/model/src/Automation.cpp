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
constexpr std::array<TargetName, 6> kTargets{{
    {AutomationTarget::ChannelVolume, "channel-volume"},
    {AutomationTarget::ChannelPan, "channel-pan"},
    {AutomationTarget::BusVolume, "bus-volume"},
    {AutomationTarget::BusPan, "bus-pan"},
    {AutomationTarget::MasterVolume, "master-volume"},
    {AutomationTarget::EffectParam, "effect-param"},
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
                if (s.id == a.id) return !s.IsPlugin() && !a.param.empty();
            }
        }
        return false;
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

} // namespace rgsdaw::model
