// Playlist arrangement: lanes, markers, clip groups, slicing, muting, and
// saving them.

#include "rgsdaw/model/Edits.h"
#include "rgsdaw/model/ProjectFile.h"
#include "rgsdaw/model/UndoStack.h"

#include <doctest/doctest.h>

using namespace rgsdaw::model;

namespace {

// Two patterns, one channel with a take, and three clips:
//   clip 1: pattern 1, lane 0, beats 0-4
//   clip 2: pattern 2, lane 1, beats 4-8
//   clip 3: audio,     lane 2, beats 2-10
Project Song() {
    Project p;
    Track t;
    t.id = 1;
    t.name = "Vox";
    t.take = "takes/take-001.wav";
    p.tracks.push_back(t);
    p.nextTrackId = 2;
    p.patterns.push_back(Pattern{2, "Lead", 3, 16, std::nullopt, {}});
    p.nextPatternId = 3;
    p.clips = {{1, 0, 0.0, 4.0, ClipKind::Pattern, 1, 0}, {2, 1, 4.0, 4.0, ClipKind::Pattern, 2, 0},
               {3, 2, 2.0, 8.0, ClipKind::Audio, 0, 1}};
    p.nextClipId = 4;
    return p;
}

} // namespace

TEST_SUITE("model/Playlist") {

TEST_CASE("moving a selection keeps the group together and stops at beat 0 and lane 0") {
    UndoStack u(Song());
    u.Do(MakeMoveClips(u.Document(), {1, 2}, 1, 2.0, "drag"), true);
    u.Do(MakeMoveClips(u.Document(), {1, 2}, 0, 2.0, "drag"), true); // same drag: merges
    CHECK(u.Document().FindClip(1)->startBeat == 4.0);
    CHECK(u.Document().FindClip(1)->lane == 1);
    CHECK(u.Document().FindClip(2)->startBeat == 8.0);
    CHECK(u.Document().FindClip(3)->startBeat == 2.0); // not selected
    u.Undo();
    CHECK(u.Document() == Song()); // one undo step for the whole drag
    u.Do(MakeMoveClips(u.Document(), {2, 3}, -5, -100.0));
    CHECK(u.Document().FindClip(3)->startBeat == 0.0); // clip 3 hit beat 0 first...
    CHECK(u.Document().FindClip(2)->startBeat == 2.0); // ...so clip 2 moved the same 2 beats
    CHECK(u.Document().FindClip(2)->lane == 0);         // clip 2 hit lane 0...
    CHECK(u.Document().FindClip(3)->lane == 1);         // ...so clip 3 moved one lane too
    CHECK(MakeMoveClips(Song(), {99}, 1, 1.0) == nullptr);
}

TEST_CASE("delete, paste and duplicate several clips") {
    UndoStack u(Song());
    u.Do(MakeRemoveClips(u.Document(), {1, 3}));
    CHECK(u.Document().clips.size() == 1);
    CHECK(u.UndoName() == "Delete 2 clips");
    u.Undo();
    // Copy clips 1 and 2 (beats 0 and 4) and paste at beat 16: spacing and lanes kept.
    const std::vector<Clip> copied{*Song().FindClip(1), *Song().FindClip(2)};
    u.Do(MakePasteClips(u.Document(), copied, 16.0));
    REQUIRE(u.Document().clips.size() == 5);
    CHECK(u.Document().FindClip(4)->startBeat == 16.0);
    CHECK(u.Document().FindClip(4)->lane == 0);
    CHECK(u.Document().FindClip(5)->startBeat == 20.0);
    CHECK(u.Document().FindClip(5)->lane == 1);
    CHECK(u.Document().nextClipId == 6);
    // Duplicate clips 1 and 2: copies start where the selection ends (beat 8).
    UndoStack d(Song());
    d.Do(MakeDuplicateClips(d.Document(), {1, 2}));
    CHECK(d.UndoName() == "Duplicate 2 clips");
    CHECK(d.Document().FindClip(4)->startBeat == 8.0);
    CHECK(d.Document().FindClip(5)->startBeat == 12.0);
    // With a grid, the copies land on it: clips 2 and 3 span beats 2-10 (8 beats); clip 3
    // shortened to end at 9.5 makes the span 7.5, rounded up to 8 on a 4-beat grid.
    Project offGrid = Song();
    offGrid.FindClip(3)->lengthBeats = 7.5;
    UndoStack g(offGrid);
    g.Do(MakeDuplicateClips(g.Document(), {2, 3}, 4.0));
    CHECK(g.Document().FindClip(4)->startBeat == 12.0); // clip 2 (4) + 8
    CHECK(g.Document().FindClip(5)->startBeat == 10.0); // clip 3 (2) + 8
    // Pasting a clip whose pattern is gone skips it.
    Project noLead = Song();
    noLead.patterns.pop_back();
    CHECK(MakePasteClips(noLead, {*Song().FindClip(2)}, 0.0) == nullptr);
}

TEST_CASE("slicing splits a clip; the second half continues where the first stopped") {
    UndoStack u(Song());
    u.Do(MakeSliceClip(u.Document(), 3, 5.0)); // audio clip 2-10, cut at 5
    const Clip& a = *u.Document().FindClip(3);
    const Clip& b = *u.Document().FindClip(4);
    CHECK(a.startBeat == 2.0);
    CHECK(a.lengthBeats == 3.0);
    CHECK(b.startBeat == 5.0);
    CHECK(b.lengthBeats == 5.0);
    CHECK(b.offsetBeats == 3.0);
    CHECK(b.kind == ClipKind::Audio);
    // Slicing the second half again adds to its offset.
    u.Do(MakeSliceClip(u.Document(), 4, 6.0));
    CHECK(u.Document().FindClip(5)->offsetBeats == 4.0);
    // Cuts at or outside the edges do nothing.
    CHECK(MakeSliceClip(Song(), 3, 2.0) == nullptr);
    CHECK(MakeSliceClip(Song(), 3, 10.0) == nullptr);
    CHECK(MakeSliceClip(Song(), 3, 50.0) == nullptr);
}

TEST_CASE("clip mute, lane mute and solo decide what sounds") {
    Project p = Song();
    for (const Clip& c : p.clips) CHECK(p.ClipAudible(c));
    UndoStack u(p);
    u.Do(MakeSetClipsMuted(u.Document(), {1}, true));
    CHECK_FALSE(u.Document().ClipAudible(*u.Document().FindClip(1)));
    CHECK(u.UndoName() == "Mute clip");
    PlaylistLane lane = u.Document().Lane(1);
    lane.muted = true;
    u.Do(MakeSetLane(u.Document(), 1, lane));
    CHECK(u.UndoName() == "Mute Track 2");
    CHECK_FALSE(u.Document().ClipAudible(*u.Document().FindClip(2)));
    PlaylistLane solo = u.Document().Lane(2);
    solo.solo = true;
    u.Do(MakeSetLane(u.Document(), 2, solo));
    CHECK(u.Document().ClipAudible(*u.Document().FindClip(3)));
    Project q = u.Document();
    q.clips[0].muted = false;
    CHECK_FALSE(q.ClipAudible(q.clips[0])); // lane 0 isn't soloed
}

TEST_CASE("lanes: names, heights within limits, and defaults trimmed away") {
    UndoStack u(Song());
    PlaylistLane l;
    l.name = "Drums";
    l.color = 2;
    l.height = 500.0f;
    u.Do(MakeSetLane(u.Document(), 3, l));
    CHECK(u.Document().LaneName(3) == "Drums");
    CHECK(u.Document().Lane(3).height == kMaxLaneHeight);
    CHECK(u.Document().LaneName(0) == "Track 1");
    CHECK(u.Document().lanes.size() == 4);
    u.Do(MakeSetLane(u.Document(), 3, PlaylistLane{}));
    CHECK(u.Document().lanes.empty()); // back to defaults: nothing stored
}

TEST_CASE("markers: song end follows the clips unless set; loop region must be forward") {
    Project p = Song();
    CHECK(p.SongEndBeat() == 10.0);
    SongMarkers m;
    m.endBeat = 32.0;
    m.loop = true;
    m.loopStartBeat = 4.0;
    m.loopEndBeat = 8.0;
    UndoStack u(p);
    u.Do(MakeSetMarkers(u.Document(), m));
    CHECK(u.Document().SongEndBeat() == 32.0);
    CHECK(u.UndoName() == "Loop on");
    m.loopEndBeat = 2.0;
    CHECK(MakeSetMarkers(p, m) == nullptr);
    m.loopEndBeat = 8.0;
    m.endBeat = 0.0;
    CHECK(MakeSetMarkers(p, m) == nullptr);
}

TEST_CASE("lanes, markers, clip offsets and mutes save and load") {
    Project p = Song();
    p.clips[2].offsetBeats = 1.5;
    p.clips[1].muted = true;
    PlaylistLane l;
    l.name = "Lead line";
    l.color = 4;
    l.solo = true;
    l.height = 60.0f;
    p.lanes = {PlaylistLane{}, l};
    p.markers.loop = true;
    p.markers.loopStartBeat = 8.0;
    p.markers.loopEndBeat = 16.0;
    p.markers.endBeat = 40.0;
    const auto loaded = ParseProjectJson(WriteProjectJson(p));
    REQUIRE(loaded.Ok());
    CHECK(*loaded.project == p);
    // A format 2 file (no lanes, markers, offsets) still loads, with defaults.
    const auto old = ParseProjectJson(R"({"schemaVersion":2,"name":"Old","nextTrackId":1,"tracks":[]})");
    REQUIRE(old.Ok());
    CHECK(old.project->lanes.empty());
    CHECK(old.project->markers == SongMarkers{});
    // Bad markers are refused with where.
    const auto bad = ParseProjectJson(R"({"schemaVersion":3,"name":"B","nextTrackId":1,"tracks":[],
        "markers":{"loopStartBeat":8,"loopEndBeat":4},"lanes":[{"height":5}]})");
    CHECK_FALSE(bad.Ok());
}

} // TEST_SUITE
