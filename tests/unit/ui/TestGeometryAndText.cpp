#include "rgsdaw/ui/DisplayList.h"
#include "rgsdaw/ui/Geometry.h"
#include "rgsdaw/ui/Text.h"

#include <doctest/doctest.h>

#include <string>

using namespace rgsdaw::ui;

#ifndef RGSDAW_TEST_FONT
#    error "RGSDAW_TEST_FONT must point at assets/fonts/Inter-Regular.ttf"
#endif

TEST_SUITE("ui/Geometry") {

TEST_CASE("intersect and union") {
    const Rect a{0, 0, 10, 10};
    const Rect b{5, 5, 10, 10};
    CHECK(Intersect(a, b) == Rect{5, 5, 5, 5});
    CHECK(Union(a, b) == Rect{0, 0, 15, 15});
    CHECK(Intersect(a, Rect{20, 20, 5, 5}).Empty());
    CHECK(Union(Rect{}, b) == b);
}

TEST_CASE("damage tracker starts empty and grows to cover every added area") {
    DamageTracker damage;
    CHECK(damage.Empty());
    damage.Add({10, 10, 5, 5});
    damage.Add({30, 0, 5, 5});
    CHECK(damage.Bounds() == Rect{10, 0, 25, 15});
    damage.Clear();
    CHECK(damage.Empty());
}

TEST_CASE("separate damage stays separate; overlapping and touching damage merges") {
    DamageTracker damage;
    damage.Add({0, 0, 10, 10});     // top-left (a clock)
    damage.Add({0, 500, 10, 10});   // bottom (a meter)
    REQUIRE(damage.Rects().size() == 2);
    damage.Add({5, 5, 10, 10});     // overlaps the first
    REQUIRE(damage.Rects().size() == 2);
    CHECK(damage.Rects().back() == Rect{0, 0, 15, 15});
    damage.Add({15, 0, 5, 5});      // touches the merged one
    CHECK(damage.Rects().size() == 2);
    damage.Add({0, 0, 0, 10});      // empty: ignored
    CHECK(damage.Rects().size() == 2);
    // A rect that bridges two others merges all three.
    damage.Add({0, 10, 10, 495});
    CHECK(damage.Rects().size() == 1);
    CHECK(damage.Bounds() == Rect{0, 0, 20, 510});
}

TEST_CASE("too many separate areas collapse into one bounding box") {
    DamageTracker damage;
    for (int i = 0; i <= static_cast<int>(DamageTracker::kMaxRects); ++i) {
        damage.Add({static_cast<float>(i) * 100.0f, 0, 10, 10});
    }
    REQUIRE(damage.Rects().size() == 1);
    CHECK(damage.Rects()[0] == Rect{0, 0, static_cast<float>(DamageTracker::kMaxRects) * 100.0f + 10.0f, 10});
}

TEST_CASE("display list builds two triangles per quad") {
    DisplayList list;
    list.AddRect({0, 0, 10, 10}, {255, 0, 0, 255}, {0.5f, 0.5f});
    CHECK(list.Vertices().size() == 4);
    CHECK(list.Indices().size() == 6);
    list.AddFrame({0, 0, 10, 10}, 1, {0, 0, 0, 255}, {0.5f, 0.5f});
    CHECK(list.Indices().size() == 6 * 5);
}

} // TEST_SUITE

TEST_SUITE("ui/Text") {

TEST_CASE("atlas reserves a white texel and packs glyphs without overlap") {
    GlyphAtlas atlas(64);
    CHECK(atlas.Pixels()[0] == 255);
    const auto a = atlas.Allocate(20, 10);
    const auto b = atlas.Allocate(20, 10);
    REQUIRE(a);
    REQUIRE(b);
    CHECK(b->x >= a->x + 20);
    // Fill until full, then a reset makes room again.
    while (atlas.Allocate(20, 10)) {
    }
    const auto generation = atlas.Generation();
    atlas.Reset();
    CHECK(atlas.Generation() == generation + 1);
    CHECK(atlas.Allocate(20, 10).has_value());
}

TEST_CASE("fonts load, measure and draw at physical pixel sizes") {
    TextSystem text;
    std::string error;
    auto font = text.LoadFont(RGSDAW_TEST_FONT, error);
    REQUIRE_MESSAGE(font != nullptr, error);

    font->SetPixelSize(14);
    const float small = font->Measure("RGS-DAW");
    font->SetPixelSize(28); // a 200% screen
    const float large = font->Measure("RGS-DAW");
    CHECK(small > 20.0f);
    CHECK(static_cast<double>(large) == doctest::Approx(static_cast<double>(small) * 2).epsilon(0.1));
    CHECK(font->LineHeight() > 28.0f);

    DisplayList list;
    const float drawn = font->Draw(list, {0, 0}, "Hi", {255, 255, 255, 255});
    CHECK(static_cast<double>(drawn) == doctest::Approx(static_cast<double>(font->Measure("Hi"))));
    CHECK(list.Indices().size() == 12); // two glyph quads
    CHECK(text.Atlas().Dirty());
}

TEST_CASE("a missing font file reports an error") {
    TextSystem text;
    std::string error;
    CHECK(text.LoadFont("/no/such/font.ttf", error) == nullptr);
    CHECK_FALSE(error.empty());
}

} // TEST_SUITE
