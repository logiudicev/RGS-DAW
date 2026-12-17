#pragma once
// SDL_GPU renderer for the UI.
//
// Frames are drawn into a persistent canvas texture and only the damaged area
// is redrawn (scissored), then the canvas is copied to the window. When
// nothing is damaged, the app doesn't call Render at all: no GPU work.

#include "rgsdaw/ui/DisplayList.h"
#include "rgsdaw/ui/Geometry.h"
#include "rgsdaw/ui/Text.h"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

struct SDL_Window;

namespace rgsdaw::ui {

// Panel images: up to kImageLayers square RGBA8 images of kImageLayerSize
// pixels, drawn with Painter::Image.
inline constexpr int kImageLayers = 6;
inline constexpr int kImageLayerSize = 1024;

class Renderer {
public:
    // Window mode: claims the window for GPU presentation.
    static std::unique_ptr<Renderer> CreateForWindow(SDL_Window* window, std::string& error);
    // Offscreen mode (tests, benchmarks): renders into a texture you can read back.
    static std::unique_ptr<Renderer> CreateOffscreen(std::string& error);

    ~Renderer();
    Renderer(const Renderer&) = delete;
    Renderer& operator=(const Renderer&) = delete;

    // Draws `list` into the canvas, clipped to `damage` (pixels), and presents
    // it (window mode). The canvas is resized to width x height first if needed;
    // a resize means the caller must pass full-window damage.
    // Returns false if the frame was skipped (e.g. minimised window).
    bool Render(const DisplayList& list, GlyphAtlas& atlas, const Rect& damage, int width, int height);
    // The same, redrawing only inside each of several separate areas.
    bool Render(const DisplayList& list, GlyphAtlas& atlas, const std::vector<Rect>& damage, int width, int height);

    // Replaces image layer `layer` (0..kImageLayers-1) with `rgba`
    // (kImageLayerSize^2 * 4 bytes). Uploaded with the next Render; the caller
    // must damage whatever shows it. The image memory is only allocated once
    // a layer is first set.
    void SetImageLayer(int layer, std::vector<std::uint8_t> rgba);

    // Offscreen mode only: RGBA8 pixels of the canvas after the last Render.
    std::vector<std::uint8_t> ReadCanvas();

    std::string DriverName() const;

private:
    struct Impl;
    explicit Renderer(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
};

} // namespace rgsdaw::ui
