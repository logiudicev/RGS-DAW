// Per-section plugin snapshots: which settings a plugin has as the playhead
// moves between sections, knob turns kept where they were made, and what a
// save writes. A fake stands in for the plugins.

#include "Snapshots.h"

#include "rgsdaw/model/Edits.h"

#include <doctest/doctest.h>

#include <map>

using namespace rgsdaw;
using namespace rgsdaw::app;

namespace {

constexpr const char* kAmp = "com.example.amp";

// A channel (id 1) with an amp plugin in insert slot 5, and a reverb in slot 6
// that no section snapshots; sections Verse (id 1) and Breakdown (id 2).
model::Project Song() {
    model::Project p;
    model::Track t;
    t.id = 1;
    t.name = "Guitar";
    model::InsertSlot amp;
    amp.id = 5;
    amp.plugin = model::PluginRef{"/amp.clap", kAmp, "Amp"};
    model::InsertSlot verb;
    verb.id = 6;
    verb.plugin = model::PluginRef{"/verb.clap", "com.example.verb", "Verb"};
    t.inserts = {amp, verb};
    p.tracks = {t};
    p.nextTrackId = 2;
    p.nextInsertId = 7;
    model::SongSection verse{1, "Verse", rgsdaw::songfile::SectionKind::Verse, {}, 0.0, 16.0};
    model::SongSection breakdown{2, "Breakdown", rgsdaw::songfile::SectionKind::Breakdown, {}, 16.0, 32.0};
    p.sections = {verse, breakdown};
    p.nextSectionId = 3;
    return p;
}

const model::SectionSnapshot kAmpSlot{false, 5};
const model::SectionSnapshot kVerbSlot{false, 6};

model::PluginState S(const std::string& bytes, const char* id = kAmp) { return {id, bytes}; }

struct FakeIo final : SnapshotIo {
    std::map<model::SectionSnapshot, model::PluginState> plugin; // what each running plugin has
    std::map<std::string, model::PluginState> folder;            // files in the song folder
    int saves = 0, loads = 0;
    std::optional<model::PluginState> Save(const model::SectionSnapshot& slot) override {
        ++saves;
        auto it = plugin.find(slot);
        if (it == plugin.end()) return std::nullopt;
        return it->second;
    }
    bool Load(const model::SectionSnapshot& slot, const model::PluginState& state) override {
        ++loads;
        plugin[slot] = state;
        return true;
    }
    std::optional<model::PluginState> ReadFile(const std::string& name, const std::string& pluginId) override {
        auto it = folder.find(name);
        if (it == folder.end() || it->second.pluginId != pluginId) return std::nullopt;
        return it->second;
    }
};

model::Project WithBreakdownSnapshot() {
    model::Project p = Song();
    auto edit = model::MakeSetSectionSnapshot(p, 2, kAmpSlot, true);
    REQUIRE(edit != nullptr);
    edit->Apply(p);
    return p;
}

} // namespace

TEST_SUITE("daw/Snapshots") {

TEST_CASE("file names: the slot's own file, and one per section") {
    CHECK(BaseStateFileName(kAmpSlot) == "insert-5.state");
    CHECK(BaseStateFileName({true, 3}) == "instrument-3.state");
    CHECK(SectionStateFileName(2, kAmpSlot) == "section-2-insert-5.state");
}

TEST_CASE("entering a section with a snapshot loads it; leaving brings the base back") {
    const model::Project p = WithBreakdownSnapshot();
    FakeIo io;
    io.plugin[kAmpSlot] = S("clean");
    io.folder["section-2-insert-5.state"] = S("crunch");
    SnapshotSwitcher sw;
    sw.Switch(p, 1, io); // Verse: no snapshot, nothing to do
    CHECK(io.plugin[kAmpSlot].bytes == "clean");
    CHECK(io.loads == 0);
    sw.Switch(p, 2, io); // Breakdown
    CHECK(io.plugin[kAmpSlot].bytes == "crunch");
    CHECK(sw.Showing(kAmpSlot) == 2);
    sw.Switch(p, std::nullopt, io); // past the end: the base again
    CHECK(io.plugin[kAmpSlot].bytes == "clean");
    CHECK(sw.Showing(kAmpSlot) == 0);
}

TEST_CASE("knob turns belong where they were made: the section's snapshot, or the base") {
    const model::Project p = WithBreakdownSnapshot();
    FakeIo io;
    io.plugin[kAmpSlot] = S("clean");
    io.folder["section-2-insert-5.state"] = S("crunch");
    SnapshotSwitcher sw;
    sw.Switch(p, 2, io);
    io.plugin[kAmpSlot] = S("crunch, more gain"); // turned in the breakdown
    sw.Switch(p, 1, io);
    CHECK(io.plugin[kAmpSlot].bytes == "clean");
    io.plugin[kAmpSlot] = S("clean, brighter"); // turned in the verse
    sw.Switch(p, 2, io);
    CHECK(io.plugin[kAmpSlot].bytes == "crunch, more gain");
    sw.Switch(p, 1, io);
    CHECK(io.plugin[kAmpSlot].bytes == "clean, brighter");
}

TEST_CASE("plugins no section snapshots are never touched") {
    const model::Project p = WithBreakdownSnapshot();
    FakeIo io;
    io.plugin[kAmpSlot] = S("clean");
    io.plugin[kVerbSlot] = S("hall", "com.example.verb");
    io.folder["section-2-insert-5.state"] = S("crunch");
    SnapshotSwitcher sw;
    sw.Switch(p, 2, io);
    sw.Switch(p, 1, io);
    CHECK(io.plugin[kVerbSlot].bytes == "hall");
    CHECK(io.loads == 2); // the amp, in and out
}

TEST_CASE("a snapshot removed while it plays: the plugin goes back to its base") {
    model::Project p = WithBreakdownSnapshot();
    FakeIo io;
    io.plugin[kAmpSlot] = S("clean");
    io.folder["section-2-insert-5.state"] = S("crunch");
    SnapshotSwitcher sw;
    sw.Switch(p, 2, io);
    model::MakeSetSectionSnapshot(p, 2, kAmpSlot, false)->Apply(p);
    sw.Switch(p, 2, io);
    CHECK(io.plugin[kAmpSlot].bytes == "clean");
    CHECK(sw.Showing(kAmpSlot) == 0);
}

TEST_CASE("taking a snapshot in the section keeps the base for the rest of the song") {
    model::Project p = Song();
    FakeIo io;
    io.plugin[kAmpSlot] = S("clean");
    SnapshotSwitcher sw;
    sw.Switch(p, 2, io); // in the breakdown, no snapshot yet
    io.plugin[kAmpSlot] = S("crunch");  // the user dials it in...
    model::MakeSetSectionSnapshot(p, 2, kAmpSlot, true)->Apply(p);
    sw.Take(kAmpSlot, 2, S("crunch"), true); // ...and snapshots it for the breakdown
    // The knob turns came before the snapshot, so they were base edits: the
    // base is "crunch" too. (To keep a clean base, snapshot first, then turn.)
    sw.Switch(p, 1, io);
    CHECK(io.plugin[kAmpSlot].bytes == "crunch");
    sw.Switch(p, 2, io);
    CHECK(io.plugin[kAmpSlot].bytes == "crunch");
}

TEST_CASE("saving: base files hold the base even while a snapshot plays, and every snapshot is kept") {
    model::Project p = WithBreakdownSnapshot();
    model::MakeSetSectionSnapshot(p, 1, kAmpSlot, true)->Apply(p); // the verse has one too, never loaded
    FakeIo io;
    io.plugin[kAmpSlot] = S("clean");
    io.folder["section-1-insert-5.state"] = S("verse tone");
    io.folder["section-2-insert-5.state"] = S("crunch");
    SnapshotSwitcher sw;
    sw.Switch(p, 2, io);
    io.plugin[kAmpSlot] = S("crunch, edited");
    const auto files = sw.Files(p, io);
    REQUIRE(files.count("insert-5.state") == 1);
    CHECK(files.at("insert-5.state").bytes == "clean");                 // the base, not what plays
    CHECK(files.at("section-2-insert-5.state").bytes == "crunch, edited"); // the edit is saved
    CHECK(files.at("section-1-insert-5.state").bytes == "verse tone");  // kept, though never loaded
    CHECK(files.count("insert-6.state") == 0); // the reverb's file is the app's usual save
}

TEST_CASE("snapshots of a slot that's gone do nothing") {
    model::Project p = WithBreakdownSnapshot();
    p.tracks[0].inserts.erase(p.tracks[0].inserts.begin()); // the amp slot removed
    FakeIo io;
    SnapshotSwitcher sw;
    sw.Switch(p, 2, io);
    CHECK(io.loads == 0);
    CHECK(sw.Files(p, io).empty());
}

} // TEST_SUITE
