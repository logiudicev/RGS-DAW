// Mouse interaction and control math.

#include "rgsdaw/ui/Controls.h"

#include <doctest/doctest.h>

#include <cmath>

using namespace rgsdaw::ui;

namespace {
constexpr WidgetId kA = MakeWidgetId(1, 1);
constexpr WidgetId kB = MakeWidgetId(1, 2);
constexpr WidgetId kBack = MakeWidgetId(2);

HitMap TwoButtons() {
    HitMap h;
    h.Add(kBack, {0, 0, 200, 100});  // a panel behind
    h.Add(kA, {10, 10, 40, 20});
    h.Add(kB, {60, 10, 40, 20});
    return h;
}

int Count(const std::vector<PointerEvent>& ev, PointerEventKind k) {
    int n = 0;
    for (const auto& e : ev) n += e.kind == k ? 1 : 0;
    return n;
}
} // namespace

TEST_SUITE("ui/Controls") {

TEST_CASE("widget ids are distinct and never zero") {
    CHECK(MakeWidgetId(0) != kNoWidget);
    CHECK(MakeWidgetId(1, 1) != MakeWidgetId(1, 2));
    CHECK(MakeWidgetId(1, 1, 0) != MakeWidgetId(1, 0, 1));
    CHECK(MakeWidgetId(2, 1) != MakeWidgetId(1, 1));
}

TEST_CASE("hit testing finds the topmost region") {
    const HitMap h = TwoButtons();
    CHECK(h.At({20, 15}) == kA);
    CHECK(h.At({70, 15}) == kB);
    CHECK(h.At({150, 80}) == kBack);
    CHECK(h.At({300, 15}) == kNoWidget);
    CHECK(h.At({50, 15}) == kBack); // right edge is exclusive
    CHECK(h.RectOf(kB)->x == 60.0f);
    HitMap empty;
    empty.Add(kA, {0, 0, 0, 10}); // empty rects are ignored
    CHECK(empty.Size() == 0);
}

TEST_CASE("hover follows the mouse; press shows pressed only while over the widget") {
    const HitMap h = TwoButtons();
    Pointer ptr;
    std::vector<PointerEvent> ev;
    CHECK(ptr.Move({20, 15}, h, ev));
    CHECK(ptr.StateOf(kA) == ControlState::Hover);
    CHECK(ptr.StateOf(kB) == ControlState::Normal);
    CHECK_FALSE(ptr.Move({21, 15}, h, ev)); // same widget: no change
    ptr.Down({20, 15}, 0, h, ev);
    CHECK(ptr.StateOf(kA) == ControlState::Pressed);
    ptr.dragThreshold = 1000; // keep it a press, not a drag
    ptr.Move({70, 15}, h, ev);
    CHECK(ptr.StateOf(kA) == ControlState::Normal); // moved off while pressed
    CHECK(ptr.StateOf(kB) == ControlState::Normal); // others don't hover during a press
    ptr.Up({70, 15}, h, ev);
    CHECK(Count(ev, PointerEventKind::Click) == 0); // released elsewhere: no click
    CHECK(ptr.StateOf(kB) == ControlState::Hover);
}

TEST_CASE("press and release on the same widget clicks it") {
    const HitMap h = TwoButtons();
    Pointer ptr;
    std::vector<PointerEvent> ev;
    ptr.Down({20, 15}, 0, h, ev);
    ptr.Up({21, 16}, h, ev);
    REQUIRE(ev.size() == 1);
    CHECK(ev[0].kind == PointerEventKind::Click);
    CHECK(ev[0].id == kA);
}

TEST_CASE("two quick clicks make a double click; slow ones, other widgets or a third click don't") {
    const HitMap h = TwoButtons();
    Pointer ptr;
    std::vector<PointerEvent> ev;
    auto click = [&](Point p, std::uint64_t t) {
        ptr.Down(p, t, h, ev);
        ptr.Up(p, h, ev);
    };
    click({20, 15}, 1000);
    click({20, 15}, 1300);
    CHECK(Count(ev, PointerEventKind::Click) == 2);
    CHECK(Count(ev, PointerEventKind::DoubleClick) == 1);
    click({20, 15}, 1500); // third click starts a new pair
    CHECK(Count(ev, PointerEventKind::DoubleClick) == 1);
    ev.clear();
    click({20, 15}, 5000);
    click({20, 15}, 5000 + 401); // too slow
    CHECK(Count(ev, PointerEventKind::DoubleClick) == 0);
    ev.clear();
    click({20, 15}, 9000);
    click({70, 15}, 9100); // different widget
    CHECK(Count(ev, PointerEventKind::DoubleClick) == 0);
}

TEST_CASE("moving past the threshold while pressed drags with totals and steps") {
    const HitMap h = TwoButtons();
    Pointer ptr;
    ptr.dragThreshold = 3;
    std::vector<PointerEvent> ev;
    ptr.Down({20, 15}, 0, h, ev);
    ptr.Move({21, 16}, h, ev);
    CHECK(ev.empty()); // under the threshold
    ptr.Move({20, 5}, h, ev);
    REQUIRE(ev.size() == 2);
    CHECK(ev[0].kind == PointerEventKind::DragStart);
    CHECK(ev[1].kind == PointerEventKind::Drag);
    CHECK(ev[1].dy == -10.0f);
    ptr.Move({20, -40}, h, ev); // far outside: still dragging the same widget
    CHECK(ev.back().id == kA);
    CHECK(ev.back().dy == -55.0f);
    CHECK(ev.back().stepY == -45.0f);
    CHECK(ptr.StateOf(kA) == ControlState::Pressed);
    ptr.Up({20, -40}, h, ev);
    CHECK(ev.back().kind == PointerEventKind::DragEnd);
    CHECK(Count(ev, PointerEventKind::Click) == 0); // a drag is not a click
}

TEST_CASE("the wheel goes to the widget under the mouse") {
    const HitMap h = TwoButtons();
    Pointer ptr;
    std::vector<PointerEvent> ev;
    ptr.Wheel({70, 15}, 2.0f, h, ev);
    REQUIRE(ev.size() == 1);
    CHECK(ev[0].id == kB);
    CHECK(ev[0].wheel == 2.0f);
    ptr.Wheel({500, 500}, 1.0f, h, ev);
    CHECK(ev.size() == 1);
}

TEST_CASE("right click goes to the widget under the mouse, not during a left press") {
    const HitMap h = TwoButtons();
    Pointer ptr;
    std::vector<PointerEvent> ev;
    ptr.RightClick({70, 15}, h, ev);
    REQUIRE(ev.size() == 1);
    CHECK(ev[0].kind == PointerEventKind::RightClick);
    CHECK(ev[0].id == kB);
    ptr.Down({20, 15}, 0, h, ev);
    ptr.RightClick({70, 15}, h, ev);
    CHECK(ev.size() == 1);
}

TEST_CASE("knob drag: up raises, down lowers, clamped, fine mode is ten times slower") {
    CHECK(KnobDragValue(0.5f, -100.0f, 200.0f) == doctest::Approx(1.0f));
    CHECK(KnobDragValue(0.5f, 50.0f, 200.0f) == doctest::Approx(0.25f));
    CHECK(KnobDragValue(0.5f, 1000.0f, 200.0f) == 0.0f);
    CHECK(KnobDragValue(0.5f, -50.0f, 200.0f, true) == doctest::Approx(0.525f));
}

TEST_CASE("fader position and value are inverse") {
    const Rect track{0, 100, 20, 200};
    const float cap = 20.0f;
    CHECK(FaderValueAt(110.0f, track, cap) == doctest::Approx(1.0f)); // cap centre at the top
    CHECK(FaderValueAt(290.0f, track, cap) == doctest::Approx(0.0f)); // at the bottom
    CHECK(FaderValueAt(0.0f, track, cap) == 1.0f);                    // clamped
    for (float v : {0.0f, 0.3f, 0.75f, 1.0f}) {
        CHECK(FaderValueAt(FaderCapCentreY(v, track, cap), track, cap) == doctest::Approx(v));
    }
    CHECK(FaderCapHeight({0, 0, 20, 200}) == doctest::Approx(12.0f));
}

TEST_CASE("scrollbar geometry and dragging") {
    const Rect track{0, 0, 8, 100};
    auto g = ScrollThumb(track, 400, 100, 0, 16);
    CHECK(g.maxOffset == 300.0f);
    CHECK(g.thumb.h == doctest::Approx(25.0f));
    CHECK(g.thumb.y == 0.0f);
    g = ScrollThumb(track, 400, 100, 300, 16);
    CHECK(g.thumb.Bottom() == doctest::Approx(100.0f));
    CHECK(ScrollThumb(track, 50, 100, 0, 16).thumb.Empty()); // everything fits
    CHECK(ScrollOffsetFromDrag(0, 75, track, 400, 100, 16) == doctest::Approx(300.0f)); // thumb travel 75 px
    CHECK(ScrollOffsetFromDrag(0, 500, track, 400, 100, 16) == 300.0f);
    CHECK(ClampScroll(-5, 400, 100) == 0.0f);
    CHECK(ClampScroll(999, 400, 100) == 300.0f);
}

TEST_CASE("meter position: -60 dB at the bottom, 0 dB at the zero mark, +6 dB at the top") {
    CHECK(MeterPosition(0.0f) == 0.0f);
    CHECK(MeterPosition(0.001f) == doctest::Approx(0.0f));
    CHECK(MeterPosition(1.0f) == doctest::Approx(kMeterZeroAt));
    CHECK(MeterPosition(1.995f) == doctest::Approx(1.0f).epsilon(0.01));
    CHECK(MeterPosition(10.0f) == 1.0f);
    CHECK(MeterPosition(0.5f) < MeterPosition(0.7f));
}

TEST_CASE("fader law: ends, 0 dB level with the meter's 0 dB, and a round trip") {
    CHECK(GainDbToFader(-60.0f) == 0.0f);
    CHECK(GainDbToFader(6.0f) == doctest::Approx(1.0f));
    CHECK(GainDbToFader(0.0f) == doctest::Approx(MeterPosition(1.0f)));
    CHECK(GainDbToFader(-200.0f) == 0.0f);
    for (float db : {-60.0f, -24.0f, -6.0f, 0.0f, 3.0f, 6.0f}) CHECK(FaderToGainDb(GainDbToFader(db)) == doctest::Approx(db));
}

TEST_CASE("peak hold holds, then falls") {
    PeakHold ph;
    ph.Update(0.8f, 0.016f);
    CHECK(ph.Value() == 0.8f);
    for (int i = 0; i < 80; ++i) ph.Update(0.1f, 0.016f); // 1.28 s: still holding
    CHECK(ph.Value() == 0.8f);
    for (int i = 0; i < 40; ++i) ph.Update(0.1f, 0.016f);
    CHECK(ph.Value() < 0.8f);
    CHECK(ph.Value() >= 0.1f); // never below the current level
    ph.Update(0.9f, 0.016f);
    CHECK(ph.Value() == 0.9f);
}

} // TEST_SUITE
