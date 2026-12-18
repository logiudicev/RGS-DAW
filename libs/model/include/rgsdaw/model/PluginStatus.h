#pragma once
// The known-good plugin list: what you've found out about each plugin on your
// machines (works, works with notes, crashes, blocked), kept in one file in
// the config folder (~/.config/rgs-daw/plugin-status.json) so it travels
// between machines and survives reinstalls. Entries are keyed by the plugin's
// id, not its path, because paths differ between machines.

#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "rgsdaw/model/Project.h"

namespace rgsdaw::model {

enum class PluginStatus : std::uint8_t {
    Untested,
    Works,
    WorksWithNotes,
    Crashes,
    Blocked, // never loaded: the DAW refuses it and says why
};

// "untested", "works", "works-with-notes", "crashes", "blocked" (the file's words).
std::string_view StatusKey(PluginStatus status);
std::optional<PluginStatus> StatusFromKey(std::string_view key);
// "Untested", "Works", "Works with notes", "Crashes", "Blocked".
std::string_view StatusLabel(PluginStatus status);

struct PluginStatusEntry {
    std::string pluginId;
    std::string name = {}; // for people reading the file; not used to match
    PluginStatus status = PluginStatus::Untested;
    std::string note = {};
    bool operator==(const PluginStatusEntry&) const = default;
};

class PluginStatusList {
public:
    // Untested when the plugin isn't listed.
    PluginStatus StatusOf(std::string_view pluginId) const;
    const PluginStatusEntry* Find(std::string_view pluginId) const;
    // Sets or replaces the entry. Untested with no note removes it, so the
    // file holds only what you've decided.
    void Set(PluginStatusEntry entry);
    const std::vector<PluginStatusEntry>& Entries() const { return entries_; } // sorted by id

private:
    std::vector<PluginStatusEntry> entries_;
};

// A missing file is an empty list, not an error.
bool ReadPluginStatusFile(const std::filesystem::path& file, PluginStatusList& out, std::string& error);
// Writes through a temporary file, so a crash mid-write keeps the old list.
bool WritePluginStatusFile(const std::filesystem::path& file, const PluginStatusList& list, std::string& error);
// plugin-status.json next to settings.json (DefaultUserSettingsFile()).
std::filesystem::path DefaultPluginStatusFile();

// The check when a project opens: every plugin it uses that is missing on
// this machine, blocked, or marked as crashing. Frozen channels' plugins
// don't count: those channels play their audio.
enum class PluginIssueKind : std::uint8_t { Missing, Blocked, Crashes };

// Where the plugin sits: a track's instrument (trackId, no insertId), a
// track's insert (trackId and insertId), a bus's insert (busId and insertId),
// or a Master insert (trackId 0, no busId, insertId).
struct PluginIssue {
    PluginIssueKind kind = PluginIssueKind::Missing;
    std::uint32_t trackId = 0;
    std::optional<std::uint32_t> insertId = std::nullopt; // empty: the track's instrument
    std::optional<std::uint32_t> busId = std::nullopt;    // an insert on a bus, not a track
    PluginRef plugin = {};
    std::string note = {}; // from the list
};

// `installed(pluginId)` says whether this machine has the plugin.
std::vector<PluginIssue> CheckProjectPlugins(const Project& project, const PluginStatusList& list,
                                             const std::function<bool(const PluginRef&)>& installed);

} // namespace rgsdaw::model
