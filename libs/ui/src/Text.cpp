#include "rgsdaw/ui/Text.h"

#include <ft2build.h>
#include FT_FREETYPE_H
#include <hb-ft.h>
#include <hb.h>

#include <algorithm>
#include <cmath>
#include <unordered_map>

namespace rgsdaw::ui {

namespace {
constexpr int kPadding = 1;
constexpr int kWhiteSize = 4; // white block at the atlas origin, sampled at its centre
} // namespace

// --- GlyphAtlas -------------------------------------------------------------

GlyphAtlas::GlyphAtlas(int size) : size_(size), pixels_(static_cast<std::size_t>(size * size), 0) {
    Reset();
    generation_ = 0;
}

void GlyphAtlas::Reset() {
    std::fill(pixels_.begin(), pixels_.end(), std::uint8_t{0});
    for (int y = 0; y < kWhiteSize; ++y) {
        for (int x = 0; x < kWhiteSize; ++x) {
            pixels_[static_cast<std::size_t>(y * size_ + x)] = 255;
        }
    }
    shelfX_ = kWhiteSize + kPadding;
    shelfY_ = 0;
    shelfHeight_ = kWhiteSize;
    ++generation_;
    MarkRows(0, size_);
}

Point GlyphAtlas::WhiteUv() const noexcept {
    const float centre = (kWhiteSize * 0.5f) / static_cast<float>(size_);
    return {centre, centre};
}

std::optional<Point> GlyphAtlas::Allocate(int w, int h) {
    if (w + kPadding > size_ || h + kPadding > size_) {
        return std::nullopt;
    }
    if (shelfX_ + w + kPadding > size_) {
        shelfY_ += shelfHeight_ + kPadding;
        shelfX_ = 0;
        shelfHeight_ = 0;
    }
    if (shelfY_ + h + kPadding > size_) {
        return std::nullopt;
    }
    const Point at{static_cast<float>(shelfX_), static_cast<float>(shelfY_)};
    shelfX_ += w + kPadding;
    shelfHeight_ = std::max(shelfHeight_, h);
    return at;
}

void GlyphAtlas::Write(int x, int y, int w, int h, const std::uint8_t* src, int srcPitch) {
    for (int row = 0; row < h; ++row) {
        std::copy_n(src + row * srcPitch, w, pixels_.begin() + (y + row) * size_ + x);
    }
    MarkRows(y, y + h);
}

void GlyphAtlas::MarkRows(int top, int bottom) noexcept {
    if (!Dirty()) {
        dirtyTop_ = top;
        dirtyBottom_ = bottom;
    } else {
        dirtyTop_ = std::min(dirtyTop_, top);
        dirtyBottom_ = std::max(dirtyBottom_, bottom);
    }
}

void GlyphAtlas::MarkUploaded() noexcept {
    dirtyTop_ = 0;
    dirtyBottom_ = 0;
}

// --- TextSystem / Font -------------------------------------------------------

struct TextSystem::Library {
    FT_Library ft = nullptr;
};

struct Font::Impl {
    FT_Face face = nullptr;
    hb_font_t* hbFont = nullptr;
    hb_buffer_t* buffer = nullptr;
    GlyphAtlas* atlas = nullptr;

    struct Glyph {
        DisplayList::UvRect uv{};
        float left = 0, top = 0, width = 0, height = 0;
        bool empty = true;
    };
    std::unordered_map<std::uint32_t, Glyph> cache;
    std::uint32_t cacheGeneration = 0;

    ~Impl() {
        if (buffer != nullptr) hb_buffer_destroy(buffer);
        if (hbFont != nullptr) hb_font_destroy(hbFont);
        if (face != nullptr) FT_Done_Face(face);
    }

    void Shape(std::string_view utf8) {
        hb_buffer_clear_contents(buffer);
        hb_buffer_add_utf8(buffer, utf8.data(), static_cast<int>(utf8.size()), 0, static_cast<int>(utf8.size()));
        hb_buffer_guess_segment_properties(buffer);
        hb_shape(hbFont, buffer, nullptr, 0);
    }

    const Glyph* GetGlyph(std::uint32_t index) {
        if (cacheGeneration != atlas->Generation()) {
            cache.clear();
            cacheGeneration = atlas->Generation();
        }
        if (const auto it = cache.find(index); it != cache.end()) {
            return &it->second;
        }
        if (FT_Load_Glyph(face, index, FT_LOAD_RENDER | FT_LOAD_TARGET_LIGHT) != 0) {
            return nullptr;
        }
        const FT_GlyphSlot slot = face->glyph;
        const FT_Bitmap& bitmap = slot->bitmap;
        Glyph glyph;
        glyph.left = static_cast<float>(slot->bitmap_left);
        glyph.top = static_cast<float>(slot->bitmap_top);
        glyph.width = static_cast<float>(bitmap.width);
        glyph.height = static_cast<float>(bitmap.rows);
        if (bitmap.width > 0 && bitmap.rows > 0) {
            const int w = static_cast<int>(bitmap.width);
            const int h = static_cast<int>(bitmap.rows);
            auto at = atlas->Allocate(w, h);
            if (!at) {
                atlas->Reset(); // full: start over; other glyphs re-rasterise on demand
                cache.clear();
                cacheGeneration = atlas->Generation();
                at = atlas->Allocate(w, h);
                if (!at) {
                    return nullptr;
                }
            }
            atlas->Write(static_cast<int>(at->x), static_cast<int>(at->y), w, h, bitmap.buffer, bitmap.pitch);
            const float s = static_cast<float>(atlas->Size());
            glyph.uv = {at->x / s, at->y / s, (at->x + glyph.width) / s, (at->y + glyph.height) / s};
            glyph.empty = false;
        }
        return &cache.emplace(index, glyph).first->second;
    }
};

Font::Font(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
Font::~Font() = default;

void Font::SetPixelSize(float pixels) {
    const float rounded = std::max(1.0f, std::round(pixels));
    if (rounded == pixelSize_) {
        return;
    }
    pixelSize_ = rounded;
    FT_Set_Pixel_Sizes(impl_->face, 0, static_cast<FT_UInt>(rounded));
    hb_ft_font_changed(impl_->hbFont);
    impl_->cache.clear();
}

float Font::Ascender() const noexcept {
    return static_cast<float>(impl_->face->size->metrics.ascender) / 64.0f;
}

float Font::LineHeight() const noexcept {
    return static_cast<float>(impl_->face->size->metrics.height) / 64.0f;
}

float Font::Measure(std::string_view utf8) {
    impl_->Shape(utf8);
    unsigned int count = 0;
    const hb_glyph_position_t* positions = hb_buffer_get_glyph_positions(impl_->buffer, &count);
    float width = 0.0f;
    for (unsigned int i = 0; i < count; ++i) {
        width += static_cast<float>(positions[i].x_advance) / 64.0f;
    }
    return width;
}

float Font::Draw(DisplayList& list, Point topLeft, std::string_view utf8, Color color) {
    impl_->Shape(utf8);
    unsigned int count = 0;
    const hb_glyph_info_t* infos = hb_buffer_get_glyph_infos(impl_->buffer, &count);
    const hb_glyph_position_t* positions = hb_buffer_get_glyph_positions(impl_->buffer, &count);

    const float baseline = std::round(topLeft.y + Ascender());
    float penX = topLeft.x;
    for (unsigned int i = 0; i < count; ++i) {
        const Impl::Glyph* glyph = impl_->GetGlyph(infos[i].codepoint);
        const float offsetX = static_cast<float>(positions[i].x_offset) / 64.0f;
        const float offsetY = static_cast<float>(positions[i].y_offset) / 64.0f;
        if (glyph != nullptr && !glyph->empty) {
            const Rect quad{std::round(penX + offsetX + glyph->left), baseline - offsetY - glyph->top,
                            glyph->width, glyph->height};
            list.AddQuad(quad, glyph->uv, color);
        }
        penX += static_cast<float>(positions[i].x_advance) / 64.0f;
    }
    return penX - topLeft.x;
}

TextSystem::TextSystem() : library_(std::make_unique<Library>()) {
    FT_Init_FreeType(&library_->ft);
}

TextSystem::~TextSystem() {
    if (library_->ft != nullptr) {
        FT_Done_FreeType(library_->ft);
    }
}

std::unique_ptr<Font> TextSystem::LoadFont(const std::filesystem::path& file, std::string& error) {
    if (library_->ft == nullptr) {
        error = "FreeType failed to initialise";
        return nullptr;
    }
    auto impl = std::make_unique<Font::Impl>();
    if (FT_New_Face(library_->ft, file.string().c_str(), 0, &impl->face) != 0) {
        error = "cannot load font " + file.string();
        return nullptr;
    }
    impl->hbFont = hb_ft_font_create_referenced(impl->face);
    impl->buffer = hb_buffer_create();
    impl->atlas = &atlas_;
    impl->cacheGeneration = atlas_.Generation();
    auto font = std::unique_ptr<Font>(new Font(std::move(impl)));
    font->SetPixelSize(14.0f);
    return font;
}

} // namespace rgsdaw::ui
