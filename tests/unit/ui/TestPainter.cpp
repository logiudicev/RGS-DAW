// Painter: rounded rects, rings, gradients, icons as atlas sprites.

#include "rgsdaw/ui/Painter.h"

#include <doctest/doctest.h>

#include <cmath>
#include <set>

using namespace rgsdaw::ui;

namespace {

// Every vertex lands on a whole pixel.
bool AllWhole(const DisplayList& list) {
    for (const Vertex& v : list.Vertices()) {
        if (v.x != std::round(v.x) || v.y != std::round(v.y)) return false;
    }
    return true;
}

// Bounding box of all vertices.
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

// Coverage the atlas holds at the texel a vertex UV points to.
std::uint8_t AtlasAt(const GlyphAtlas& atlas, float u, float v) {
    const int x = std::clamp(static_cast<int>(u * static_cast<float>(atlas.Size())), 0, atlas.Size() - 1);
    const int y = std::clamp(static_cast<int>(v * static_cast<float>(atlas.Size())), 0, atlas.Size() - 1);
    return atlas.Pixels()[static_cast<std::size_t>(y * atlas.Size() + x)];
}

} // namespace

TEST_SUITE("ui/Painter") {

TEST_CASE("corner coverage: outside the disc is empty, inside is full, the edge is in between") {
    const int r = 8;
    CHECK(ShapeSprites::CornerCoverage(r, 0, 0, 0) == 0);           // far corner, outside
    CHECK(ShapeSprites::CornerCoverage(r, 0, r - 1, r - 1) == 255); // next to the centre
    CHECK(ShapeSprites::CornerCoverage(r, 0, 1, 3) > 0);            // on the rim: partial
    CHECK(ShapeSprites::CornerCoverage(r, 0, 1, 3) < 255);
    // A ring 2 px wide is empty near the centre.
    CHECK(ShapeSprites::CornerCoverage(r, 2, r - 1, r - 1) == 0);
    CHECK(ShapeSprites::CornerCoverage(r, 2, 0, r - 1) == 255); // inside the 2 px band
}

TEST_CASE("icon coverage") {
    const int s = 20;
    CHECK(ShapeSprites::IconCoverage(Icon::Play, s, 10, 10) == 255); // middle of the triangle
    CHECK(ShapeSprites::IconCoverage(Icon::Play, s, 19, 0) == 0);    // top right: outside
    CHECK(ShapeSprites::IconCoverage(Icon::Play, s, 2, 10) == 0);    // left of the triangle
    CHECK(ShapeSprites::IconCoverage(Icon::Stop, s, 10, 10) == 255);
    CHECK(ShapeSprites::IconCoverage(Icon::Stop, s, 1, 1) == 0);
    CHECK(ShapeSprites::IconCoverage(Icon::Record, s, 10, 10) == 255);
    CHECK(ShapeSprites::IconCoverage(Icon::Record, s, 1, 10) == 0);
    CHECK(ShapeSprites::IconCoverage(Icon::Dot, s, 1, 10) > 0);      // the dot fills the square
}

TEST_CASE("Snap rounds edges to whole pixels") {
    const Rect s = Painter::Snap({10.4f, 20.6f, 30.2f, 9.7f});
    CHECK(s.x == 10.0f);
    CHECK(s.y == 21.0f);
    CHECK(s.Right() == 41.0f);  // 40.6 -> 41
    CHECK(s.Bottom() == 30.0f); // 30.3 -> 30
}

TEST_CASE("a rounded rect covers exactly its box, on whole pixels, with rounded corners in the atlas") {
    GlyphAtlas atlas(256);
    ShapeSprites sprites(atlas);
    DisplayList list;
    Painter p(list, sprites, atlas.WhiteUv());
    p.FillRound({10.3f, 20.0f, 100.0f, 40.0f}, 8.0f, {255, 0, 0, 255});
    CHECK(AllWhole(list));
    CHECK(Bounds(list) == Rect{10, 20, 100, 40});
    CHECK(list.Indices().size() == 7 * 6); // 4 corners + top, bottom, middle bands
    // The top-left corner quad's top-left texel is outside the disc.
    const Vertex& tl = list.Vertices()[0];
    CHECK(tl.x == 10.0f);
    CHECK(AtlasAt(atlas, tl.u, tl.v) == 0);
}

TEST_CASE("radius is clamped to half the short side; zero radius is a plain rect") {
    GlyphAtlas atlas(256);
    ShapeSprites sprites(atlas);
    DisplayList list;
    Painter p(list, sprites, atlas.WhiteUv());
    p.FillRound({0, 0, 40, 10}, 50.0f, {255, 255, 255, 255}); // pill: radius 5
    CHECK(Bounds(list) == Rect{0, 0, 40, 10});
    CHECK(list.Vertices()[0].x == 0.0f);
    CHECK(list.Vertices()[1].x == 5.0f); // corner quad is 5 px wide
    list.Clear();
    p.FillRound({0, 0, 40, 10}, 0.0f, {255, 255, 255, 255});
    CHECK(list.Indices().size() == 6);
}

TEST_CASE("the same sprite is made once and re-made after the atlas resets") {
    GlyphAtlas atlas(256);
    ShapeSprites sprites(atlas);
    const auto a = sprites.Corner(6);
    const auto b = sprites.Corner(6);
    CHECK(a.u0 == b.u0);
    CHECK(a.v0 == b.v0);
    const auto c = sprites.Corner(7);
    CHECK((c.u0 != a.u0 || c.v0 != a.v0));
    atlas.Reset();
    const auto d = sprites.Corner(6); // re-rasterised into the fresh atlas
    CHECK(atlas.Dirty());
    CHECK(AtlasAt(atlas, d.u1 - 0.5f / 256.0f, d.v1 - 0.5f / 256.0f) == 255);
}

TEST_CASE("a rounded outline leaves the middle empty") {
    GlyphAtlas atlas(256);
    ShapeSprites sprites(atlas);
    DisplayList list;
    Painter p(list, sprites, atlas.WhiteUv());
    p.StrokeRound({0, 0, 50, 30}, 6.0f, 1.0f, {255, 255, 255, 255});
    CHECK(Bounds(list) == Rect{0, 0, 50, 30});
    CHECK(list.Indices().size() == 8 * 6); // 4 ring corners + 4 edges
    for (const Vertex& v : list.Vertices()) {
        // No vertex sits strictly inside the 1 px border and away from corners.
        const bool inside = v.x > 1 && v.x < 49 && v.y > 1 && v.y < 29 && v.x != 6 && v.x != 44 && v.y != 6 && v.y != 24;
        CHECK_FALSE(inside);
    }
}

TEST_CASE("gradients put the colours on the right corners") {
    GlyphAtlas atlas(64);
    ShapeSprites sprites(atlas);
    DisplayList list;
    Painter p(list, sprites, atlas.WhiteUv());
    p.FillGradientV({0, 0, 10, 10}, {255, 0, 0, 255}, {0, 0, 255, 255});
    REQUIRE(list.Vertices().size() == 4);
    CHECK(list.Vertices()[0].r == 255);
    CHECK(list.Vertices()[1].r == 255);
    CHECK(list.Vertices()[2].b == 255);
    CHECK(list.Vertices()[3].b == 255);
    list.Clear();
    p.FillGradientH({0, 0, 10, 10}, {255, 0, 0, 255}, {0, 0, 255, 255});
    CHECK(list.Vertices()[0].r == 255);
    CHECK(list.Vertices()[1].b == 255);
    CHECK(list.Vertices()[2].b == 255);
    CHECK(list.Vertices()[3].r == 255);
}

TEST_CASE("a shadow sits outside the box and is faint") {
    GlyphAtlas atlas(256);
    ShapeSprites sprites(atlas);
    DisplayList list;
    Painter p(list, sprites, atlas.WhiteUv());
    p.Shadow({20, 20, 60, 30}, 6.0f, 6.0f, {0, 0, 0, 160});
    const Rect b = Bounds(list);
    CHECK(b.x < 20.0f);
    CHECK(b.Right() > 80.0f);
    for (const Vertex& v : list.Vertices()) CHECK(v.a < 160);
}

} // TEST_SUITE
