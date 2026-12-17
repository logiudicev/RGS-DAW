// Editing several notes at once: set (move/resize/velocity), delete, add,
// duplicate.

#include "rgsdaw/model/Edits.h"
#include "rgsdaw/model/UndoStack.h"

#include <doctest/doctest.h>

using namespace rgsdaw::model;

namespace {

Project WithNotes() {
    Project p;
    Track t;
    t.id = 1;
    t.name = "Lead";
    p.tracks.push_back(t);
    p.nextTrackId = 2;
    p.patterns.front().Ensure(1).notes = {{60, 0, 2, 0.8f}, {64, 2, 2, 0.8f}, {67, 4, 4, 0.8f}};
    return p;
}

const std::vector<Note>& NotesOf(const UndoStack& u) { return u.Document().patterns.front().Find(1)->notes; }

} // namespace

TEST_SUITE("model/NoteEdits") {

TEST_CASE("set notes replaces each one; a drag merges into one undo step; invalid changes nothing") {
    UndoStack u(WithNotes());
    const std::uint32_t pat = u.Document().patterns.front().id;
    u.Do(MakeSetNotes(u.Document(), pat, 1, {0, 2}, {{62, 1, 2, 0.8f}, {69, 5, 4, 0.8f}}, "Move notes", "drag/1"), true);
    u.Do(MakeSetNotes(u.Document(), pat, 1, {0, 2}, {{63, 1, 2, 0.8f}, {70, 5, 4, 0.8f}}, "Move notes", "drag/1"), true);
    CHECK(NotesOf(u)[0].key == 63);
    CHECK(NotesOf(u)[2].start == 5.0);
    CHECK(NotesOf(u)[1].key == 64); // untouched
    u.Undo();
    CHECK(NotesOf(u)[0].key == 60);
    CHECK(MakeSetNotes(u.Document(), pat, 1, {0}, {{200, 0, 1, 0.5f}}, "Bad") == nullptr); // key out of range
    CHECK(MakeSetNotes(u.Document(), pat, 1, {9}, {{60, 0, 1, 0.5f}}, "Bad") == nullptr);  // no such note
    CHECK(MakeSetNotes(u.Document(), pat, 1, {0, 1}, {{60, 0, 1, 0.5f}}, "Bad") == nullptr); // sizes differ
}

TEST_CASE("delete several notes, in any order and with repeats") {
    UndoStack u(WithNotes());
    const std::uint32_t pat = u.Document().patterns.front().id;
    u.Do(MakeRemoveNotes(u.Document(), pat, 1, {2, 0, 2}));
    REQUIRE(NotesOf(u).size() == 1);
    CHECK(NotesOf(u)[0].key == 64);
    CHECK(u.UndoName() == "Delete 2 notes");
    CHECK(MakeRemoveNotes(u.Document(), pat, 1, {7}) == nullptr);
}

TEST_CASE("add appends notes; a channel without notes yet gets them too") {
    UndoStack u(WithNotes());
    const std::uint32_t pat = u.Document().patterns.front().id;
    u.Do(MakeAddNotes(u.Document(), pat, 1, {{72, 8, 1, 1.0f}}, "Add note"));
    CHECK(NotesOf(u).size() == 4);
    CHECK(NotesOf(u)[3].key == 72);
    CHECK(MakeAddNotes(u.Document(), pat, 1, {{-1, 0, 1, 1.0f}}, "Bad") == nullptr);
    CHECK(MakeAddNotes(u.Document(), pat, 99, {{60, 0, 1, 1.0f}}, "Bad") == nullptr);
}

TEST_CASE("duplicate copies notes after themselves, on the grid") {
    UndoStack u(WithNotes());
    const std::uint32_t pat = u.Document().patterns.front().id;
    u.Do(MakeDuplicateNotes(u.Document(), pat, 1, {0, 1})); // span 0-4: copies at 4 and 6
    REQUIRE(NotesOf(u).size() == 5);
    CHECK(NotesOf(u)[3].start == 4.0);
    CHECK(NotesOf(u)[4].start == 6.0);
    UndoStack g(WithNotes());
    g.Do(MakeDuplicateNotes(g.Document(), pat, 1, {2}, 16.0)); // a 4-step note on a 16-step grid: copy at 4 + 16
    CHECK(NotesOf(g)[3].start == 20.0);
    CHECK(g.UndoName() == "Duplicate note");
}

} // TEST_SUITE
