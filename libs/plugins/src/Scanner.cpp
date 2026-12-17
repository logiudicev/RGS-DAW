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

namespace rgsdaw::plugins {

namespace fs = std::filesystem;

namespace {

#if defined(_WIN32)
constexpr char kListSeparator = ';';
#else
constexpr char kListSeparator = ':';
#endif

void AddList(std::vector<fs::path>& paths, const char* env) {
    if (env == nullptr) return;
    std::stringstream list(env);
    std::string entry;
    while (std::getline(list, entry, kListSeparator)) {
        if (!entry.empty()) paths.emplace_back(entry);
    }
}

std::string EnvOr(const char* name, const char* fallback = "") {
    const char* v = std::getenv(name);
    return v != nullptr && *v != '\0' ? std::string(v) : std::string(fallback);
}

} // namespace

// Where each system's plugins are installed (the CLAP and VST3 specs' own
// locations), after $CLAP_PATH and $VST3_PATH.
std::vector<fs::path> DefaultSearchPaths() {
    std::vector<fs::path> paths;
    AddList(paths, std::getenv("CLAP_PATH"));
#if defined(_WIN32)
    const std::string common = EnvOr("COMMONPROGRAMFILES", "C:\\Program Files\\Common Files");
    const std::string local = EnvOr("LOCALAPPDATA");
    paths.push_back(fs::path(common) / "CLAP");
    if (!local.empty()) paths.push_back(fs::path(local) / "Programs" / "Common" / "CLAP");
    AddList(paths, std::getenv("VST3_PATH"));
    paths.push_back(fs::path(common) / "VST3");
    if (!local.empty()) paths.push_back(fs::path(local) / "Programs" / "Common" / "VST3");
#elif defined(__APPLE__)
    const std::string home = EnvOr("HOME");
    if (!home.empty()) paths.push_back(fs::path(home) / "Library" / "Audio" / "Plug-Ins" / "CLAP");
    paths.emplace_back("/Library/Audio/Plug-Ins/CLAP");
    AddList(paths, std::getenv("VST3_PATH"));
    if (!home.empty()) paths.push_back(fs::path(home) / "Library" / "Audio" / "Plug-Ins" / "VST3");
    paths.emplace_back("/Library/Audio/Plug-Ins/VST3");
#else
    const std::string home = EnvOr("HOME");
    if (!home.empty()) paths.push_back(fs::path(home) / ".clap");
    paths.emplace_back("/usr/lib/clap");
    paths.emplace_back("/usr/local/lib/clap");
    AddList(paths, std::getenv("VST3_PATH"));
    if (!home.empty()) paths.push_back(fs::path(home) / ".vst3");
    paths.emplace_back("/usr/lib/vst3");
    paths.emplace_back("/usr/local/lib/vst3");
#endif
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
    if (NeedsBridge(p)) return vst3 ? "VST3 Win" : "CLAP Win";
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
            // A plugin is a file, or a bundle (a folder: VST3 everywhere, CLAP
            // on macOS) whose binary plughost finds inside.
            if ((ext == ".clap" || ext == ".vst3") && it->is_directory(ec)) {
                files.push_back(it->path());
                it.disable_recursion_pending();
                continue;
            }
            if ((ext == ".clap" || ext == ".vst3") && it->is_regular_file(ec)) files.push_back(it->path());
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
#if defined(_WIN32)
        file = path / "Contents" / "x86_64-win" / path.filename();
#elif defined(__APPLE__)
        file = path / "Contents" / "MacOS" / path.stem();
#else
        file = path / "Contents" / (IsWindowsPlugin(path) ? "x86_64-win" : "x86_64-linux") /
               (IsWindowsPlugin(path) ? path.filename().string() : path.stem().string() + ".so");
#endif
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
    ipc::Stream output;
    ipc::Native childOut = ipc::kNone;
    std::string why;
    if (!ipc::MakePipeFromChild(output, childOut, why)) {
        entry.failure = why;
        return;
    }
    ipc::Spawn spawn;
    spawn.argv = cmd.argv;
    spawn.env = cmd.env;
    spawn.stdoutTo = childOut;
    ipc::Process process;
    const bool started = process.Start(spawn, why);
    ipc::CloseHandle(childOut);
    if (!started) {
        entry.failure = "cannot start plugin host: " + why;
        return;
    }

    LineReader reader(output);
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
    output.Close();
    if (!finished) {
        process.Kill(); // never leave a stuck scan process behind
    }
    process.Wait(-1);
    if (timedOut) {
        entry.plugins.clear();
        entry.failure = "timed out after " + std::to_string(timeoutMs / 1000) + " s";
    } else if (process.Crashed()) {
        entry.plugins.clear();
        std::string how = process.HowItEnded(); // "crashed (...)"
        entry.failure = "crashed while scanning" + how.substr(how.find(' '));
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
