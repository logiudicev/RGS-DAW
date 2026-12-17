#pragma once
// Shape drawing on top of DisplayList: rounded rectangles, gradients, soft
// shadows and a few transport icons. Shapes are antialiased coverage sprites
// rasterised into the glyph atlas at their exact pixel size (the atlas is
// sampled nearest, so one sprite texel lands on one screen pixel). Sprites are
// cached by size and re-made if the atlas is reset.
//
// All rectangles are snapped to whole pixels; radii are whole pixels.

#include "rgsdaw/ui/DisplayList.h"
#include "rgsdaw/ui/Geometry.h"
#include "rgsdaw/ui/Text.h"

#include <cstdint>
#include <map>

namespace rgsdaw::ui {

enum class Icon : std::uint8_t { Play, Stop, Record, Dot };

class ShapeSprites {
public:
    explicit ShapeSprites(GlyphAtlas& atlas) : atlas_(atlas) {}

    // Quarter disc of radius r px; the disc's centre is the sprite's
    // bottom-right corner (so it is the top-left corner of a rounded rect).
    DisplayList::UvRect Corner(int r);
    // A filled ring quarter: outer radius r, `thickness` px wide.
    DisplayList::UvRect RingCorner(int r, int thickness);
    // A square icon `size` px wide.
    DisplayList::UvRect IconSprite(Icon icon, int size);
    // Coverage of an icon at a pixel centre, for tests. 0..255.
    static std::uint8_t IconCoverage(Icon icon, int size, int px, int py);
    static std::uint8_t CornerCoverage(int r, int thickness, int px, int py);

private:
    DisplayList::UvRect Make(std::uint64_t key, int size, std::uint8_t (*cov)(int, int, int, int), int a, int b);
    void CheckGeneration();

    GlyphAtlas& atlas_;
    std::uint32_t generation_ = 0xffffffffu;
    std::map<std::uint64_t, DisplayList::UvRect> cache_;
};

class Painter {
public:
    Painter(DisplayList& list, ShapeSprites& sprites, Point whiteUv) : list_(list), sprites_(sprites), white_(whiteUv) {}

    void Fill(const Rect& r, Color c);
    void FillRound(const Rect& r, float radius, Color c);
    // Rounded outline, `thickness` px wide, inside r.
    void StrokeRound(const Rect& r, float radius, float thickness, Color c);
    // Vertical gradient, top to bottom (square corners).
    void FillGradientV(const Rect& r, Color top, Color bottom);
    // Horizontal gradient, left to right (square corners).
    void FillGradientH(const Rect& r, Color left, Color right);
    // A soft shadow around a rounded rect: `spread` px of fading layers.
    void Shadow(const Rect& r, float radius, float spread, Color c);
    void DrawIcon(Icon icon, const Rect& square, Color c);

    static Rect Snap(const Rect& r);

private:
    DisplayList& list_;
    ShapeSprites& sprites_;
    Point white_;
};

} // namespace rgsdaw::ui
