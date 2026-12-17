#pragma once
// Panel background images for skins: built once per skin into square RGBA
// layers (ui::kImageLayerSize) that the renderer draws with Painter::Image.
//
// A source is either a built-in texture ("texture:grain", "texture:noise",
// "texture:brushed", "texture:dots", "texture:gradient"), which tiles, or an
// image file (PNG/JPG) next to the skin file, which covers the panel.

#include "Skin.h"

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace rgsdaw::app {

inline constexpr std::array<const char*, 5> kBuiltInTextures{"grain", "noise", "brushed", "dots", "gradient"};

struct ImageLayer {
    std::vector<std::uint8_t> rgba; // size*size*4, empty on failure
    int size = 0;
    bool tiles = false;   // textures repeat; photos cover the panel
    float aspect = 1.0f;  // the photo's width / height before it was squared
};

// Builds a layer for `image`. Files are looked up next to the skin
// (`skinFolder`) or as an absolute path; names cannot climb out with "..".
// On failure the layer is empty and `error` says why.
ImageLayer BuildImageLayer(const PanelImage& image, const std::filesystem::path& skinFolder, int size, std::string& error);

// The built-in texture called `name` (tileable, grey, opaque), or empty.
std::vector<std::uint8_t> BuiltInTexture(const std::string& name, int size);
// Decodes a PNG/JPG; false with `error` if it can't.
bool DecodeImageFile(const std::filesystem::path& file, std::vector<std::uint8_t>& rgba, int& width, int& height, std::string& error);
// Bilinear resize of an RGBA image.
std::vector<std::uint8_t> ResizeImage(const std::vector<std::uint8_t>& rgba, int width, int height, int outWidth, int outHeight);
// Three-pass box blur (close to a Gaussian of the same radius), wrapping at the
// edges when `wrap` so textures stay tileable.
void BlurImage(std::vector<std::uint8_t>& rgba, int size, int radius, bool wrap);

// Where on a panel of `panelW` x `panelH` pixels the layer's image
// coordinates go, for Painter::Image: tiled textures repeat every
// size/2 * scale * uiScale pixels (one texture pixel per 2 texels at 100%); photos cover the panel, centred, keeping their
// aspect (scale > 1 zooms in).
struct ImageUv {
    float u0, v0, u1, v1;
};
ImageUv PanelImageUv(const ImageLayer& layer, const PanelImage& image, float panelX, float panelY, float panelW,
                     float panelH, float uiScale);

} // namespace rgsdaw::app
