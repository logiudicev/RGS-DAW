#pragma once
// Text: FreeType rasterises glyphs, HarfBuzz shapes strings, and glyph
// coverage is packed into one single-channel atlas shared by every font.
// Glyphs are rasterised at physical pixel size, so text is sharp at any scale.

#include "rgsdaw/ui/DisplayList.h"
#include "rgsdaw/ui/Geometry.h"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace rgsdaw::ui {

// CPU copy of the atlas. The renderer uploads the dirty part each frame.
class GlyphAtlas {
public:
    explicit GlyphAtlas(int size = 1024);

    int Size() const noexcept { return size_; }
    const std::vector<std::uint8_t>& Pixels() const noexcept { return pixels_; }

    // Finds room for a w x h bitmap (shelf packing, 1 px padding).
    std::optional<Point> Allocate(int w, int h);
    void Write(int x, int y, int w, int h, const std::uint8_t* src, int srcPitch);

    // Clears everything except the white texel; bumps Generation() so fonts
    // drop their cached glyph positions.
    void Reset();
    std::uint32_t Generation() const noexcept { return generation_; }

    Point WhiteUv() const noexcept;

    // Rows touched since the last upload; [dirtyTop, dirtyBottom).
    bool Dirty() const noexcept { return dirtyBottom_ > dirtyTop_; }
    int DirtyTop() const noexcept { return dirtyTop_; }
    int DirtyBottom() const noexcept { return dirtyBottom_; }
    void MarkUploaded() noexcept;

private:
    void MarkRows(int top, int bottom) noexcept;

    int size_;
    std::vector<std::uint8_t> pixels_;
    int shelfX_ = 0;
    int shelfY_ = 0;
    int shelfHeight_ = 0;
    std::uint32_t generation_ = 0;
    int dirtyTop_ = 0;
    int dirtyBottom_ = 0;
};

class TextSystem;

class Font {
public:
    ~Font();
    Font(const Font&) = delete;
    Font& operator=(const Font&) = delete;

    // Size in physical pixels (logical size x display scale).
    void SetPixelSize(float pixels);
    float PixelSize() const noexcept { return pixelSize_; }
    float Ascender() const noexcept;
    float LineHeight() const noexcept;

    // Width in pixels of the shaped text.
    float Measure(std::string_view utf8);

    // Draws text with its top-left corner at `topLeft` (pixels). Returns width.
    float Draw(DisplayList& list, Point topLeft, std::string_view utf8, Color color);

private:
    friend class TextSystem;
    struct Impl;
    explicit Font(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
    float pixelSize_ = 0.0f;
};

class TextSystem {
public:
    TextSystem();
    ~TextSystem();
    TextSystem(const TextSystem&) = delete;
    TextSystem& operator=(const TextSystem&) = delete;

    // nullptr (and a message in `error`) if the file can't be loaded.
    std::unique_ptr<Font> LoadFont(const std::filesystem::path& file, std::string& error);

    GlyphAtlas& Atlas() noexcept { return atlas_; }

private:
    struct Library;
    std::unique_ptr<Library> library_;
    GlyphAtlas atlas_;
};

} // namespace rgsdaw::ui
