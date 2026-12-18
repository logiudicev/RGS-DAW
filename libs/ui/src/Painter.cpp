#include "rgsdaw/ui/Painter.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace rgsdaw::ui {

namespace {

constexpr int kSamples = 4; // 4x4 supersampling per icon texel
constexpr float kTwoPi = 6.28318530718f;

template <typename Inside>
std::uint8_t Supersample(int px, int py, Inside inside) {
    int hits = 0;
    for (int sy = 0; sy < kSamples; ++sy) {
        for (int sx = 0; sx < kSamples; ++sx) {
            const float x = static_cast<float>(px) + (static_cast<float>(sx) + 0.5f) / kSamples;
            const float y = static_cast<float>(py) + (static_cast<float>(sy) + 0.5f) / kSamples;
            hits += inside(x, y) ? 1 : 0;
        }
    }
    return static_cast<std::uint8_t>((hits * 255 + kSamples * kSamples / 2) / (kSamples * kSamples));
}

float Cross(float ax, float ay, float bx, float by, float px, float py) {
    return (bx - ax) * (py - ay) - (by - ay) * (px - ax);
}

} // namespace

// --- Icon sprites ----------------------------------------------------------------

std::uint8_t ShapeSprites::IconCoverage(Icon icon, int size, int px, int py) {
    const float s = static_cast<float>(size);
    switch (icon) {
    case Icon::Play: {
        const float ax = 0.24f * s, ay = 0.14f * s, bx = 0.24f * s, by = 0.86f * s, cx = 0.88f * s, cy = 0.5f * s;
        return Supersample(px, py, [&](float x, float y) {
            const float d1 = Cross(ax, ay, bx, by, x, y);
            const float d2 = Cross(bx, by, cx, cy, x, y);
            const float d3 = Cross(cx, cy, ax, ay, x, y);
            return (d1 <= 0 && d2 <= 0 && d3 <= 0) || (d1 >= 0 && d2 >= 0 && d3 >= 0);
        });
    }
    case Icon::Stop: {
        const float lo = 0.2f * s, hi = 0.8f * s, rr = 0.1f * s;
        return Supersample(px, py, [&](float x, float y) {
            if (x < lo || x > hi || y < lo || y > hi) return false;
            const float cx = std::clamp(x, lo + rr, hi - rr);
            const float cy = std::clamp(y, lo + rr, hi - rr);
            return std::hypot(x - cx, y - cy) <= rr;
        });
    }
    case Icon::Metronome: {
        // A pyramid-shaped case, outlined, with its arm leaning right.
        const float w = 0.085f * s;
        auto segment = [&](float x, float y, float ax, float ay, float bx, float by) {
            const float dx = bx - ax, dy = by - ay;
            const float t = std::clamp(((x - ax) * dx + (y - ay) * dy) / (dx * dx + dy * dy), 0.0f, 1.0f);
            return std::hypot(x - (ax + t * dx), y - (ay + t * dy)) <= w * 0.5f;
        };
        return Supersample(px, py, [&](float x, float y) {
            const float lx = 0.22f * s, rx = 0.78f * s, by = 0.86f * s, tl = 0.40f * s, tr = 0.60f * s, ty = 0.14f * s;
            return segment(x, y, lx, by, rx, by) || segment(x, y, lx, by, tl, ty) || segment(x, y, rx, by, tr, ty) ||
                   segment(x, y, tl, ty, tr, ty) || segment(x, y, 0.5f * s, 0.72f * s, 0.76f * s, 0.24f * s);
        });
    }
    case Icon::Record:
    case Icon::Dot: {
        const float radius = (icon == Icon::Record ? 0.33f : 0.5f) * s;
        return Supersample(px, py, [&](float x, float y) { return std::hypot(x - 0.5f * s, y - 0.5f * s) <= radius; });
    }
    }
    return 0;
}

DisplayList::UvRect ShapeSprites::IconSprite(Icon icon, int size) {
    if (generation_ != atlas_.Generation()) {
        cache_.clear();
        generation_ = atlas_.Generation();
    }
    const std::uint64_t key = (std::uint64_t{static_cast<unsigned>(icon)} << 32) | std::uint64_t{static_cast<unsigned>(size)};
    if (const auto it = cache_.find(key); it != cache_.end()) return it->second;
    std::vector<std::uint8_t> pixels(static_cast<std::size_t>(size * size));
    for (int y = 0; y < size; ++y) {
        for (int x = 0; x < size; ++x) pixels[static_cast<std::size_t>(y * size + x)] = IconCoverage(icon, size, x, y);
    }
    auto pos = atlas_.Allocate(size, size);
    if (!pos) {
        atlas_.Reset();
        cache_.clear();
        generation_ = atlas_.Generation();
        pos = atlas_.Allocate(size, size);
        if (!pos) {
            const Point w = atlas_.WhiteUv();
            return {w.x, w.y, w.x, w.y};
        }
    }
    atlas_.Write(static_cast<int>(pos->x), static_cast<int>(pos->y), size, size, pixels.data(), size);
    const float inv = 1.0f / static_cast<float>(atlas_.Size());
    const DisplayList::UvRect uv{pos->x * inv, pos->y * inv, (pos->x + static_cast<float>(size)) * inv,
                                 (pos->y + static_cast<float>(size)) * inv};
    cache_[key] = uv;
    return uv;
}

// --- Painter -------------------------------------------------------------------

Rect Painter::Snap(const Rect& r) {
    const float x0 = std::round(r.x);
    const float y0 = std::round(r.y);
    return {x0, y0, std::round(r.Right()) - x0, std::round(r.Bottom()) - y0};
}

void Painter::Fill(const Rect& r, Color c) {
    const Rect s = Snap(r);
    if (!s.Empty()) list_.AddRect(s, c, white_);
}

void Painter::FillRoundGradientV(const Rect& r, float radius, Color top, Color bottom) {
    const Rect s = Snap(r);
    if (s.Empty()) return;
    const float rr = std::clamp(radius, 0.0f, std::min(s.w, s.h) * 0.5f);
    const Point centre{s.x + s.w * 0.5f, s.y + s.h * 0.5f};
    // The quad is the box itself: the box edges are on whole pixels, so no
    // antialiasing is needed outside it.
    list_.AddShape(s, centre, ShapeKind::RoundRect, {s.w * 0.5f, s.h * 0.5f, rr, 0.0f}, top, top, bottom, bottom);
}

void Painter::FillRound(const Rect& r, float radius, Color c) { FillRoundGradientV(r, radius, c, c); }

void Painter::StrokeRound(const Rect& r, float radius, float thickness, Color c) {
    const Rect s = Snap(r);
    if (s.Empty()) return;
    const float rr = std::clamp(radius, 0.0f, std::min(s.w, s.h) * 0.5f);
    const Point centre{s.x + s.w * 0.5f, s.y + s.h * 0.5f};
    list_.AddShape(s, centre, ShapeKind::RoundRect, {s.w * 0.5f, s.h * 0.5f, rr, std::max(1.0f, thickness)}, c, c, c, c);
}

void Painter::FillGradientV(const Rect& r, Color top, Color bottom) {
    const Rect s = Snap(r);
    if (!s.Empty()) list_.AddQuadColors(s, {white_.x, white_.y, white_.x, white_.y}, top, top, bottom, bottom);
}

void Painter::FillGradientH(const Rect& r, Color left, Color right) {
    const Rect s = Snap(r);
    if (!s.Empty()) list_.AddQuadColors(s, {white_.x, white_.y, white_.x, white_.y}, left, right, right, left);
}

void Painter::Circle(Point centre, float radius, Color c) { Arc(centre, radius, radius, 0.0f, kTwoPi, c); }

void Painter::Arc(Point centre, float radius, float thickness, float startRadians, float sweepRadians, Color c) {
    if (radius <= 0.0f || thickness <= 0.0f || sweepRadians <= 0.0f) return;
    const float e = radius + 1.0f; // one pixel of room for the antialiased edge
    list_.AddShape({centre.x - e, centre.y - e, 2 * e, 2 * e}, centre, ShapeKind::Arc,
                   {radius, std::min(thickness, radius), startRadians, std::min(sweepRadians, kTwoPi)}, c, c, c, c);
}

void Painter::Line(Point a, Point b, float width, Color c) {
    const float h = std::max(0.5f, width * 0.5f);
    const float e = h + 1.0f;
    const Rect box{std::min(a.x, b.x) - e, std::min(a.y, b.y) - e, std::fabs(b.x - a.x) + 2 * e,
                   std::fabs(b.y - a.y) + 2 * e};
    list_.AddShape(box, a, ShapeKind::Line, {b.x - a.x, b.y - a.y, h, 0.0f}, c, c, c, c);
}

void Painter::Shadow(const Rect& r, float radius, float blur, Color c, float offsetY) {
    const float b = std::max(1.0f, blur);
    const Rect body{r.x, r.y + offsetY, r.w, r.h};
    const Point centre{body.x + body.w * 0.5f, body.y + body.h * 0.5f};
    const Rect box{body.x - b - 1, body.y - b - 1, body.w + 2 * b + 2, body.h + 2 * b + 2};
    const float rr = std::clamp(radius, 0.0f, std::min(r.w, r.h) * 0.5f);
    list_.AddShape(box, centre, ShapeKind::Shadow, {body.w * 0.5f, body.h * 0.5f, rr, b}, c, c, c, c);
}

void Painter::Image(const Rect& r, float radius, int layer, Point uv0, Point uv1, Color tint) {
    if (r.w <= 0 || r.h <= 0 || tint.a == 0) return;
    list_.AddImage(r, std::clamp(radius, 0.0f, std::min(r.w, r.h) * 0.5f), layer, uv0, uv1, tint);
}

void Painter::DrawIcon(Icon icon, const Rect& square, Color c) {
    const Rect s = Snap(square);
    const int size = static_cast<int>(std::min(s.w, s.h));
    if (size < 2) return;
    list_.AddQuad({s.x, s.y, static_cast<float>(size), static_cast<float>(size)}, sprites_.IconSprite(icon, size), c);
}

} // namespace rgsdaw::ui
