#include "rgsdaw/model/Commands.h"
#include "rgsdaw/model/Controller.h"

#include <doctest/doctest.h>

#include <set>

using namespace rgsdaw::model;

namespace {

struct FakeServices : AppServices {
    bool playing = false;
    int paletteOpened = 0;
    int quits = 0;
    int chooseCalls = 0;
    int editorCalls = 0;
    int reloadCalls = 0;
    bool needsReload = true;
    void TogglePlay() override { playing = !playing; }
    bool IsPlaying() const override { return playing; }
    void OpenPalette() override { ++paletteOpened; }
    void Quit() override { ++quits; }
    void ChoosePlugin(std::uint32_t) override { ++chooseCalls; }
    bool CanChoosePlugin() const override { return true; }
    void OpenPluginEditor(std::uint32_t) override { ++editorCalls; }
    void ReloadPlugin(std::uint32_t) override { ++reloadCalls; }
    bool PluginNeedsReload(std::uint32_t) const override { return needsReload; }
    void ToggleRecord() override {}
    bool CanRecord() const override { return true; }
    void ChooseInputDevice() override {}
    bool HasAudioInput() const override { return true; }
};

constexpr std::uint32_t kSpace = 0x20u;
constexpr std::uint32_t kUp = 0x40000052u;
constexpr std::uint32_t kDown = 0x40000051u;

// A project with two tracks (one with a plugin) and track 1 selected, so every
// command is enabled.
struct Fixture {
    FakeServices services;
    UndoStack undo;
    Controller controller{undo, services};
    Fixture() {
        controller.AddTrack();
        controller.AddTrack();
        controller.SetPluginForSelected(PluginRef{"/p/gain.clap", "com.test.gain", "Test Gain"});
        controller.Select(undo.Document().tracks.front().id);
        controller.SetPluginForSelected(PluginRef{"/p/gain.clap", "com.test.gain", "Test Gain"});
        // An input track with a take, so arm, monitor and clear-take are enabled too.
        const std::uint32_t id = undo.Document().tracks.front().id;
        undo.Do(MakeSetSource(undo.Document(), id, TrackSource::Input, false, 0));
        undo.Do(MakeSetTake(undo.Document(), id, std::string("/takes/a.wav")));
    }
};

} // namespace

TEST_SUITE("model/Commands") {

TEST_CASE("key labels") {
    CHECK(ToLabel({'z', kModCtrl | kModShift}) == "Ctrl+Shift+Z");
    CHECK(ToLabel({kSpace, kModNone}) == "Space");
    CHECK(ToLabel({kUp, kModShift}) == "Shift+Up");
}

TEST_CASE("registry rejects duplicate ids and duplicate keys") {
    CommandRegistry r;
    CHECK(r.Add({"a.one", "One", {{'a', kModNone}}, false, nullptr, [] {}}));
    CHECK_FALSE(r.Add({"a.one", "Again", {{'b', kModNone}}, false, nullptr, [] {}}));
    CHECK_FALSE(r.Add({"a.two", "Two", {{'a', kModNone}}, false, nullptr, [] {}}));
    CHECK_FALSE(r.Add({"a.three", "No action", {}, true, nullptr, nullptr}));
}

TEST_CASE("disabled commands don't run from keys or the palette") {
    CommandRegistry r;
    int runs = 0;
    r.Add({"x.go", "Go", {{'g', kModNone}}, false, [] { return false; }, [&] { ++runs; }});
    CHECK_FALSE(r.RunKey({'g', kModNone}));
    CHECK_FALSE(r.Run("x.go"));
    CHECK(r.Search("").empty());
    CHECK(runs == 0);
}

TEST_CASE("fuzzy search finds by letters in order and ranks word starts first") {
    CHECK(FuzzyScore("mt", "Mute track").has_value());
    CHECK_FALSE(FuzzyScore("tm", "Mute").has_value());
    CHECK(*FuzzyScore("mute", "Mute or unmute track") > *FuzzyScore("mute", "Command palette mute"));

    Fixture f;
    const auto results = f.controller.Commands().Search("undo");
    REQUIRE_FALSE(results.empty());
    CHECK(results.front()->id == "edit.undo");
    CHECK(f.controller.Commands().Search("plug").size() >= 3);
}

TEST_CASE("RULE: every command has a key or is explicitly palette-only") {
    Fixture f;
    std::set<std::string> ids;
    for (const Command& c : f.controller.Commands().All()) {
        CAPTURE(c.id);
        CHECK_FALSE(c.title.empty());
        CHECK(ids.insert(c.id).second);
        CHECK((!c.keys.empty() || c.paletteOnly));
    }
    CHECK(ids.size() >= 15);
}

TEST_CASE("RULE: every command that changes the document leaves exactly one undo step") {
    // Run each command on a fresh fixture; if the document changed, there must
    // be one new undo step, and undoing it must restore the document exactly.
    Fixture probe;
    for (const Command& c : probe.controller.Commands().All()) {
        if (c.id == "edit.undo" || c.id == "edit.redo") {
            continue; // these move through history rather than adding to it
        }
        Fixture f;
        const Project before = f.undo.Document();
        const auto depth = f.undo.UndoDepth();
        CAPTURE(c.id);
        f.controller.Commands().Run(c.id);
        if (!(f.undo.Document() == before)) {
            CHECK(f.undo.UndoDepth() == depth + 1);
            f.undo.Undo();
            CHECK(f.undo.Document() == before);
        } else {
            CHECK(f.undo.UndoDepth() == depth);
        }
    }
}

TEST_CASE("keys drive the controller") {
    Fixture f;
    auto& cmds = f.controller.Commands();
    const std::uint32_t first = f.undo.Document().tracks[0].id;
    const std::uint32_t second = f.undo.Document().tracks[1].id;

    CHECK(cmds.RunKey({kSpace, kModNone}));
    CHECK(f.services.playing);

    CHECK(cmds.RunKey({'m', kModNone}));
    CHECK(f.undo.Document().FindTrack(first)->muted);

    CHECK(cmds.RunKey({kDown, kModNone}));
    CHECK(f.controller.SelectedTrack() == second);
    CHECK(cmds.RunKey({kUp, kModShift}));
    CHECK(cmds.RunKey({kUp, kModShift}));
    CHECK(f.undo.Document().FindTrack(second)->gainDb == -4.0f);

    CHECK(cmds.RunKey({'z', kModCtrl})); // both nudges undo together
    CHECK(f.undo.Document().FindTrack(second)->gainDb == -6.0f);
    CHECK(cmds.RunKey({'y', kModCtrl}));
    CHECK(f.undo.Document().FindTrack(second)->gainDb == -4.0f);

    CHECK(cmds.RunKey({'k', kModCtrl}));
    CHECK(f.services.paletteOpened == 1);
    CHECK_FALSE(cmds.RunKey({'j', kModNone})); // unbound key
}

TEST_CASE("removing tracks keeps a sensible selection, and undo restores it") {
    Fixture f;
    auto& cmds = f.controller.Commands();
    REQUIRE(f.undo.Document().tracks.size() == 2);
    CHECK(cmds.Run("track.remove"));
    CHECK(f.undo.Document().tracks.size() == 1);
    CHECK(f.controller.SelectedTrack() == f.undo.Document().tracks[0].id);
    CHECK(cmds.Run("track.remove"));
    CHECK(f.undo.Document().tracks.empty());
    CHECK_FALSE(f.controller.SelectedTrack().has_value());
    CHECK_FALSE(cmds.Run("track.mute")); // disabled with no track
    CHECK(cmds.Run("edit.undo"));
    CHECK(f.controller.SelectedTrack().has_value());
}

TEST_CASE("plugin commands are enabled only when they apply") {
    Fixture f;
    auto& cmds = f.controller.Commands();
    CHECK(cmds.Run("plugin.open_editor"));
    CHECK(f.services.editorCalls == 1);
    CHECK(cmds.Run("plugin.reload"));
    f.services.needsReload = false;
    CHECK_FALSE(cmds.Run("plugin.reload"));
    CHECK(cmds.Run("plugin.remove"));
    CHECK_FALSE(f.undo.Document().FindTrack(*f.controller.SelectedTrack())->plugin.has_value());
    CHECK_FALSE(cmds.Run("plugin.open_editor"));
    CHECK(cmds.Run("plugin.choose"));
    CHECK(f.services.chooseCalls == 1);
}

} // TEST_SUITE
