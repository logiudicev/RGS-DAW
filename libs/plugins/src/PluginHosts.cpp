#include "rgsdaw/plugins/PluginHosts.h"

#include "rgsdaw/plugins/Ipc.h"

#include <chrono>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <thread>

#if !defined(_WIN32)
#include <unistd.h> // getuid
#endif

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
        // RGSDAW_WINEDEBUG_TRACE set: Wine logs exception handling (finding why a
        // plugin crash wasn't reported); otherwise Wine stays quiet.
        std::getenv("RGSDAW_WINEDEBUG_TRACE") ? std::string("WINEDEBUG=+seh") : std::string("WINEDEBUG=-all"),
        // No Mono or Gecko install prompts when Wine creates the prefix.
        "WINEDLLOVERRIDES=mscoree,mshtml=",
    };
}

// Runs a program to completion (or kills it after timeoutMs). Returns its
// exit status, or -1 if it didn't start, timed out or crashed.
[[maybe_unused]] int RunAndWait(const std::vector<std::string>& argv, const std::vector<std::string>& env, int timeoutMs,
               std::string* output) {
    ipc::Spawn spawn;
    spawn.argv = argv;
    spawn.env = env;
    spawn.quietStderr = true;
    ipc::Stream out;
    ipc::Native childOut = ipc::kNone;
    std::string error;
    if (output != nullptr) {
        if (!ipc::MakePipeFromChild(out, childOut, error)) return -1;
        spawn.stdoutTo = childOut;
    }
    ipc::Process process;
    const bool started = process.Start(spawn, error);
    ipc::CloseHandle(childOut);
    if (!started) return -1;
    if (output != nullptr) {
        char buffer[256];
        for (long n; (n = out.Read(buffer, sizeof buffer, timeoutMs)) > 0;) output->append(buffer, static_cast<std::size_t>(n));
    }
    if (!process.Wait(timeoutMs)) {
        process.Kill();
        process.Wait(-1);
        return -1;
    }
    return process.Crashed() ? -1 : process.ExitStatus();
}

} // namespace

PluginHosts DefaultPluginHosts(const fs::path& binDir) {
    PluginHosts hosts;
#if defined(_WIN32)
    hosts.native = (binDir / "plughost.exe").string();
    return hosts; // Windows plugins are native here: no bridge
#elif defined(__APPLE__)
    // In the app bundle plughost sits next to the program (Contents/MacOS),
    // while binDir (SDL's base path) is Contents/Resources.
    fs::path dir = binDir;
    if (!dir.has_filename()) dir = dir.parent_path(); // a trailing slash
    if (dir.filename() == "Resources") dir = dir.parent_path() / "MacOS";
    hosts.native = (dir / "plughost").string();
    return hosts; // no Windows plugins on macOS
#else
    hosts.native = (binDir / "plughost").string();
    std::error_code ec;
    if (const fs::path bridge = binDir / "plughost-win.exe.so"; fs::is_regular_file(bridge, ec)) {
        hosts.bridge = bridge.string();
    }
    if (std::string wine = Env("RGSDAW_WINE"); !wine.empty()) {
        hosts.wine = wine;
    } else if (const fs::path bundled = binDir / ".." / "share" / "rgs-daw" / "wine" / "lib" / "wine" / "wine64";
               fs::is_regular_file(bundled, ec)) {
        // The release package's own pinned Wine (packaging/bundle-wine.sh).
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
#endif
}

bool IsWindowsPlugin(const fs::path& plugin) {
    std::error_code ec;
    if (fs::is_directory(plugin, ec)) return fs::is_directory(plugin / "Contents" / "x86_64-win", ec);
    return fs::is_regular_file(plugin, ec) && StartsWithMz(plugin);
}

bool NeedsBridge(const fs::path& plugin) {
#if defined(_WIN32)
    (void)plugin;
    return false; // Windows plugins are native on Windows
#else
    return IsWindowsPlugin(plugin);
#endif
}

HostCommand HostCommandFor(const PluginHosts& hosts, const fs::path& plugin, const std::vector<std::string>& args) {
    HostCommand cmd;
#if defined(__APPLE__)
    if (IsWindowsPlugin(plugin)) {
        cmd.error = "Windows plugins don't run on macOS";
        return cmd;
    }
#endif
    if (!NeedsBridge(plugin)) {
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

std::string PrepareWinePrefix(const PluginHosts& hosts, int timeoutMs) {
    if (!hosts.HasBridge()) return "Windows plugins aren't available in this build";
#if defined(_WIN32) || defined(__APPLE__)
    (void)timeoutMs;
    return "the Windows bridge is for Linux";
#else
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
#endif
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
