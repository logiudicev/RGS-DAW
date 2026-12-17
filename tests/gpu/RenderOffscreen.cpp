// GPU check: renders a known frame offscreen through the real pipeline and
// reads the pixels back. Proves the shaders, the y-orientation, blending,
// scissored partial redraw and text rasterisation all work on this GPU.
// Exits 77 (CTest "skipped") when the machine has no usable GPU device.

#include "rgsdaw/ui/Painter.h"
#include "rgsdaw/ui/Renderer.h"

#include <SDL3/SDL.h>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>

using namespace rgsdaw::ui;

namespace {

int failures = 0;

void Expect(bool ok, const char* what) {
    std::printf("%s %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) ++failures;
}

struct Pixel {
    int r, g, b;
};

Pixel At(const std::vector<std::uint8_t>& px, int width, int x, int y) {
    const std::size_t i = static_cast<std::size_t>((y * width + x) * 4);
    return {px[i], px[i + 1], px[i + 2]};
}

bool Near(Pixel p, int r, int g, int b) {
    auto close = [](int a, int b2) { return a - b2 < 3 && b2 - a < 3; };
    return close(p.r, r) && close(p.g, g) && close(p.b, b);
}

} // namespace

int main() {
    if (!SDL_Init(SDL_INIT_VIDEO)) {
        std::printf("SKIP: SDL_Init failed: %s\n", SDL_GetError());
        return 77;
    }
    std::string error;
    auto renderer = Renderer::CreateOffscreen(error);
    if (!renderer) {
        std::printf("SKIP: %s\n", error.c_str());
        SDL_Quit();
        return 77;
    }
    std::printf("GPU driver: %s\n", renderer->DriverName().c_str());

    constexpr int kW = 64;
    constexpr int kH = 48;
    TextSystem text;
    const Point white = text.Atlas().WhiteUv();

    // Frame 1: dark background, red block top-left, half-transparent blue over it.
    DisplayList list;
    list.AddRect({0, 0, kW, kH}, {20, 20, 20, 255}, white);
    list.AddRect({0, 0, 16, 8}, {255, 0, 0, 255}, white);
    list.AddRect({8, 0, 8, 8}, {0, 0, 255, 128}, white);
    Expect(renderer->Render(list, text.Atlas(), {0, 0, kW, kH}, kW, kH), "full frame renders");
    auto px = renderer->ReadCanvas();
    Expect(px.size() == kW * kH * 4, "canvas read back at the right size");
    Expect(Near(At(px, kW, 2, 2), 255, 0, 0), "red block is at the TOP-left (y orientation)");
    Expect(Near(At(px, kW, 2, kH - 2), 20, 20, 20), "bottom-left is background");
    const Pixel blended = At(px, kW, 12, 2);
    Expect(blended.r > 100 && blended.r < 150 && blended.b > 100 && blended.b < 150, "alpha blending mixes red and blue");

    // Frame 2: paint everything green but damage only the right half.
    DisplayList green;
    green.AddRect({0, 0, kW, kH}, {0, 200, 0, 255}, white);
    Expect(renderer->Render(green, text.Atlas(), {32, 0, 32, kH}, kW, kH), "partial frame renders");
    px = renderer->ReadCanvas();
    Expect(Near(At(px, kW, 40, 20), 0, 200, 0), "damaged area was redrawn");
    Expect(Near(At(px, kW, 2, 2), 255, 0, 0), "undamaged area kept its old pixels");

    // Frame 3: text. Some pixels inside the text box must be lit.
    std::string fontError;
    auto font = text.LoadFont(RGSDAW_TEST_FONT, fontError);
    Expect(font != nullptr, "font loads");
    if (font) {
        font->SetPixelSize(20);
        DisplayList words;
        words.AddRect({0, 0, kW, kH}, {0, 0, 0, 255}, white);
        font->Draw(words, {2, 2}, "Hi", {255, 255, 255, 255});
        renderer->Render(words, text.Atlas(), {0, 0, kW, kH}, kW, kH);
        px = renderer->ReadCanvas();
        int lit = 0;
        for (int y = 0; y < 26; ++y)
            for (int x = 0; x < 30; ++x)
                if (At(px, kW, x, y).r > 128) ++lit;
        Expect(lit > 20, "text pixels are drawn");
        int litOutside = 0;
        for (int y = 30; y < kH; ++y)
            for (int x = 0; x < kW; ++x)
                if (At(px, kW, x, y).r > 128) ++litOutside;
        Expect(litOutside == 0, "nothing drawn outside the text box");
    }

    // Frame 4: SDF shapes through the real shader.
    {
        constexpr int kSW = 128;
        constexpr int kSH = 112;
        ShapeSprites sprites(text.Atlas());
        DisplayList shapes;
        Painter p(shapes, sprites, white);
        p.Fill({0, 0, kSW, kSH}, {0, 0, 0, 255});
        p.FillRound({8, 8, 40, 30}, 8.0f, {255, 255, 255, 255});
        p.Arc({90, 30}, 15.0f, 4.0f, 0.0f, 3.14159265f, {255, 255, 255, 255}); // bottom half
        p.FillGradientV({2, 60, 10, 30}, {255, 0, 0, 255}, {0, 0, 255, 255});
        p.Line({20, 70}, {60, 90}, 3.0f, {255, 255, 255, 255});
        p.Arc({30, 100}, 10.0f, 10.0f, 0.5f, 4.0f, {255, 255, 255, 255}); // a slanted start edge
        p.Fill({70, 50, 58, 62}, {100, 100, 100, 255});
        p.Shadow({84, 66, 30, 20}, 4.0f, 6.0f, {0, 0, 0, 220});
        Expect(renderer->Render(shapes, text.Atlas(), {0, 0, kSW, kSH}, kSW, kSH), "shape frame renders");
        auto sp = renderer->ReadCanvas();
        auto at = [&](int x, int y) { return At(sp, kSW, x, y); };
        // Optional: RGSDAW_SHAPES_PPM=<file> saves this frame for a look.
        if (const char* dump = std::getenv("RGSDAW_SHAPES_PPM")) {
            if (std::FILE* f = std::fopen(dump, "wb")) {
                std::fprintf(f, "P6 %d %d 255\n", kSW, kSH);
                for (std::size_t i = 0; i < sp.size(); i += 4) std::fwrite(&sp[i], 1, 3, f);
                std::fclose(f);
            }
        }
        // Rounded rect: the corner pixel is outside the curve, edges and middle are full,
        // and a pixel on the curve is partly covered (a smooth edge).
        Expect(at(8, 8).r < 10, "rounded rect: corner pixel is empty");
        Expect(at(28, 8).r > 245, "rounded rect: top edge is full");
        Expect(at(28, 23).r > 245, "rounded rect: middle is full");
        Expect(at(10, 10).r > 40 && at(10, 10).r < 240, "rounded rect: pixel on the curve is partly covered");
        Expect(at(48, 23).r < 10, "rounded rect: nothing past the right edge");
        // Arc: the bottom half of a ring, 4 px thick.
        Expect(at(90, 43).r > 200, "arc: lit at 6 o'clock (inside the sweep)");
        Expect(at(90, 17).r < 10, "arc: dark at 12 o'clock (outside the sweep)");
        Expect(at(90, 30).r < 10, "arc: hollow middle");
        Expect(at(82, 40).r > 200, "arc: lit at about 5 past 7");
        // The slanted start of a filled sector: pixels it crosses (well inside the
        // radius) are partly covered, not cut hard.
        int soft = 0;
        for (int y = 100; y < 106; ++y) {
            for (int x = 30; x < 38; ++x) {
                const float dx = static_cast<float>(x) + 0.5f - 30.0f;
                const float dy = static_cast<float>(y) + 0.5f - 100.0f;
                if (std::sqrt(dx * dx + dy * dy) > 8.0f) continue;
                const int r = at(x, y).r;
                if (r > 20 && r < 235) ++soft;
            }
        }
        Expect(soft >= 2, "arc: the start of the sweep has a soft edge");
        Expect(at(27, 104).r > 230, "arc: inside the sector is full");

        // Gradient ends.
        Expect(at(6, 60).r > 230 && at(6, 60).b < 25, "gradient: top row is the top colour");
        Expect(at(6, 89).b > 230 && at(6, 89).r < 25, "gradient: bottom row is the bottom colour");
        Expect(at(6, 75).r > 90 && at(6, 75).b > 90, "gradient: middle is a mix");
        // Line.
        Expect(at(40, 80).r > 200, "line: lit at its midpoint");
        Expect(at(40, 72).r < 10, "line: dark beside it");
        // Shadow: darker near the box, untouched far away.
        const int nearShadow = at(99, 89).r;
        Expect(nearShadow < 90 && nearShadow > 5, "shadow: soft and dark just below the box");
        Expect(at(74, 54).r == 100 || Near(at(74, 54), 100, 100, 100), "shadow: does not reach far away");
    }

    // Frame 5: clip ranges. A white rect clipped to its left half; then an
    // unclipped red square after ClearClip.
    {
        DisplayList clipped;
        clipped.AddRect({0, 0, kW, kH}, {0, 0, 0, 255}, white);
        clipped.SetClip({0, 0, 32, kH});
        clipped.AddRect({8, 8, 48, 16}, {255, 255, 255, 255}, white);
        clipped.ClearClip();
        clipped.AddRect({40, 30, 8, 8}, {255, 0, 0, 255}, white);
        Expect(renderer->Render(clipped, text.Atlas(), {0, 0, kW, kH}, kW, kH), "clipped frame renders");
        auto cp = renderer->ReadCanvas();
        Expect(Near(At(cp, kW, 20, 12), 255, 255, 255), "clip: inside the clip is drawn");
        Expect(Near(At(cp, kW, 40, 12), 0, 0, 0), "clip: outside the clip is not drawn");
        Expect(Near(At(cp, kW, 44, 34), 255, 0, 0), "clip: drawing after ClearClip is not clipped");
    }

    // Frame 6: two separate damaged areas: both are redrawn, the space between is not.
    {
        DisplayList black;
        black.AddRect({0, 0, kW, kH}, {0, 0, 0, 255}, white);
        renderer->Render(black, text.Atlas(), {0, 0, kW, kH}, kW, kH);
        DisplayList blue;
        blue.AddRect({0, 0, kW, kH}, {0, 0, 255, 255}, white);
        Expect(renderer->Render(blue, text.Atlas(), std::vector<Rect>{{0, 0, 8, 8}, {50, 40, 8, 8}}, kW, kH), "multi-area frame renders");
        auto mp = renderer->ReadCanvas();
        Expect(Near(At(mp, kW, 2, 2), 0, 0, 255), "multi-area: the first area is redrawn");
        Expect(Near(At(mp, kW, 54, 44), 0, 0, 255), "multi-area: the second area is redrawn");
        Expect(Near(At(mp, kW, 30, 24), 0, 0, 0), "multi-area: between them is untouched");
    }

    // Frame 7: images. Layer 2 holds a checkerboard of 512-pixel squares
    // (left half red, right half green), drawn twice across with
    // repeat, tinted, half transparent, and with rounded corners.
    {
        std::vector<std::uint8_t> checker(static_cast<std::size_t>(kImageLayerSize) * kImageLayerSize * 4u);
        for (int y = 0; y < kImageLayerSize; ++y) {
            for (int x = 0; x < kImageLayerSize; ++x) {
                const std::size_t i = static_cast<std::size_t>((y * kImageLayerSize + x) * 4);
                const bool left = x < kImageLayerSize / 2;
                checker[i] = left ? 255 : 0;
                checker[i + 1] = left ? 0 : 255;
                checker[i + 2] = 0;
                checker[i + 3] = 255;
            }
        }
        renderer->SetImageLayer(2, checker);
        DisplayList img;
        img.AddRect({0, 0, kW, kH}, {0, 0, 0, 255}, white);
        ShapeSprites sprites(text.Atlas());
        Painter p(img, sprites, white);
        // 64 px wide showing u 0..2: red 0-15, green 16-31, red 32-47, green 48-63.
        p.Image({0, 0, 64, 24}, 0.0f, 2, {0, 0}, {2, 1}, {255, 255, 255, 255});
        // Tint blue-free white at half opacity over black: red becomes ~128.
        p.Image({0, 24, 32, 24}, 0.0f, 2, {0, 0}, {0.5f, 1}, {255, 255, 255, 128});
        // Rounded: radius 12 cuts the corner.
        p.Image({32, 24, 32, 24}, 12.0f, 2, {0, 0}, {0.5f, 1}, {255, 255, 255, 255});
        Expect(renderer->Render(img, text.Atlas(), {0, 0, kW, kH}, kW, kH), "image frame renders");
        auto ip = renderer->ReadCanvas();
        Expect(Near(At(ip, kW, 8, 10), 255, 0, 0), "image: first tile, red half");
        Expect(Near(At(ip, kW, 24, 10), 0, 255, 0), "image: first tile, green half");
        Expect(Near(At(ip, kW, 40, 10), 255, 0, 0), "image: repeats past u = 1");
        Expect(Near(At(ip, kW, 56, 10), 0, 255, 0), "image: second tile, green half");
        const Pixel half = At(ip, kW, 16, 36);
        Expect(half.r > 118 && half.r < 138 && half.g < 6, "image: opacity blends over what's below");
        Expect(Near(At(ip, kW, 33, 25), 0, 0, 0), "image: rounded corner is cut");
        Expect(Near(At(ip, kW, 48, 36), 255, 0, 0), "image: inside the rounded rect is drawn");
    }

    renderer.reset();
    SDL_Quit();
    std::printf("%s\n", failures == 0 ? "ALL PASS" : "FAILURES");
    return failures == 0 ? 0 : 1;
}
