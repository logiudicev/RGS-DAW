#include "rgsdaw/model/UndoStack.h"

#include <doctest/doctest.h>

using namespace rgsdaw::model;

namespace {

Track MakeTrack(std::uint32_t id) {
    Track t;
    t.id = id;
    t.name = "Track " + std::to_string(id);
    return t;
}

UndoStack WithTwoTracks() {
    Project p;
    p.tracks = {MakeTrack(1), MakeTrack(2)};
    p.nextTrackId = 3;
    return UndoStack(p);
}

} // namespace

TEST_SUITE("model/UndoStack") {

TEST_CASE("every edit undoes back to the exact previous document and redoes forward") {
    UndoStack undo = WithTwoTracks();
    const Project start = undo.Document();

    PluginRef plugin{"/plugins/gain.clap", "com.test.gain", "Test Gain"};
    std::vector<std::unique_ptr<Edit>> edits;
    edits.push_back(MakeSetGain(start, 1, -3.0f));
    edits.push_back(MakeSetMute(start, 2, true));
    edits.push_back(MakeRenameTrack(start, 1, "Guitars"));
    {
        InsertSlot slot;
        slot.plugin = plugin;
        edits.push_back(MakeAddInsert(start, InsertOwner::ForTrack(2), slot, plugin.name));
        InsertSlot eq;
        eq.effect = "eq";
        edits.push_back(MakeAddInsert(start, InsertOwner::Master(), eq, "EQ"));
    }
    edits.push_back(MakeAddTrack(MakeTrack(3), 1));
    edits.push_back(MakeRemoveTrack(start, 1));

    for (auto& edit : edits) {
        REQUIRE(edit != nullptr);
        const Project before = undo.Document();
        const std::string name = edit->Name();
        CAPTURE(name);
        undo.Do(std::move(edit));
        const Project after = undo.Document();
        CHECK_FALSE(after == before);
        CHECK(undo.UndoName() == name);
        REQUIRE(undo.Undo());
        CHECK(undo.Document() == before);
        REQUIRE(undo.Redo());
        CHECK(undo.Document() == after);
        undo.Undo(); // leave the document as it was for the next edit
    }
    CHECK(undo.Document() == start);
}

TEST_CASE("edits that change nothing are not created") {
    UndoStack undo = WithTwoTracks();
    const Project& p = undo.Document();
    CHECK(MakeSetGain(p, 1, 0.0f) == nullptr);       // already 0 dB
    CHECK(MakeSetMute(p, 1, false) == nullptr);       // already unmuted
    CHECK(MakeRenameTrack(p, 1, "Track 1") == nullptr);
    CHECK(MakeRenameTrack(p, 1, "") == nullptr);
    CHECK(MakeSetGain(p, 99, -3.0f) == nullptr);      // no such track
    CHECK(MakeRemoveTrack(p, 99) == nullptr);
}

TEST_CASE("gain is clamped to the allowed range") {
    UndoStack undo = WithTwoTracks();
    undo.Do(MakeSetGain(undo.Document(), 1, 100.0f));
    CHECK(undo.Document().FindTrack(1)->gainDb == kMaxGainDb);
    undo.Do(MakeSetGain(undo.Document(), 1, -500.0f));
    CHECK(undo.Document().FindTrack(1)->gainDb == kMinGainDb);
}

TEST_CASE("a run of gain nudges on one track merges into one undo step") {
    UndoStack undo = WithTwoTracks();
    for (int i = 0; i < 5; ++i) {
        undo.Do(MakeSetGain(undo.Document(), 1, undo.Document().FindTrack(1)->gainDb + 1.0f), true);
    }
    CHECK(undo.UndoDepth() == 1);
    CHECK(undo.Document().FindTrack(1)->gainDb == 5.0f);
    undo.Undo();
    CHECK(undo.Document().FindTrack(1)->gainDb == 0.0f);
}

TEST_CASE("merging stops at a different track, a different edit, or BreakMerge") {
    UndoStack undo = WithTwoTracks();
    undo.Do(MakeSetGain(undo.Document(), 1, 1.0f), true);
    undo.Do(MakeSetGain(undo.Document(), 2, 1.0f), true);
    CHECK(undo.UndoDepth() == 2);
    undo.Do(MakeSetMute(undo.Document(), 2, true));
    undo.Do(MakeSetGain(undo.Document(), 2, 2.0f), true);
    CHECK(undo.UndoDepth() == 4);
    undo.BreakMerge();
    undo.Do(MakeSetGain(undo.Document(), 2, 3.0f), true);
    CHECK(undo.UndoDepth() == 5);
}

TEST_CASE("a new edit clears the redo history") {
    UndoStack undo = WithTwoTracks();
    undo.Do(MakeSetMute(undo.Document(), 1, true));
    undo.Undo();
    CHECK(undo.CanRedo());
    undo.Do(MakeSetMute(undo.Document(), 2, true));
    CHECK_FALSE(undo.CanRedo());
}

TEST_CASE("history is capped and the version counter moves on every change") {
    Project start;
    start.tracks = {MakeTrack(1)};
    start.nextTrackId = 2;
    UndoStack undo(start, 3);
    const auto v0 = undo.Version();
    for (int i = 1; i <= 5; ++i) {
        undo.Do(MakeSetGain(undo.Document(), 1, static_cast<float>(-i)));
    }
    CHECK(undo.UndoDepth() == 3);
    CHECK(undo.Version() > v0);
    const auto v5 = undo.Version();
    undo.Undo();
    CHECK(undo.Version() > v5);
    CHECK_FALSE(undo.Redo() == false);
}

TEST_CASE("removing a track and undoing puts it back in the same place") {
    UndoStack undo = WithTwoTracks();
    undo.Do(MakeAddTrack(MakeTrack(3), 1)); // 1, 3, 2
    undo.Do(MakeRemoveTrack(undo.Document(), 3));
    undo.Undo();
    REQUIRE(undo.Document().tracks.size() == 3);
    CHECK(undo.Document().tracks[1].id == 3);
}

TEST_CASE("choosing an instrument for an armed input channel disarms it in the same undo step") {
    Project start;
    Track t;
    t.id = 1;
    t.name = "Keys";
    t.source = TrackSource::Input;
    t.armed = true;
    t.monitoring = true;
    start.tracks = {t};
    start.nextTrackId = 2;
    UndoStack undo(start);
    undo.Do(MakeSetInstrument(undo.Document(), 1, PluginRef{"/p/synth.clap", "com.test.synth", "Synth"}));
    const Track& after = *undo.Document().FindTrack(1);
    CHECK(after.HasInstrument());
    CHECK(after.PlaysNotes());
    CHECK_FALSE(after.armed);
    CHECK_FALSE(after.monitoring);
    CHECK(undo.UndoName() == "Play Keys with Synth");
    undo.Undo();
    CHECK(undo.Document().FindTrack(1)->armed);
    CHECK(undo.Document().FindTrack(1)->inserts.empty());
    // An insert effect leaves arming alone and doesn't make the input play notes.
    InsertSlot comp;
    comp.plugin = PluginRef{"/p/comp.clap", "com.test.comp", "Comp"};
    undo.Do(MakeAddInsert(undo.Document(), InsertOwner::ForTrack(1), comp, "Comp"));
    CHECK(undo.Document().FindTrack(1)->armed);
    CHECK_FALSE(undo.Document().FindTrack(1)->PlaysNotes());
    // Instrument and inserts live side by side.
    undo.Do(MakeSetInstrument(undo.Document(), 1, PluginRef{"/p/synth.clap", "com.test.synth", "Synth"}));
    CHECK(undo.Document().FindTrack(1)->inserts.at(0).plugin->name == "Comp");
    CHECK(undo.Document().FindTrack(1)->instrument->name == "Synth");
    undo.Do(MakeSetInstrument(undo.Document(), 1, std::nullopt));
    CHECK(undo.UndoName() == "Remove Synth from Keys");
    CHECK(undo.Document().FindTrack(1)->inserts.size() == 1);
}

} // TEST_SUITE

TEST_CASE("a new undo stack never reuses a version (opening a project is always a change)") {
    UndoStack a;
    const auto va = a.Version();
    UndoStack b; // e.g. a project just opened
    CHECK(b.Version() != va);
    a = UndoStack(Project{});
    CHECK(a.Version() != va);
    CHECK(a.Version() != b.Version());
}
