// Per-section plugin snapshots in the model: the undoable edit, which slots
// qualify, and saving (a gone slot's snapshot isn't saved; bad files are
// reported at their paths).

#include "rgsdaw/model/Edits.h"
#include "rgsdaw/model/ProjectFile.h"
#include "rgsdaw/model/UndoStack.h"

#include <doctest/doctest.h>

#include <algorithm>

using namespace rgsdaw::model;

namespace {

// An instrument channel (id 1), a channel with a plugin insert (slot 4) and a
// built-in EQ (slot 5), and two sections (ids 1, 2).
Project Song() {
    Project p;
    Track synth;
    synth.id = 1;
    synth.name = "Synth";
    synth.instrument = PluginRef{"/synth.clap", "com.example.synth", "Synth"};
    Track guitar;
    guitar.id = 2;
    guitar.name = "Guitar";
    InsertSlot amp;
    amp.id = 4;
    amp.plugin = PluginRef{"/amp.clap", "com.example.amp", "Amp"};
    InsertSlot eq;
    eq.id = 5;
    eq.effect = "eq";
    guitar.inserts = {amp, eq};
    p.tracks = {synth, guitar};
    p.nextTrackId = 3;
    p.nextInsertId = 6;
    p.sections = {{1, "Verse", rgsdaw::songfile::SectionKind::Verse, {}, 0.0, 16.0},
                  {2, "Breakdown", rgsdaw::songfile::SectionKind::Breakdown, {}, 16.0, 32.0}};
    p.nextSectionId = 3;
    return p;
}

bool HasError(const ProjectLoadResult& r, const std::string& path) {
    return std::any_of(r.errors.begin(), r.errors.end(), [&](const ProjectError& e) { return e.path == path; });
}

} // namespace

TEST_SUITE("model/SectionSnapshots") {

TEST_CASE("a section snapshot is one undoable step, on and off, sorted, each once") {
    const Project start = Song();
    UndoStack undo(start);
    undo.Do(MakeSetSectionSnapshot(undo.Document(), 2, {false, 4}, true));
    undo.Do(MakeSetSectionSnapshot(undo.Document(), 2, {true, 1}, true));
    const auto& snaps = undo.Document().FindSection(2)->snapshots;
    REQUIRE(snaps.size() == 2);
    CHECK(snaps[0] == SectionSnapshot{false, 4}); // inserts sort before instruments (false < true)
    CHECK(snaps[1] == SectionSnapshot{true, 1});
    CHECK(MakeSetSectionSnapshot(undo.Document(), 2, {false, 4}, true) == nullptr); // already there
    undo.Do(MakeSetSectionSnapshot(undo.Document(), 2, {false, 4}, false));
    CHECK(undo.Document().FindSection(2)->snapshots.size() == 1);
    undo.Undo();
    undo.Undo();
    undo.Undo();
    CHECK(undo.Document() == start);
}

TEST_CASE("only a slot that holds a plugin can have a snapshot") {
    const Project p = Song();
    CHECK(MakeSetSectionSnapshot(p, 1, {false, 5}, true) == nullptr);  // the built-in EQ
    CHECK(MakeSetSectionSnapshot(p, 1, {true, 2}, true) == nullptr);   // a channel with no instrument
    CHECK(MakeSetSectionSnapshot(p, 1, {false, 99}, true) == nullptr); // no such slot
    CHECK(MakeSetSectionSnapshot(p, 9, {false, 4}, true) == nullptr);  // no such section
    REQUIRE(p.SnapshotPlugin({false, 4}) != nullptr);
    CHECK(p.SnapshotPlugin({false, 4})->name == "Amp");
    CHECK(p.SnapshotPlugin({true, 1})->name == "Synth");
}

TEST_CASE("snapshots round-trip through project.json; a gone slot's snapshot isn't saved") {
    Project p = Song();
    MakeSetSectionSnapshot(p, 2, {false, 4}, true)->Apply(p);
    MakeSetSectionSnapshot(p, 2, {true, 1}, true)->Apply(p);
    const std::string json = WriteProjectJson(p);
    CHECK(json.find(R"("insert": 4)") != std::string::npos);
    const auto loaded = ParseProjectJson(json);
    REQUIRE_MESSAGE(loaded.Ok(), (loaded.errors.empty() ? "" : loaded.errors[0].path + " " + loaded.errors[0].message));
    CHECK(*loaded.project == p);

    // The amp slot removed (its snapshot is left in the model, doing nothing): not written.
    Project gone = p;
    gone.tracks[1].inserts.erase(gone.tracks[1].inserts.begin());
    const auto reloaded = ParseProjectJson(WriteProjectJson(gone));
    REQUIRE(reloaded.Ok());
    REQUIRE(reloaded.project->FindSection(2)->snapshots.size() == 1);
    CHECK(reloaded.project->FindSection(2)->snapshots[0] == SectionSnapshot{true, 1});
}

TEST_CASE("bad snapshots in a file are reported at their paths") {
    Project p = Song();
    MakeSetSectionSnapshot(p, 2, {false, 4}, true)->Apply(p);
    std::string json = WriteProjectJson(p);
    const auto replace = [&](const std::string& from, const std::string& to) {
        std::string out = json;
        const auto at = out.find(from);
        REQUIRE(at != std::string::npos);
        out.replace(at, from.size(), to);
        return out;
    };
    CHECK(HasError(ParseProjectJson(replace(R"("insert": 4)", R"("insert": 5)")), "/sections/1/snapshots/0"));  // not a plugin
    CHECK(HasError(ParseProjectJson(replace(R"("insert": 4)", R"("plugin": 4)")), "/sections/1/snapshots/0"));  // unknown key
}

} // TEST_SUITE
