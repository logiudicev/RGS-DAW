#include "rgsdaw/plugins/Scanner.h"

#include "rgsdaw/plugins/PluginHosts.h"

#include "rgsdaw/plugins/Protocol.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <sstream>

#include <csignal>
#include <fcntl.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

extern char** environ;

namespace rgsdaw::plugins {

namespace fs = std::filesystem;

std::vector<fs::path> DefaultSearchPaths() {
    std::vector<fs::path> paths;
    if (const char* env = std::getenv("CLAP_PATH")) {
        std::stringstream list(env);
        std::string entry;
        while (std::getline(list, entry, ':')) {
            if (!entry.empty()) paths.emplace_back(entry);
        }
    }
    if (const char* home = std::getenv("HOME")) {
        paths.push_back(fs::path(home) / ".clap");
    }
    paths.emplace_back("/usr/lib/clap");
    paths.emplace_back("/usr/local/lib/clap");
    // VST3 (Steinberg's Linux locations).
    if (const char* env = std::getenv("VST3_PATH")) {
        std::stringstream list(env);
        std::string entry;
        while (std::getline(list, entry, ':')) {
            if (!entry.empty()) paths.emplace_back(entry);
        }
    }
    if (const char* home = std::getenv("HOME")) {
        paths.push_back(fs::path(home) / ".vst3");
    }
    paths.emplace_back("/usr/lib/vst3");
    paths.emplace_back("/usr/local/lib/vst3");
    return paths;
}

fs::path DefaultCacheFile() {
    fs::path base;
    if (const char* xdg = std::getenv("XDG_CONFIG_HOME"); xdg && *xdg) {
        base = xdg;
    } else if (const char* home = std::getenv("HOME")) {
        base = fs::path(home) / ".config";
    } else {
        return {};
    }
    return base / "rgs-daw" / "plugin-cache.tsv";
}

bool IsInstrument(const PluginInfo& info) {
    std::string f = info.features;
    std::transform(f.begin(), f.end(), f.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return f.find("instrument") != std::string::npos;
}

const char* FormatOf(const fs::path& file) {
    fs::path p = file;
    if (!p.has_filename()) p = p.parent_path(); // trailing slash on a bundle
    const bool vst3 = p.extension() == ".vst3";
    if (IsWindowsPlugin(p)) return vst3 ? "VST3 Win" : "CLAP Win";
    return vst3 ? "VST3" : "CLAP";
}

std::vector<fs::path> FindPluginFiles(const std::vector<fs::path>& folders) {
    std::vector<fs::path> files;
    for (const fs::path& folder : folders) {
        std::error_code ec;
        if (!fs::is_directory(folder, ec)) continue;
        for (fs::recursive_directory_iterator it(folder, fs::directory_options::skip_permission_denied, ec), end;
             it != end; it.increment(ec)) {
            if (ec) break;
            const auto ext = it->path().extension();
            if (ext == ".clap" && it->is_regular_file(ec)) {
                files.push_back(it->path());
            } else if (ext == ".vst3" && it->is_directory(ec)) {
                files.push_back(it->path()); // a bundle: plughost finds the binary inside
                it.disable_recursion_pending();
                continue;
            }
            if (it.depth() >= 2) it.disable_recursion_pending();
        }
    }
    std::sort(files.begin(), files.end());
    files.erase(std::unique(files.begin(), files.end()), files.end());
    return files;
}

namespace {

// Cache line: path, size, mtime, then either "plugin"+fields or "failed"+reason.
struct FileStamp {
    std::uintmax_t size = 0;
    long long mtime = 0;
    bool operator==(const FileStamp&) const = default;
};

FileStamp StampOf(const fs::path& path) {
    std::error_code ec;
    // For a .vst3 bundle, the binary inside is what changes.
    fs::path file = path;
    if (fs::is_directory(path, ec)) {
        file = path / "Contents" / "x86_64-linux" / (path.stem().string() + ".so");
    }
    FileStamp s;
    s.size = fs::file_size(file, ec);
    s.mtime = static_cast<long long>(fs::last_write_time(file, ec).time_since_epoch().count());
    return s;
}

struct CacheEntry {
    FileStamp stamp;
    std::vector<PluginInfo> plugins;
    std::string failure;
};

std::map<std::string, CacheEntry> LoadCache(const fs::path& cacheFile) {
    std::map<std::string, CacheEntry> cache;
    std::ifstream in(cacheFile);
    std::string line;
    while (std::getline(in, line)) {
        const auto f = SplitFields(line);
        if (f.size() < 4) continue;
        CacheEntry& entry = cache[f[0]];
        entry.stamp = {static_cast<std::uintmax_t>(std::strtoull(f[1].c_str(), nullptr, 10)),
                       std::strtoll(f[2].c_str(), nullptr, 10)};
        if (f[3] == "plugin" && f.size() >= 9) {
            entry.plugins.push_back({f[0], f[4], f[5], f[6], f[7], f[8]});
        } else if (f[3] == "failed" && f.size() >= 5) {
            entry.failure = f[4];
        } else if (f[3] == "empty") {
            // a valid file that holds no plugins
        }
    }
    return cache;
}

void SaveCache(const fs::path& cacheFile, const std::map<std::string, CacheEntry>& cache) {
    std::error_code ec;
    fs::create_directories(cacheFile.parent_path(), ec);
    const fs::path temp = cacheFile.string() + ".tmp";
    {
        std::ofstream out(temp, std::ios::trunc);
        for (const auto& [path, entry] : cache) {
            const std::string size = std::to_string(entry.stamp.size);
            const std::string mtime = std::to_string(entry.stamp.mtime);
            if (!entry.failure.empty()) {
                out << JoinFields({path, size, mtime, "failed", entry.failure}) << "\n";
            } else if (entry.plugins.empty()) {
                out << JoinFields({path, size, mtime, "empty"}) << "\n";
            }
            for (const PluginInfo& p : entry.plugins) {
                out << JoinFields({path, size, mtime, "plugin", p.id, p.name, p.vendor, p.version, p.features}) << "\n";
            }
        }
    }
    fs::rename(temp, cacheFile, ec);
}

// Runs plughost --scan <file>; fills entry with plugins or a failure reason.
void ScanOne(const PluginHosts& hosts, const fs::path& file, int timeoutMs, CacheEntry& entry) {
    HostCommand cmd = HostCommandFor(hosts, file, {"--scan", file.string()});
    if (!cmd.error.empty()) {
        entry.failure = cmd.error;
        return;
    }
    int pipeFds[2];
    if (pipe2(pipeFds, O_CLOEXEC) != 0) {
        entry.failure = "cannot create pipe";
        return;
    }
    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_adddup2(&actions, pipeFds[1], STDOUT_FILENO);
    std::vector<char*> argv;
    for (std::string& a : cmd.argv) argv.push_back(a.data());
    argv.push_back(nullptr);
    std::vector<std::string> env = MergeEnvironment(cmd.env);
    std::vector<char*> envp;
    for (std::string& e : env) envp.push_back(e.data());
    envp.push_back(nullptr);
    const std::string exe = cmd.argv[0];
    pid_t pid = -1;
    const int spawned = posix_spawn(&pid, exe.c_str(), &actions, nullptr, argv.data(), envp.data());
    posix_spawn_file_actions_destroy(&actions);
    close(pipeFds[1]);
    if (spawned != 0) {
        close(pipeFds[0]);
        entry.failure = std::string("cannot start plugin host: ") + std::strerror(spawned);
        return;
    }

    LineReader reader(pipeFds[0]);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    bool finished = false;
    bool timedOut = false;
    std::string line;
    while (!finished) {
        const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now()).count();
        if (left <= 0) {
            timedOut = true;
            break;
        }
        if (!reader.ReadLine(line, static_cast<int>(left))) {
            if (reader.Eof()) {
                break; // the scan process closed its output (exited or crashed)
            }
            continue; // poll woke early or was interrupted: check the deadline again
        }
        const auto f = SplitFields(line);
        if (f[0] == "plugin" && f.size() >= 6) {
            entry.plugins.push_back({file.string(), f[1], f[2], f[3], f[4], f.size() >= 6 ? f[5] : ""});
        } else if (f[0] == "error" && f.size() >= 2) {
            entry.failure = f[1];
        } else if (f[0] == "done") {
            finished = true;
        }
    }
    close(pipeFds[0]);
    if (!finished) {
        kill(pid, SIGKILL); // never leave a stuck scan process behind
    }
    int status = 0;
    waitpid(pid, &status, 0);
    if (timedOut) {
        entry.plugins.clear();
        entry.failure = "timed out after " + std::to_string(timeoutMs / 1000) + " s";
    } else if (WIFSIGNALED(status)) {
        entry.plugins.clear();
        entry.failure = "crashed while scanning (signal " + std::to_string(WTERMSIG(status)) + ")";
    } else if (!finished && entry.failure.empty()) {
        entry.failure = "scan ended unexpectedly";
    }
    if (!entry.failure.empty()) {
        entry.plugins.clear();
    }
}

} // namespace

ScanResult ScanPlugins(const PluginHosts& hosts, const std::vector<fs::path>& files,
                       const fs::path& cacheFile, int timeoutMs,
                       const std::function<void(const ScanResult&)>& progress) {
    ScanResult result;
    auto cache = cacheFile.empty() ? std::map<std::string, CacheEntry>{} : LoadCache(cacheFile);
    std::map<std::string, CacheEntry> updated;

    for (const fs::path& file : files) {
        const std::string key = file.string();
        const FileStamp stamp = StampOf(file);
        CacheEntry entry;
        if (auto it = cache.find(key); it != cache.end() && it->second.stamp == stamp) {
            entry = it->second;
            ++result.filesCached;
        } else {
            entry.stamp = stamp;
            ScanOne(hosts, file, timeoutMs, entry);
            ++result.filesScanned;
        }
        if (!entry.failure.empty()) {
            result.failures.push_back({key, entry.failure});
        }
        result.plugins.insert(result.plugins.end(), entry.plugins.begin(), entry.plugins.end());
        updated[key] = std::move(entry);
        if (progress) {
            progress(result);
        }
    }
    if (!cacheFile.empty()) {
        SaveCache(cacheFile, updated);
    }
    return result;
}

} // namespace rgsdaw::plugins
