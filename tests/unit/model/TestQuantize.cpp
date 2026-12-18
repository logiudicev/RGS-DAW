// Quantize: note starts (and optionally ends) onto the grid, by strength.

#include "rgsdaw/model/Edits.h"

#include <doctest/doctest.h>

using namespace rgsdaw::model;

namespace {
Project Song(std::vector<Note> notes) {
    Project p;
    Track t;
    t.id = 1;
    t.name = "Keys";
    p.tracks = {t};
    p.nextTrackId = 2;
    Pattern pat{1, "Riff", 0, 16, std::nullopt, {}};
    pat.Ensure(1).notes = std::move(notes);
    p.patterns = {pat};
    p.nextPatternId = 2;
    return p;
}
const std::vector<Note>& NotesOf(const Project& p) { return p.patterns[0].channels[0].notes; }
} // namespace

TEST_CASE("quantize: starts move onto the grid, lengths stay; undo puts them back") {
    Project p = Song({{60, 0.3, 1.0, 0.8f}, {62, 1.8, 0.5, 0.8f}, {64, 3.0, 2.0, 0.8f}});
    const Project before = p;
    auto e = MakeQuantizeNotes(p, 1, 1, {0, 1, 2}, 1.0, false);
    REQUIRE(e != nullptr);
    e->Apply(p);
    CHECK(NotesOf(p)[0].start == 0.0);
    CHECK(NotesOf(p)[0].length == 1.0);
    CHECK(NotesOf(p)[1].start == 2.0);
    CHECK(NotesOf(p)[1].length == 0.5);
    CHECK(NotesOf(p)[2].start == 3.0);
    e->Revert(p);
    CHECK(p == before);
}

TEST_CASE("quantize: only the chosen notes; nothing to move is no edit") {
    Project p = Song({{60, 0.3, 1.0, 0.8f}, {62, 1.8, 0.5, 0.8f}});
    MakeQuantizeNotes(p, 1, 1, {1}, 1.0, false)->Apply(p);
    CHECK(NotesOf(p)[0].start == 0.3);
    CHECK(NotesOf(p)[1].start == 2.0);
    CHECK(MakeQuantizeNotes(p, 1, 1, {1}, 1.0, false) == nullptr); // already on the grid
    CHECK(MakeQuantizeNotes(p, 1, 1, {0}, 0.0, false) == nullptr); // no grid
    CHECK(MakeQuantizeNotes(p, 9, 1, {0}, 1.0, false) == nullptr);
}

TEST_CASE("quantize: strength moves part of the way") {
    Project p = Song({{60, 0.4, 1.0, 0.8f}});
    MakeQuantizeNotes(p, 1, 1, {0}, 1.0, false, 0.5)->Apply(p);
    CHECK(NotesOf(p)[0].start == doctest::Approx(0.2));
}

TEST_CASE("quantize: ends too, and a note never collapses below a grid step") {
    Project p = Song({{60, 0.2, 1.7, 0.8f}, {62, 4.1, 0.3, 0.8f}});
    MakeQuantizeNotes(p, 1, 1, {0, 1}, 1.0, true)->Apply(p);
    CHECK(NotesOf(p)[0].start == 0.0);
    CHECK(NotesOf(p)[0].length == doctest::Approx(2.0)); // ended at 1.9: onto 2
    CHECK(NotesOf(p)[1].start == 4.0);
    CHECK(NotesOf(p)[1].length == doctest::Approx(1.0)); // ended at 4.4 (rounds to 4): kept a whole step
}

TEST_CASE("quantize: a start never goes before the pattern's start") {
    Project p = Song({{60, 0.1, 1.0, 0.8f}});
    MakeQuantizeNotes(p, 1, 1, {0}, 4.0, false)->Apply(p);
    CHECK(NotesOf(p)[0].start == 0.0);
}
