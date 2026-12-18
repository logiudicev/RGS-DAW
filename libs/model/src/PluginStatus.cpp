#include "rgsdaw/model/PluginStatus.h"

#include "rgsdaw/model/UserSettings.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <fstream>
#include <iterator>
#include <set>
#include <system_error>
#include <utility>

namespace rgsdaw::model {

namespace fs = std::filesystem;

namespace {
struct StatusName {
    PluginStatus status;
    std::string_view key;
    std::string_view label;
};
constexpr std::array<StatusName, 5> kNames{{
    {PluginStatus::Untested, "untested", "Untested"},
    {PluginStatus::Works, "works", "Works"},
    {PluginStatus::WorksWithNotes, "works-with-notes", "Works with notes"},
    {PluginStatus::Crashes, "crashes", "Crashes"},
    {PluginStatus::Blocked, "blocked", "Blocked"},
}};

const StatusName& NameOf(PluginStatus status) {
    for (const StatusName& n : kNames) {
        if (n.status == status) return n;
    }
    return kNames[0];
}
} // namespace

std::string_view StatusKey(PluginStatus status) { return NameOf(status).key; }
std::string_view StatusLabel(PluginStatus status) { return NameOf(status).label; }

std::optional<PluginStatus> StatusFromKey(std::string_view key) {
    for (const StatusName& n : kNames) {
        if (n.key == key) return n.status;
    }
    return std::nullopt;
}

const PluginStatusEntry* PluginStatusList::Find(std::string_view pluginId) const {
    const auto it = std::lower_bound(entries_.begin(), entries_.end(), pluginId,
                                     [](const PluginStatusEntry& e, std::string_view id) { return e.pluginId < id; });
    return it != entries_.end() && it->pluginId == pluginId ? &*it : nullptr;
}

PluginStatus PluginStatusList::StatusOf(std::string_view pluginId) const {
    const PluginStatusEntry* e = Find(pluginId);
    return e != nullptr ? e->status : PluginStatus::Untested;
}

void PluginStatusList::Set(PluginStatusEntry entry) {
    const auto it = std::lower_bound(entries_.begin(), entries_.end(), entry.pluginId,
                                     [](const PluginStatusEntry& e, const std::string& id) { return e.pluginId < id; });
    const bool exists = it != entries_.end() && it->pluginId == entry.pluginId;
    const bool empty = entry.status == PluginStatus::Untested && entry.note.empty();
    if (empty) {
        if (exists) entries_.erase(it);
        return;
    }
    if (exists) *it = std::move(entry);
    else entries_.insert(it, std::move(entry));
}

bool ReadPluginStatusFile(const fs::path& file, PluginStatusList& out, std::string& error) {
    out = {};
    std::ifstream in(file, std::ios::binary);
    if (!in) return true; // no list yet
    const std::string text{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    const auto root = nlohmann::json::parse(text, nullptr, false);
    if (root.is_discarded() || !root.is_object()) {
        error = file.string() + ": not valid JSON";
        return false;
    }
    const auto plugins = root.find("plugins");
    if (plugins == root.end()) return true;
    if (!plugins->is_array()) {
        error = file.string() + ": plugins must be a list";
        return false;
    }
    std::set<std::string> seen;
    for (std::size_t i = 0; i < plugins->size(); ++i) {
        const auto& p = (*plugins)[i];
        const std::string where = file.string() + ": plugins[" + std::to_string(i) + "]";
        if (!p.is_object() || !p.contains("id") || !p["id"].is_string() || p["id"].get<std::string>().empty()) {
            error = where + ": needs an id";
            return false;
        }
        PluginStatusEntry e;
        e.pluginId = p["id"].get<std::string>();
        if (!seen.insert(e.pluginId).second) {
            error = where + ": " + e.pluginId + " is listed twice";
            return false;
        }
        if (const auto it = p.find("name"); it != p.end() && it->is_string()) e.name = it->get<std::string>();
        if (const auto it = p.find("note"); it != p.end() && it->is_string()) e.note = it->get<std::string>();
        if (const auto it = p.find("status"); it != p.end()) {
            const std::optional<PluginStatus> s = it->is_string() ? StatusFromKey(it->get<std::string>()) : std::nullopt;
            if (!s) {
                error = where + ": status must be untested, works, works-with-notes, crashes or blocked";
                return false;
            }
            e.status = *s;
        }
        out.Set(std::move(e));
    }
    return true;
}

bool WritePluginStatusFile(const fs::path& file, const PluginStatusList& list, std::string& error) {
    if (file.empty()) {
        error = "no config folder";
        return false;
    }
    nlohmann::ordered_json root;
    root["format"] = 1;
    root["plugins"] = nlohmann::ordered_json::array();
    for (const PluginStatusEntry& e : list.Entries()) {
        nlohmann::ordered_json j;
        j["id"] = e.pluginId;
        if (!e.name.empty()) j["name"] = e.name;
        j["status"] = std::string(StatusKey(e.status));
        if (!e.note.empty()) j["note"] = e.note;
        root["plugins"].push_back(std::move(j));
    }
    std::error_code ec;
    fs::create_directories(file.parent_path(), ec);
    const fs::path temp = file.string() + ".tmp";
    {
        std::ofstream out(temp, std::ios::binary | std::ios::trunc);
        out << root.dump(2) << "\n";
        if (!out) {
            error = "cannot write " + temp.string();
            return false;
        }
    }
    fs::rename(temp, file, ec);
    if (ec) {
        error = "cannot replace " + file.string() + ": " + ec.message();
        return false;
    }
    return true;
}

fs::path DefaultPluginStatusFile() {
    const fs::path settings = DefaultUserSettingsFile();
    return settings.empty() ? fs::path() : settings.parent_path() / "plugin-status.json";
}

std::vector<PluginIssue> CheckProjectPlugins(const Project& project, const PluginStatusList& list,
                                             const std::function<bool(const PluginRef&)>& installed) {
    std::vector<PluginIssue> out;
    auto check = [&](const PluginRef& ref, PluginIssue where) {
        if (!installed(ref)) {
            where.kind = PluginIssueKind::Missing;
        } else {
            const PluginStatusEntry* e = list.Find(ref.pluginId);
            if (e == nullptr) return;
            if (e->status == PluginStatus::Blocked) where.kind = PluginIssueKind::Blocked;
            else if (e->status == PluginStatus::Crashes) where.kind = PluginIssueKind::Crashes;
            else return;
            where.note = e->note;
        }
        where.plugin = ref;
        out.push_back(std::move(where));
    };
    for (const Track& t : project.tracks) {
        if (t.frozen) continue; // it plays its frozen audio: its plugins aren't needed here
        if (t.instrument) check(*t.instrument, PluginIssue{.trackId = t.id});
        for (const InsertSlot& slot : t.inserts) {
            if (slot.plugin) check(*slot.plugin, PluginIssue{.trackId = t.id, .insertId = slot.id});
        }
    }
    for (const MixerBus& b : project.buses) {
        for (const InsertSlot& slot : b.inserts) {
            if (slot.plugin) check(*slot.plugin, PluginIssue{.insertId = slot.id, .busId = b.id});
        }
    }
    for (const InsertSlot& slot : project.masterInserts) {
        if (slot.plugin) check(*slot.plugin, PluginIssue{.insertId = slot.id});
    }
    return out;
}

} // namespace rgsdaw::model
