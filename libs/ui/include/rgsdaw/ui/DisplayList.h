#pragma once
// A frame's worth of textured, coloured quads in physical pixels.
// Rectangles sample a white texel of the glyph atlas; glyphs sample their
// coverage. One vertex format and one pipeline draw everything.

#include "rgsdaw/ui/Geometry.h"

#include <cstdint>
#include <vector>

namespace rgsdaw::ui {

struct Vertex {
    float x, y;        // pixels, top-left origin
    float u, v;        // atlas coordinates, 0..1
    std::uint8_t r, g, b, a;
};
static_assert(sizeof(Vertex) == 20);

class DisplayList {
public:
    void Clear() noexcept {
        vertices_.clear();
        indices_.clear();
    }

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
        vertices_.push_back({r.x, r.y, uv.u0, uv.v0, c.r, c.g, c.b, c.a});
        vertices_.push_back({r.Right(), r.y, uv.u1, uv.v0, c.r, c.g, c.b, c.a});
        vertices_.push_back({r.Right(), r.Bottom(), uv.u1, uv.v1, c.r, c.g, c.b, c.a});
        vertices_.push_back({r.x, r.Bottom(), uv.u0, uv.v1, c.r, c.g, c.b, c.a});
        indices_.insert(indices_.end(), {base, base + 1, base + 2, base, base + 2, base + 3});
    }

    // Quad with one colour per corner: top-left, top-right, bottom-right, bottom-left.
    void AddQuadColors(const Rect& r, UvRect uv, Color tl, Color tr, Color br, Color bl) {
        const auto base = static_cast<std::uint32_t>(vertices_.size());
        vertices_.push_back({r.x, r.y, uv.u0, uv.v0, tl.r, tl.g, tl.b, tl.a});
        vertices_.push_back({r.Right(), r.y, uv.u1, uv.v0, tr.r, tr.g, tr.b, tr.a});
        vertices_.push_back({r.Right(), r.Bottom(), uv.u1, uv.v1, br.r, br.g, br.b, br.a});
        vertices_.push_back({r.x, r.Bottom(), uv.u0, uv.v1, bl.r, bl.g, bl.b, bl.a});
        indices_.insert(indices_.end(), {base, base + 1, base + 2, base, base + 2, base + 3});
    }

    const std::vector<Vertex>& Vertices() const noexcept { return vertices_; }
    const std::vector<std::uint32_t>& Indices() const noexcept { return indices_; }
    bool Empty() const noexcept { return indices_.empty(); }

private:
    std::vector<Vertex> vertices_;
    std::vector<std::uint32_t> indices_;
};

} // namespace rgsdaw::ui
