// User settings: UI zoom and skin, saved per user.

#include "rgsdaw/model/UserSettings.h"

#include <doctest/doctest.h>

#include <cstdio>
#include <filesystem>
#include <fstream>

using namespace rgsdaw::model;
namespace fs = std::filesystem;

TEST_SUITE("model/UserSettings") {

TEST_CASE("save and load round trip") {
    const fs::path file = fs::temp_directory_path() / "rgsdaw-settings-test" / "settings.json";
    fs::remove_all(file.parent_path());
    UserSettings s;
    s.uiZoom = 1.25f;
    s.skin = "midnight";
    std::string error;
    REQUIRE(SaveUserSettings(file, s, error));
    const auto loaded = LoadUserSettings(file);
    CHECK(loaded.problems.empty());
    CHECK(loaded.settings == s);
    fs::remove_all(file.parent_path());
}

TEST_CASE("a missing file gives defaults quietly") {
    const auto loaded = LoadUserSettings(fs::temp_directory_path() / "rgsdaw-no-such-dir" / "settings.json");
    CHECK(loaded.problems.empty());
    CHECK(loaded.settings == UserSettings{});
}

TEST_CASE("bad values fall back one by one, with a message each") {
    auto r = ParseUserSettings(R"({"uiZoom": "big", "skin": "warm"})");
    CHECK(r.settings.uiZoom == 1.0f);
    CHECK(r.settings.skin == "warm");
    CHECK(r.problems.size() == 1);
    r = ParseUserSettings(R"({"uiZoom": 9, "skin": ""})");
    CHECK(r.settings.uiZoom == kMaxUiZoom);
    CHECK(r.settings.skin == "default");
    CHECK(r.problems.size() == 2);
    r = ParseUserSettings("not json {");
    CHECK(r.settings == UserSettings{});
    CHECK(r.problems.size() == 1);
    r = ParseUserSettings(R"({"uiZoom": 0.1})");
    CHECK(r.settings.uiZoom == kMinUiZoom);
}

TEST_CASE("zoom steps go 75 to 200 percent and stop at the ends") {
    CHECK(NextUiZoom(1.0f) == doctest::Approx(1.1f));
    CHECK(PreviousUiZoom(1.0f) == doctest::Approx(0.9f));
    CHECK(NextUiZoom(2.0f) == kMaxUiZoom);
    CHECK(PreviousUiZoom(0.75f) == kMinUiZoom);
    CHECK(NextUiZoom(1.05f) == doctest::Approx(1.1f)); // from between steps
    float z = kMinUiZoom;
    int steps = 0;
    while (z < kMaxUiZoom && steps < 20) {
        z = NextUiZoom(z);
        ++steps;
    }
    CHECK(steps == 7);
}

} // TEST_SUITE

TEST_CASE("user settings: the metronome's on/off and level save and load") {
    UserSettings s;
    s.metronome = true;
    s.metronomeDb = -12.0f;
    const UserSettingsLoad back = ParseUserSettings(WriteUserSettings(s));
    CHECK(back.problems.empty());
    CHECK(back.settings.metronome);
    CHECK(back.settings.metronomeDb == -12.0f);
    // Defaults aren't written; bad values fall back with a note.
    CHECK(WriteUserSettings(UserSettings{}).find("metronome") == std::string::npos);
    const UserSettingsLoad bad = ParseUserSettings(R"({"metronome": "yes", "metronomeDb": 40})");
    CHECK_FALSE(bad.settings.metronome);
    CHECK(bad.settings.metronomeDb == -6.0f);
    CHECK(bad.problems.size() == 2);
}
