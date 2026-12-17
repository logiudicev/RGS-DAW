#pragma once
// "Open this song in the DAW" (the engine editor's link to us).
//
//   rgs-daw --open <folder>
//
// <folder> is a DAW project folder (has project.json) or a song folder the
// DAW exported (has song.json and source/daw-project.txt naming the project).
// If RGS-DAW is already running, the request goes to it over a local socket
// and the new process exits; the running window comes to the front and opens
// the project. The engine can also connect to the socket itself and send one
// line:
//
//   open <folder>\n        ->  ok\n  |  error <message>\n
//
// The socket is $XDG_RUNTIME_DIR/rgs-daw.sock (or /tmp/rgs-daw-<uid>.sock).
// Not available on Windows yet: there, --open just opens in a new window.

#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>

namespace rgsdaw::app {

// The project folder to open for <given>, or nullopt with a reason.
std::optional<std::filesystem::path> ResolveOpenTarget(const std::filesystem::path& given, std::string& error);

std::filesystem::path DefaultOpenSocket();

// The running instance's side: accepts requests on a background thread and
// hands each folder to onRequest (on that thread). Stops when destroyed.
class OpenServer {
public:
    OpenServer();
    ~OpenServer();
    OpenServer(const OpenServer&) = delete;
    OpenServer& operator=(const OpenServer&) = delete;
    // False if the socket can't be set up (or another instance holds it).
    bool Start(const std::filesystem::path& socketPath, std::function<void(std::filesystem::path)> onRequest,
               std::string& error);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// A second launch's side.
enum class OpenSend { Taken, NoInstance, Refused };
OpenSend SendOpenRequest(const std::filesystem::path& socketPath, const std::filesystem::path& folder, std::string& error);

} // namespace rgsdaw::app
