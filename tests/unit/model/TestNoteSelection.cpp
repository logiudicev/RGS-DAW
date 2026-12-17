// Piano Roll note selection, and FIT acting on the selected notes only.

#include "rgsdaw/model/Edits.h"
#include "rgsdaw/model/NoteSelection.h"
#include "rgsdaw/model/UndoStack.h"

#include <doctest/doctest.h>

using namespace rgsdaw::model;

TEST_SUITE("model/NoteSelection") {

TEST_CASE("click selects one; shift+click adds and removes; select all; clear") {
    NoteSelection sel;
    sel.SyncTo(1, 1, 5);
    CHECK(sel.Empty());
    sel.Click(3, false);
    CHECK(sel.Indices() == std::vector<std::size_t>{3});
    sel.Click(1, true);
    sel.Click(4, true);
    CHECK(sel.Indices() == std::vector<std::size_t>{1, 3, 4}); // kept sorted
    sel.Click(3, true);
    CHECK(sel.Indices() == std::vector<std::size_t>{1, 4});   // shift+click again takes it out
    CHECK(sel.Contains(4));
    CHECK_FALSE(sel.Contains(3));
    sel.Click(2, false);
    CHECK(sel.Indices() == std::vector<std::size_t>{2});      // plain click replaces
    sel.SelectAll(5);
    CHECK(sel.Indices().size() == 5);
    sel.Clear();
    CHECK(sel.Empty());
}

TEST_CASE("the selection belongs to one pattern and channel, and drops notes that are gone") {
    NoteSelection sel;
    sel.SyncTo(1, 7, 4);
    sel.SelectAll(4);
    sel.SyncTo(1, 7, 2); // e.g. an undo removed two notes
    CHECK(sel.Indices() == std::vector<std::size_t>{0, 1});
    sel.SyncTo(2, 7, 2); // another pattern
    CHECK(sel.Empty());
    sel.Click(0, false);
    sel.SyncTo(2, 8, 2); // another channel
    CHECK(sel.Empty());
}

TEST_CASE("FIT acts on the selection, or on every note when nothing is selected") {
    NoteSelection sel;
    sel.SyncTo(1, 1, 3);
    CHECK(sel.TargetsOrAll(3) == std::vector<std::size_t>{0, 1, 2});
    sel.Click(1, false);
    CHECK(sel.TargetsOrAll(3) == std::vector<std::size_t>{1});

    // In C major, fit only the second of three out-of-key notes (all C#).
    Project p;
    p.key = {0, Scale::Major};
    Track t;
    t.id = 1;
    p.tracks.push_back(t);
    PatternChannel& c = p.patterns.front().Ensure(1);
    c.notes = {{61, 0, 4, 0.8f}, {61, 4, 4, 0.8f}, {61, 8, 4, 0.8f}};
    UndoStack undo(p);
    undo.Do(MakeFitNotesToScale(undo.Document(), p.patterns.front().id, 1, sel.TargetsOrAll(3)));
    const auto& notes = undo.Document().patterns.front().Find(1)->notes;
    CHECK(notes[0].key == 61);
    CHECK(notes[1].key == 62); // fitted (ties go up)
    CHECK(notes[2].key == 61);
    undo.Undo();
    CHECK(undo.Document().patterns.front().Find(1)->notes[1].key == 61);
}

} // TEST_SUITE
