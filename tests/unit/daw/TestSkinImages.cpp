// Skin images: built-in textures, decoding, resizing, blur, and where
// images land on a panel.

#include "SkinImages.h"

#include <doctest/doctest.h>

#include <filesystem>
#include <fstream>

using namespace rgsdaw::app;
namespace fs = std::filesystem;

namespace {

int Grey(const std::vector<std::uint8_t>& px, int size, int x, int y) {
    return px[(static_cast<std::size_t>(y) * static_cast<std::size_t>(size) + static_cast<std::size_t>(x)) * 4u];
}

// A valid 2x1 PNG: a red pixel then a blue pixel (made with ImageMagick).
const unsigned char kPng2x1[] = {
    0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A, 0x00, 0x00, 0x00, 0x0D, 0x49, 0x48, 0x44, 0x52, 0x00, 0x00, 0x00,
    0x02, 0x00, 0x00, 0x00, 0x01, 0x08, 0x02, 0x00, 0x00, 0x00, 0x7B, 0x40, 0xE8, 0xDD, 0x00, 0x00, 0x00, 0x20, 0x63,
    0x48, 0x52, 0x4D, 0x00, 0x00, 0x7A, 0x26, 0x00, 0x00, 0x80, 0x84, 0x00, 0x00, 0xFA, 0x00, 0x00, 0x00, 0x80, 0xE8,
    0x00, 0x00, 0x75, 0x30, 0x00, 0x00, 0xEA, 0x60, 0x00, 0x00, 0x3A, 0x98, 0x00, 0x00, 0x17, 0x70, 0x9C, 0xBA, 0x51,
    0x3C, 0x00, 0x00, 0x00, 0x06, 0x62, 0x4B, 0x47, 0x44, 0x00, 0xFF, 0x00, 0xFF, 0x00, 0xFF, 0xA0, 0xBD, 0xA7, 0x93,
    0x00, 0x00, 0x00, 0x07, 0x74, 0x49, 0x4D, 0x45, 0x07, 0xEA, 0x0C, 0x11, 0x02, 0x16, 0x15, 0x24, 0x9F, 0xCA, 0xED,
    0x00, 0x00, 0x00, 0x0F, 0x49, 0x44, 0x41, 0x54, 0x08, 0xD7, 0x63, 0xF8, 0xCF, 0xC0, 0xC0, 0xC0, 0xF0, 0x1F, 0x00,
    0x07, 0x00, 0x01, 0xFF, 0x76, 0xD5, 0xA7, 0x60, 0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4E, 0x44, 0xAE, 0x42, 0x60,
    0x82};

} // namespace

TEST_SUITE("daw/SkinImages") {

TEST_CASE("every built-in texture builds, is opaque, and has texture") {
    for (const char* name : kBuiltInTextures) {
        CAPTURE(name);
        const auto px = BuiltInTexture(name, 128);
        REQUIRE(px.size() == 128u * 128u * 4u);
        int lo = 255, hi = 0;
        bool opaque = true;
        for (std::size_t i = 0; i < px.size(); i += 4) {
            lo = std::min<int>(lo, px[i]);
            hi = std::max<int>(hi, px[i]);
            opaque = opaque && px[i + 3] == 255;
        }
        CHECK(opaque);
        CHECK(hi - lo > 40); // not flat
    }
    CHECK(BuiltInTexture("plaid", 64).empty());
}

TEST_CASE("textures are the same every time (deterministic)") {
    CHECK(BuiltInTexture("noise", 64) == BuiltInTexture("noise", 64));
    CHECK(BuiltInTexture("grain", 64) == BuiltInTexture("grain", 64));
}

TEST_CASE("tiling textures match across their edges") {
    // The noise texture wraps: the last column sits next to the first.
    const int n = 256;
    const auto px = BuiltInTexture("noise", n);
    int worst = 0;
    for (int y = 0; y < n; ++y) worst = std::max(worst, std::abs(Grey(px, n, n - 1, y) - Grey(px, n, 0, y)));
    CHECK(worst < 24);
}

TEST_CASE("resize keeps colours and averages when shrinking") {
    std::vector<std::uint8_t> two{255, 0, 0, 255, 0, 0, 255, 255}; // red, blue
    const auto big = ResizeImage(two, 2, 1, 8, 4);
    CHECK(big[0] > 200);                  // left is red
    CHECK(big[(7) * 4 + 2] > 200);        // right is blue
    std::vector<std::uint8_t> stripes(16 * 16 * 4);
    for (int y = 0; y < 16; ++y)
        for (int x = 0; x < 16; ++x) {
            const std::size_t i = static_cast<std::size_t>((y * 16 + x) * 4);
            stripes[i] = stripes[i + 1] = stripes[i + 2] = (x % 2) ? 255 : 0;
            stripes[i + 3] = 255;
        }
    const auto small = ResizeImage(stripes, 16, 16, 2, 2);
    CHECK(small[0] > 100);
    CHECK(small[0] < 155); // averaged to grey, not aliased to black or white
}

TEST_CASE("blur smooths and keeps the average; wrap keeps tiles seamless") {
    const int n = 32;
    std::vector<std::uint8_t> dot(static_cast<std::size_t>(n * n * 4), 0);
    for (std::size_t i = 3; i < dot.size(); i += 4) dot[i] = 255;
    const std::size_t c = static_cast<std::size_t>((16 * n + 16) * 4);
    dot[c] = 255;
    auto sum = [&](const std::vector<std::uint8_t>& px) { long s = 0; for (std::size_t i = 0; i < px.size(); i += 4) s += px[i]; return s; };
    auto blurred = dot;
    BlurImage(blurred, n, 2, true);
    CHECK(blurred[c] < 255);
    CHECK(Grey(blurred, n, 17, 16) > 0);  // spread to neighbours
    CHECK(sum(blurred) <= sum(dot));
    CHECK(sum(blurred) > sum(dot) / 3);   // integer rounding loses a little, not most
    // A dot at the edge spreads across to the far edge when wrapping.
    std::vector<std::uint8_t> edge(static_cast<std::size_t>(n * n * 4), 0);
    edge[static_cast<std::size_t>((16 * n) * 4)] = 255;
    auto wrapped = edge, clamped = edge;
    BlurImage(wrapped, n, 2, true);
    BlurImage(clamped, n, 2, false);
    CHECK(Grey(wrapped, n, n - 1, 16) > 0);
    CHECK(Grey(clamped, n, n - 1, 16) == 0);
}

TEST_CASE("image files decode; bad ones say why and never crash") {
    const fs::path dir = fs::temp_directory_path() / "rgsdaw-skin-images";
    fs::remove_all(dir);
    fs::create_directories(dir);
    { std::ofstream(dir / "two.png", std::ios::binary).write(reinterpret_cast<const char*>(kPng2x1), sizeof(kPng2x1)); }
    { std::ofstream(dir / "junk.png") << "this is not an image"; }
    { std::ofstream(dir / "empty.png"); }
    std::vector<std::uint8_t> px;
    int w = 0, h = 0;
    std::string error;
    REQUIRE(DecodeImageFile(dir / "two.png", px, w, h, error));
    CHECK(w == 2);
    CHECK(h == 1);
    CHECK(px[0] == 255);
    CHECK(px[6] == 255);
    CHECK_FALSE(DecodeImageFile(dir / "junk.png", px, w, h, error));
    CHECK(error.find("junk.png") != std::string::npos);
    CHECK_FALSE(DecodeImageFile(dir / "empty.png", px, w, h, error));
    CHECK_FALSE(DecodeImageFile(dir / "missing.png", px, w, h, error));

    PanelImage img;
    img.source = "two.png";
    ImageLayer layer = BuildImageLayer(img, dir, 64, error);
    REQUIRE(layer.rgba.size() == 64u * 64u * 4u);
    CHECK_FALSE(layer.tiles);
    CHECK(layer.aspect == doctest::Approx(2.0f));
    img.source = "../two.png";
    CHECK(BuildImageLayer(img, dir / "sub", 64, error).rgba.empty());
    CHECK(error.find("..") != std::string::npos);
    img.source = "texture:dots";
    layer = BuildImageLayer(img, dir, 64, error);
    CHECK(layer.tiles);
    img.source = "texture:nope";
    CHECK(BuildImageLayer(img, dir, 64, error).rgba.empty());
    fs::remove_all(dir);
}

TEST_CASE("tiled textures repeat by position so neighbouring panels line up") {
    ImageLayer tiled;
    tiled.size = 1024;
    tiled.tiles = true;
    PanelImage img;
    const ImageUv a = PanelImageUv(tiled, img, 0, 0, 512, 100, 1.0f);
    CHECK(a.u0 == 0.0f);
    CHECK(a.u1 == doctest::Approx(1.0f)); // 512 px = one tile at 100%
    const ImageUv b = PanelImageUv(tiled, img, 512, 0, 512, 100, 1.0f);
    CHECK(b.u0 == doctest::Approx(a.u1)); // continues where the left panel stopped
    const ImageUv z = PanelImageUv(tiled, img, 0, 0, 512, 100, 2.0f);
    CHECK(z.u1 == doctest::Approx(0.5f)); // texture scales with the UI
}

TEST_CASE("photos cover the panel without stretching") {
    ImageLayer photo;
    photo.size = 1024;
    photo.aspect = 2.0f; // a 2:1 photo
    PanelImage img;
    // A 4:1 panel: full width, half the photo's height, centred.
    ImageUv uv = PanelImageUv(photo, img, 0, 0, 400, 100, 1.0f);
    CHECK(uv.u0 == doctest::Approx(0.0f));
    CHECK(uv.u1 == doctest::Approx(1.0f));
    CHECK(uv.v0 == doctest::Approx(0.25f));
    CHECK(uv.v1 == doctest::Approx(0.75f));
    // A square panel: full height, half the width.
    uv = PanelImageUv(photo, img, 0, 0, 100, 100, 1.0f);
    CHECK(uv.u1 - uv.u0 == doctest::Approx(0.5f));
    CHECK(uv.v1 - uv.v0 == doctest::Approx(1.0f));
    // Zoom 2x: half of that, still centred.
    img.scale = 2.0f;
    uv = PanelImageUv(photo, img, 0, 0, 100, 100, 1.0f);
    CHECK(uv.u1 - uv.u0 == doctest::Approx(0.25f));
    CHECK((uv.u0 + uv.u1) * 0.5f == doctest::Approx(0.5f));
}

} // TEST_SUITE
