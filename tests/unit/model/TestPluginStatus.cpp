#include <doctest/doctest.h>

#include "rgsdaw/model/PluginStatus.h"
#include "rgsdaw/model/UserSettings.h"
#include "rgsdaw/model/PluginStates.h"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <set>
#include <string>

using namespace rgsdaw::model;
namespace fs = std::filesystem;

namespace {

fs::path TempFile(const char* name) {
    const fs::path dir = fs::temp_directory_path() / "rgsdaw-plugin-status-test";
    fs::create_directories(dir);
    const fs::path f = dir / name;
    fs::remove(f);
    return f;
}

void WriteText(const fs::path& f, const std::string& text) {
    std::ofstream out(f, std::ios::binary | std::ios::trunc);
    out << text;
}

PluginRef Ref(const char* id, const char* name) { return PluginRef{std::string("/plugins/") + id + ".clap", id, name}; }

} // namespace

TEST_CASE("plugin status: every status has a file key and a label, and keys read back") {
    for (PluginStatus s : {PluginStatus::Untested, PluginStatus::Works, PluginStatus::WorksWithNotes, PluginStatus::Crashes,
                           PluginStatus::Blocked}) {
        CHECK_FALSE(StatusKey(s).empty());
        CHECK_FALSE(StatusLabel(s).empty());
        REQUIRE(StatusFromKey(StatusKey(s)).has_value());
        CHECK(*StatusFromKey(StatusKey(s)) == s);
    }
    CHECK_FALSE(StatusFromKey("fine").has_value());
    CHECK(StatusLabel(PluginStatus::WorksWithNotes) == "Works with notes");
}

TEST_CASE("plugin status list: set, replace, find, and untested with no note removes the entry") {
    PluginStatusList list;
    CHECK(list.StatusOf("com.a") == PluginStatus::Untested);
    list.Set({"com.b", "B", PluginStatus::Works, ""});
    list.Set({"com.a", "A", PluginStatus::Crashes, "dies on load in Wine 9"});
    REQUIRE(list.Entries().size() == 2);
    CHECK(list.Entries()[0].pluginId == "com.a"); // kept sorted
    CHECK(list.StatusOf("com.a") == PluginStatus::Crashes);
    REQUIRE(list.Find("com.a") != nullptr);
    CHECK(list.Find("com.a")->note == "dies on load in Wine 9");

    list.Set({"com.a", "A", PluginStatus::Blocked, ""});
    CHECK(list.Entries().size() == 2);
    CHECK(list.StatusOf("com.a") == PluginStatus::Blocked);

    // A note alone is worth keeping, even untested.
    list.Set({"com.b", "B", PluginStatus::Untested, "try the 2.1 update"});
    CHECK(list.Find("com.b") != nullptr);
    list.Set({"com.b", "B", PluginStatus::Untested, ""});
    CHECK(list.Find("com.b") == nullptr);
    CHECK(list.Entries().size() == 1);
}

TEST_CASE("plugin status file: writes, reads back the same list, and a missing file is an empty list") {
    const fs::path f = TempFile("roundtrip.json");
    PluginStatusList list;
    std::string error;
    REQUIRE(ReadPluginStatusFile(f, list, error)); // missing: fine
    CHECK(list.Entries().empty());

    list.Set({"com.vendor.amp", "Amp Sim", PluginStatus::WorksWithNotes, "GUI opens slowly"});
    list.Set({"com.vendor.drums", "Drums", PluginStatus::Works, ""});
    list.Set({"com.vendor.bad", "", PluginStatus::Blocked, "iLok"});
    REQUIRE(WritePluginStatusFile(f, list, error));
    CHECK_FALSE(fs::exists(f.string() + ".tmp"));

    PluginStatusList back;
    REQUIRE(ReadPluginStatusFile(f, back, error));
    CHECK(back.Entries() == list.Entries());
}

TEST_CASE("plugin status file: bad files say where the problem is") {
    PluginStatusList list;
    std::string error;
    const fs::path f = TempFile("bad.json");

    WriteText(f, "not json");
    CHECK_FALSE(ReadPluginStatusFile(f, list, error));
    CHECK(error.find("not valid JSON") != std::string::npos);

    WriteText(f, R"({"plugins": [{"id": "com.a", "status": "fine"}]})");
    CHECK_FALSE(ReadPluginStatusFile(f, list, error));
    CHECK(error.find("plugins[0]") != std::string::npos);
    CHECK(error.find("status must be") != std::string::npos);

    WriteText(f, R"({"plugins": [{"id": "com.a"}, {"id": "com.a"}]})");
    CHECK_FALSE(ReadPluginStatusFile(f, list, error));
    CHECK(error.find("listed twice") != std::string::npos);

    WriteText(f, R"({"plugins": [{"status": "works"}]})");
    CHECK_FALSE(ReadPluginStatusFile(f, list, error));
    CHECK(error.find("needs an id") != std::string::npos);
}

TEST_CASE("plugin status file: lives next to settings.json") {
    if (DefaultUserSettingsFile().empty()) {
        CHECK(DefaultPluginStatusFile().empty()); // no config folder: nowhere to keep it either
        return;
    }
    CHECK(DefaultPluginStatusFile().filename() == "plugin-status.json");
    CHECK(DefaultPluginStatusFile().parent_path() == DefaultUserSettingsFile().parent_path());
}

TEST_CASE("project check: missing, blocked and crashing plugins are listed with where they sit") {
    Project project;
    Track lead;
    lead.id = 1;
    lead.instrument = Ref("com.synth", "Synth");
    InsertSlot amp;
    amp.id = 4;
    amp.plugin = Ref("com.amp", "Amp");
    InsertSlot eq;
    eq.id = 5;
    eq.effect = "eq";
    lead.inserts = {amp, eq};
    project.tracks.push_back(lead);

    MixerBus bus;
    bus.id = 2;
    InsertSlot verb;
    verb.id = 6;
    verb.plugin = Ref("com.verb", "Verb");
    bus.inserts = {verb};
    project.buses.push_back(bus);

    InsertSlot lim;
    lim.id = 7;
    lim.plugin = Ref("com.lim", "Limiter");
    project.masterInserts = {lim};

    PluginStatusList list;
    list.Set({"com.amp", "Amp", PluginStatus::Blocked, "crashes the bridge"});
    list.Set({"com.lim", "Limiter", PluginStatus::Crashes, ""});
    list.Set({"com.synth", "Synth", PluginStatus::Works, ""});
    list.Set({"com.verb", "Verb", PluginStatus::Crashes, ""}); // but it's not installed: missing wins

    const std::set<std::string> here{"com.synth", "com.amp", "com.lim"};
    const auto issues = CheckProjectPlugins(project, list, [&](const PluginRef& r) { return here.count(r.pluginId) > 0; });
    REQUIRE(issues.size() == 3);

    CHECK(issues[0].kind == PluginIssueKind::Blocked);
    CHECK(issues[0].trackId == 1);
    CHECK(issues[0].insertId == 4u);
    CHECK_FALSE(issues[0].busId.has_value());
    CHECK(issues[0].note == "crashes the bridge");
    CHECK(issues[0].plugin.name == "Amp");

    CHECK(issues[1].kind == PluginIssueKind::Missing);
    CHECK(issues[1].busId == 2u);
    CHECK(issues[1].insertId == 6u);

    CHECK(issues[2].kind == PluginIssueKind::Crashes);
    CHECK(issues[2].trackId == 0);
    CHECK_FALSE(issues[2].busId.has_value());
    CHECK(issues[2].insertId == 7u);

    // A frozen channel plays its audio: its missing or blocked plugins don't count.
    Project frozen = project;
    frozen.tracks[0].frozen = FrozenAudio{"takes/lead-freeze.wav", 0.0, 8.0};
    const auto afterFreeze = CheckProjectPlugins(frozen, list, [&](const PluginRef& r) { return here.count(r.pluginId) > 0; });
    REQUIRE(afterFreeze.size() == 2); // the bus and Master plugins are still needed
    CHECK(afterFreeze[0].busId == 2u);

    // Everything installed and nothing marked: no issues.
    const auto none = CheckProjectPlugins(project, PluginStatusList{}, [](const PluginRef&) { return true; });
    CHECK(none.empty());
}

TEST_CASE("saving plugin settings: a slot whose plugin isn't running keeps what it had") {
    const fs::path folder = fs::temp_directory_path() / "rgsdaw-states-to-save";
    fs::remove_all(folder);
    std::string error;
    // On disk from another machine: the missing plugin's settings, and an old file for a slot that now holds another plugin.
    REQUIRE(WritePluginStates(folder, {{"insert-1.state", {"com.missing", "AMP1"}}, {"insert-2.state", {"com.old", "OLD"}}}, error));
    const std::vector<SlotToSave> slots{
        {"insert-1.state", "com.missing", std::nullopt, std::nullopt},                           // missing here: its file stays
        {"insert-2.state", "com.new", std::nullopt, std::nullopt},                               // another plugin now: no file
        {"insert-3.state", "com.blocked", std::nullopt, PluginState{"com.blocked", "BLK"}},      // blocked: remembered settings
        {"instrument-3.state", "com.synth", PluginState{"com.synth", "LIVE"}, PluginState{"com.synth", "OLDER"}}, // live wins
        {"insert-4.state", "com.x", std::nullopt, PluginState{"com.y", "WRONG"}},                // remembered for another plugin: not kept
    };
    const auto files = StatesToSave(folder, slots);
    REQUIRE(files.size() == 3);
    CHECK(files.at("insert-1.state").bytes == "AMP1");
    CHECK(files.at("insert-3.state").bytes == "BLK");
    CHECK(files.at("instrument-3.state").bytes == "LIVE");
    CHECK(files.count("insert-2.state") == 0);
    CHECK(files.count("insert-4.state") == 0);
    // Writing them keeps the missing plugin's file.
    REQUIRE(WritePluginStates(folder, files, error));
    CHECK(ReadPluginState(folder, "insert-1.state", "com.missing").has_value());
    fs::remove_all(folder);
}
