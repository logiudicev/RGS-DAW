// GPU check: renders a known frame offscreen through the real pipeline and
// reads the pixels back. Proves the shaders, the y-orientation, blending,
// scissored partial redraw and text rasterisation all work on this GPU.
// Exits 77 (CTest "skipped") when the machine has no usable GPU device.

#include "rgsdaw/ui/Renderer.h"

#include <SDL3/SDL.h>

#include <cstdio>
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

    renderer.reset();
    SDL_Quit();
    std::printf("%s\n", failures == 0 ? "ALL PASS" : "FAILURES");
    return failures == 0 ? 0 : 1;
}
