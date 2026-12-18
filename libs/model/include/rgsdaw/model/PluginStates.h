#pragma once
// Plugin settings in the song folder (ADR 0008).
//
// A plugin's settings are an opaque blob only the plugin understands, often
// binary and sometimes megabytes, so they live beside project.json rather
// than inside it:
//
//   <song folder>/plugin-states/instrument-<track id>.state
//   <song folder>/plugin-states/insert-<slot id>.state
//
// Keyed by the slot, so editing a plugin's settings never changes
// project.json. Each file starts with a short text header naming the plugin
// it belongs to; a file whose plugin id doesn't match the slot's current
// plugin (the slot was given another plugin) is ignored.
//
//   rgsdaw-plugin-state 1\n
//   <plugin id>\n
//   <bytes>

#include <cstdint>
#include <filesystem>
#include <map>
#include <vector>
#include <optional>
#include <string>
#include <string_view>

namespace rgsdaw::model {

inline constexpr std::string_view kPluginStatesFolderName = "plugin-states";

enum class PluginStateOwner { Instrument, Insert };

struct PluginState {
    std::string pluginId;
    std::string bytes;
    bool operator==(const PluginState&) const = default;
};

// "instrument-12.state" / "insert-7.state".
std::string PluginStateFileName(PluginStateOwner owner, std::uint32_t id);

std::string EncodePluginStateFile(const PluginState& state);
std::optional<PluginState> DecodePluginStateFile(std::string_view data);

// Replaces the folder's plugin-states/ with exactly `states` (by file name):
// each file is written to a temp file and renamed, then .state files not in
// `states` are removed. No states removes the folder.
bool WritePluginStates(const std::filesystem::path& songFolder, const std::map<std::string, PluginState>& states,
                       std::string& error);

// The saved settings for a slot, if the file exists, reads, and belongs to
// `pluginId`.
std::optional<PluginState> ReadPluginState(const std::filesystem::path& songFolder, const std::string& fileName,
                                           const std::string& pluginId);

// What a save writes for one plugin slot the song has.
struct SlotToSave {
    std::string file;     // its state file name
    std::string pluginId; // the plugin in the slot now
    std::optional<PluginState> live;       // from the running plugin, if it runs and answered
    std::optional<PluginState> remembered; // kept this session after it stopped (undo, blocked, frozen)
};
// The files a save writes. A slot whose plugin isn't running here (missing
// on this machine, blocked, frozen) keeps the settings it had: the ones
// remembered this session, else its file as it is now. Settings for another
// plugin than the slot's are never kept. Slots with nothing to keep have no file.
std::map<std::string, PluginState> StatesToSave(const std::filesystem::path& songFolder, const std::vector<SlotToSave>& slots);

} // namespace rgsdaw::model
