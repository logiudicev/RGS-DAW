#include "OpenRequests.h"

#include <cstdlib>
#include <fstream>
#include <string_view>
#include <system_error>

#ifndef _WIN32
#include <atomic>
#include <cerrno>
#include <cstring>
#include <thread>

#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#endif

namespace rgsdaw::app {

namespace fs = std::filesystem;

std::optional<fs::path> ResolveOpenTarget(const fs::path& given, std::string& error) {
    std::error_code ec;
    fs::path folder = fs::absolute(given, ec);
    if (fs::is_regular_file(folder, ec)) folder = folder.parent_path(); // project.json or song.json named directly
    if (!fs::is_directory(folder, ec)) {
        error = given.string() + " isn't a folder";
        return std::nullopt;
    }
    if (fs::exists(folder / "project.json", ec)) return folder;
    // An exported song folder: its source note names the project.
    const fs::path note = folder / "source" / "daw-project.txt";
    if (fs::exists(folder / "song.json", ec) && fs::exists(note, ec)) {
        std::ifstream in(note);
        std::string line;
        constexpr std::string_view kKey = "Project folder: ";
        while (std::getline(in, line)) {
            if (line.rfind(kKey, 0) == 0) {
                const fs::path project = line.substr(kKey.size());
                if (fs::exists(project / "project.json", ec)) return project;
                error = "the song " + folder.filename().string() + " was exported from " + project.string() + ", which isn't there any more";
                return std::nullopt;
            }
        }
        error = note.string() + " doesn't name a project";
        return std::nullopt;
    }
    if (fs::exists(folder / "song.json", ec)) {
        error = "the song " + folder.filename().string() + " wasn't exported from RGS-DAW, so there's no project to open";
        return std::nullopt;
    }
    error = folder.string() + " is neither a project nor a song folder";
    return std::nullopt;
}

fs::path DefaultOpenSocket() {
    if (const char* forced = std::getenv("RGSDAW_OPEN_SOCKET"); forced != nullptr && *forced) return forced;
#ifndef _WIN32
    if (const char* runtime = std::getenv("XDG_RUNTIME_DIR"); runtime != nullptr && *runtime) return fs::path(runtime) / "rgs-daw.sock";
    return fs::path("/tmp") / ("rgs-daw-" + std::to_string(getuid()) + ".sock");
#else
    return {};
#endif
}

#ifndef _WIN32

namespace {

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0 // macOS: SO_NOSIGPIPE on the socket instead (Socket below)
#endif

// A local stream socket that closes on exec and never raises SIGPIPE.
int Socket() {
    const int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return fd;
    fcntl(fd, F_SETFD, FD_CLOEXEC);
#ifdef SO_NOSIGPIPE
    const int on = 1;
    setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof on);
#endif
    return fd;
}

bool MakeAddress(const fs::path& path, sockaddr_un& addr, std::string& error) {
    const std::string p = path.string();
    std::memset(&addr, 0, sizeof addr);
    addr.sun_family = AF_UNIX;
    if (p.size() >= sizeof addr.sun_path) {
        error = "socket path too long: " + p;
        return false;
    }
    std::memcpy(addr.sun_path, p.c_str(), p.size() + 1);
    return true;
}

// Reads one line (without the newline), waiting up to timeoutMs in total.
bool ReadLine(int fd, std::string& line, int timeoutMs) {
    line.clear();
    char c = 0;
    while (line.size() < 8192) {
        pollfd pfd{fd, POLLIN, 0};
        if (poll(&pfd, 1, timeoutMs) <= 0) return false;
        const ssize_t n = read(fd, &c, 1);
        if (n <= 0) return false;
        if (c == '\n') return true;
        line += c;
    }
    return false;
}

void WriteAll(int fd, const std::string& text) {
    std::size_t sent = 0;
    while (sent < text.size()) {
        // MSG_NOSIGNAL: a peer that already hung up mustn't kill us with SIGPIPE.
        const ssize_t n = send(fd, text.data() + sent, text.size() - sent, MSG_NOSIGNAL);
        if (n <= 0) return;
        sent += static_cast<std::size_t>(n);
    }
}

} // namespace

struct OpenServer::Impl {
    int listenFd = -1;
    int wake[2] = {-1, -1};
    fs::path path;
    std::thread thread;
    std::function<void(fs::path)> onRequest;

    void Run() {
        while (true) {
            pollfd fds[2] = {{listenFd, POLLIN, 0}, {wake[0], POLLIN, 0}};
            if (poll(fds, 2, -1) < 0) {
                if (errno == EINTR) continue;
                return;
            }
            if (fds[1].revents != 0) return; // stopping
            if ((fds[0].revents & POLLIN) == 0) continue;
            const int client = accept(listenFd, nullptr, nullptr);
            if (client < 0) continue;
            fcntl(client, F_SETFD, FD_CLOEXEC);
#ifdef SO_NOSIGPIPE
            const int on = 1;
            setsockopt(client, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof on);
#endif
            std::string line;
            if (ReadLine(client, line, 1000) && line.rfind("open ", 0) == 0) {
                std::string error;
                if (auto project = ResolveOpenTarget(line.substr(5), error)) {
                    WriteAll(client, "ok\n");
                    onRequest(*project);
                } else {
                    WriteAll(client, "error " + error + "\n");
                }
            } else if (!line.empty()) {
                WriteAll(client, "error expected: open <folder>\n");
            }
            close(client);
        }
    }
};

OpenServer::OpenServer() : impl_(std::make_unique<Impl>()) {}

OpenServer::~OpenServer() {
    if (impl_->thread.joinable()) {
        const char b = 1;
        (void)!write(impl_->wake[1], &b, 1);
        impl_->thread.join();
    }
    if (impl_->listenFd >= 0) {
        close(impl_->listenFd);
        std::error_code ec;
        fs::remove(impl_->path, ec);
    }
    for (int fd : impl_->wake) {
        if (fd >= 0) close(fd);
    }
}

bool OpenServer::Start(const fs::path& socketPath, std::function<void(fs::path)> onRequest, std::string& error) {
    sockaddr_un addr{};
    if (!MakeAddress(socketPath, addr, error)) return false;
    // Someone answering there already: another instance has it.
    {
        const int probe = Socket();
        if (probe >= 0 && connect(probe, reinterpret_cast<const sockaddr*>(&addr), sizeof addr) == 0) {
            close(probe);
            error = "another RGS-DAW is running";
            return false;
        }
        if (probe >= 0) close(probe);
    }
    std::error_code ec;
    fs::remove(socketPath, ec); // left over from a crash
    const int fd = Socket();
    if (fd < 0 || bind(fd, reinterpret_cast<const sockaddr*>(&addr), sizeof addr) != 0 || listen(fd, 4) != 0) {
        error = "can't listen on " + socketPath.string() + ": " + std::strerror(errno);
        if (fd >= 0) close(fd);
        return false;
    }
    if (pipe(impl_->wake) != 0) {
        error = std::string("can't make a pipe: ") + std::strerror(errno);
        close(fd);
        return false;
    }
    for (int w : impl_->wake) fcntl(w, F_SETFD, FD_CLOEXEC);
    impl_->listenFd = fd;
    impl_->path = socketPath;
    impl_->onRequest = std::move(onRequest);
    impl_->thread = std::thread([impl = impl_.get()] { impl->Run(); });
    return true;
}

OpenSend SendOpenRequest(const fs::path& socketPath, const fs::path& folder, std::string& error) {
    sockaddr_un addr{};
    if (!MakeAddress(socketPath, addr, error)) return OpenSend::NoInstance;
    const int fd = Socket();
    if (fd < 0) {
        error = std::strerror(errno);
        return OpenSend::NoInstance;
    }
    if (connect(fd, reinterpret_cast<const sockaddr*>(&addr), sizeof addr) != 0) {
        error = "no RGS-DAW running";
        close(fd);
        return OpenSend::NoInstance;
    }
    std::error_code ec;
    WriteAll(fd, "open " + fs::absolute(folder, ec).string() + "\n");
    std::string reply;
    const bool got = ReadLine(fd, reply, 3000);
    close(fd);
    if (!got) {
        error = "the running RGS-DAW didn't answer";
        return OpenSend::Refused;
    }
    if (reply == "ok") return OpenSend::Taken;
    error = reply.rfind("error ", 0) == 0 ? reply.substr(6) : reply;
    return OpenSend::Refused;
}

#else

struct OpenServer::Impl {};
OpenServer::OpenServer() : impl_(std::make_unique<Impl>()) {}
OpenServer::~OpenServer() = default;
bool OpenServer::Start(const fs::path&, std::function<void(fs::path)>, std::string& error) {
    error = "not available on Windows yet";
    return false;
}
OpenSend SendOpenRequest(const fs::path&, const fs::path&, std::string& error) {
    error = "not available on Windows yet";
    return OpenSend::NoInstance;
}

#endif

} // namespace rgsdaw::app
