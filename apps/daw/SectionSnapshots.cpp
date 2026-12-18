// Per-section plugin snapshots in the app: the plugins follow the section
// under the playhead (song mode), saving keeps base and snapshot settings,
// stem export renders each section with its own, and the section menu takes
// and removes snapshots. The rules are in song/Snapshots.h.

#include "DawApp.h"

#include "rgsdaw/model/Edits.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <map>
#include <memory>
#include <set>

namespace rgsdaw::app {

// The plugins, as the switcher sees them.
class AppSnapshotIo final : public SnapshotIo {
public:
    explicit AppSnapshotIo(DawApp& app) : app_(app) {}
    std::optional<model::PluginState> Save(const model::SectionSnapshot& slot) override {
#if RGSDAW_HAVE_PLUGINS
        auto it = app_.pluginSlots_.find(Key(slot));
        if (it == app_.pluginSlots_.end() || it->second.remote->GetState() != plugins::RemotePlugin::State::Running) return std::nullopt;
        std::string bytes, error;
        if (!it->second.remote->SaveState(bytes, error, 3000)) return std::nullopt;
        return model::PluginState{it->second.ref.pluginId, std::move(bytes)};
#else
        (void)slot;
        return std::nullopt;
#endif
    }
    bool Load(const model::SectionSnapshot& slot, const model::PluginState& state) override {
#if RGSDAW_HAVE_PLUGINS
        auto it = app_.pluginSlots_.find(Key(slot));
        if (it == app_.pluginSlots_.end() || it->second.ref.pluginId != state.pluginId) return false;
        std::string error;
        if (!it->second.remote->LoadState(state.bytes, error, 3000)) {
            app_.pluginNote_ = it->second.ref.name + ": " + error;
            return false;
        }
        it->second.remote->TakeChanged(); // switching settings isn't an edit
        return true;
#else
        (void)slot;
        (void)state;
        return false;
#endif
    }
    std::optional<model::PluginState> ReadFile(const std::string& fileName, const std::string& pluginId) override {
        return model::ReadPluginState(app_.projectDir_, fileName, pluginId);
    }

private:
    static std::uint64_t Key(const model::SectionSnapshot& slot) {
        return slot.instrument ? DawApp::InstrumentKey(slot.id) : DawApp::InsertKey(slot.id);
    }
    DawApp& app_;
};

std::optional<std::uint32_t> DawApp::SectionAt(double beat) const {
    std::optional<std::uint32_t> found;
    double latest = -1.0;
    for (const model::SongSection& s : undo_.Document().sections) {
        if (beat >= s.startBeat && beat < s.endBeat && s.startBeat > latest) {
            latest = s.startBeat;
            found = s.id;
        }
    }
    return found;
}

void DawApp::SwitchSnapshots(std::optional<std::uint32_t> sectionId) {
    AppSnapshotIo io(*this);
    snapshots_.Switch(undo_.Document(), sectionId, io);
    snapshotSection_ = sectionId;
    snapshotSectionKnown_ = true;
}

std::map<std::string, model::PluginState> DawApp::SnapshotFiles() {
    AppSnapshotIo io(*this);
    return snapshots_.Files(undo_.Document(), io);
}

void DawApp::SyncSnapshots() {
    // Pattern mode leaves the plugins as they are (dialling a snapshot in
    // shouldn't fight the transport); stem export has the plugins to itself.
    if (exporting_ || !songMode_) return;
    const std::optional<std::uint32_t> now = SectionAt(PlayheadBeats());
    // A snapshot added or removed counts too: switch whenever the document changed.
    if (snapshotSectionKnown_ && now == snapshotSection_ && snapshotVersion_ == undo_.Version()) return;
    snapshotVersion_ = undo_.Version();
    SwitchSnapshots(now);
}

void DawApp::PrepareExportSnapshots(const model::Project& project, StemExportSources& sources) {
#if RGSDAW_HAVE_PLUGINS
    struct Load {
        std::shared_ptr<plugins::RemotePlugin> remote;
        std::string bytes;
        model::SectionSnapshot slot{};
    };
    auto plan = std::make_shared<std::map<std::uint32_t, std::vector<Load>>>(); // by section id
    auto restore = std::make_shared<std::vector<Load>>();
    AppSnapshotIo io(*this);
    const std::map<std::string, model::PluginState> files = snapshots_.Files(project, io);
    std::set<model::SectionSnapshot> slots;
    for (const model::SongSection& s : project.sections) {
        for (const model::SectionSnapshot& snap : s.snapshots) {
            if (project.SnapshotPlugin(snap) != nullptr) slots.insert(snap);
        }
    }
    for (const model::SectionSnapshot& slot : slots) {
        auto it = pluginSlots_.find(slot.instrument ? InstrumentKey(slot.id) : InsertKey(slot.id));
        if (it == pluginSlots_.end() || it->second.remote->GetState() != plugins::RemotePlugin::State::Running) continue;
        const auto now = io.Save(slot);
        if (!now) continue;
        restore->push_back({it->second.remote, now->bytes}); // what it has now, back after the export
        // Its base: kept by the switcher if a snapshot plays now, else what it has.
        const auto baseFile = files.find(BaseStateFileName(slot));
        const std::string base = baseFile != files.end() ? baseFile->second.bytes : now->bytes;
        (*plan)[0].push_back({it->second.remote, base, slot}); // outside every section (section ids start at 1)
        for (const model::SongSection& s : project.sections) {
            const bool has = std::find(s.snapshots.begin(), s.snapshots.end(), slot) != s.snapshots.end();
            const auto snapFile = has ? files.find(SectionStateFileName(s.id, slot)) : files.end();
            (*plan)[s.id].push_back({it->second.remote, snapFile != files.end() ? snapFile->second.bytes : base, slot});
        }
    }
    if (restore->empty()) return;
    sources.beforeSection = [plan](const model::SongSection* sec) {
        const auto it = plan->find(sec != nullptr ? sec->id : 0);
        if (it == plan->end()) return;
        for (const Load& l : it->second) {
            std::string error;
            l.remote->LoadState(l.bytes, error, 5000);
        }
    };
    sources.beforeSectionSlot = [plan](const model::SongSection* sec, const model::SectionSnapshot& slot) {
        const auto it = plan->find(sec != nullptr ? sec->id : 0);
        if (it == plan->end()) return;
        for (const Load& l : it->second) {
            if (!(l.slot == slot)) continue;
            std::string error;
            l.remote->LoadState(l.bytes, error, 5000);
        }
    };
    sources.afterExport = [restore] {
        for (const Load& l : *restore) {
            std::string error;
            l.remote->LoadState(l.bytes, error, 5000);
            l.remote->TakeChanged(); // putting settings back isn't an edit
        }
    };
#else
    (void)project;
    (void)sources;
#endif
}

void DawApp::SnapshotMenu(std::uint32_t sectionId) {
    const model::Project& doc = undo_.Document();
    const model::SongSection* sec = doc.FindSection(sectionId);
    if (sec == nullptr || exporting_) return;
    std::vector<PickerItem> items;
    // Every plugin slot: channel instruments, then inserts (channels, buses, Master).
    auto offer = [&](const model::SectionSnapshot& slot, const std::string& where) {
        const model::PluginRef* plugin = doc.SnapshotPlugin(slot);
        if (plugin == nullptr) return;
        const bool has = std::find(sec->snapshots.begin(), sec->snapshots.end(), slot) != sec->snapshots.end();
        const std::string title = (has ? "Update snapshot: " : "Snapshot: ") + plugin->name + " (" + where + ")";
        items.push_back({title, has ? "its settings now replace the section's" : "the plugin's settings now, for this section",
                         [this, sectionId, slot] {
                             AppSnapshotIo io(*this);
                             const auto state = io.Save(slot);
                             if (!state) {
                                 pluginNote_ = "That plugin isn't running: nothing to snapshot";
                                 DamageAll();
                                 return;
                             }
                             if (auto edit = model::MakeSetSectionSnapshot(undo_.Document(), sectionId, slot, true)) undo_.Do(std::move(edit));
                             const bool showing = songMode_ && SectionAt(PlayheadBeats()) == sectionId;
                             snapshots_.Take(slot, sectionId, *state, showing);
                             pluginStatesDirty_ = true;
                             snapshotVersion_ = undo_.Version(); // already in step
                             if (showing) snapshotSection_ = sectionId;
                             DamageAll();
                         }});
        if (has) {
            items.push_back({"Remove snapshot: " + plugin->name + " (" + where + ")", "the plugin keeps its usual settings here",
                             [this, sectionId, slot] {
                                 if (auto edit = model::MakeSetSectionSnapshot(undo_.Document(), sectionId, slot, false)) undo_.Do(std::move(edit));
                                 DamageAll();
                             }});
        }
    };
    for (const model::Track& t : doc.tracks) offer({true, t.id}, t.name);
    for (const auto& [owner, chain] : doc.AllInsertChains()) {
        std::string where = owner.kind == model::InsertOwner::Kind::Master ? "Master"
                            : owner.kind == model::InsertOwner::Kind::Bus  ? doc.BusName(owner.id)
                                                                           : (doc.FindTrack(owner.id) ? doc.FindTrack(owner.id)->name : "");
        for (const model::InsertSlot& slot : *chain) offer({false, slot.id}, where);
    }
    if (items.empty()) items.push_back({"No plugins in this song to snapshot", "add a plugin instrument or insert", nullptr});
    picker_.Open(sec->name + ": plugin snapshots", std::move(items));
    SDL_StartTextInput(window_);
    DamageAll();
}

} // namespace rgsdaw::app
