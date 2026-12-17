#include "rgsdaw/plugins/PluginHosts.h"

#include <chrono>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <thread>

#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

extern char** environ;

namespace rgsdaw::plugins {

namespace fs = std::filesystem;

namespace {

std::string Env(const char* name) {
    const char* v = std::getenv(name);
    return v != nullptr ? std::string(v) : std::string();
}

bool StartsWithMz(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    char magic[2] = {};
    return in.read(magic, 2) && magic[0] == 'M' && magic[1] == 'Z';
}

std::vector<std::string> WineEnvironment(const PluginHosts& hosts) {
    return {
        "WINEPREFIX=" + hosts.winePrefix,
        "WINEDEBUG=-all",
        // No Mono or Gecko install prompts when Wine creates the prefix.
        "WINEDLLOVERRIDES=mscoree,mshtml=",
    };
}

// Runs a program to completion (or kills it after timeoutMs). Returns its
// exit status as waitpid gives it, or -1 if it didn't start or timed out.
int RunAndWait(const std::vector<std::string>& argv, const std::vector<std::string>& env, int timeoutMs,
               std::string* output) {
    int pipeFds[2] = {-1, -1};
    if (output != nullptr && pipe2(pipeFds, O_CLOEXEC) != 0) return -1;
    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    if (output != nullptr) posix_spawn_file_actions_adddup2(&actions, pipeFds[1], STDOUT_FILENO);
    posix_spawn_file_actions_addopen(&actions, STDERR_FILENO, "/dev/null", O_WRONLY, 0);
    std::vector<std::string> args = argv;
    std::vector<char*> cargv;
    for (std::string& a : args) cargv.push_back(a.data());
    cargv.push_back(nullptr);
    std::vector<std::string> merged = MergeEnvironment(env);
    std::vector<char*> cenv;
    for (std::string& e : merged) cenv.push_back(e.data());
    cenv.push_back(nullptr);
    pid_t pid = -1;
    const int spawned = posix_spawn(&pid, cargv[0], &actions, nullptr, cargv.data(), cenv.data());
    posix_spawn_file_actions_destroy(&actions);
    if (output != nullptr) close(pipeFds[1]);
    if (spawned != 0) {
        if (output != nullptr) close(pipeFds[0]);
        return -1;
    }
    if (output != nullptr) {
        char buffer[256];
        ssize_t n;
        while ((n = read(pipeFds[0], buffer, sizeof(buffer))) > 0) output->append(buffer, static_cast<std::size_t>(n));
        close(pipeFds[0]);
    }
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    int status = 0;
    while (true) {
        const pid_t done = waitpid(pid, &status, WNOHANG);
        if (done == pid) return status;
        if (std::chrono::steady_clock::now() > deadline) {
            kill(pid, SIGKILL);
            waitpid(pid, &status, 0);
            return -1;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
}

} // namespace

PluginHosts DefaultPluginHosts(const fs::path& binDir) {
    PluginHosts hosts;
    hosts.native = (binDir / "plughost").string();
    std::error_code ec;
    if (const fs::path bridge = binDir / "plughost-win.exe.so"; fs::is_regular_file(bridge, ec)) {
        hosts.bridge = bridge.string();
    }
    if (std::string wine = Env("RGSDAW_WINE"); !wine.empty()) {
        hosts.wine = wine;
    } else if (const fs::path bundled = binDir / ".." / "lib" / "rgs-daw" / "wine" / "bin" / "wine64";
               fs::is_regular_file(bundled, ec)) {
        hosts.wine = bundled.lexically_normal().string();
    } else if (fs::is_regular_file("/usr/lib/wine/wine64", ec)) {
        hosts.wine = "/usr/lib/wine/wine64"; // development: the distribution's build of the pinned version
    }
    if (std::string prefix = Env("RGSDAW_WINEPREFIX"); !prefix.empty()) {
        hosts.winePrefix = prefix;
    } else {
        std::string data = Env("XDG_DATA_HOME");
        if (data.empty()) data = Env("HOME") + "/.local/share";
        hosts.winePrefix = data + "/rgs-daw/wine";
    }
    return hosts;
}

bool IsWindowsPlugin(const fs::path& plugin) {
    std::error_code ec;
    if (fs::is_directory(plugin, ec)) return fs::is_directory(plugin / "Contents" / "x86_64-win", ec);
    return fs::is_regular_file(plugin, ec) && StartsWithMz(plugin);
}

HostCommand HostCommandFor(const PluginHosts& hosts, const fs::path& plugin, const std::vector<std::string>& args) {
    HostCommand cmd;
    if (!IsWindowsPlugin(plugin)) {
        cmd.argv.push_back(hosts.native);
    } else if (!hosts.HasBridge()) {
        cmd.error = hosts.bridge.empty() ? "Windows plugins need the Windows bridge, which this build doesn't include"
                                         : "Windows plugins need Wine (" + std::string(kPinnedWineVersion) + "), which wasn't found";
        return cmd;
    } else {
        cmd.argv = {hosts.wine, hosts.bridge};
        cmd.env = WineEnvironment(hosts);
    }
    cmd.argv.insert(cmd.argv.end(), args.begin(), args.end());
    return cmd;
}

std::vector<std::string> MergeEnvironment(const std::vector<std::string>& extra) {
    std::vector<std::string> out;
    auto nameOf = [](const std::string& kv) { return kv.substr(0, kv.find('=')); };
    for (char** e = environ; e != nullptr && *e != nullptr; ++e) {
        const std::string kv = *e;
        bool replaced = false;
        for (const std::string& x : extra) replaced = replaced || nameOf(x) == nameOf(kv);
        if (!replaced) out.push_back(kv);
    }
    out.insert(out.end(), extra.begin(), extra.end());
    return out;
}

std::string PrepareWinePrefix(const PluginHosts& hosts, int timeoutMs) {
    if (!hosts.HasBridge()) return "Windows plugins aren't available in this build";
    // Wine needs the login session's runtime folder; without it it crashes at start.
    if (const fs::path run = "/run/user/" + std::to_string(getuid()); !fs::is_directory(run)) {
        return "Windows plugins need the folder " + run.string() + ", which a desktop login creates";
    }
    std::string version;
    const int vs = RunAndWait({hosts.wine, "--version"}, {}, 10000, &version);
    while (!version.empty() && (version.back() == '\n' || version.back() == '\r')) version.pop_back();
    if (vs != 0) return "cannot run Wine at " + hosts.wine;
    // "wine-9.0" or "wine-9.0 (Ubuntu 9.0~repack-4build3)"
    const bool pinned = version == kPinnedWineVersion || version.rfind(std::string(kPinnedWineVersion) + " ", 0) == 0;
    if (!pinned && Env("RGSDAW_WINE_ANY_VERSION") != "1") {
        return "Windows plugins need " + std::string(kPinnedWineVersion) + ", but " + hosts.wine + " is " + version;
    }
    std::error_code ec;
    if (fs::is_regular_file(fs::path(hosts.winePrefix) / "system.reg", ec)) return {}; // already made
    fs::create_directories(fs::path(hosts.winePrefix).parent_path(), ec);
    const int status = RunAndWait({hosts.wine, "wineboot", "--init"}, WineEnvironment(hosts), timeoutMs, nullptr);
    // Wine's server writes the registry a few seconds after wineboot returns;
    // wait for it to finish (wineserver -w) so the prefix is complete.
    if (const fs::path server = fs::path(hosts.wine).parent_path() / "wineserver"; fs::is_regular_file(server, ec)) {
        RunAndWait({server.string(), "-w"}, WineEnvironment(hosts), timeoutMs, nullptr);
    }
    if (status != 0 || !fs::is_regular_file(fs::path(hosts.winePrefix) / "system.reg", ec)) {
        return "cannot set up the Wine prefix at " + hosts.winePrefix;
    }
    return {};
}

std::vector<fs::path> WindowsSearchPaths(const PluginHosts& hosts) {
    std::vector<fs::path> out;
    if (!hosts.winePrefix.empty()) {
        const fs::path common = fs::path(hosts.winePrefix) / "drive_c" / "Program Files" / "Common Files";
        out.push_back(common / "CLAP");
        out.push_back(common / "VST3");
    }
    const std::string extra = Env("RGSDAW_WIN_PLUGIN_PATH");
    std::size_t start = 0;
    while (start <= extra.size() && !extra.empty()) {
        const std::size_t colon = extra.find(':', start);
        const std::string part = extra.substr(start, colon == std::string::npos ? std::string::npos : colon - start);
        if (!part.empty()) out.emplace_back(part);
        if (colon == std::string::npos) break;
        start = colon + 1;
    }
    return out;
}

} // namespace rgsdaw::plugins
