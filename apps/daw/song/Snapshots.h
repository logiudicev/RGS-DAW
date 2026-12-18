#pragma once
// Per-section plugin snapshots: a section can have its own settings for a
// plugin (an amp for the breakdown) that it switches to while it plays and
// renders with in stem export, without automation lanes.
//
// The switcher keeps, for each plugin slot that has a snapshot anywhere in
// the song, its base settings and its settings per section, and which of
// them the running plugin has now. Moving to another section saves what the
// plugin has (knob turns made in a section belong to that section's
// snapshot; made elsewhere, to the base) and loads what the new section
// wants. It talks to the plugins only through SnapshotIo, so it can be
// tested without one.

#include "rgsdaw/model/PluginStates.h"
#include "rgsdaw/model/Project.h"

#include <cstdint>
#include <map>
#include <optional>
#include <string>

namespace rgsdaw::app {

// plugin-states/section-<section id>-instrument-<id>.state (or -insert-).
std::string SectionStateFileName(std::uint32_t sectionId, const model::SectionSnapshot& slot);
// The slot's own (base) settings file: instrument-<id>.state / insert-<id>.state.
std::string BaseStateFileName(const model::SectionSnapshot& slot);

class SnapshotIo {
public:
    virtual ~SnapshotIo() = default;
    // The running plugin's settings now (nothing if it isn't running).
    virtual std::optional<model::PluginState> Save(const model::SectionSnapshot& slot) = 0;
    // Loads settings into the running plugin.
    virtual bool Load(const model::SectionSnapshot& slot, const model::PluginState& state) = 0;
    // A settings file from the song folder, if it's there and for `pluginId`.
    virtual std::optional<model::PluginState> ReadFile(const std::string& fileName, const std::string& pluginId) = 0;
};

class SnapshotSwitcher {
public:
    // The playhead is in `sectionId` (nothing: in no section). Every slot
    // with a snapshot gets that section's settings, or its base settings.
    void Switch(const model::Project& project, std::optional<std::uint32_t> sectionId, SnapshotIo& io);
    // A snapshot just taken (or replaced): `state` becomes the section's
    // settings for the slot. If the plugin is showing that section, it
    // already has them.
    void Take(const model::SectionSnapshot& slot, std::uint32_t sectionId, model::PluginState state, bool showing);
    // Which section's settings the slot's plugin has now (0: its base).
    std::uint32_t Showing(const model::SectionSnapshot& slot) const;
    // For saving: the base settings of slots whose plugin is showing a
    // section's (their base file must hold the base, not what plays now),
    // and every snapshot file, by file name. Uses the plugins' current
    // settings for what they show, kept copies, else the song folder's files.
    std::map<std::string, model::PluginState> Files(const model::Project& project, SnapshotIo& io);
    // Another song, or a new one.
    void Reset() { slots_.clear(); }

private:
    struct Slot {
        std::uint32_t showing = 0; // 0: base
        std::optional<model::PluginState> base;
        std::map<std::uint32_t, model::PluginState> sections;
    };
    std::optional<model::PluginState> Stored(const model::Project& project, const model::SectionSnapshot& slot, Slot& s,
                                             std::uint32_t which, SnapshotIo& io);
    std::map<model::SectionSnapshot, Slot> slots_;
};

} // namespace rgsdaw::app
