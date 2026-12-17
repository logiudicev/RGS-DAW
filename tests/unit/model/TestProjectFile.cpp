#include "rgsdaw/model/ProjectFile.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <thread>

using namespace rgsdaw::model;
namespace fs = std::filesystem;

namespace {

Project MakeProject() {
    Project p;
    p.name = "Titans Main Theme";
    Track tone;
    tone.id = 1;
    tone.name = "Click";
    tone.toneHz = 440.0f;
    tone.gainDb = -12.0f;
    Track vocal;
    vocal.id = 2;
    vocal.name = "Vocal";
    vocal.source = TrackSource::Input;
    vocal.inputChannel = 0;
    vocal.gainDb = -3.5f;
    vocal.pan = -0.25f;
    vocal.armed = true;
    vocal.monitoring = true;
    vocal.take = "takes/Vocal-20261216-170000.wav";
    vocal.plugin = PluginRef{"/usr/lib/clap/comp.clap", "com.example.comp", "Comp"};
    Track guitars;
    guitars.id = 3;
    guitars.name = "Guitars";
    guitars.source = TrackSource::Input;
    guitars.stereo = true;
    guitars.muted = true;
    p.tracks = {tone, vocal, guitars};
    p.nextTrackId = 4;
    return p;
}

struct TempDir {
    fs::path path = fs::temp_directory_path() / ("rgsdaw-project-test-" + std::to_string(std::hash<std::thread::id>{}(std::this_thread::get_id())));
    TempDir() { fs::remove_all(path); }
    ~TempDir() { std::error_code ec; fs::remove_all(path, ec); }
};

bool HasErrorAt(const ProjectLoadResult& r, const std::string& path) {
    return std::any_of(r.errors.begin(), r.errors.end(), [&](const ProjectError& e) { return e.path == path; });
}

} // namespace

TEST_SUITE("model/ProjectFile") {

TEST_CASE("every field round-trips through project.json") {
    const Project p = MakeProject();
    const auto result = ParseProjectJson(WriteProjectJson(p));
    REQUIRE_MESSAGE(result.Ok(), (result.errors.empty() ? "" : result.errors[0].path + " " + result.errors[0].message));
    CHECK(*result.project == p);
}

TEST_CASE("writing is deterministic and readable") {
    const std::string text = WriteProjectJson(MakeProject());
    CHECK(text == WriteProjectJson(*ParseProjectJson(text).project));
    CHECK(text.find("\"schemaVersion\": " + std::to_string(kProjectSchemaVersion)) != std::string::npos);
    CHECK(text.find("\"take\": \"takes/Vocal-20261216-170000.wav\"") != std::string::npos);
}

TEST_CASE("save and load through a real folder") {
    TempDir dir;
    std::string error;
    REQUIRE(SaveProject(dir.path / "Song", MakeProject(), error));
    CHECK(fs::exists(dir.path / "Song" / "project.json"));
    CHECK_FALSE(fs::exists(dir.path / "Song" / "project.json.tmp"));
    const auto loaded = LoadProject(dir.path / "Song");
    REQUIRE(loaded.Ok());
    CHECK(*loaded.project == MakeProject());
    CHECK(ListProjects(dir.path) == std::vector<fs::path>{dir.path / "Song"});
}

TEST_CASE("a folder with no project.json reports it") {
    TempDir dir;
    fs::create_directories(dir.path);
    const auto loaded = LoadProject(dir.path);
    REQUIRE(loaded.errors.size() == 1);
    CHECK(loaded.errors[0].path.empty());
}

TEST_CASE("problems are reported with paths, all at once") {
    const auto r = ParseProjectJson(R"({"schemaVersion":1,"name":"","nextTrackId":2,"extra":1,"tracks":[
        {"id":1,"name":"A","source":"mic","gainDb":99,"pan":2,"take":"../outside.wav"},
        {"id":1,"name":"B","source":"tone","gainDb":0,"armed":true}]})");
    CHECK_FALSE(r.Ok());
    CHECK(HasErrorAt(r, "/name"));
    CHECK(HasErrorAt(r, "/extra"));
    CHECK(HasErrorAt(r, "/tracks/0/source"));
    CHECK(HasErrorAt(r, "/tracks/0/gainDb"));
    CHECK(HasErrorAt(r, "/tracks/0/pan"));
    CHECK(HasErrorAt(r, "/tracks/0/take"));
    CHECK(HasErrorAt(r, "/tracks/1/id"));  // duplicate
    CHECK(HasErrorAt(r, "/tracks/1"));     // a tone can't be armed
}

TEST_CASE("a project from a newer version is refused with one clear message") {
    const auto r = ParseProjectJson(R"({"schemaVersion":)" + std::to_string(kProjectSchemaVersion + 1) + R"(,"somethingNew":true})");
    REQUIRE(r.errors.size() == 1);
    CHECK(r.errors[0].message.find("newer") != std::string::npos);
    CHECK(ParseProjectJson("not json").errors.size() == 1);
}

TEST_CASE("take paths must stay inside the project folder") {
    CHECK(IsValidProjectRelativePath("takes/a.wav"));
    CHECK_FALSE(IsValidProjectRelativePath("/home/me/a.wav"));
    CHECK_FALSE(IsValidProjectRelativePath("../a.wav"));
    CHECK_FALSE(IsValidProjectRelativePath("takes\\a.wav"));
    CHECK_FALSE(IsValidProjectRelativePath("C:/a.wav"));
}

TEST_CASE("folder names are made safe on every OS") {
    CHECK(SafeFolderName("Titans Main Theme") == "Titans Main Theme");
    CHECK(SafeFolderName("Riff: v2/final?") == "Riff- v2-final-");
    CHECK(SafeFolderName("   ") == "Untitled");
    CHECK(SafeFolderName("..") == "Untitled");
}

TEST_CASE("a channel's instrument round-trips next to its insert plugin") {
    Project p = MakeProject();
    p.tracks[0].instrument = PluginRef{"/usr/lib/clap/synth.clap", "com.example.synth", "Synth"};
    p.tracks[1].instrument = PluginRef{"/usr/lib/vst3/Keys.vst3", "0123", "Keys"}; // Vocal keeps its Comp insert too
    const auto r = ParseProjectJson(WriteProjectJson(p));
    REQUIRE(r.project);
    CHECK(*r.project == p);
    CHECK(r.project->tracks[0].SourceLabel() == "Synth");
    CHECK(r.project->tracks[1].plugin->name == "Comp");
    CHECK_FALSE(r.project->tracks[2].HasInstrument());
}

TEST_CASE("an instrument with a missing field is reported at its path") {
    const auto r = ParseProjectJson(R"({"schemaVersion":5,"name":"x","nextTrackId":2,"tracks":[
        {"id":1,"name":"Keys","source":"tone","instrument":{"path":"/p/s.clap","name":"S"}}]})");
    CHECK(HasErrorAt(r, "/tracks/0/instrument/id"));
}

} // TEST_SUITE
