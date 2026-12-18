// A finished recording on the Playlist: one clip, or one per loop pass
// stacked on free lanes with only the newest pass playing.

#include "Takes.h"

#include <doctest/doctest.h>

using namespace rgsdaw;
using namespace rgsdaw::app;

namespace {
model::SongMarkers Loop(double from, double to) {
    model::SongMarkers m;
    m.loop = true;
    m.loopStartBeat = from;
    m.loopEndBeat = to;
    return m;
}
} // namespace

TEST_SUITE("daw/Takes") {

TEST_CASE("without the loop, a recording is one clip from where it began") {
    const auto clips = TakePassClips(4.0, 10.0, model::SongMarkers{});
    REQUIRE(clips.size() == 1);
    CHECK(clips[0].startBeat == 4.0);
    CHECK(clips[0].lengthBeats == 10.0);
    CHECK(clips[0].offsetBeats == 0.0);
    CHECK_FALSE(clips[0].muted);
    CHECK(clips[0].kind == model::ClipKind::Audio);
}

TEST_CASE("recording over a loop gives a clip per pass, offset into the file, newest playing") {
    // Loop beats 8-16; recording began at beat 10 and ran 6 + 8 + 8 beats (stopped at the loop end).
    const auto clips = TakePassClips(10.0, 22.0, Loop(8.0, 16.0));
    REQUIRE(clips.size() == 3);
    CHECK(clips[0].startBeat == 10.0);
    CHECK(clips[0].lengthBeats == 6.0);
    CHECK(clips[0].offsetBeats == 0.0);
    for (std::size_t i = 1; i < 3; ++i) {
        CAPTURE(i);
        CHECK(clips[i].startBeat == 8.0);
        CHECK(clips[i].lengthBeats == 8.0);
        CHECK(clips[i].offsetBeats == doctest::Approx(6.0 + 8.0 * static_cast<double>(i - 1)));
    }
    CHECK(clips[0].muted);
    CHECK(clips[1].muted);
    CHECK_FALSE(clips[2].muted);
}

TEST_CASE("stopped part-way through a pass: the pass before plays the rest, so nothing goes silent") {
    // Loop 8-16, recording from 8: two whole passes, then 3 beats of a third.
    const auto clips = TakePassClips(8.0, 19.0, Loop(8.0, 16.0));
    REQUIRE(clips.size() == 4);
    // Pass 1, whole, muted.
    CHECK(clips[0].offsetBeats == 0.0);
    CHECK(clips[0].lengthBeats == 8.0);
    CHECK(clips[0].muted);
    // Pass 2, cut where pass 3 ends: its first 3 beats muted, the other 5 playing.
    CHECK(clips[1].startBeat == 8.0);
    CHECK(clips[1].lengthBeats == 3.0);
    CHECK(clips[1].offsetBeats == 8.0);
    CHECK(clips[1].muted);
    CHECK(clips[2].startBeat == 11.0);
    CHECK(clips[2].lengthBeats == 5.0);
    CHECK(clips[2].offsetBeats == 11.0);
    CHECK_FALSE(clips[2].muted);
    // Pass 3, partial, playing.
    CHECK(clips[3].startBeat == 8.0);
    CHECK(clips[3].lengthBeats == 3.0);
    CHECK(clips[3].offsetBeats == 16.0);
    CHECK_FALSE(clips[3].muted);
    // Every beat of the loop has exactly one playing clip.
    for (double b = 8.0; b < 16.0; b += 0.25) {
        int playing = 0;
        for (const auto& c : clips) playing += !c.muted && b >= c.startBeat && b < c.startBeat + c.lengthBeats;
        CHECK(playing == 1);
    }
}

TEST_CASE("one whole pass then a partial one: the first pass fills in") {
    const auto clips = TakePassClips(8.0, 10.0, Loop(8.0, 16.0)); // 8 beats, then 2
    REQUIRE(clips.size() == 3);
    CHECK(clips[0].lengthBeats == 2.0);
    CHECK(clips[0].muted);
    CHECK(clips[1].startBeat == 10.0);
    CHECK_FALSE(clips[1].muted);
    CHECK_FALSE(clips[2].muted);
}

TEST_CASE("a sliver of a last pass is dropped; the one before plays") {
    const auto clips = TakePassClips(8.0, 16.1, Loop(8.0, 16.0)); // two passes and a tenth of a beat
    REQUIRE(clips.size() == 2);
    CHECK(clips[0].muted);
    CHECK_FALSE(clips[1].muted);
}

TEST_CASE("a recording that begins outside the loop, or never reaches its end, isn't split") {
    CHECK(TakePassClips(2.0, 30.0, Loop(8.0, 16.0)).size() == 1);  // began before the loop
    CHECK(TakePassClips(20.0, 30.0, Loop(8.0, 16.0)).size() == 1); // after it
    CHECK(TakePassClips(9.0, 4.0, Loop(8.0, 16.0)).size() == 1);   // stopped before wrapping
    CHECK(TakePassClips(0.0, 0.0, Loop(8.0, 16.0)).empty());
}

TEST_CASE("passes stack on the first free lanes, below what's already there") {
    model::Project p;
    model::Clip existing;
    existing.id = 1;
    existing.lane = 0;
    existing.startBeat = 0.0;
    existing.lengthBeats = 32.0;
    model::Clip elsewhere; // lane 1 is busy only later in the song
    elsewhere.id = 2;
    elsewhere.lane = 1;
    elsewhere.startBeat = 40.0;
    elsewhere.lengthBeats = 4.0;
    p.clips = {existing, elsewhere};
    auto clips = TakePassClips(8.0, 24.0, Loop(8.0, 16.0)); // three passes
    PlaceOnFreeLanes(p, clips);
    REQUIRE(clips.size() == 3);
    CHECK(clips[0].lane == 1);
    CHECK(clips[1].lane == 2);
    CHECK(clips[2].lane == 3);
}

} // TEST_SUITE
