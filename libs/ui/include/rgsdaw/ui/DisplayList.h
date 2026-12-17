#pragma once
// A frame's worth of textured, coloured quads in physical pixels.
// Rectangles sample a white texel of the glyph atlas; glyphs sample their
// coverage. One vertex format and one pipeline draw everything.

#include "rgsdaw/ui/Geometry.h"

#include <cstdint>
#include <vector>

namespace rgsdaw::ui {

// Shape kinds evaluated in the fragment shader (see shaders/quad.frag).
enum class ShapeKind : std::uint8_t { Atlas = 0, RoundRect = 1, Arc = 2, Line = 3, Shadow = 4, Image = 5 };

struct Vertex {
    float x, y;        // pixels, top-left origin
    float u, v;        // atlas coordinates, 0..1 (ShapeKind::Atlas)
    std::uint8_t r, g, b, a;
    float lx, ly;      // pixel position relative to the shape's origin
    float p0, p1, p2, p3; // shape parameters
    float kind;        // ShapeKind as a float
};
static_assert(sizeof(Vertex) == 48);

struct ShapeParams {
    float p0 = 0, p1 = 0, p2 = 0, p3 = 0;
};

class DisplayList {
public:
    void Clear() noexcept {
        vertices_.clear();
        indices_.clear();
        clips_.clear();
    }

    // Everything added after SetClip is drawn only inside `r` (until the next
    // SetClip or ClearClip). Used for scrolling lists and panels.
    struct ClipRange {
        std::uint32_t firstIndex;
        bool clipped;
        Rect rect;
    };
    void SetClip(const Rect& r) { clips_.push_back({static_cast<std::uint32_t>(indices_.size()), true, r}); }
    void ClearClip() { clips_.push_back({static_cast<std::uint32_t>(indices_.size()), false, {}}); }
    const std::vector<ClipRange>& Clips() const noexcept { return clips_; }

    // Solid rectangle. whiteUv is the centre of the atlas's white texel.
    void AddRect(const Rect& r, Color c, Point whiteUv) {
        AddQuad(r, {whiteUv.x, whiteUv.y, whiteUv.x, whiteUv.y}, c);
    }

    // Rectangle outline drawn inside r, `thickness` pixels wide.
    void AddFrame(const Rect& r, float thickness, Color c, Point whiteUv) {
        AddRect({r.x, r.y, r.w, thickness}, c, whiteUv);
        AddRect({r.x, r.Bottom() - thickness, r.w, thickness}, c, whiteUv);
        AddRect({r.x, r.y + thickness, thickness, r.h - 2 * thickness}, c, whiteUv);
        AddRect({r.Right() - thickness, r.y + thickness, thickness, r.h - 2 * thickness}, c, whiteUv);
    }

    // uv = {u0, v0, u1, v1}
    struct UvRect {
        float u0, v0, u1, v1;
    };

    void AddQuad(const Rect& r, UvRect uv, Color c) {
        const auto base = static_cast<std::uint32_t>(vertices_.size());
        vertices_.push_back({r.x, r.y, uv.u0, uv.v0, c.r, c.g, c.b, c.a, 0, 0, 0, 0, 0, 0, 0});
        vertices_.push_back({r.Right(), r.y, uv.u1, uv.v0, c.r, c.g, c.b, c.a, 0, 0, 0, 0, 0, 0, 0});
        vertices_.push_back({r.Right(), r.Bottom(), uv.u1, uv.v1, c.r, c.g, c.b, c.a, 0, 0, 0, 0, 0, 0, 0});
        vertices_.push_back({r.x, r.Bottom(), uv.u0, uv.v1, c.r, c.g, c.b, c.a, 0, 0, 0, 0, 0, 0, 0});
        indices_.insert(indices_.end(), {base, base + 1, base + 2, base, base + 2, base + 3});
    }

    // Quad with one colour per corner: top-left, top-right, bottom-right, bottom-left.
    void AddQuadColors(const Rect& r, UvRect uv, Color tl, Color tr, Color br, Color bl) {
        const auto base = static_cast<std::uint32_t>(vertices_.size());
        vertices_.push_back({r.x, r.y, uv.u0, uv.v0, tl.r, tl.g, tl.b, tl.a, 0, 0, 0, 0, 0, 0, 0});
        vertices_.push_back({r.Right(), r.y, uv.u1, uv.v0, tr.r, tr.g, tr.b, tr.a, 0, 0, 0, 0, 0, 0, 0});
        vertices_.push_back({r.Right(), r.Bottom(), uv.u1, uv.v1, br.r, br.g, br.b, br.a, 0, 0, 0, 0, 0, 0, 0});
        vertices_.push_back({r.x, r.Bottom(), uv.u0, uv.v1, bl.r, bl.g, bl.b, bl.a, 0, 0, 0, 0, 0, 0, 0});
        indices_.insert(indices_.end(), {base, base + 1, base + 2, base, base + 2, base + 3});
    }

    // A quad covering `r` whose pixels the shader evaluates as `kind`, with
    // local coordinates measured from `origin`. Corner colours: top-left,
    // top-right, bottom-right, bottom-left (equal for a flat colour).
    void AddShape(const Rect& r, Point origin, ShapeKind kind, ShapeParams p, Color tl, Color tr, Color br, Color bl) {
        const auto base = static_cast<std::uint32_t>(vertices_.size());
        const float k = static_cast<float>(kind);
        auto v = [&](float x, float y, Color c) {
            vertices_.push_back({x, y, 0, 0, c.r, c.g, c.b, c.a, x - origin.x, y - origin.y, p.p0, p.p1, p.p2, p.p3, k});
        };
        v(r.x, r.y, tl);
        v(r.Right(), r.y, tr);
        v(r.Right(), r.Bottom(), br);
        v(r.x, r.Bottom(), bl);
        indices_.insert(indices_.end(), {base, base + 1, base + 2, base, base + 2, base + 3});
    }

    // An image layer (Renderer::SetImageLayer) drawn into `r` with rounded
    // corners; uv0/uv1 are the image coordinates at the top-left and
    // bottom-right corners (outside 0..1 the image repeats).
    void AddImage(const Rect& r, float radius, int layer, Point uv0, Point uv1, Color tint) {
        const auto base = static_cast<std::uint32_t>(vertices_.size());
        const float k = static_cast<float>(ShapeKind::Image);
        const Point c{r.x + r.w * 0.5f, r.y + r.h * 0.5f};
        const float hw = r.w * 0.5f, hh = r.h * 0.5f, l = static_cast<float>(layer);
        auto v = [&](float x, float y, float u, float w) {
            vertices_.push_back({x, y, u, w, tint.r, tint.g, tint.b, tint.a, x - c.x, y - c.y, hw, hh, radius, l, k});
        };
        v(r.x, r.y, uv0.x, uv0.y);
        v(r.Right(), r.y, uv1.x, uv0.y);
        v(r.Right(), r.Bottom(), uv1.x, uv1.y);
        v(r.x, r.Bottom(), uv0.x, uv1.y);
        indices_.insert(indices_.end(), {base, base + 1, base + 2, base, base + 2, base + 3});
    }

    const std::vector<Vertex>& Vertices() const noexcept { return vertices_; }
    const std::vector<std::uint32_t>& Indices() const noexcept { return indices_; }
    bool Empty() const noexcept { return indices_.empty(); }

private:
    std::vector<Vertex> vertices_;
    std::vector<std::uint32_t> indices_;
    std::vector<ClipRange> clips_;
};

} // namespace rgsdaw::ui
