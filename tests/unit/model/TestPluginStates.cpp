#include "rgsdaw/model/PluginStates.h"

#include <doctest/doctest.h>

#include <filesystem>
#include <fstream>

using namespace rgsdaw::model;
namespace fs = std::filesystem;

namespace {

fs::path FreshFolder(const char* name) {
    const fs::path dir = fs::temp_directory_path() / name;
    fs::remove_all(dir);
    fs::create_directories(dir);
    return dir;
}

std::string Binary() {
    std::string b;
    for (int i = 0; i < 1000; ++i) b += static_cast<char>(i & 0xFF); // includes '\n' and '\0'
    return b;
}

} // namespace

TEST_SUITE("model/PluginStates") {

TEST_CASE("file names are keyed by the slot") {
    CHECK(PluginStateFileName(PluginStateOwner::Instrument, 12) == "instrument-12.state");
    CHECK(PluginStateFileName(PluginStateOwner::Insert, 7) == "insert-7.state");
}

TEST_CASE("a state file round-trips binary settings and names its plugin") {
    const PluginState s{"com.example.synth", Binary()};
    const std::string file = EncodePluginStateFile(s);
    CHECK(file.rfind("rgsdaw-plugin-state 1\ncom.example.synth\n", 0) == 0);
    const auto back = DecodePluginStateFile(file);
    REQUIRE(back);
    CHECK(*back == s);
    CHECK(DecodePluginStateFile(EncodePluginStateFile({"x", ""}))->bytes.empty());
}

TEST_CASE("damaged state files are rejected") {
    CHECK(!DecodePluginStateFile(""));
    CHECK(!DecodePluginStateFile("something else\nid\nbytes"));
    CHECK(!DecodePluginStateFile("rgsdaw-plugin-state 1\n"));
    CHECK(!DecodePluginStateFile("rgsdaw-plugin-state 1\n\nbytes")); // no plugin id
}

TEST_CASE("writing replaces the folder's states exactly; reading checks the plugin") {
    const fs::path song = FreshFolder("rgsdaw-plugin-states");
    std::string error;
    std::map<std::string, PluginState> states{
        {"instrument-1.state", {"com.example.synth", Binary()}},
        {"insert-4.state", {"com.example.eq", "eq"}},
    };
    REQUIRE_MESSAGE(WritePluginStates(song, states, error), error);
    CHECK(ReadPluginState(song, "instrument-1.state", "com.example.synth")->bytes == Binary());
    CHECK(ReadPluginState(song, "insert-4.state", "com.example.eq")->bytes == "eq");
    // Another plugin in the slot: the old settings don't apply.
    CHECK(!ReadPluginState(song, "insert-4.state", "com.example.comp"));
    CHECK(!ReadPluginState(song, "insert-9.state", "com.example.eq"));

    // A slot that's gone loses its file; a changed one is replaced.
    states.erase("insert-4.state");
    states["instrument-1.state"].bytes = "new";
    { std::ofstream(song / "plugin-states" / "insert-4.state.tmp") << "leftover"; }
    REQUIRE_MESSAGE(WritePluginStates(song, states, error), error);
    CHECK(!fs::exists(song / "plugin-states" / "insert-4.state"));
    CHECK(!fs::exists(song / "plugin-states" / "insert-4.state.tmp"));
    CHECK(ReadPluginState(song, "instrument-1.state", "com.example.synth")->bytes == "new");

    // No plugins left: no folder.
    REQUIRE_MESSAGE(WritePluginStates(song, {}, error), error);
    CHECK(!fs::exists(song / "plugin-states"));
    fs::remove_all(song);
}

} // TEST_SUITE
