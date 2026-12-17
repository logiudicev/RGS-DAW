// Mixer buses, channel outputs and sends: edits, loops refused, removal,
// mixing order, and saving.

#include "rgsdaw/model/Edits.h"
#include "rgsdaw/model/ProjectFile.h"
#include "rgsdaw/model/UndoStack.h"

#include <doctest/doctest.h>

using namespace rgsdaw::model;

namespace {

Project TwoChannels() {
    Project p;
    Track a;
    a.id = 1;
    a.name = "Kick";
    Track b;
    b.id = 2;
    b.name = "Vox";
    p.tracks = {a, b};
    p.nextTrackId = 3;
    return p;
}

} // namespace

TEST_SUITE("model/MixerRouting") {

TEST_CASE("buses are added with names and ids; channels route and send to them") {
    UndoStack u(TwoChannels());
    u.Do(MakeAddBus(u.Document(), "Drum bus"));
    u.Do(MakeAddBus(u.Document()));
    REQUIRE(u.Document().buses.size() == 2);
    CHECK(u.Document().buses[0].name == "Drum bus");
    CHECK(u.Document().buses[1].name == "Bus 2");
    CHECK(u.Document().BusName(kMasterBus) == "Master");
    u.Do(MakeSetTrackOutput(u.Document(), 1, 1));
    CHECK(u.Document().FindTrack(1)->outputBus == 1);
    CHECK(u.UndoName() == "Route Kick to Drum bus");
    u.Do(MakeAddSend(u.Document(), 2, 2, -6.0f));
    REQUIRE(u.Document().FindTrack(2)->sends.size() == 1);
    CHECK(u.Document().FindTrack(2)->sends[0].levelDb == -6.0f);
    CHECK(MakeAddSend(u.Document(), 2, 2) == nullptr);   // already sending there
    CHECK(MakeAddSend(u.Document(), 2, 99) == nullptr);  // no such bus
    CHECK(MakeSetTrackOutput(u.Document(), 1, 99) == nullptr);
    u.Do(MakeSetSendLevel(u.Document(), 2, 2, -12.0f), true);
    u.Do(MakeSetSendLevel(u.Document(), 2, 2, -3.0f), true); // a drag: merges
    CHECK(u.Document().FindTrack(2)->sends[0].levelDb == -3.0f);
    u.Undo();
    CHECK(u.Document().FindTrack(2)->sends[0].levelDb == -6.0f);
    u.Do(MakeSetSendPreFader(u.Document(), 2, 2, true));
    CHECK(u.Document().FindTrack(2)->sends[0].preFader);
    u.Do(MakeRemoveSend(u.Document(), 2, 2));
    CHECK(u.Document().FindTrack(2)->sends.empty());
}

TEST_CASE("bus routing that would loop is refused") {
    UndoStack u(TwoChannels());
    for (int i = 0; i < 3; ++i) u.Do(MakeAddBus(u.Document()));
    u.Do(MakeSetBusOutput(u.Document(), 1, 2)); // 1 -> 2
    u.Do(MakeSetBusOutput(u.Document(), 2, 3)); // 2 -> 3
    CHECK(MakeSetBusOutput(u.Document(), 3, 1) == nullptr); // 3 -> 1 would loop
    CHECK(MakeSetBusOutput(u.Document(), 1, 1) == nullptr); // into itself
    CHECK(u.Document().BusReaches(1, 3));
    CHECK_FALSE(u.Document().BusReaches(3, 1));
    // Mixing order: every bus before the bus it feeds.
    const auto order = u.Document().BusOrder();
    REQUIRE(order.size() == 3);
    CHECK(order[0] == 1);
    CHECK(order[1] == 2);
    CHECK(order[2] == 3);
}

TEST_CASE("removing a bus reroutes what fed it and drops sends to it") {
    UndoStack u(TwoChannels());
    u.Do(MakeAddBus(u.Document(), "Drums"));
    u.Do(MakeAddBus(u.Document(), "Glue"));
    u.Do(MakeSetBusOutput(u.Document(), 1, 2));   // Drums -> Glue
    u.Do(MakeSetTrackOutput(u.Document(), 1, 1)); // Kick -> Drums
    u.Do(MakeAddSend(u.Document(), 2, 1));        // Vox sends to Drums
    u.Do(MakeRemoveBus(u.Document(), 1));
    CHECK(u.Document().FindBus(1) == nullptr);
    CHECK(u.Document().FindTrack(1)->outputBus == 2); // Kick now feeds Glue
    CHECK(u.Document().FindTrack(2)->sends.empty());
    CHECK(u.UndoName() == "Remove Drums");
    u.Undo();
    CHECK(u.Document().FindTrack(1)->outputBus == 1);
}

TEST_CASE("bus fader, pan and mute stay in range; drags merge") {
    UndoStack u(TwoChannels());
    u.Do(MakeAddBus(u.Document()));
    u.Do(MakeSetBusGain(u.Document(), 1, 99.0f));
    CHECK(u.Document().FindBus(1)->gainDb == kMaxGainDb);
    u.Do(MakeSetBusPan(u.Document(), 1, -5.0f));
    CHECK(u.Document().FindBus(1)->pan == -1.0f);
    u.Do(MakeSetBusMute(u.Document(), 1, true));
    CHECK(u.Document().FindBus(1)->muted);
    u.Do(MakeRenameBus(u.Document(), 1, "Reverb"));
    CHECK(u.Document().BusName(1) == "Reverb");
    CHECK(MakeRenameBus(u.Document(), 1, "") == nullptr);
}

TEST_CASE("buses, outputs and sends save and load; broken routing is refused") {
    Project p = TwoChannels();
    p.buses = {{1, "Drums", 2, -3.0f, 0.25f, false, 2, {}, rgsdaw::songfile::StemBus::Drums}, {2, "Glue", 5, 0.0f, 0.0f, true, kMasterBus, {}, std::nullopt}};
    p.nextBusId = 3;
    p.tracks[0].outputBus = 1;
    p.tracks[1].sends = {{2, -9.0f, true}};
    const auto loaded = ParseProjectJson(WriteProjectJson(p));
    REQUIRE(loaded.Ok());
    CHECK(*loaded.project == p);
    // A loop in the file, a missing bus, and a send to nowhere.
    const auto bad = ParseProjectJson(R"({"schemaVersion":4,"name":"B","nextTrackId":2,"nextBusId":3,
        "tracks":[{"id":1,"name":"A","source":"tone","gainDb":0,"output":9,"sends":[{"bus":7}]}],
        "buses":[{"id":1,"name":"X","output":2},{"id":2,"name":"Y","output":1}]})");
    CHECK_FALSE(bad.Ok());
    int loops = 0, missing = 0;
    for (const auto& e : bad.errors) {
        if (e.message.find("loops") != std::string::npos) ++loops;
        if (e.message.find("no bus") != std::string::npos) ++missing;
    }
    CHECK(loops == 2);
    CHECK(missing == 2);
    // Older files have no buses and route everything to Master.
    const auto old = ParseProjectJson(R"({"schemaVersion":3,"name":"Old","nextTrackId":1,"tracks":[]})");
    REQUIRE(old.Ok());
    CHECK(old.project->buses.empty());
}

} // TEST_SUITE
