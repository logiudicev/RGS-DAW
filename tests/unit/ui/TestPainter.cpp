// Painter: what each shape puts in the display list. Pixel results through
// the real shaders are checked in tests/gpu/RenderOffscreen.cpp.

#include "rgsdaw/ui/Painter.h"

#include <doctest/doctest.h>

#include <cmath>

using namespace rgsdaw::ui;

namespace {

Rect Bounds(const DisplayList& list) {
    float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
    for (const Vertex& v : list.Vertices()) {
        x0 = std::min(x0, v.x);
        y0 = std::min(y0, v.y);
        x1 = std::max(x1, v.x);
        y1 = std::max(y1, v.y);
    }
    return {x0, y0, x1 - x0, y1 - y0};
}

struct Fixture {
    GlyphAtlas atlas{256};
    ShapeSprites sprites{atlas};
    DisplayList list;
    Painter p{list, sprites, atlas.WhiteUv()};
};

ShapeKind KindOf(const Vertex& v) { return static_cast<ShapeKind>(static_cast<int>(v.kind)); }

} // namespace

TEST_SUITE("ui/Painter") {

TEST_CASE("Snap rounds edges to whole pixels") {
    const Rect s = Painter::Snap({10.4f, 20.6f, 30.2f, 9.7f});
    CHECK(s.x == 10.0f);
    CHECK(s.y == 21.0f);
    CHECK(s.Right() == 41.0f);
    CHECK(s.Bottom() == 30.0f);
}

TEST_CASE("plain fills use the atlas path") {
    Fixture f;
    f.p.Fill({1, 2, 3, 4}, {255, 0, 0, 255});
    REQUIRE(f.list.Vertices().size() == 4);
    CHECK(KindOf(f.list.Vertices()[0]) == ShapeKind::Atlas);
}

TEST_CASE("a rounded rect is one quad over its snapped box, local coordinates from the centre") {
    Fixture f;
    f.p.FillRound({10.3f, 20.0f, 100.0f, 40.0f}, 6.0f, {255, 0, 0, 255});
    REQUIRE(f.list.Vertices().size() == 4);
    CHECK(Bounds(f.list) == Rect{10, 20, 100, 40});
    const Vertex& tl = f.list.Vertices()[0];
    CHECK(KindOf(tl) == ShapeKind::RoundRect);
    CHECK(tl.lx == -50.0f);
    CHECK(tl.ly == -20.0f);
    CHECK(tl.p0 == 50.0f); // half width
    CHECK(tl.p1 == 20.0f); // half height
    CHECK(tl.p2 == 6.0f);  // radius
    CHECK(tl.p3 == 0.0f);  // filled
}

TEST_CASE("the radius is clamped to half the short side") {
    Fixture f;
    f.p.FillRound({0, 0, 40, 10}, 50.0f, {255, 255, 255, 255});
    CHECK(f.list.Vertices()[0].p2 == 5.0f);
}

TEST_CASE("an outline carries its width") {
    Fixture f;
    f.p.StrokeRound({0, 0, 50, 30}, 4.0f, 2.0f, {255, 255, 255, 255});
    CHECK(f.list.Vertices()[0].p3 == 2.0f);
}

TEST_CASE("a rounded gradient puts the colours top and bottom") {
    Fixture f;
    f.p.FillRoundGradientV({0, 0, 10, 20}, 3.0f, {255, 0, 0, 255}, {0, 0, 255, 255});
    const auto& v = f.list.Vertices();
    CHECK(v[0].r == 255);
    CHECK(v[1].r == 255);
    CHECK(v[2].b == 255);
    CHECK(v[3].b == 255);
}

TEST_CASE("square gradients") {
    Fixture f;
    f.p.FillGradientV({0, 0, 10, 10}, {255, 0, 0, 255}, {0, 0, 255, 255});
    CHECK(f.list.Vertices()[0].r == 255);
    CHECK(f.list.Vertices()[3].b == 255);
    f.list.Clear();
    f.p.FillGradientH({0, 0, 10, 10}, {255, 0, 0, 255}, {0, 0, 255, 255});
    CHECK(f.list.Vertices()[0].r == 255);
    CHECK(f.list.Vertices()[1].b == 255);
}

TEST_CASE("circles and arcs cover the radius plus one pixel for the edge") {
    Fixture f;
    f.p.Circle({50, 50}, 10.0f, {255, 255, 255, 255});
    CHECK(Bounds(f.list) == Rect{39, 39, 22, 22});
    CHECK(KindOf(f.list.Vertices()[0]) == ShapeKind::Arc);
    CHECK(f.list.Vertices()[0].p1 == 10.0f); // a disc: thickness == radius
    f.list.Clear();
    f.p.Arc({50, 50}, 10.0f, 3.0f, 1.0f, 100.0f, {255, 255, 255, 255});
    CHECK(f.list.Vertices()[0].p1 == 3.0f);
    CHECK(f.list.Vertices()[0].p2 == 1.0f);
    CHECK(f.list.Vertices()[0].p3 == doctest::Approx(6.2831853)); // sweep clamped to a full turn
}

TEST_CASE("empty shapes add nothing") {
    Fixture f;
    f.p.Circle({0, 0}, 0.0f, {255, 255, 255, 255});
    f.p.Arc({0, 0}, 5.0f, 2.0f, 0.0f, 0.0f, {255, 255, 255, 255});
    f.p.FillRound({0, 0, 0, 10}, 2.0f, {255, 255, 255, 255});
    CHECK(f.list.Empty());
}

TEST_CASE("a line's quad covers both ends and its width; local coordinates start at the first point") {
    Fixture f;
    f.p.Line({10, 10}, {30, 20}, 2.0f, {255, 255, 255, 255});
    CHECK(Bounds(f.list) == Rect{8, 8, 24, 14});
    const Vertex& v = f.list.Vertices()[0];
    CHECK(KindOf(v) == ShapeKind::Line);
    CHECK(v.lx == -2.0f);
    CHECK(v.p0 == 20.0f);
    CHECK(v.p1 == 10.0f);
    CHECK(v.p2 == 1.0f); // half width
}

TEST_CASE("a shadow extends past the box by the blur and can be offset") {
    Fixture f;
    f.p.Shadow({20, 20, 60, 30}, 6.0f, 8.0f, {0, 0, 0, 160}, 4.0f);
    const Rect b = Bounds(f.list);
    CHECK(b.x == 11.0f);
    CHECK(b.y == 15.0f); // 20 + 4 offset - 8 blur - 1
    CHECK(KindOf(f.list.Vertices()[0]) == ShapeKind::Shadow);
}

TEST_CASE("icon coverage") {
    const int s = 20;
    CHECK(ShapeSprites::IconCoverage(Icon::Play, s, 10, 10) == 255);
    CHECK(ShapeSprites::IconCoverage(Icon::Play, s, 19, 0) == 0);
    CHECK(ShapeSprites::IconCoverage(Icon::Stop, s, 10, 10) == 255);
    CHECK(ShapeSprites::IconCoverage(Icon::Stop, s, 1, 1) == 0);
    CHECK(ShapeSprites::IconCoverage(Icon::Record, s, 1, 10) == 0);
}

TEST_CASE("icon sprites are made once and again after an atlas reset") {
    Fixture f;
    const auto a = f.sprites.IconSprite(Icon::Play, 16);
    const auto b = f.sprites.IconSprite(Icon::Play, 16);
    CHECK(a.u0 == b.u0);
    f.atlas.Reset();
    f.sprites.IconSprite(Icon::Play, 16);
    CHECK(f.atlas.Dirty());
}

} // TEST_SUITE
