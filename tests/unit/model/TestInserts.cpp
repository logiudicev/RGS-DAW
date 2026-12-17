// Mixer insert chains in the document: adding, moving, removing, bypass,
// parameter edits (one undo step per gesture), refusals and slot ids.

#include "rgsdaw/model/Edits.h"
#include "rgsdaw/model/UndoStack.h"

#include <doctest/doctest.h>

using namespace rgsdaw::model;

namespace {

UndoStack WithChannelAndBus() {
    Project p;
    Track a;
    a.id = 1;
    a.name = "Kick";
    p.tracks = {a};
    p.nextTrackId = 2;
    MixerBus b;
    b.id = 1;
    b.name = "Drums";
    p.buses = {b};
    p.nextBusId = 2;
    return UndoStack(std::move(p));
}

InsertSlot Effect(const char* type) {
    InsertSlot s;
    s.effect = type;
    return s;
}

std::vector<std::uint32_t> Ids(const std::vector<InsertSlot>& chain) {
    std::vector<std::uint32_t> ids;
    for (const InsertSlot& s : chain) ids.push_back(s.id);
    return ids;
}

} // namespace

TEST_SUITE("model/Inserts") {

TEST_CASE("adding puts a slot at the index asked, with a fresh id, and undoes") {
    UndoStack undo = WithChannelAndBus();
    const InsertOwner kick = InsertOwner::ForTrack(1);
    std::uint32_t a = 0, b = 0, c = 0;
    undo.Do(MakeAddInsert(undo.Document(), kick, Effect("eq"), "EQ", -1, &a));
    undo.Do(MakeAddInsert(undo.Document(), kick, Effect("compressor"), "Compressor", -1, &b));
    undo.Do(MakeAddInsert(undo.Document(), kick, Effect("eq"), "EQ", 1, &c));
    CHECK(Ids(undo.Document().FindTrack(1)->inserts) == std::vector<std::uint32_t>{a, c, b});
    CHECK(a != b);
    CHECK(b != c);
    CHECK(undo.UndoName() == "Add EQ to Kick");
    undo.Undo();
    CHECK(Ids(undo.Document().FindTrack(1)->inserts) == std::vector<std::uint32_t>{a, b});
    // Ids are not reused, even after an undo and a new add.
    std::uint32_t d = 0;
    undo.Do(MakeAddInsert(undo.Document(), kick, Effect("eq"), "EQ", -1, &d));
    CHECK(d != a);
    CHECK(d != b);
}

TEST_CASE("bus and Master chains work like a channel's") {
    UndoStack undo = WithChannelAndBus();
    undo.Do(MakeAddInsert(undo.Document(), InsertOwner::ForBus(1), Effect("compressor"), "Compressor"));
    undo.Do(MakeAddInsert(undo.Document(), InsertOwner::Master(), Effect("eq"), "EQ"));
    CHECK(undo.Document().FindBus(1)->inserts.size() == 1);
    CHECK(undo.Document().masterInserts.size() == 1);
    CHECK(undo.UndoName() == "Add EQ to Master");
    CHECK(undo.Document().AllInsertChains().size() == 3); // the channel's (empty), the bus's and Master's
}

TEST_CASE("move, bypass and remove") {
    UndoStack undo = WithChannelAndBus();
    const InsertOwner kick = InsertOwner::ForTrack(1);
    std::uint32_t a = 0, b = 0, c = 0;
    undo.Do(MakeAddInsert(undo.Document(), kick, Effect("eq"), "EQ", -1, &a));
    undo.Do(MakeAddInsert(undo.Document(), kick, Effect("compressor"), "Compressor", -1, &b));
    undo.Do(MakeAddInsert(undo.Document(), kick, Effect("eq"), "EQ", -1, &c));

    undo.Do(MakeMoveInsert(undo.Document(), kick, c, 0, "EQ"));
    CHECK(Ids(undo.Document().FindTrack(1)->inserts) == std::vector<std::uint32_t>{c, a, b});
    undo.Do(MakeMoveInsert(undo.Document(), kick, c, 2, "EQ"));
    CHECK(Ids(undo.Document().FindTrack(1)->inserts) == std::vector<std::uint32_t>{a, b, c});

    undo.Do(MakeSetInsertBypass(undo.Document(), kick, b, true, "Compressor"));
    CHECK(undo.Document().FindTrack(1)->inserts[1].bypass);
    CHECK(undo.UndoName() == "Bypass Compressor");
    undo.Do(MakeSetInsertBypass(undo.Document(), kick, b, false, "Compressor"));
    CHECK(undo.UndoName() == "Enable Compressor");

    undo.Do(MakeRemoveInsert(undo.Document(), kick, a, "EQ"));
    CHECK(Ids(undo.Document().FindTrack(1)->inserts) == std::vector<std::uint32_t>{b, c});
    CHECK(undo.UndoName() == "Remove EQ from Kick");
    undo.Undo();
    CHECK(Ids(undo.Document().FindTrack(1)->inserts) == std::vector<std::uint32_t>{a, b, c});
}

TEST_CASE("a knob drag is one undo step; parameters at their default stay listed only once") {
    UndoStack undo = WithChannelAndBus();
    const InsertOwner kick = InsertOwner::ForTrack(1);
    std::uint32_t id = 0;
    undo.Do(MakeAddInsert(undo.Document(), kick, Effect("compressor"), "Compressor", -1, &id));
    const Project before = undo.Document();
    undo.BreakMerge();
    for (float t = -10.0f; t >= -30.0f; t -= 2.0f) {
        undo.Do(MakeSetInsertParam(undo.Document(), kick, id, "threshold", t, "Compressor Threshold", "drag1"), true);
    }
    const InsertSlot& slot = undo.Document().FindTrack(1)->inserts.at(0);
    CHECK(slot.Param("threshold", 0.0f) == -30.0f);
    CHECK(slot.params.size() == 1);
    CHECK(undo.UndoName() == "Set Compressor Threshold");
    undo.Undo();
    CHECK(undo.Document() == before); // the whole drag at once
}

TEST_CASE("edits that can't apply are refused") {
    UndoStack undo = WithChannelAndBus();
    const InsertOwner kick = InsertOwner::ForTrack(1);
    // A slot is exactly one of an effect and a plugin.
    InsertSlot both = Effect("eq");
    both.plugin = PluginRef{"/p/a.clap", "a", "A"};
    CHECK(MakeAddInsert(undo.Document(), kick, both, "A") == nullptr);
    CHECK(MakeAddInsert(undo.Document(), kick, InsertSlot{}, "none") == nullptr);
    // Unknown owners and slots.
    CHECK(MakeAddInsert(undo.Document(), InsertOwner::ForTrack(99), Effect("eq"), "EQ") == nullptr);
    CHECK(MakeAddInsert(undo.Document(), InsertOwner::ForBus(99), Effect("eq"), "EQ") == nullptr);
    CHECK(MakeRemoveInsert(undo.Document(), kick, 42, "EQ") == nullptr);
    CHECK(MakeSetInsertBypass(undo.Document(), kick, 42, true, "EQ") == nullptr);
    // A full chain.
    for (std::size_t i = 0; i < kMaxInserts; ++i) undo.Do(MakeAddInsert(undo.Document(), kick, Effect("eq"), "EQ"));
    CHECK(MakeAddInsert(undo.Document(), kick, Effect("eq"), "EQ") == nullptr);
    // Moving past the end goes to the end; moving to where it is changes nothing.
    const std::uint32_t first = undo.Document().FindTrack(1)->inserts.front().id;
    CHECK(MakeMoveInsert(undo.Document(), kick, first, 0, "EQ") == nullptr);
    undo.Do(MakeMoveInsert(undo.Document(), kick, first, kMaxInserts + 5, "EQ"));
    CHECK(undo.Document().FindTrack(1)->inserts.back().id == first);
}

TEST_CASE("removing a channel or bus takes its chain with it") {
    UndoStack undo = WithChannelAndBus();
    undo.Do(MakeAddInsert(undo.Document(), InsertOwner::ForTrack(1), Effect("eq"), "EQ"));
    undo.Do(MakeAddInsert(undo.Document(), InsertOwner::ForBus(1), Effect("eq"), "EQ"));
    undo.Do(MakeRemoveTrack(undo.Document(), 1));
    undo.Do(MakeRemoveBus(undo.Document(), 1));
    CHECK(undo.Document().InsertsOf(InsertOwner::ForTrack(1)) == nullptr);
    CHECK(undo.Document().InsertsOf(InsertOwner::ForBus(1)) == nullptr);
    CHECK(undo.Document().OwnerName(InsertOwner::Master()) == "Master");
}

} // TEST_SUITE
