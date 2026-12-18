#pragma once
// Shape drawing on top of DisplayList. Rounded rects, circles, arcs, lines
// and shadows are signed-distance shapes evaluated per pixel in the quad
// shader, so their edges are smooth at any size and scale. Gradients use
// per-corner colours. Transport icons are small cached atlas sprites.
//
// Coordinates are physical pixels. Plain and rounded rects snap to whole
// pixels so their straight edges stay crisp.

#include "rgsdaw/ui/DisplayList.h"
#include "rgsdaw/ui/Geometry.h"
#include "rgsdaw/ui/Text.h"

#include <cstdint>
#include <map>

namespace rgsdaw::ui {

enum class Icon : std::uint8_t { Play, Stop, Record, Dot, Metronome };

// Icon sprites (transport symbols), antialiased and cached by pixel size in
// the glyph atlas; re-made if the atlas is reset.
class ShapeSprites {
public:
    explicit ShapeSprites(GlyphAtlas& atlas) : atlas_(atlas) {}
    DisplayList::UvRect IconSprite(Icon icon, int size);
    // Coverage of an icon at a pixel, 0..255 (for tests).
    static std::uint8_t IconCoverage(Icon icon, int size, int px, int py);

private:
    GlyphAtlas& atlas_;
    std::uint32_t generation_ = 0xffffffffu;
    std::map<std::uint64_t, DisplayList::UvRect> cache_;
};

class Painter {
public:
    Painter(DisplayList& list, ShapeSprites& sprites, Point whiteUv) : list_(list), sprites_(sprites), white_(whiteUv) {}

    void Fill(const Rect& r, Color c);
    void FillRound(const Rect& r, float radius, Color c);
    // Rounded rect with a vertical gradient, top to bottom.
    void FillRoundGradientV(const Rect& r, float radius, Color top, Color bottom);
    // Rounded outline, `thickness` px wide, inside r.
    void StrokeRound(const Rect& r, float radius, float thickness, Color c);
    // Vertical gradient, top to bottom (square corners).
    void FillGradientV(const Rect& r, Color top, Color bottom);
    // Horizontal gradient, left to right (square corners).
    void FillGradientH(const Rect& r, Color left, Color right);
    void Circle(Point centre, float radius, Color c);
    // A ring `thickness` px wide inside `radius`. Angles in radians, clockwise
    // from 3 o'clock on screen; sweep >= 2*pi draws the whole ring.
    void Arc(Point centre, float radius, float thickness, float startRadians, float sweepRadians, Color c);
    // A line with round ends, `width` px wide.
    void Line(Point a, Point b, float width, Color c);
    // A soft shadow under a rounded rect: blurred over `blur` px, moved down by `offsetY`.
    void Shadow(const Rect& r, float radius, float blur, Color c, float offsetY = 0.0f);
    void DrawIcon(Icon icon, const Rect& square, Color c);
    // Draws image layer `layer` over `r` (see DisplayList::AddImage).
    void Image(const Rect& r, float radius, int layer, Point uv0, Point uv1, Color tint);

    static Rect Snap(const Rect& r);
    DisplayList& List() noexcept { return list_; }

private:
    DisplayList& list_;
    ShapeSprites& sprites_;
    Point white_;
};

} // namespace rgsdaw::ui
