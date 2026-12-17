// The skin editor's model: HSV colour editing, limits, save naming, and
// skin packages that carry their images.

#include "SkinEditorModel.h"

#include <doctest/doctest.h>

#include <filesystem>
#include <cmath>
#include <fstream>

using namespace rgsdaw::app;
using rgsdaw::ui::Color;
namespace fs = std::filesystem;

TEST_SUITE("daw/SkinEditor") {

TEST_CASE("HSV round trips every 8-bit colour closely") {
    int worst = 0;
    for (int r = 0; r < 256; r += 15)
        for (int g = 0; g < 256; g += 15)
            for (int b = 0; b < 256; b += 15) {
                const Color c{static_cast<std::uint8_t>(r), static_cast<std::uint8_t>(g), static_cast<std::uint8_t>(b), 200};
                const Color back = FromHsv(ToHsv(c), 200);
                worst = std::max({worst, std::abs(back.r - r), std::abs(back.g - g), std::abs(back.b - b)});
                CHECK(back.a == 200);
            }
    CHECK(worst <= 1);
    CHECK(ToHsv({255, 0, 0, 255}).h == doctest::Approx(0.0f));
    CHECK(ToHsv({0, 255, 0, 255}).h == doctest::Approx(120.0f));
    CHECK(ToHsv({0, 0, 255, 255}).h == doctest::Approx(240.0f));
    CHECK(ToHsv({128, 128, 128, 255}).s == 0.0f);
    CHECK(FromHsv({360.0f, 1, 1}, 255) == Color{255, 0, 0, 255}); // hue wraps
}

TEST_CASE("colours: channels first, then every skin colour; edits mark the skin dirty") {
    SkinEditorModel m;
    m.Begin(DefaultSkin(), true);
    CHECK_FALSE(m.Dirty());
    CHECK(m.ColorCount() == 8 + static_cast<int>(SkinColorFields().size()));
    CHECK(m.ColorName(0) == "channels[0]");
    CHECK(m.ColorName(8) == SkinColorFields()[0].name);
    const int accent = m.ColorIndexOf("accent");
    REQUIRE(accent >= 0);
    m.SetColor(accent, {1, 2, 3, 255});
    CHECK(m.Working().accent == Color{1, 2, 3, 255});
    CHECK(m.Dirty());
    CHECK(m.DefaultColor(accent) == DefaultSkin().accent);
    m.SetColor(2, {9, 9, 9, 255});
    CHECK(m.Working().channelColors[2] == Color{9, 9, 9, 255});
    CHECK(m.ColorIndexOf("channels[2]") == 2);
    CHECK(m.ColorIndexOf("nope") == -1);
    m.SetColor(-1, {});                // ignored
    m.SetColor(m.ColorCount(), {});    // ignored
    m.Revert();
    CHECK_FALSE(m.Dirty());
}

TEST_CASE("changing the accent carries the colours made from it, but not ones set apart") {
    SkinEditorModel m;
    m.Begin(DefaultSkin(), true);
    const std::uint8_t softA = m.Working().accentSoft.a;
    m.SetColor(m.ColorIndexOf("accent"), {0, 200, 200, 255});
    CHECK(m.Working().accentSoft == Color{0, 200, 200, softA}); // alpha kept
    CHECK(m.Working().selection.r == 0);
    m.SetColor(m.ColorIndexOf("selection"), {50, 60, 70, 80});  // set apart
    m.SetColor(m.ColorIndexOf("accent"), {200, 0, 0, 255});
    CHECK(m.Working().selection == Color{50, 60, 70, 80});
    CHECK(m.Working().accentSoft.r == 200);
}

TEST_CASE("sizes, radius scale and image settings stay inside their limits") {
    SkinEditorModel m;
    m.Begin(DefaultSkin(), false);
    const auto& f = SkinSizeFields()[2]; // fontSize
    m.SetSize(2, 999.0f);
    CHECK(m.GetSize(2) == f.max);
    m.SetSize(2, -5.0f);
    CHECK(m.GetSize(2) == f.min);
    m.SetSize(2, std::nanf(""));
    CHECK(m.GetSize(2) == f.min);
    m.SetRadiusScale(10.0f);
    CHECK(m.Working().radiusScale == kMaxRadiusScale);
    m.SetImage("toolbar", {"texture:grain", 4.0f, {255, 255, 255, 255}, 500.0f, 0.0f});
    REQUIRE(m.Image("toolbar") != nullptr);
    CHECK(m.Image("toolbar")->opacity == 1.0f);
    CHECK(m.Image("toolbar")->blur == 64.0f);
    CHECK(m.Image("toolbar")->scale == doctest::Approx(0.1f));
    m.SetImage("kitchen", {"texture:grain"}); // not a slot
    CHECK(m.Working().images.count("kitchen") == 0);
    m.SetImage("toolbar", {});                 // empty source removes it
    CHECK(m.Image("toolbar") == nullptr);
}

TEST_CASE("saving a premade skin makes a copy with a fresh name; user skins keep theirs") {
    SkinLibrary lib;
    lib.Refresh({});
    SkinEditorModel m;
    m.Begin(DefaultSkin(), true);
    CHECK(m.SaveName(lib) == "Default copy");
    m.MarkSaved("Default copy");
    CHECK_FALSE(m.EditingPremade());
    CHECK_FALSE(m.Dirty());
    const fs::path dir = fs::temp_directory_path() / "rgsdaw-skin-editor";
    fs::remove_all(dir);
    Skin copy = DefaultSkin();
    copy.name = "Default copy";
    std::string error;
    REQUIRE(lib.SaveUser(dir, copy, error));
    CHECK(UniqueSkinName(lib, "Default") == "Default copy 2");
    m.Begin(copy, false);
    CHECK(m.SaveName(lib) == "Default copy");
    fs::remove_all(dir);
}

TEST_CASE("the contrast warnings follow edits") {
    SkinEditorModel m;
    m.Begin(DefaultSkin(), true);
    CHECK(m.Issues().empty());
    m.SetColor(m.ColorIndexOf("textDim"), m.Working().panelBody);
    CHECK_FALSE(m.Issues().empty());
}

TEST_CASE("base64 round trips and rejects garbage") {
    for (std::size_t n = 0; n < 9; ++n) {
        std::vector<std::uint8_t> bytes;
        for (std::size_t i = 0; i < n; ++i) bytes.push_back(static_cast<std::uint8_t>(i * 37 + 200));
        const auto back = Base64Decode(Base64Encode(bytes));
        REQUIRE(back.has_value());
        CHECK(*back == bytes);
    }
    CHECK(Base64Encode({'M', 'a', 'n'}) == "TWFu");
    CHECK(Base64Encode({'M'}) == "TQ==");
    CHECK_FALSE(Base64Decode("TW!u").has_value());
    CHECK_FALSE(Base64Decode("TQ==TQ").has_value());
}

TEST_CASE("export embeds image files; import writes them into the skin folder and points the skin at them") {
    const fs::path root = fs::temp_directory_path() / "rgsdaw-skin-package";
    fs::remove_all(root);
    const fs::path from = root / "from", to = root / "to";
    fs::create_directories(from / "pics");
    const std::vector<std::uint8_t> png{0x89, 'P', 'N', 'G', 1, 2, 3, 0, 255};
    { std::ofstream(from / "pics" / "wood.png", std::ios::binary).write(reinterpret_cast<const char*>(png.data()), static_cast<std::streamsize>(png.size())); }
    Skin s = PremadeSkins()[4];
    s.name = "Wood Shop";
    s.images["browser"] = {"pics/wood.png", 0.2f, {255, 255, 255, 255}, 2.0f, 1.0f};
    std::string error;
    REQUIRE(ExportSkinPackage(s, from, root / "wood-shop.rgsskin", error));

    std::vector<std::string> problems;
    const auto imported = ImportSkinPackage(root / "wood-shop.rgsskin", to, problems);
    REQUIRE(imported.has_value());
    CHECK(problems.empty());
    CHECK(imported->name == "Wood Shop");
    CHECK(imported->images.at("browser").source == "images/wood-shop/wood.png");
    CHECK(imported->images.at("panels").source == "texture:grain"); // textures pass straight through
    {
        std::ifstream in(to / "images" / "wood-shop" / "wood.png", std::ios::binary); // closed before the folder is removed (Windows)
        const std::vector<std::uint8_t> got((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        CHECK(got == png);
    }

    // Exporting a skin whose image is missing says so.
    fs::remove(from / "pics" / "wood.png");
    CHECK_FALSE(ExportSkinPackage(s, from, root / "again.rgsskin", error));
    CHECK(error.find("wood.png") != std::string::npos);
    fs::remove_all(root);
}

TEST_CASE("import never writes outside the skin folder, and survives bad files") {
    const fs::path root = fs::temp_directory_path() / "rgsdaw-skin-package-bad";
    fs::remove_all(root);
    fs::create_directories(root);
    {
        std::ofstream(root / "evil.rgsskin") << R"({"name": "Evil", "images": {"toolbar": {"source": "../../escape.png"}},
            "embeddedImages": {"../../escape.png": "AAEC"}})";
    }
    std::vector<std::string> problems;
    auto skin = ImportSkinPackage(root / "evil.rgsskin", root / "skins", problems);
    REQUIRE(skin.has_value());
    if (skin->images.count("toolbar")) CHECK(skin->images.at("toolbar").source == "images/evil/escape.png");
    CHECK_FALSE(fs::exists(root / "escape.png"));
    CHECK_FALSE(fs::exists(root.parent_path() / "escape.png"));

    { std::ofstream(root / "junk.rgsskin") << "{{{{"; }
    problems.clear();
    CHECK_FALSE(ImportSkinPackage(root / "junk.rgsskin", root / "skins", problems).has_value());
    CHECK_FALSE(problems.empty());
    { std::ofstream(root / "damaged.rgsskin") << R"({"name": "D", "images": {"mixer": {"source": "a.png"}}, "embeddedImages": {"a.png": "!!!"}})"; }
    problems.clear();
    skin = ImportSkinPackage(root / "damaged.rgsskin", root / "skins", problems);
    REQUIRE(skin.has_value());
    CHECK(skin->images.count("mixer") == 0);
    CHECK_FALSE(problems.empty());
    problems.clear();
    CHECK_FALSE(ImportSkinPackage(root / "missing.rgsskin", root / "skins", problems).has_value());
    fs::remove_all(root);
}

} // TEST_SUITE
