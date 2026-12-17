// "Open this song in the DAW": which folder opens, and the request socket.

#include "OpenRequests.h"

#include <doctest/doctest.h>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <random>
#include <thread>
#include <vector>

using namespace rgsdaw::app;
namespace fs = std::filesystem;

namespace {

struct TempDir {
    fs::path path;
    TempDir() {
        std::random_device rd;
        path = fs::temp_directory_path() / ("rgsdaw-open-" + std::to_string(rd()));
        fs::create_directories(path);
    }
    ~TempDir() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

void Touch(const fs::path& p, const std::string& text = "{}") {
    fs::create_directories(p.parent_path());
    std::ofstream(p) << text;
}

} // namespace

TEST_SUITE("daw/OpenRequests") {

TEST_CASE("a project folder, an exported song folder, or their files open the project") {
    TempDir d;
    const fs::path project = d.path / "projects" / "Titans";
    Touch(project / "project.json");
    const fs::path song = d.path / "music" / "songs" / "titans";
    Touch(song / "song.json");
    Touch(song / "source" / "daw-project.txt", "Exported from RGS-DAW.\nProject folder: " + project.string() + "\n");
    std::string error;
    CHECK(ResolveOpenTarget(project, error) == project);
    CHECK(ResolveOpenTarget(project / "project.json", error) == project);
    CHECK(ResolveOpenTarget(song, error) == project);
    CHECK(ResolveOpenTarget(song / "song.json", error) == project);
}

TEST_CASE("what can't be opened says why") {
    TempDir d;
    std::string error;
    CHECK(!ResolveOpenTarget(d.path / "nope", error));
    CHECK(error.find("isn't a folder") != std::string::npos);
    Touch(d.path / "other" / "song.json"); // made by another DAW
    CHECK(!ResolveOpenTarget(d.path / "other", error));
    CHECK(error.find("wasn't exported from RGS-DAW") != std::string::npos);
    Touch(d.path / "moved" / "song.json");
    Touch(d.path / "moved" / "source" / "daw-project.txt", "Project folder: " + (d.path / "gone").string() + "\n");
    CHECK(!ResolveOpenTarget(d.path / "moved", error));
    CHECK(error.find("isn't there any more") != std::string::npos);
    CHECK(!ResolveOpenTarget(d.path, error));
    CHECK(error.find("neither a project nor a song folder") != std::string::npos);
}

#ifndef _WIN32
TEST_CASE("a second launch hands its request to the running one") {
    TempDir d;
    const fs::path project = d.path / "Titans";
    Touch(project / "project.json");
    const fs::path sock = d.path / "daw.sock";
    std::string error;
    CHECK(SendOpenRequest(sock, project, error) == OpenSend::NoInstance);

    std::mutex m;
    std::vector<fs::path> got;
    {
        OpenServer server;
        REQUIRE_MESSAGE(server.Start(sock, [&](fs::path p) { std::lock_guard l(m); got.push_back(p); }, error), error);
        OpenServer second; // only one may listen
        CHECK(!second.Start(sock, [](fs::path) {}, error));
        CHECK(error.find("another RGS-DAW") != std::string::npos);

        CHECK(SendOpenRequest(sock, project, error) == OpenSend::Taken);
        CHECK(SendOpenRequest(sock, d.path / "nothing", error) == OpenSend::Refused);
        CHECK(error.find("isn't a folder") != std::string::npos);
        std::lock_guard l(m);
        REQUIRE(got.size() == 1);
        CHECK(got[0] == project);
    }
    // Gone with the server: the next launch opens by itself.
    CHECK(!fs::exists(sock));
    CHECK(SendOpenRequest(sock, project, error) == OpenSend::NoInstance);
    // A socket file left by a crash doesn't stop a new server.
    Touch(sock, "");
    OpenServer again;
    CHECK(again.Start(sock, [](fs::path) {}, error));
}
#endif

} // TEST_SUITE
