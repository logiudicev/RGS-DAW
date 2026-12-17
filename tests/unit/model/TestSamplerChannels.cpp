// Sampler channels in the document: adding, naming, parameters (one undo
// step per drag), sampler vs plugin instrument, and the song file.

#include "rgsdaw/model/Controller.h"
#include "rgsdaw/model/Edits.h"
#include "rgsdaw/model/ProjectFile.h"
#include "rgsdaw/model/UndoStack.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <filesystem>

using namespace rgsdaw::model;

namespace {

struct NoServices : AppServices {
    void TogglePlay() override {}
    bool IsPlaying() const override { return false; }
    void OpenPalette() override {}
    void Quit() override {}
    int editors = 0;
    void OpenInstrumentEditor(std::uint32_t) override { ++editors; }
};

} // namespace

TEST_SUITE("model/SamplerChannels") {

TEST_CASE("a sampler channel is named after its sample, in one undo step") {
    NoServices services;
    UndoStack undo;
    Controller controller{undo, services};
    controller.AddSamplerChannel("samples/Kick 01.wav");
    controller.AddSamplerChannel("samples/Kick 01.wav");
    const auto& tracks = undo.Document().tracks;
    REQUIRE(tracks.size() == 2);
    CHECK(tracks[0].name == "Kick 01");
    CHECK(tracks[1].name == "Kick 01 2");
    CHECK(tracks[0].sampler->sample == "samples/Kick 01.wav");
    CHECK(tracks[0].HasInstrument());
    CHECK(tracks[0].PlaysNotes());
    CHECK(tracks[0].SourceLabel() == "Kick 01");
    CHECK(undo.UndoName() == "Add Kick 01 2");
    undo.Undo();
    CHECK(undo.Document().tracks.size() == 1);
    controller.AddSamplerChannel(""); // nothing to play: nothing added
    CHECK(undo.Document().tracks.size() == 1);
}

TEST_CASE("instrument commands work on the sampler: open, remove") {
    NoServices services;
    UndoStack undo;
    Controller controller{undo, services};
    controller.AddSamplerChannel("samples/snare.wav");
    CHECK(controller.Commands().Run("instrument.open_editor"));
    CHECK(services.editors == 1);
    CHECK(controller.Commands().Run("instrument.remove"));
    CHECK_FALSE(undo.Document().tracks[0].sampler.has_value());
    CHECK(undo.UndoName() == "Remove snare from snare");
    CHECK_FALSE(controller.Commands().Run("instrument.remove"));
}

TEST_CASE("a channel has a plugin instrument or a sampler, never both") {
    UndoStack undo;
    Track t;
    t.id = 1;
    t.name = "Keys";
    Project p;
    p.tracks = {t};
    p.nextTrackId = 2;
    undo = UndoStack(p);
    SamplerSettings s;
    s.sample = "samples/piano.wav";
    undo.Do(MakeSetSampler(undo.Document(), 1, s));
    CHECK(undo.UndoName() == "Play Keys with piano");
    undo.Do(MakeSetInstrument(undo.Document(), 1, PluginRef{"/p/s.clap", "s", "Synth"}));
    CHECK_FALSE(undo.Document().tracks[0].sampler.has_value());
    CHECK(undo.Document().tracks[0].instrument.has_value());
    undo.Do(MakeSetSampler(undo.Document(), 1, s));
    CHECK_FALSE(undo.Document().tracks[0].instrument.has_value());
    // An empty sample path is refused.
    SamplerSettings none;
    CHECK(MakeSetSampler(undo.Document(), 1, none) == nullptr);
}

TEST_CASE("a knob drag on the sampler is one undo step") {
    NoServices services;
    UndoStack undo;
    Controller controller{undo, services};
    controller.AddSamplerChannel("samples/hat.wav");
    const std::uint32_t id = undo.Document().tracks[0].id;
    const Project before = undo.Document();
    undo.BreakMerge();
    for (float p = 0.5f; p <= 5.0f; p += 0.5f) undo.Do(MakeSetSamplerParam(undo.Document(), id, "pitch", p, "Pitch", "drag"), true);
    CHECK(undo.Document().tracks[0].sampler->Param("pitch", 0.0f) == 5.0f);
    CHECK(undo.UndoName() == "Set hat Pitch");
    undo.Undo();
    CHECK(undo.Document() == before);
    CHECK(MakeSetSamplerParam(undo.Document(), 99, "pitch", 1.0f, "Pitch") == nullptr);
}

TEST_CASE("the sampler round-trips through the song file; bad ones are reported") {
    Project p;
    Track t;
    t.id = 1;
    t.name = "Kick";
    t.sampler = SamplerSettings{"samples/kick.wav", {{"pitch", -2.0f}, {"oneshot", 0.0f}}};
    Track lib;
    lib.id = 2;
    lib.name = "Clap";
    // An absolute path on this OS (on Windows "/home/..." has no drive, so isn't one).
    lib.sampler = SamplerSettings{(std::filesystem::temp_directory_path() / "clap.wav").string(), {}};
    p.tracks = {t, lib};
    p.nextTrackId = 3;
    const auto r = ParseProjectJson(WriteProjectJson(p));
    REQUIRE(r.errors.empty());
    REQUIRE(r.project);
    CHECK(*r.project == p);

    const auto bad = ParseProjectJson(R"({"schemaVersion":7,"name":"x","nextTrackId":2,"tracks":[
        {"id":1,"name":"A","source":"tone","gainDb":0,"pan":0,"muted":false,
         "sampler":{"sample":"../outside.wav","params":{"pitch":"up"}},
         "instrument":{"path":"/p/s.clap","id":"s","name":"S"}}]})");
    CHECK_FALSE(bad.project);
    auto has = [&](const std::string& path) {
        return std::any_of(bad.errors.begin(), bad.errors.end(), [&](const ProjectError& e) { return e.path == path; });
    };
    CHECK(has("/tracks/0/sampler/sample"));
    CHECK(has("/tracks/0/sampler/params/pitch"));
    CHECK(has("/tracks/0"));
}

} // TEST_SUITE
