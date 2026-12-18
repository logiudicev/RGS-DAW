// The known-good plugin list in the app (model/PluginStatus.h): the status
// menu on a plugin in the browser, refusing blocked plugins, and the check
// when a project opens (missing, blocked or crashing plugins it uses).

#include "DawApp.h"

#include <SDL3/SDL.h>

#include <string>
#include <utility>
#include <vector>

namespace rgsdaw::app {

void DawApp::LoadPluginStatus() {
    pluginStatusFile_ = model::DefaultPluginStatusFile();
    std::string error;
    if (!model::ReadPluginStatusFile(pluginStatusFile_, pluginStatus_, error)) {
        // Keep the file as it is (don't overwrite what you wrote by hand) and say why.
        pluginNote_ = "Plugin list: " + error;
        pluginStatusFile_.clear();
    }
}

void DawApp::SetPluginStatus(const model::PluginRef& ref, model::PluginStatus status, std::string note) {
    const model::PluginStatus before = pluginStatus_.StatusOf(ref.pluginId);
    pluginStatus_.Set({ref.pluginId, ref.name, status, std::move(note)});
    std::string error;
    if (pluginStatusFile_.empty()) {
        pluginNote_ = "Plugin list not saved: the file couldn't be read, so it's left as it is";
    } else if (!model::WritePluginStatusFile(pluginStatusFile_, pluginStatus_, error)) {
        pluginNote_ = "Plugin list not saved: " + error;
    } else {
        pluginNote_ = ref.name + ": " + std::string(model::StatusLabel(status));
    }
    // Blocking stops it now; unblocking starts it again.
    if ((before == model::PluginStatus::Blocked) != (status == model::PluginStatus::Blocked)) {
#if RGSDAW_HAVE_PLUGINS
        if (status == model::PluginStatus::Blocked) {
            for (auto it = pluginSlots_.begin(); it != pluginSlots_.end();) {
                if (it->second.ref.pluginId == ref.pluginId) {
                    if (auto st = CaptureState(it->second)) pluginStateCache_[it->first] = *st;
                    it = pluginSlots_.erase(it);
                } else {
                    ++it;
                }
            }
        }
#endif
        syncedVersion_ = ~0ull; // relaunch or drop, and rebuild the graph
    }
    DamageAll();
}

void DawApp::PluginStatusMenu(const model::PluginRef& ref) {
    const model::PluginStatusEntry* entry = pluginStatus_.Find(ref.pluginId);
    const model::PluginStatus current = entry != nullptr ? entry->status : model::PluginStatus::Untested;
    const std::string note = entry != nullptr ? entry->note : std::string();
    std::vector<PickerItem> items;
    for (model::PluginStatus st : {model::PluginStatus::Works, model::PluginStatus::WorksWithNotes, model::PluginStatus::Crashes,
                                   model::PluginStatus::Blocked, model::PluginStatus::Untested}) {
        std::string hint = st == current ? "current" : "";
        if (st == model::PluginStatus::Blocked && hint.empty()) hint = "never loads on this machine";
        items.push_back({"Mark as: " + std::string(model::StatusLabel(st)), hint, [this, ref, st, note] {
                             if (st == model::PluginStatus::WorksWithNotes && note.empty()) {
                                 // A status about notes needs the note.
                                 picker_.OpenText(ref.name + ": what to know about it", "", [this, ref](const std::string& typed) {
                                     SetPluginStatus(ref, model::PluginStatus::WorksWithNotes, typed);
                                 });
                                 SDL_StartTextInput(window_);
                                 return;
                             }
                             SetPluginStatus(ref, st, note);
                         }});
    }
    items.push_back({note.empty() ? "Add a note..." : "Edit the note...", note, [this, ref, current, note] {
                         picker_.OpenText(ref.name + ": note", note, [this, ref, current](const std::string& typed) {
                             SetPluginStatus(ref, current, typed);
                         });
                         SDL_StartTextInput(window_);
                     }});
    picker_.Open(ref.name + "  (" + std::string(model::StatusLabel(current)) + ")", std::move(items));
    SDL_StartTextInput(window_);
}

bool DawApp::PluginInstalled(const model::PluginRef& ref) const {
#if RGSDAW_HAVE_PLUGINS
    std::lock_guard lock(scanMutex_);
    for (const plugins::PluginInfo& pi : scanResult_.plugins) {
        if (pi.id == ref.pluginId) return true;
    }
#else
    (void)ref;
#endif
    return false;
}

namespace {
const char* IssueWord(model::PluginIssueKind kind) {
    switch (kind) {
    case model::PluginIssueKind::Missing: return "Missing";
    case model::PluginIssueKind::Blocked: return "Blocked";
    case model::PluginIssueKind::Crashes: return "Crashes";
    }
    return "";
}
} // namespace

void DawApp::CheckOpenedProjectPlugins() {
    const model::Project& doc = undo_.Document();
    const auto issues = model::CheckProjectPlugins(doc, pluginStatus_, [this](const model::PluginRef& r) { return PluginInstalled(r); });
    if (issues.empty()) return;
    std::vector<PickerItem> items;
    for (const model::PluginIssue& issue : issues) {
        std::string where;
        model::InsertOwner owner = model::InsertOwner::Master();
        if (issue.busId) {
            const model::MixerBus* b = doc.FindBus(*issue.busId);
            where = (b != nullptr ? b->name : std::string("a bus")) + " effects";
            owner = model::InsertOwner::ForBus(*issue.busId);
        } else if (issue.trackId != 0) {
            const model::Track* t = doc.FindTrack(issue.trackId);
            const std::string name = t != nullptr ? t->name : std::string("a channel");
            where = issue.insertId ? name + " effects" : name + " instrument";
            owner = model::InsertOwner::ForTrack(issue.trackId);
        } else {
            where = "Master effects";
        }
        std::string hint = issue.kind == model::PluginIssueKind::Missing ? "not here: freeze its channel where it is"
                           : issue.kind == model::PluginIssueKind::Blocked ? (issue.insertId ? "blocked: skipped" : "blocked: silent")
                                                                           : "marked as crashing";
        if (!issue.note.empty()) hint += " - " + issue.note;
        const std::uint32_t trackId = issue.trackId;
        const std::optional<std::uint32_t> insertId = issue.insertId;
        items.push_back({std::string(IssueWord(issue.kind)) + ": " + issue.plugin.name + "  (" + where + ")", hint,
                         [this, owner, trackId, insertId] {
                             // Take you to it: the channel, or the Mixer strip and its slot (F9 shows the Mixer).
                             if (trackId != 0 && !insertId) {
                                 controller_.Select(trackId);
                                 return;
                             }
                             controller_.SelectOwner(owner);
                             controller_.SelectInsert(insertId);
                         }});
    }
    const std::size_t n = issues.size();
    picker_.Open(std::to_string(n) + (n == 1 ? " plugin in this project needs attention" : " plugins in this project need attention"),
                 std::move(items));
    SDL_StartTextInput(window_);
    DamageAll(); // opened from the loop, not from a click: draw it now
}

} // namespace rgsdaw::app
