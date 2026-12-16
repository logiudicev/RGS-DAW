#pragma once
// Basic 2D types for the UI. Layout works in logical units; the renderer works
// in physical pixels. Scale converts between them (2.0 on a 200% screen).

#include <algorithm>
#include <cstdint>

namespace rgsdaw::ui {

struct Point {
    float x = 0.0f;
    float y = 0.0f;
};

struct Rect {
    float x = 0.0f;
    float y = 0.0f;
    float w = 0.0f;
    float h = 0.0f;

    float Right() const noexcept { return x + w; }
    float Bottom() const noexcept { return y + h; }
    bool Empty() const noexcept { return w <= 0.0f || h <= 0.0f; }
    bool Contains(Point p) const noexcept { return p.x >= x && p.y >= y && p.x < Right() && p.y < Bottom(); }
    bool operator==(const Rect&) const = default;

    Rect Scaled(float scale) const noexcept { return {x * scale, y * scale, w * scale, h * scale}; }
    Rect Inset(float d) const noexcept { return {x + d, y + d, std::max(0.0f, w - 2 * d), std::max(0.0f, h - 2 * d)}; }
};

inline Rect Intersect(const Rect& a, const Rect& b) noexcept {
    const float left = std::max(a.x, b.x);
    const float top = std::max(a.y, b.y);
    const float right = std::min(a.Right(), b.Right());
    const float bottom = std::min(a.Bottom(), b.Bottom());
    if (right <= left || bottom <= top) {
        return {};
    }
    return {left, top, right - left, bottom - top};
}

inline Rect Union(const Rect& a, const Rect& b) noexcept {
    if (a.Empty()) {
        return b;
    }
    if (b.Empty()) {
        return a;
    }
    const float left = std::min(a.x, b.x);
    const float top = std::min(a.y, b.y);
    return {left, top, std::max(a.Right(), b.Right()) - left, std::max(a.Bottom(), b.Bottom()) - top};
}

struct Color {
    std::uint8_t r = 0;
    std::uint8_t g = 0;
    std::uint8_t b = 0;
    std::uint8_t a = 255;
    bool operator==(const Color&) const = default;
};

// Collects the areas that changed since the last frame. An empty tracker
// means nothing is drawn at all, which keeps idle CPU and GPU near zero.
class DamageTracker {
public:
    void Add(const Rect& area) noexcept { bounds_ = Union(bounds_, area); }
    void AddAll(float pixelWidth, float pixelHeight) noexcept { Add({0, 0, pixelWidth, pixelHeight}); }
    bool Empty() const noexcept { return bounds_.Empty(); }
    Rect Bounds() const noexcept { return bounds_; }
    void Clear() noexcept { bounds_ = {}; }

private:
    Rect bounds_{};
};

} // namespace rgsdaw::ui
