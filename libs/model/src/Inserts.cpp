// Mixer insert chains: slots of built-in effects or plugins on channels,
// buses and Master.

#include "rgsdaw/model/Edits.h"
#include "rgsdaw/model/Project.h"

#include <algorithm>
#include <cmath>

namespace rgsdaw::model {

float InsertSlot::Param(std::string_view paramId, float fallback) const {
    for (const auto& [key, value] : params) {
        if (key == paramId) return value;
    }
    return fallback;
}

void InsertSlot::SetParam(const std::string& paramId, float value) {
    for (auto& [key, v] : params) {
        if (key == paramId) {
            v = value;
            return;
        }
    }
    params.emplace_back(paramId, value);
}

float SamplerSettings::Param(std::string_view paramId, float fallback) const {
    for (const auto& [key, value] : params) {
        if (key == paramId) return value;
    }
    return fallback;
}

void SamplerSettings::SetParam(const std::string& paramId, float value) {
    for (auto& [key, v] : params) {
        if (key == paramId) {
            v = value;
            return;
        }
    }
    params.emplace_back(paramId, value);
}

std::vector<InsertSlot>* Project::InsertsOf(InsertOwner owner) noexcept {
    switch (owner.kind) {
    case InsertOwner::Kind::Track: {
        Track* t = FindTrack(owner.id);
        return t ? &t->inserts : nullptr;
    }
    case InsertOwner::Kind::Bus: {
        MixerBus* b = FindBus(owner.id);
        return b ? &b->inserts : nullptr;
    }
    case InsertOwner::Kind::Master: return &masterInserts;
    }
    return nullptr;
}

const std::vector<InsertSlot>* Project::InsertsOf(InsertOwner owner) const noexcept {
    return const_cast<Project*>(this)->InsertsOf(owner);
}

std::string Project::OwnerName(InsertOwner owner) const {
    switch (owner.kind) {
    case InsertOwner::Kind::Track: {
        const Track* t = FindTrack(owner.id);
        return t ? t->name : "?";
    }
    case InsertOwner::Kind::Bus: return BusName(owner.id);
    case InsertOwner::Kind::Master: return "Master";
    }
    return "?";
}

std::vector<std::pair<InsertOwner, const std::vector<InsertSlot>*>> Project::AllInsertChains() const {
    std::vector<std::pair<InsertOwner, const std::vector<InsertSlot>*>> out;
    for (const Track& t : tracks) out.emplace_back(InsertOwner::ForTrack(t.id), &t.inserts);
    for (const MixerBus& b : buses) out.emplace_back(InsertOwner::ForBus(b.id), &b.inserts);
    out.emplace_back(InsertOwner::Master(), &masterInserts);
    return out;
}

namespace {

// Finds slot `slotId` in an owner's chain of a copy, or nullptr.
InsertSlot* FindSlot(Project& p, InsertOwner owner, std::uint32_t slotId, std::size_t* index = nullptr) {
    std::vector<InsertSlot>* chain = p.InsertsOf(owner);
    if (chain == nullptr) return nullptr;
    for (std::size_t i = 0; i < chain->size(); ++i) {
        if ((*chain)[i].id == slotId) {
            if (index != nullptr) *index = i;
            return &(*chain)[i];
        }
    }
    return nullptr;
}

} // namespace

std::unique_ptr<Edit> MakeAddInsert(const Project& project, InsertOwner owner, InsertSlot slot, const std::string& label,
                                    int index, std::uint32_t* newId) {
    const std::vector<InsertSlot>* chain = project.InsertsOf(owner);
    if (chain == nullptr || chain->size() >= kMaxInserts) return nullptr;
    if (slot.effect.empty() == !slot.plugin.has_value()) return nullptr; // exactly one of the two
    Project after = project;
    slot.id = after.nextInsertId++;
    if (newId != nullptr) *newId = slot.id;
    std::vector<InsertSlot>& c = *after.InsertsOf(owner);
    const auto at = index < 0 || static_cast<std::size_t>(index) > c.size() ? c.size() : static_cast<std::size_t>(index);
    c.insert(c.begin() + static_cast<std::ptrdiff_t>(at), std::move(slot));
    return MakeSnapshotEdit(project, std::move(after), "Add " + label + " to " + project.OwnerName(owner));
}

std::unique_ptr<Edit> MakeRemoveInsert(const Project& project, InsertOwner owner, std::uint32_t slotId,
                                       const std::string& label) {
    Project after = project;
    std::size_t index = 0;
    if (FindSlot(after, owner, slotId, &index) == nullptr) return nullptr;
    std::vector<InsertSlot>& c = *after.InsertsOf(owner);
    c.erase(c.begin() + static_cast<std::ptrdiff_t>(index));
    return MakeSnapshotEdit(project, std::move(after), "Remove " + label + " from " + project.OwnerName(owner));
}

std::unique_ptr<Edit> MakeMoveInsert(const Project& project, InsertOwner owner, std::uint32_t slotId, std::size_t newIndex,
                                     const std::string& label) {
    Project after = project;
    std::size_t index = 0;
    if (FindSlot(after, owner, slotId, &index) == nullptr) return nullptr;
    std::vector<InsertSlot>& c = *after.InsertsOf(owner);
    newIndex = std::min(newIndex, c.size() - 1);
    if (newIndex == index) return nullptr;
    InsertSlot moved = c[index];
    c.erase(c.begin() + static_cast<std::ptrdiff_t>(index));
    c.insert(c.begin() + static_cast<std::ptrdiff_t>(newIndex), std::move(moved));
    return MakeSnapshotEdit(project, std::move(after), "Move " + label);
}

std::unique_ptr<Edit> MakeSetInsertBypass(const Project& project, InsertOwner owner, std::uint32_t slotId, bool bypass,
                                          const std::string& label) {
    Project after = project;
    InsertSlot* s = FindSlot(after, owner, slotId);
    if (s == nullptr || s->bypass == bypass) return nullptr;
    s->bypass = bypass;
    return MakeSnapshotEdit(project, std::move(after), (bypass ? "Bypass " : "Enable ") + label);
}

std::unique_ptr<Edit> MakeSetInsertParam(const Project& project, InsertOwner owner, std::uint32_t slotId,
                                         const std::string& paramId, float value, const std::string& label,
                                         std::string mergeKey) {
    if (!std::isfinite(value)) return nullptr;
    Project after = project;
    InsertSlot* s = FindSlot(after, owner, slotId);
    if (s == nullptr || s->IsPlugin()) return nullptr;
    if (s->Param(paramId, std::nanf("")) == value) return nullptr;
    s->SetParam(paramId, value);
    return MakeSnapshotEdit(project, std::move(after), "Set " + label, std::move(mergeKey));
}

} // namespace rgsdaw::model
