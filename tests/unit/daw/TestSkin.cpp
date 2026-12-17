// Skins: loading, saving, fallback, contrast, and that drawing code takes
// every colour from the skin.

#include "Skin.h"
#include "Theme.h"

#include <doctest/doctest.h>

#include <filesystem>
#include <fstream>
#include <regex>
#include <sstream>

using namespace rgsdaw::app;
using rgsdaw::ui::Color;
namespace fs = std::filesystem;

TEST_SUITE("daw/Skin") {

TEST_CASE("hex colours") {
    CHECK(ParseHexColor("#FF6B3D") == Color{255, 107, 61, 255});
    CHECK(ParseHexColor("#ff6b3d80") == Color{255, 107, 61, 128});
    CHECK_FALSE(ParseHexColor("FF6B3D").has_value());
    CHECK_FALSE(ParseHexColor("#FF6B3").has_value());
    CHECK_FALSE(ParseHexColor("#GG6B3D").has_value());
    CHECK(ColorToHex({255, 107, 61, 255}) == "#FF6B3D");
    CHECK(ColorToHex({1, 2, 3, 4}) == "#01020304");
}

TEST_CASE("every premade skin saves and loads back unchanged") {
    for (const Skin& s : PremadeSkins()) {
        CAPTURE(s.name);
        const SkinLoad loaded = ParseSkin(WriteSkin(s));
        CHECK(loaded.problems.empty());
        CHECK(loaded.skin == s);
    }
}

TEST_CASE("a skin file saves to disk and loads") {
    const fs::path dir = fs::temp_directory_path() / "rgsdaw-skin-test";
    fs::remove_all(dir);
    Skin s = PremadeSkins()[3];
    s.name = "My Skin";
    std::string error;
    REQUIRE(SaveSkinFile(dir / SkinFileName(s.name), s, error));
    CHECK(fs::exists(dir / "my-skin.json"));
    const SkinLoad loaded = LoadSkinFile(dir / "my-skin.json");
    CHECK(loaded.problems.empty());
    CHECK(loaded.skin == s);
    fs::remove_all(dir);
}

TEST_CASE("a partial skin keeps the default for everything it leaves out") {
    const SkinLoad loaded = ParseSkin(R"({"name": "Just Accent", "colors": {"accent": "#00AAFF"}})");
    CHECK(loaded.problems.empty());
    CHECK(loaded.skin.name == "Just Accent");
    CHECK(loaded.skin.accent == Color{0, 170, 255, 255});
    CHECK(loaded.skin.text == DefaultSkin().text);
    CHECK(loaded.skin.rackRowHeight == DefaultSkin().rackRowHeight);
}

TEST_CASE("bad values fall back one by one and say why; nothing throws") {
    const SkinLoad loaded = ParseSkin(R"({
        "name": "Broken",
        "colors": {"text": "white", "accent": "#00AAFF", "channels": ["#112233", 5]},
        "sizes": {"rackRowHeight": -4, "panelRadius": 99, "fontSize": 13, "radiusScale": 9},
        "fonts": {"regular": "../../etc/passwd"},
        "images": {"toolbar": {"source": "texture:grain", "opacity": 3}, "kitchen": {"source": "x.png"}, "mixer": {}}
    })");
    CHECK(loaded.skin.text == DefaultSkin().text);         // bad: default
    CHECK(loaded.skin.accent == Color{0, 170, 255, 255});  // good: kept
    CHECK(loaded.skin.channelColors[0] == Color{0x11, 0x22, 0x33, 255});
    CHECK(loaded.skin.channelColors[1] == DefaultSkin().channelColors[1]);
    CHECK(loaded.skin.rackRowHeight == DefaultSkin().rackRowHeight);
    CHECK(loaded.skin.panelRadius == DefaultSkin().panelRadius);
    CHECK(loaded.skin.fontSize == 13.0f);
    CHECK(loaded.skin.radiusScale == 1.0f);
    CHECK(loaded.skin.fontRegular == DefaultSkin().fontRegular);
    CHECK(loaded.skin.images.count("toolbar") == 1); // kept, with its bad opacity left at the default
    CHECK(loaded.skin.images.at("toolbar").opacity == PanelImage{}.opacity);
    CHECK(loaded.skin.images.count("kitchen") == 0);
    CHECK(loaded.skin.images.count("mixer") == 0);
    CHECK(loaded.problems.size() == 9);
    for (const char* garbage : {"", "[]", "nope", "{\"colors\": 4}", "{\"sizes\": []}"}) {
        const SkinLoad g = ParseSkin(garbage);
        CHECK_FALSE(g.problems.empty());
    }
    CHECK_FALSE(LoadSkinFile("/nonexistent/skin.json").problems.empty());
}

TEST_CASE("every size has sane limits that hold its default; files outside them fall back") {
    for (const SkinSizeField& f : SkinSizeFields()) {
        CAPTURE(f.name);
        CHECK(f.min < f.max);
        CHECK(f.defaultValue >= f.min);
        CHECK(f.defaultValue <= f.max);
        CHECK(DefaultSkin().*f.member == f.defaultValue);
        CHECK(std::string(f.description).size() > 3);
    }
    // fontSize used to slip through a name-based check; now each size has its own limits.
    const SkinLoad big = ParseSkin(R"({"sizes": {"fontSize": 300, "rackRowHeight": 1000}})");
    CHECK(big.skin.fontSize == DefaultSkin().fontSize);
    CHECK(big.skin.rackRowHeight == DefaultSkin().rackRowHeight);
    CHECK(big.problems.size() == 2);
    for (const Skin& s : PremadeSkins()) {
        CAPTURE(s.name);
        for (const SkinSizeField& f : SkinSizeFields()) {
            CHECK(s.*f.member >= f.min);
            CHECK(s.*f.member <= f.max);
        }
    }
}

TEST_CASE("contrast ratio matches WCAG") {
    CHECK(ContrastRatio({0, 0, 0, 255}, {255, 255, 255, 255}) == doctest::Approx(21.0));
    CHECK(ContrastRatio({255, 255, 255, 255}, {255, 255, 255, 255}) == doctest::Approx(1.0));
    CHECK(ContrastRatio({118, 118, 118, 255}, {255, 255, 255, 255}) == doctest::Approx(4.54).epsilon(0.01));
}

TEST_CASE("every premade skin passes the contrast check") {
    CHECK(PremadeSkins().size() >= 5);
    for (const Skin& s : PremadeSkins()) {
        CAPTURE(s.name);
        for (const ContrastIssue& i : CheckContrast(s)) {
            MESSAGE(s.name << ": " << i.foreground << " on " << i.background << " = " << i.ratio << " (needs " << i.minimum << ")");
        }
        CHECK(CheckContrast(s).empty());
    }
}

TEST_CASE("every premade skin tells in-key Piano Roll rows from the rest at a glance") {
    for (const Skin& s : PremadeSkins()) {
        CAPTURE(s.name);
        CHECK(ContrastRatio(s.rowInScale, s.rowOutOfScale) >= 1.25);
        CHECK(ContrastRatio(s.rowRoot, s.rowOutOfScale) >= 1.25);
    }
}

TEST_CASE("a low-contrast skin is caught") {
    Skin s = DefaultSkin();
    s.text = s.panelBody;
    bool found = false;
    for (const ContrastIssue& i : CheckContrast(s)) found = found || (i.foreground == "text" && i.background == "panelBody");
    CHECK(found);
}

TEST_CASE("premade names are protected; file names are safe") {
    CHECK(IsPremade("Default"));
    CHECK(IsPremade("Daylight"));
    CHECK_FALSE(IsPremade("My Skin"));
    CHECK(SkinFileName("My  Cool Skin!") == "my-cool-skin.json");
    CHECK(SkinFileName("../../x") == "x.json");
    CHECK(SkinFileName("") == "skin.json");
}

TEST_CASE("the library lists premade and user skins; user skins save, rename and delete; premade ones don't") {
    const fs::path dir = fs::temp_directory_path() / "rgsdaw-skin-lib";
    fs::remove_all(dir);
    SkinLibrary lib;
    lib.Refresh(dir); // no folder yet: premade only
    CHECK(lib.All().size() == PremadeSkins().size());
    Skin mine = PremadeSkins()[4];
    mine.name = "Tape Deck";
    std::string error;
    REQUIRE(lib.SaveUser(dir, mine, error));
    REQUIRE(lib.Find("Tape Deck") != nullptr);
    CHECK_FALSE(lib.Find("Tape Deck")->premade);
    Skin clash = DefaultSkin(); // saving over a premade name is refused
    CHECK_FALSE(lib.SaveUser(dir, clash, error));
    CHECK_FALSE(lib.RemoveUser("Default", error));
    CHECK_FALSE(lib.RenameUser(dir, "Daylight", "Night", error));
    REQUIRE(lib.RenameUser(dir, "Tape Deck", "Reel to Reel", error));
    CHECK(lib.Find("Tape Deck") == nullptr);
    CHECK(fs::exists(dir / "reel-to-reel.json"));
    CHECK_FALSE(fs::exists(dir / "tape-deck.json"));
    // A broken file still lists, with its problems, and never throws.
    { std::ofstream(dir / "broken.json") << "{ not json"; }
    lib.Refresh(dir);
    const SkinLibrary::Entry* broken = lib.Find("Default"); // the broken file's name falls back to "Default"...
    REQUIRE(broken != nullptr);
    CHECK(broken->premade); // ...but the premade one keeps the name; the file is listed as "broken"
    REQUIRE(lib.Find("broken") != nullptr);
    CHECK_FALSE(lib.Find("broken")->problems.empty());
    REQUIRE(lib.RemoveUser("Reel to Reel", error));
    CHECK(lib.Find("Reel to Reel") == nullptr);
    fs::remove_all(dir);
}

TEST_CASE("switching the active skin takes effect at once") {
    theme::SetActive(PremadeSkins()[2]); // Daylight
    CHECK(theme::Sk().name == "Daylight");
    CHECK(theme::Sk().panelBody == PremadeSkins()[2].panelBody);
    CHECK(theme::PaletteColor(1) == PremadeSkins()[2].channelColors[1]);
    theme::SetActive(DefaultSkin());
    CHECK(theme::Sk().name == "Default");
}

TEST_CASE("RULE: drawing code takes every colour from the skin") {
    // Colour literals are allowed only in the skin files themselves.
    const fs::path dir = fs::path(RGSDAW_SOURCE_DIR) / "apps" / "daw";
    const std::regex literal(R"(ui::Color\s*\{\s*\d|Color\{\s*\d+\s*,\s*\d+\s*,\s*\d+|\{\s*\d{1,3}\s*,\s*\d{1,3}\s*,\s*\d{1,3}\s*,\s*\d{1,3}\s*\})");
    int checked = 0;
    for (const auto& entry : fs::recursive_directory_iterator(dir)) {
        const fs::path p = entry.path();
        if (p.extension() != ".cpp" && p.extension() != ".h") continue;
        if (p.parent_path().filename() == "skin" || p.parent_path().filename() == "layout") continue;
        std::ifstream in(p);
        std::string line;
        int n = 0;
        while (std::getline(in, line)) {
            ++n;
            if (std::regex_search(line, literal) && line.find("colour-picker literal") == std::string::npos) {
                CAPTURE(p.filename().string());
                CAPTURE(n);
                CAPTURE(line);
                CHECK_MESSAGE(false, "colour literal outside the skin");
            }
        }
        ++checked;
    }
    CHECK(checked >= 6);
}

} // TEST_SUITE
