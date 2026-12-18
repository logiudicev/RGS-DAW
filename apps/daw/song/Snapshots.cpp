#include "Snapshots.h"

#include <set>

namespace rgsdaw::app {

std::string BaseStateFileName(const model::SectionSnapshot& slot) {
    return model::PluginStateFileName(slot.instrument ? model::PluginStateOwner::Instrument : model::PluginStateOwner::Insert, slot.id);
}

std::string SectionStateFileName(std::uint32_t sectionId, const model::SectionSnapshot& slot) {
    return "section-" + std::to_string(sectionId) + "-" + BaseStateFileName(slot);
}

namespace {
// Every slot some section has a snapshot for, that still holds a plugin.
std::set<model::SectionSnapshot> SnapshotSlots(const model::Project& project) {
    std::set<model::SectionSnapshot> out;
    for (const model::SongSection& s : project.sections) {
        for (const model::SectionSnapshot& snap : s.snapshots) {
            if (project.SnapshotPlugin(snap) != nullptr) out.insert(snap);
        }
    }
    return out;
}

bool HasSnapshot(const model::Project& project, std::uint32_t sectionId, const model::SectionSnapshot& slot) {
    const model::SongSection* s = project.FindSection(sectionId);
    if (s == nullptr) return false;
    for (const model::SectionSnapshot& snap : s->snapshots) {
        if (snap == slot) return true;
    }
    return false;
}
} // namespace

std::optional<model::PluginState> SnapshotSwitcher::Stored(const model::Project& project, const model::SectionSnapshot& slot, Slot& s,
                                                           std::uint32_t which, SnapshotIo& io) {
    if (which == 0) return s.base;
    if (auto it = s.sections.find(which); it != s.sections.end()) return it->second;
    const model::PluginRef* plugin = project.SnapshotPlugin(slot);
    if (plugin == nullptr) return std::nullopt;
    auto file = io.ReadFile(SectionStateFileName(which, slot), plugin->pluginId);
    if (file) s.sections[which] = *file;
    return file;
}

void SnapshotSwitcher::Switch(const model::Project& project, std::optional<std::uint32_t> sectionId, SnapshotIo& io) {
    std::set<model::SectionSnapshot> wanted = SnapshotSlots(project);
    // Slots still showing a section whose snapshot went away go back to their base too.
    for (const auto& [slot, s] : slots_) {
        if (s.showing != 0) wanted.insert(slot);
    }
    for (const model::SectionSnapshot& slot : wanted) {
        Slot& s = slots_[slot];
        const std::uint32_t want = sectionId && HasSnapshot(project, *sectionId, slot) ? *sectionId : 0;
        if (want == s.showing) continue;
        if (project.SnapshotPlugin(slot) == nullptr) {
            s.showing = 0; // the slot is gone: nothing to switch
            continue;
        }
        // What the plugin has now belongs to what it was showing (knob turns included).
        if (auto now = io.Save(slot)) {
            if (s.showing == 0) s.base = std::move(now);
            else s.sections[s.showing] = std::move(*now);
        }
        const std::optional<model::PluginState> target = Stored(project, slot, s, want, io);
        if (target && io.Load(slot, *target)) {
            s.showing = want;
        } else if (want != 0 && !target) {
            // A snapshot with no settings yet (taken, then the file lost): the current settings stand for it.
            if (auto now = io.Save(slot)) s.sections[want] = std::move(*now);
            s.showing = want;
        }
    }
}

void SnapshotSwitcher::Take(const model::SectionSnapshot& slot, std::uint32_t sectionId, model::PluginState state, bool showing) {
    Slot& s = slots_[slot];
    if (showing && s.showing == 0 && !s.base) s.base = state; // its settings until now were the base
    s.sections[sectionId] = std::move(state);
    if (showing) s.showing = sectionId;
}

std::uint32_t SnapshotSwitcher::Showing(const model::SectionSnapshot& slot) const {
    const auto it = slots_.find(slot);
    return it == slots_.end() ? 0 : it->second.showing;
}

std::map<std::string, model::PluginState> SnapshotSwitcher::Files(const model::Project& project, SnapshotIo& io) {
    std::map<std::string, model::PluginState> files;
    for (const model::SongSection& section : project.sections) {
        for (const model::SectionSnapshot& slot : section.snapshots) {
            const model::PluginRef* plugin = project.SnapshotPlugin(slot);
            if (plugin == nullptr) continue;
            Slot& s = slots_[slot];
            std::optional<model::PluginState> state;
            if (s.showing == section.id) state = io.Save(slot); // what plays now is this section's
            if (!state) state = Stored(project, slot, s, section.id, io);
            if (state && !state->bytes.empty() && state->pluginId == plugin->pluginId) {
                s.sections[section.id] = *state;
                files[SectionStateFileName(section.id, slot)] = std::move(*state);
            }
        }
    }
    // A plugin showing a section's settings: its base file gets its base.
    for (auto& [slot, s] : slots_) {
        const model::PluginRef* plugin = project.SnapshotPlugin(slot);
        if (s.showing != 0 && s.base && plugin != nullptr && s.base->pluginId == plugin->pluginId && !s.base->bytes.empty()) {
            files[BaseStateFileName(slot)] = *s.base;
        }
    }
    return files;
}

} // namespace rgsdaw::app
