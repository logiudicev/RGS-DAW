#include "rgsdaw/model/PluginStates.h"

#include <fstream>
#include <iterator>
#include <system_error>
#include <vector>

namespace rgsdaw::model {

namespace fs = std::filesystem;

namespace {
constexpr std::string_view kHeader = "rgsdaw-plugin-state 1\n";
constexpr std::string_view kExtension = ".state";
} // namespace

std::string PluginStateFileName(PluginStateOwner owner, std::uint32_t id) {
    return std::string(owner == PluginStateOwner::Instrument ? "instrument-" : "insert-") + std::to_string(id) +
           std::string(kExtension);
}

std::string EncodePluginStateFile(const PluginState& state) {
    std::string out(kHeader);
    out += state.pluginId;
    out += '\n';
    out += state.bytes;
    return out;
}

std::optional<PluginState> DecodePluginStateFile(std::string_view data) {
    if (data.substr(0, kHeader.size()) != kHeader) return std::nullopt;
    data.remove_prefix(kHeader.size());
    const std::size_t newline = data.find('\n');
    if (newline == std::string_view::npos || newline == 0) return std::nullopt;
    PluginState state;
    state.pluginId = std::string(data.substr(0, newline));
    state.bytes = std::string(data.substr(newline + 1));
    return state;
}

bool WritePluginStates(const fs::path& songFolder, const std::map<std::string, PluginState>& states,
                       std::string& error) {
    const fs::path dir = songFolder / kPluginStatesFolderName;
    std::error_code ec;
    if (states.empty()) {
        fs::remove_all(dir, ec);
        if (ec) {
            error = "cannot remove " + dir.string() + ": " + ec.message();
            return false;
        }
        return true;
    }
    fs::create_directories(dir, ec);
    if (ec) {
        error = "cannot create " + dir.string() + ": " + ec.message();
        return false;
    }
    for (const auto& [name, state] : states) {
        const fs::path finalPath = dir / name;
        fs::path temp = finalPath;
        temp += ".tmp";
        {
            std::ofstream out(temp, std::ios::binary | std::ios::trunc);
            const std::string data = EncodePluginStateFile(state);
            out.write(data.data(), static_cast<std::streamsize>(data.size()));
            if (!out) {
                error = "cannot write " + temp.string();
                return false;
            }
        }
        fs::rename(temp, finalPath, ec);
        if (ec) {
            error = "cannot replace " + finalPath.string() + ": " + ec.message();
            return false;
        }
    }
    // Settings of slots that are gone (and leftover temp files).
    std::vector<fs::path> stale;
    for (const fs::directory_entry& e : fs::directory_iterator(dir, ec)) {
        const std::string name = e.path().filename().string();
        if (!states.contains(name)) stale.push_back(e.path());
    }
    for (const fs::path& p : stale) fs::remove(p, ec);
    return true;
}

std::optional<PluginState> ReadPluginState(const fs::path& songFolder, const std::string& fileName,
                                           const std::string& pluginId) {
    std::ifstream in(songFolder / kPluginStatesFolderName / fileName, std::ios::binary);
    if (!in) return std::nullopt;
    const std::string data((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    std::optional<PluginState> state = DecodePluginStateFile(data);
    if (!state || state->pluginId != pluginId) return std::nullopt;
    return state;
}

std::map<std::string, PluginState> StatesToSave(const fs::path& songFolder, const std::vector<SlotToSave>& slots) {
    std::map<std::string, PluginState> out;
    for (const SlotToSave& slot : slots) {
        std::optional<PluginState> state;
        if (slot.live && slot.live->pluginId == slot.pluginId && !slot.live->bytes.empty()) {
            state = slot.live;
        } else if (slot.remembered && slot.remembered->pluginId == slot.pluginId && !slot.remembered->bytes.empty()) {
            state = slot.remembered;
        } else {
            state = ReadPluginState(songFolder, slot.file, slot.pluginId);
        }
        if (state && !state->bytes.empty()) out[slot.file] = std::move(*state);
    }
    return out;
}

} // namespace rgsdaw::model
