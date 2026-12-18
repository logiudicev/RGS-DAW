#include "rgsdaw/model/Sections.h"

#include "rgsdaw/model/Edits.h"

#include <algorithm>
#include <cctype>
#include <set>

namespace rgsdaw::model {

std::string ToKebab(std::string_view text) {
    std::string out;
    bool dash = false;
    for (const char ch : text) {
        const auto c = static_cast<unsigned char>(ch);
        if (std::isalnum(c) != 0 && c < 128) {
            if (dash && !out.empty()) out += '-';
            dash = false;
            out += static_cast<char>(std::tolower(c));
        } else {
            dash = true;
        }
    }
    return out;
}

std::vector<std::string> SectionExportIds(const Project& project) {
    std::vector<std::string> ids;
    std::set<std::string> used;
    for (const SongSection& s : project.sections) {
        std::string base = ToKebab(s.name);
        if (base.empty()) base = "section-" + std::to_string(s.id);
        std::string id = base;
        for (int n = 2; used.contains(id); ++n) id = base + "-" + std::to_string(n);
        used.insert(id);
        ids.push_back(id);
    }
    return ids;
}

std::optional<songfile::StemBus> StemOfTrack(const Project& project, std::uint32_t trackId) {
    const Track* t = project.FindTrack(trackId);
    if (t == nullptr) return std::nullopt;
    return StemOfBus(project, t->outputBus);
}

std::optional<songfile::StemBus> StemOfBus(const Project& project, std::uint32_t busId) {
    std::uint32_t bus = busId;
    // Bus outputs never loop (routing refuses it); the count is a guard anyway.
    for (std::size_t hops = 0; bus != kMasterBus && hops <= project.buses.size(); ++hops) {
        const MixerBus* b = project.FindBus(bus);
        if (b == nullptr) return std::nullopt;
        if (b->stem) return b->stem;
        bus = b->outputBus;
    }
    return std::nullopt;
}

std::string StemBusName(songfile::StemBus stem) {
    switch (stem) {
    case songfile::StemBus::Drums: return "Drums";
    case songfile::StemBus::Guitars: return "Guitars";
    case songfile::StemBus::Bass: return "Bass";
    case songfile::StemBus::Leads: return "Leads";
    case songfile::StemBus::Vocals: return "Vocals";
    case songfile::StemBus::Other: return "Other";
    }
    return "Other";
}

const SongSection* Project::FindSection(std::uint32_t id) const noexcept {
    for (const SongSection& s : sections) {
        if (s.id == id) return &s;
    }
    return nullptr;
}

std::string Project::ExportSongId() const {
    if (!songId.empty()) return songId;
    const std::string id = ToKebab(name);
    return id.empty() ? std::string("untitled-song") : id;
}

const MixerBus* Project::StemBusFor(songfile::StemBus stem) const noexcept {
    for (const MixerBus& b : buses) {
        if (b.stem == stem) return &b;
    }
    return nullptr;
}

// --- Edits ---------------------------------------------------------------------

namespace {

bool ValidSection(const SongSection& s) {
    if (s.name.empty() || !(s.startBeat >= 0.0) || !(s.endBeat > s.startBeat)) return false;
    return std::all_of(s.tags.begin(), s.tags.end(), [](const std::string& t) { return !t.empty() && ToKebab(t) == t; });
}

void SortSections(std::vector<SongSection>& sections) {
    std::stable_sort(sections.begin(), sections.end(), [](const SongSection& a, const SongSection& b) { return a.startBeat < b.startBeat; });
}

} // namespace

std::unique_ptr<Edit> MakeAddSection(const Project& project, SongSection section, std::uint32_t* newId) {
    if (!ValidSection(section)) return nullptr;
    Project after = project;
    section.id = after.nextSectionId++;
    if (newId != nullptr) *newId = section.id;
    const std::string name = "Add section " + section.name;
    after.sections.push_back(std::move(section));
    SortSections(after.sections);
    return MakeSnapshotEdit(project, std::move(after), name);
}

std::unique_ptr<Edit> MakeSetSection(const Project& project, const SongSection& section, std::string mergeKey) {
    const SongSection* old = project.FindSection(section.id);
    if (old == nullptr || *old == section || !ValidSection(section)) return nullptr;
    Project after = project;
    for (SongSection& s : after.sections) {
        if (s.id == section.id) s = section;
    }
    SortSections(after.sections);
    std::string name = "Change section " + old->name;
    if (old->name != section.name) name = "Rename section " + old->name + " to " + section.name;
    else if (old->startBeat != section.startBeat || old->endBeat != section.endBeat) name = "Move section " + section.name;
    return MakeSnapshotEdit(project, std::move(after), name, std::move(mergeKey));
}

std::unique_ptr<Edit> MakeRemoveSection(const Project& project, std::uint32_t sectionId) {
    const SongSection* old = project.FindSection(sectionId);
    if (old == nullptr) return nullptr;
    Project after = project;
    std::erase_if(after.sections, [&](const SongSection& s) { return s.id == sectionId; });
    return MakeSnapshotEdit(project, std::move(after), "Remove section " + old->name);
}

std::unique_ptr<Edit> MakeSetBusStem(const Project& project, std::uint32_t busId, std::optional<songfile::StemBus> stem) {
    const MixerBus* bus = project.FindBus(busId);
    if (bus == nullptr || bus->stem == stem) return nullptr;
    Project after = project;
    for (MixerBus& b : after.buses) {
        if (b.id == busId) b.stem = stem;
        else if (stem && b.stem == stem) b.stem.reset(); // one bus per stem
    }
    const std::string name = stem ? "Make " + bus->name + " the " + StemBusName(*stem) + " stem" : bus->name + " is no stem";
    return MakeSnapshotEdit(project, std::move(after), name);
}

std::unique_ptr<Edit> MakeAddStemBuses(const Project& project) {
    Project after = project;
    bool added = false;
    for (const songfile::StemBus stem : kStemBuses) {
        if (after.StemBusFor(stem) != nullptr) continue;
        if (after.buses.size() >= kMaxBuses) break;
        MixerBus b;
        b.id = after.nextBusId++;
        b.name = StemBusName(stem);
        b.color = static_cast<std::uint8_t>((b.id + 3) % 8);
        b.stem = stem;
        after.buses.push_back(std::move(b));
        added = true;
    }
    if (!added) return nullptr;
    return MakeSnapshotEdit(project, std::move(after), "Add stem buses");
}

std::unique_ptr<Edit> MakeSetSongId(const Project& project, std::string songId) {
    if (!songId.empty() && ToKebab(songId) != songId) return nullptr;
    if (project.songId == songId) return nullptr;
    Project after = project;
    after.songId = std::move(songId);
    return MakeSnapshotEdit(project, std::move(after), "Set song id");
}

const PluginRef* Project::SnapshotPlugin(const SectionSnapshot& snapshot) const noexcept {
    if (snapshot.instrument) {
        const Track* t = FindTrack(snapshot.id);
        return t != nullptr && t->instrument ? &*t->instrument : nullptr;
    }
    for (const auto& [owner, chain] : AllInsertChains()) {
        for (const InsertSlot& slot : *chain) {
            if (slot.id == snapshot.id) return slot.plugin ? &*slot.plugin : nullptr;
        }
    }
    return nullptr;
}

std::unique_ptr<Edit> MakeSetSectionSnapshot(const Project& project, std::uint32_t sectionId, SectionSnapshot snapshot, bool on) {
    const PluginRef* plugin = project.SnapshotPlugin(snapshot);
    if (on && plugin == nullptr) return nullptr;
    Project after = project;
    SongSection* section = nullptr;
    for (SongSection& s : after.sections) {
        if (s.id == sectionId) section = &s;
    }
    if (section == nullptr) return nullptr;
    auto& list = section->snapshots;
    const auto it = std::find(list.begin(), list.end(), snapshot);
    if (on == (it != list.end())) return nullptr;
    if (on) {
        list.push_back(snapshot);
        std::sort(list.begin(), list.end());
    } else {
        list.erase(it);
    }
    const std::string what = plugin != nullptr ? plugin->name : std::string("plugin");
    return MakeSnapshotEdit(project, std::move(after),
                            on ? "Snapshot " + what + " for " + section->name : "Remove " + section->name + "'s " + what + " snapshot");
}

} // namespace rgsdaw::model
