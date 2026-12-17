#include "rgsdaw/ui/Painter.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace rgsdaw::ui {

namespace {

constexpr int kSamples = 4; // 4x4 supersampling per sprite texel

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

std::uint8_t CornerCov(int r, int thickness, int px, int py) { return ShapeSprites::CornerCoverage(r, thickness, px, py); }
std::uint8_t IconCov(int icon, int size, int px, int py) {
    return ShapeSprites::IconCoverage(static_cast<Icon>(icon), size, px, py);
}

Color Scaled(Color c, float alpha) {
    return {c.r, c.g, c.b, static_cast<std::uint8_t>(std::clamp(static_cast<float>(c.a) * alpha, 0.0f, 255.0f))};
}

} // namespace

std::uint8_t ShapeSprites::CornerCoverage(int r, int thickness, int px, int py) {
    const float rf = static_cast<float>(r);
    const float inner = thickness > 0 ? rf - static_cast<float>(thickness) : -1.0f;
    return Supersample(px, py, [&](float x, float y) {
        const float d = std::hypot(rf - x, rf - y);
        return d <= rf && d >= inner;
    });
}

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
        // Square with slightly rounded corners.
        const float lo = 0.2f * s, hi = 0.8f * s, rr = 0.1f * s;
        return Supersample(px, py, [&](float x, float y) {
            if (x < lo || x > hi || y < lo || y > hi) return false;
            const float cx = std::clamp(x, lo + rr, hi - rr);
            const float cy = std::clamp(y, lo + rr, hi - rr);
            return std::hypot(x - cx, y - cy) <= rr;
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

void ShapeSprites::CheckGeneration() {
    if (generation_ != atlas_.Generation()) {
        cache_.clear();
        generation_ = atlas_.Generation();
    }
}

DisplayList::UvRect ShapeSprites::Make(std::uint64_t key, int size, std::uint8_t (*cov)(int, int, int, int), int a,
                                       int b) {
    CheckGeneration();
    if (const auto it = cache_.find(key); it != cache_.end()) return it->second;
    std::vector<std::uint8_t> pixels(static_cast<std::size_t>(size * size));
    for (int y = 0; y < size; ++y) {
        for (int x = 0; x < size; ++x) pixels[static_cast<std::size_t>(y * size + x)] = cov(a, b, x, y);
    }
    auto pos = atlas_.Allocate(size, size);
    if (!pos) {
        atlas_.Reset();
        CheckGeneration();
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

DisplayList::UvRect ShapeSprites::Corner(int r) { return RingCorner(r, 0); }

DisplayList::UvRect ShapeSprites::RingCorner(int r, int thickness) {
    const std::uint64_t key = (std::uint64_t{1} << 56) | (std::uint64_t{static_cast<unsigned>(r)} << 16) |
                             std::uint64_t{static_cast<unsigned>(thickness)};
    return Make(key, r, &CornerCov, r, thickness);
}

DisplayList::UvRect ShapeSprites::IconSprite(Icon icon, int size) {
    const std::uint64_t key = (std::uint64_t{2} << 56) | (std::uint64_t{static_cast<unsigned>(icon)} << 32) |
                             std::uint64_t{static_cast<unsigned>(size)};
    return Make(key, size, &IconCov, static_cast<int>(icon), size);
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

namespace {
struct Corners {
    DisplayList::UvRect tl, tr, bl, br;
};
Corners Flips(DisplayList::UvRect uv) {
    return {uv, {uv.u1, uv.v0, uv.u0, uv.v1}, {uv.u0, uv.v1, uv.u1, uv.v0}, {uv.u1, uv.v1, uv.u0, uv.v0}};
}
int ClampRadius(const Rect& s, float radius) {
    const float maxR = std::floor(std::min(s.w, s.h) * 0.5f);
    return static_cast<int>(std::clamp(std::round(radius), 0.0f, maxR));
}
} // namespace

void Painter::FillRound(const Rect& r, float radius, Color c) {
    const Rect s = Snap(r);
    if (s.Empty()) return;
    const int ri = ClampRadius(s, radius);
    if (ri < 1) {
        list_.AddRect(s, c, white_);
        return;
    }
    const float rf = static_cast<float>(ri);
    const Corners k = Flips(sprites_.Corner(ri));
    list_.AddQuad({s.x, s.y, rf, rf}, k.tl, c);
    list_.AddQuad({s.Right() - rf, s.y, rf, rf}, k.tr, c);
    list_.AddQuad({s.x, s.Bottom() - rf, rf, rf}, k.bl, c);
    list_.AddQuad({s.Right() - rf, s.Bottom() - rf, rf, rf}, k.br, c);
    if (s.w > 2 * rf) {
        list_.AddRect({s.x + rf, s.y, s.w - 2 * rf, rf}, c, white_);
        list_.AddRect({s.x + rf, s.Bottom() - rf, s.w - 2 * rf, rf}, c, white_);
    }
    if (s.h > 2 * rf) list_.AddRect({s.x, s.y + rf, s.w, s.h - 2 * rf}, c, white_);
}

void Painter::StrokeRound(const Rect& r, float radius, float thickness, Color c) {
    const Rect s = Snap(r);
    if (s.Empty()) return;
    const float t = std::max(1.0f, std::round(thickness));
    const int ri = ClampRadius(s, radius);
    if (ri < 1) {
        list_.AddFrame(s, t, c, white_);
        return;
    }
    const float rf = static_cast<float>(ri);
    const int ti = std::min(ri, static_cast<int>(t));
    const Corners k = Flips(sprites_.RingCorner(ri, ti));
    list_.AddQuad({s.x, s.y, rf, rf}, k.tl, c);
    list_.AddQuad({s.Right() - rf, s.y, rf, rf}, k.tr, c);
    list_.AddQuad({s.x, s.Bottom() - rf, rf, rf}, k.bl, c);
    list_.AddQuad({s.Right() - rf, s.Bottom() - rf, rf, rf}, k.br, c);
    if (s.w > 2 * rf) {
        list_.AddRect({s.x + rf, s.y, s.w - 2 * rf, t}, c, white_);
        list_.AddRect({s.x + rf, s.Bottom() - t, s.w - 2 * rf, t}, c, white_);
    }
    if (s.h > 2 * rf) {
        list_.AddRect({s.x, s.y + rf, t, s.h - 2 * rf}, c, white_);
        list_.AddRect({s.Right() - t, s.y + rf, t, s.h - 2 * rf}, c, white_);
    }
}

void Painter::FillGradientV(const Rect& r, Color top, Color bottom) {
    const Rect s = Snap(r);
    if (!s.Empty()) list_.AddQuadColors(s, {white_.x, white_.y, white_.x, white_.y}, top, top, bottom, bottom);
}

void Painter::FillGradientH(const Rect& r, Color left, Color right) {
    const Rect s = Snap(r);
    if (!s.Empty()) list_.AddQuadColors(s, {white_.x, white_.y, white_.x, white_.y}, left, right, right, left);
}

void Painter::Shadow(const Rect& r, float radius, float spread, Color c) {
    const int n = std::max(1, static_cast<int>(std::round(spread)));
    for (int i = n; i >= 1; --i) {
        const float f = static_cast<float>(i);
        const float fade = 1.0f - f / static_cast<float>(n + 1);
        FillRound({r.x - f, r.y - f + f * 0.5f, r.w + 2 * f, r.h + 2 * f}, radius + f,
                  Scaled(c, fade * fade * 2.0f / static_cast<float>(n)));
    }
}

void Painter::DrawIcon(Icon icon, const Rect& square, Color c) {
    const Rect s = Snap(square);
    const int size = static_cast<int>(std::min(s.w, s.h));
    if (size < 2) return;
    list_.AddQuad({s.x, s.y, static_cast<float>(size), static_cast<float>(size)}, sprites_.IconSprite(icon, size), c);
}

} // namespace rgsdaw::ui
