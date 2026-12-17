#include "SkinImages.h"

#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#define STBI_ONLY_JPEG
#define STBI_NO_STDIO_LOCALE
#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wconversion"
#pragma GCC diagnostic ignored "-Wsign-conversion"
#pragma GCC diagnostic ignored "-Wold-style-cast"
#pragma GCC diagnostic ignored "-Wcast-align"
#pragma GCC diagnostic ignored "-Wdouble-promotion"
#pragma GCC diagnostic ignored "-Wshadow"
#pragma GCC diagnostic ignored "-Wimplicit-fallthrough"
#pragma GCC diagnostic ignored "-Wnull-dereference"
#pragma GCC diagnostic ignored "-Wunused-function"
#endif
#if defined(_MSC_VER)
#pragma warning(push, 0)
#endif
#include <stb_image.h>
#if defined(_MSC_VER)
#pragma warning(pop)
#endif
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

#include <algorithm>
#include <cmath>
#include <fstream>
#include <iterator>

namespace rgsdaw::app {

namespace fs = std::filesystem;

namespace {

// Small deterministic hash noise, so textures are the same on every machine.
std::uint32_t Hash(std::uint32_t x, std::uint32_t y, std::uint32_t seed) {
    std::uint32_t h = x * 0x8DA6B343u ^ y * 0xD8163841u ^ seed * 0xCB1AB31Fu;
    h ^= h >> 13;
    h *= 0x5BD1E995u;
    h ^= h >> 15;
    return h;
}

float Unit(std::uint32_t h) { return static_cast<float>(h & 0xFFFFu) / 65535.0f; }

// Tileable value noise with `cells` cells across.
float ValueNoise(float x, float y, int cells, std::uint32_t seed) {
    const int x0 = static_cast<int>(std::floor(x)), y0 = static_cast<int>(std::floor(y));
    const float fx = x - static_cast<float>(x0), fy = y - static_cast<float>(y0);
    auto at = [&](int cx, int cy) {
        const auto wx = static_cast<std::uint32_t>(((cx % cells) + cells) % cells);
        const auto wy = static_cast<std::uint32_t>(((cy % cells) + cells) % cells);
        return Unit(Hash(wx, wy, seed));
    };
    const float sx = fx * fx * (3 - 2 * fx), sy = fy * fy * (3 - 2 * fy);
    const float top = at(x0, y0) + (at(x0 + 1, y0) - at(x0, y0)) * sx;
    const float bottom = at(x0, y0 + 1) + (at(x0 + 1, y0 + 1) - at(x0, y0 + 1)) * sx;
    return top + (bottom - top) * sy;
}

std::uint8_t ToByte(float v) { return static_cast<std::uint8_t>(std::clamp(v, 0.0f, 1.0f) * 255.0f + 0.5f); }

} // namespace

std::vector<std::uint8_t> BuiltInTexture(const std::string& name, int size) {
    if (size <= 0) return {};
    std::vector<std::uint8_t> out(static_cast<std::size_t>(size) * static_cast<std::size_t>(size) * 4u);
    const float n = static_cast<float>(size);
    auto put = [&](int x, int y, float v) {
        const std::size_t i = (static_cast<std::size_t>(y) * static_cast<std::size_t>(size) + static_cast<std::size_t>(x)) * 4u;
        out[i] = out[i + 1] = out[i + 2] = ToByte(v);
        out[i + 3] = 255;
    };
    for (int y = 0; y < size; ++y) {
        for (int x = 0; x < size; ++x) {
            const float fx = static_cast<float>(x), fy = static_cast<float>(y);
            float v = 0.0f;
            if (name == "grain") {
                // Fine film grain around mid grey.
                v = 0.5f + (Unit(Hash(static_cast<std::uint32_t>(x / 2), static_cast<std::uint32_t>(y / 2), 1)) - 0.5f) * 0.9f; // 2x2 texels = 1 pixel at 100%
            } else if (name == "noise") {
                // Soft cloudy noise, three octaves.
                v = 0.0f;
                float amp = 0.55f;
                for (int o = 0, cells = 8; o < 3; ++o, cells *= 2, amp *= 0.5f) {
                    v += amp * ValueNoise(fx / n * static_cast<float>(cells), fy / n * static_cast<float>(cells), cells, static_cast<std::uint32_t>(7 + o));
                }
                v = 0.15f + v;
            } else if (name == "brushed") {
                // Horizontal streaks: noise stretched along x.
                const float streak = ValueNoise(fx / n * 4.0f, fy / n * 256.0f, 4 * 64, 3) * 0.7f
                                   + ValueNoise(fx / n * 16.0f, fy / n * 512.0f, 16 * 32, 4) * 0.3f;
                v = 0.3f + streak * 0.55f;
            } else if (name == "dots") {
                // A dot grid, 16 per tile.
                const float cell = n / 16.0f;
                const float dx = std::fmod(fx, cell) - cell * 0.5f + 0.5f;
                const float dy = std::fmod(fy, cell) - cell * 0.5f + 0.5f;
                const float d = std::sqrt(dx * dx + dy * dy) - cell * 0.09f;
                v = std::clamp(0.5f - d / std::max(1.0f, n / 1024.0f), 0.0f, 1.0f);
            } else if (name == "gradient") {
                // Bright at the top-left, fading down and right; it tiles
                // vertically only in theory, so it is drawn once per panel.
                v = 1.0f - std::clamp((fy / n) * 0.8f + (fx / n) * 0.2f, 0.0f, 1.0f);
            } else {
                return {};
            }
            put(x, y, v);
        }
    }
    return out;
}

bool DecodeImageFile(const fs::path& file, std::vector<std::uint8_t>& rgba, int& width, int& height, std::string& error) {
    std::ifstream in(file, std::ios::binary);
    if (!in) {
        error = "cannot open " + file.filename().string();
        return false;
    }
    const std::vector<unsigned char> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (bytes.empty() || bytes.size() > 64u * 1024u * 1024u) {
        error = file.filename().string() + (bytes.empty() ? " is empty" : " is too large (over 64 MB)");
        return false;
    }
    int channels = 0;
    unsigned char* pixels = stbi_load_from_memory(bytes.data(), static_cast<int>(bytes.size()), &width, &height, &channels, 4);
    if (pixels == nullptr) {
        error = file.filename().string() + " is not a PNG or JPG image (" + stbi_failure_reason() + ")";
        return false;
    }
    if (width <= 0 || height <= 0 || width > 16384 || height > 16384) {
        stbi_image_free(pixels);
        error = file.filename().string() + " is too big (over 16384 pixels)";
        return false;
    }
    rgba.assign(pixels, pixels + static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4u);
    stbi_image_free(pixels);
    return true;
}

std::vector<std::uint8_t> ResizeImage(const std::vector<std::uint8_t>& rgba, int width, int height, int outWidth, int outHeight) {
    std::vector<std::uint8_t> out(static_cast<std::size_t>(outWidth) * static_cast<std::size_t>(outHeight) * 4u);
    if (width <= 0 || height <= 0 || outWidth <= 0 || outHeight <= 0) return out;
    // Shrinking a lot: average boxes first so the result doesn't shimmer.
    const int stepX = std::max(1, width / outWidth), stepY = std::max(1, height / outHeight);
    auto texel = [&](int x, int y, int c) {
        x = std::clamp(x, 0, width - 1);
        y = std::clamp(y, 0, height - 1);
        int sum = 0, count = 0;
        for (int by = 0; by < stepY && y + by < height; ++by) {
            for (int bx = 0; bx < stepX && x + bx < width; ++bx) {
                sum += rgba[(static_cast<std::size_t>(y + by) * static_cast<std::size_t>(width) + static_cast<std::size_t>(x + bx)) * 4u + static_cast<std::size_t>(c)];
                ++count;
            }
        }
        return static_cast<float>(sum) / static_cast<float>(count);
    };
    for (int y = 0; y < outHeight; ++y) {
        const float sy = (static_cast<float>(y) + 0.5f) * static_cast<float>(height) / static_cast<float>(outHeight) - 0.5f - static_cast<float>(stepY - 1) * 0.5f;
        const int y0 = static_cast<int>(std::floor(sy));
        const float fy = sy - static_cast<float>(y0);
        for (int x = 0; x < outWidth; ++x) {
            const float sx = (static_cast<float>(x) + 0.5f) * static_cast<float>(width) / static_cast<float>(outWidth) - 0.5f - static_cast<float>(stepX - 1) * 0.5f;
            const int x0 = static_cast<int>(std::floor(sx));
            const float fx = sx - static_cast<float>(x0);
            for (int c = 0; c < 4; ++c) {
                const float top = texel(x0, y0, c) * (1 - fx) + texel(x0 + 1, y0, c) * fx;
                const float bottom = texel(x0, y0 + 1, c) * (1 - fx) + texel(x0 + 1, y0 + 1, c) * fx;
                out[(static_cast<std::size_t>(y) * static_cast<std::size_t>(outWidth) + static_cast<std::size_t>(x)) * 4u + static_cast<std::size_t>(c)] =
                    static_cast<std::uint8_t>(std::clamp(top * (1 - fy) + bottom * fy + 0.5f, 0.0f, 255.0f));
            }
        }
    }
    return out;
}

void BlurImage(std::vector<std::uint8_t>& rgba, int size, int radius, bool wrap) {
    if (radius <= 0 || size <= 0) return;
    radius = std::min(radius, size / 2);
    std::vector<std::uint8_t> tmp(rgba.size());
    const int window = 2 * radius + 1;
    auto index = [&](int x, int y) { return (static_cast<std::size_t>(y) * static_cast<std::size_t>(size) + static_cast<std::size_t>(x)) * 4u; };
    auto edge = [&](int v) { return wrap ? ((v % size) + size) % size : std::clamp(v, 0, size - 1); };
    for (int pass = 0; pass < 3; ++pass) {
        for (int horizontal = 1; horizontal >= 0; --horizontal) {
            const std::vector<std::uint8_t>& src = rgba;
            for (int line = 0; line < size; ++line) {
                int sum[4] = {0, 0, 0, 0};
                for (int k = -radius; k <= radius; ++k) {
                    const std::size_t i = horizontal ? index(edge(k), line) : index(line, edge(k));
                    for (int c = 0; c < 4; ++c) sum[c] += src[i + static_cast<std::size_t>(c)];
                }
                for (int t = 0; t < size; ++t) {
                    const std::size_t o = horizontal ? index(t, line) : index(line, t);
                    for (int c = 0; c < 4; ++c) tmp[o + static_cast<std::size_t>(c)] = static_cast<std::uint8_t>(sum[c] / window);
                    const std::size_t add = horizontal ? index(edge(t + radius + 1), line) : index(line, edge(t + radius + 1));
                    const std::size_t sub = horizontal ? index(edge(t - radius), line) : index(line, edge(t - radius));
                    for (int c = 0; c < 4; ++c) sum[c] += src[add + static_cast<std::size_t>(c)] - src[sub + static_cast<std::size_t>(c)];
                }
            }
            rgba.swap(tmp);
        }
    }
}

ImageLayer BuildImageLayer(const PanelImage& image, const fs::path& skinFolder, int size, std::string& error) {
    ImageLayer layer;
    layer.size = size;
    const std::string& src = image.source;
    if (src.empty()) {
        error = "no image source";
        return layer;
    }
    if (src.rfind("texture:", 0) == 0) {
        layer.rgba = BuiltInTexture(src.substr(8), size);
        if (layer.rgba.empty()) {
            error = "unknown texture \"" + src.substr(8) + "\"";
            return layer;
        }
        layer.tiles = src != "texture:gradient";
    } else {
        const fs::path rel(src);
        for (const auto& part : rel) {
            if (part == "..") {
                error = "image path \"" + src + "\" can't use ..";
                return layer;
            }
        }
        const fs::path file = rel.is_absolute() ? rel : skinFolder / rel;
        std::vector<std::uint8_t> pixels;
        int w = 0, h = 0;
        if (!DecodeImageFile(file, pixels, w, h, error)) return layer;
        layer.aspect = static_cast<float>(w) / static_cast<float>(h);
        layer.rgba = ResizeImage(pixels, w, h, size, size);
    }
    const int radius = static_cast<int>(std::lround(std::clamp(image.blur, 0.0f, 64.0f) * static_cast<float>(size) / 1024.0f));
    BlurImage(layer.rgba, size, radius, layer.tiles);
    return layer;
}

ImageUv PanelImageUv(const ImageLayer& layer, const PanelImage& image, float panelX, float panelY, float panelW,
                     float panelH, float uiScale) {
    const float scale = std::clamp(image.scale, 0.1f, 10.0f);
    if (layer.tiles) {
        // Anchored to the window, so neighbouring panels line up.
        const float tile = static_cast<float>(layer.size) * 0.5f * scale * std::max(uiScale, 0.1f);
        return {panelX / tile, panelY / tile, (panelX + panelW) / tile, (panelY + panelH) / tile};
    }
    if (layer.size > 0 && image.source == "texture:gradient") return {0, 0, 1, 1}; // once per panel
    // Cover: the largest centred part of the photo with the panel's aspect.
    const float panelAspect = panelW / std::max(panelH, 1.0f);
    float uw = 1.0f, vh = 1.0f;
    if (panelAspect > layer.aspect) vh = layer.aspect / panelAspect;
    else uw = panelAspect / layer.aspect;
    uw /= scale;
    vh /= scale;
    return {0.5f - uw * 0.5f, 0.5f - vh * 0.5f, 0.5f + uw * 0.5f, 0.5f + vh * 0.5f};
}

} // namespace rgsdaw::app
