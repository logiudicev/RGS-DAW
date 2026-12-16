#include "rgsdaw/model/Controller.h"
#include "rgsdaw/model/UndoStack.h"

#include <doctest/doctest.h>

using namespace rgsdaw::model;

namespace {

struct Services : AppServices {
    int records = 0;
    int deviceChoices = 0;
    void TogglePlay() override {}
    bool IsPlaying() const override { return false; }
    void OpenPalette() override {}
    void Quit() override {}
    void ToggleRecord() override { ++records; }
    bool CanRecord() const override { return true; }
    void ChooseInputDevice() override { ++deviceChoices; }
    bool HasAudioInput() const override { return true; }
};

constexpr std::uint32_t kLeft = 0x40000050u;
constexpr std::uint32_t kRight = 0x4000004fu;

struct Fixture {
    Services services;
    UndoStack undo;
    Controller controller{undo, services};
    Fixture() { controller.AddTrack(); }
    const Track& T() const { return undo.Document().tracks.front(); }
};

} // namespace

TEST_SUITE("model/Recording") {

TEST_CASE("new tracks are centred, unarmed, not monitoring, with no take") {
    Fixture f;
    CHECK(f.T().pan == 0.0f);
    CHECK_FALSE(f.T().armed);
    CHECK_FALSE(f.T().monitoring);
    CHECK_FALSE(f.T().take.has_value());
    CHECK(f.T().SourceLabel() == "Test tone 220 Hz");
}

TEST_CASE("choosing mono input 1, mono input 2 and stereo 1+2") {
    Fixture f;
    auto& cmds = f.controller.Commands();
    CHECK(cmds.RunKey({'1', kModAlt}));
    CHECK(f.T().source == TrackSource::Input);
    CHECK_FALSE(f.T().stereo);
    CHECK(f.T().inputChannel == 0);
    CHECK(f.T().SourceLabel() == "Mono in 1");
    CHECK(cmds.RunKey({'2', kModAlt}));
    CHECK(f.T().inputChannel == 1);
    CHECK(f.T().SourceLabel() == "Mono in 2");
    CHECK(cmds.RunKey({'3', kModAlt}));
    CHECK(f.T().stereo);
    CHECK(f.T().inputChannel == 0);
    CHECK(f.T().SourceLabel() == "Stereo in 1+2");
    CHECK(cmds.Run("edit.undo"));
    CHECK(f.T().SourceLabel() == "Mono in 2");
}

TEST_CASE("S cycles tone, mono 1, mono 2, stereo, and back") {
    Fixture f;
    const char* expected[] = {"Mono in 1", "Mono in 2", "Stereo in 1+2", "Test tone 220 Hz"};
    for (const char* label : expected) {
        f.controller.Commands().RunKey({'s', kModNone});
        CHECK(f.T().SourceLabel() == label);
    }
}

TEST_CASE("arm and monitor only apply to input tracks, and switching to a tone clears them") {
    Fixture f;
    auto& cmds = f.controller.Commands();
    CHECK_FALSE(cmds.Run("track.arm"));     // a tone can't be recorded
    CHECK_FALSE(cmds.Run("track.monitor"));
    cmds.RunKey({'1', kModAlt});
    CHECK(cmds.RunKey({'a', kModNone}));
    CHECK(cmds.RunKey({'i', kModNone}));
    CHECK(f.T().armed);
    CHECK(f.T().monitoring);
    cmds.RunKey({'0', kModAlt});
    CHECK_FALSE(f.T().armed);
    CHECK_FALSE(f.T().monitoring);
    cmds.Run("edit.undo"); // undo restores both along with the source
    CHECK(f.T().armed);
    CHECK(f.T().monitoring);
}

TEST_CASE("pan nudges in 5% steps, clamps, merges into one undo step, and centres") {
    Fixture f;
    auto& cmds = f.controller.Commands();
    for (int i = 0; i < 3; ++i) cmds.RunKey({kLeft, kModShift});
    CHECK(f.T().pan == doctest::Approx(-0.15f));
    const auto depth = f.undo.UndoDepth();
    for (int i = 0; i < 40; ++i) cmds.RunKey({kRight, kModShift});
    CHECK(f.T().pan == 1.0f); // clamped
    CHECK(f.undo.UndoDepth() == depth); // still the same merged step
    CHECK(f.undo.UndoName() == "Pan Track 1 R100");
    CHECK(cmds.RunKey({'c', kModNone}));
    CHECK(f.T().pan == 0.0f);
    CHECK(f.undo.UndoName() == "Pan Track 1 C");
}

TEST_CASE("a take is an undoable change; undo leaves the file alone and clears it from the track") {
    Fixture f;
    f.undo.Do(MakeSetTake(f.undo.Document(), f.T().id, std::string("/takes/track-1.wav")));
    CHECK(f.T().take == std::optional<std::string>("/takes/track-1.wav"));
    CHECK(f.undo.UndoName() == "Record Track 1");
    CHECK(f.controller.Commands().Run("track.clear_take"));
    CHECK_FALSE(f.T().take.has_value());
    f.undo.Undo();
    CHECK(f.T().take.has_value());
}

TEST_CASE("record and input-device commands go to the app") {
    Fixture f;
    CHECK(f.controller.Commands().RunKey({'r', kModCtrl}));
    CHECK(f.services.records == 1);
    CHECK(f.controller.Commands().RunKey({'i', kModCtrl | kModShift}));
    CHECK(f.services.deviceChoices == 1);
}

} // TEST_SUITE
