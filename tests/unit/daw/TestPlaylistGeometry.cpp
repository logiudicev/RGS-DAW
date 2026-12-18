// Playlist geometry: snapping, lanes with their own heights, box selection.

#include "PlaylistGeometry.h"

#include <doctest/doctest.h>

using namespace rgsdaw;
using namespace rgsdaw::app;

TEST_SUITE("daw/PlaylistGeometry") {

TEST_CASE("snap rounds to the grid, or floors, in every mode") {
    CHECK(SnapBeat(5.3, Snap::Bar, 4) == 4.0);
    CHECK(SnapBeat(6.1, Snap::Bar, 4) == 8.0);
    CHECK(SnapBeat(6.1, Snap::Bar, 4, true) == 4.0);
    CHECK(SnapBeat(6.1, Snap::Bar, 3) == 6.0); // 3/4: bars are 3 beats
    CHECK(SnapBeat(2.4, Snap::Beat, 4) == 2.0);
    CHECK(SnapBeat(2.3, Snap::HalfBeat, 4) == 2.5);
    CHECK(SnapBeat(2.3, Snap::Step, 4) == 2.25);
    CHECK(SnapBeat(2.3, Snap::None, 4) == 2.3);
    CHECK(SnapBeat(3.9999999999, Snap::Beat, 4, true) == 4.0); // floating-point dust doesn't drop a beat
    CHECK(SnapBeats(Snap::None, 4) == 0.0);
    for (Snap s : kAllSnaps) CHECK(std::string(SnapName(s)).size() > 0);
}

TEST_CASE("tools have FL Studio's keys") {
    CHECK(ToolKey(PlaylistTool::Draw) == 'P');
    CHECK(ToolKey(PlaylistTool::Paint) == 'B');
    CHECK(ToolKey(PlaylistTool::Delete) == 'D');
    CHECK(ToolKey(PlaylistTool::Mute) == 'T');
    CHECK(ToolKey(PlaylistTool::Slice) == 'C');
    CHECK(ToolKey(PlaylistTool::Select) == 'E');
    CHECK(ToolKey(PlaylistTool::Zoom) == 'Z');
}

TEST_CASE("lanes stack with their own heights; past the last, the default continues") {
    model::Project p;
    p.lanes.resize(3);
    p.lanes[1].height = 80.0f;
    const LaneLayout l(p, 4, 44.0f, 2.0f); // 200%: 88 px default
    CHECK(l.Top(0) == 0.0f);
    CHECK(l.Height(0) == 88.0f);
    CHECK(l.Top(1) == 88.0f);
    CHECK(l.Height(1) == 160.0f);
    CHECK(l.Top(2) == 248.0f);
    CHECK(l.Total() == 248.0f + 88.0f * 2.0f);
    CHECK(l.Top(6) == l.Total() + 2 * 88.0f);
    CHECK(l.LaneAt(-5.0f) == 0);
    CHECK(l.LaneAt(87.0f) == 0);
    CHECK(l.LaneAt(88.0f) == 1);
    CHECK(l.LaneAt(247.0f) == 1);
    CHECK(l.LaneAt(250.0f) == 2);
    CHECK(l.LaneAt(l.Total() + 89.0f) == 5);
    CHECK(l.LaneAt(1e9f) == model::kMaxPlaylistLanes - 1);
}

TEST_CASE("a selection box picks the clips it touches, in either drag direction") {
    model::Project p;
    p.clips = {{1, 0, 0.0, 4.0, model::ClipKind::Pattern, 1, 0}, {2, 1, 4.0, 4.0, model::ClipKind::Pattern, 1, 0},
               {3, 3, 2.0, 2.0, model::ClipKind::Pattern, 1, 0}};
    CHECK(ClipsInBox(p, 3.0, 5.0, 0, 1) == std::vector<std::uint32_t>{1, 2});
    CHECK(ClipsInBox(p, 5.0, 3.0, 1, 0) == std::vector<std::uint32_t>{1, 2}); // dragged up-left
    CHECK(ClipsInBox(p, 4.0, 6.0, 0, 0).empty());                             // touching the end isn't inside
    CHECK(ClipsInBox(p, 0.0, 100.0, 2, 3) == std::vector<std::uint32_t>{3});
}

} // TEST_SUITE

TEST_CASE("automation box: point positions and hit-testing") {
    AutomationBox box;
    box.left = 100.0f;
    box.top = 10.0f;
    box.height = 50.0f;
    box.pxPerBeat = 20.0f;
    box.offsetBeats = 2.0;
    box.lengthBeats = 8.0;
    CHECK(box.X(2.0) == 100.0f);
    CHECK(box.X(4.0) == 140.0f);
    CHECK(box.Y(1.0f) == 10.0f);
    CHECK(box.Y(0.0f) == 60.0f);
    CHECK(box.BeatAt(160.0f) == doctest::Approx(5.0));
    CHECK(box.ValueAt(35.0f) == doctest::Approx(0.5f));
    CHECK(box.ValueAt(-100.0f) == 1.0f);
    const std::vector<model::AutomationPoint> pts{{0.0, 0.5f}, {4.0, 0.5f}, {6.0, 1.0f}};
    CHECK_FALSE(AutomationPointAt(pts, box, 60.0f, 35.0f, 6.0f).has_value()); // beat 0 is sliced off
    REQUIRE(AutomationPointAt(pts, box, 143.0f, 37.0f, 6.0f).has_value());
    CHECK(*AutomationPointAt(pts, box, 143.0f, 37.0f, 6.0f) == 1);
    CHECK(*AutomationPointAt(pts, box, 181.0f, 11.0f, 6.0f) == 2);
    CHECK_FALSE(AutomationPointAt(pts, box, 160.0f, 35.0f, 6.0f).has_value());
}
