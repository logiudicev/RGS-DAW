#pragma once
// Finds CLAP plugins and reads what each file contains, by running
// `plughost --scan <file>` in a separate process with a timeout, so a bad
// plugin can't hang or crash the DAW. Results are cached by path, size and
// modified time, and the scan never runs at startup on the UI thread.

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

#include "rgsdaw/plugins/PluginHosts.h"

namespace rgsdaw::plugins {

struct PluginInfo {
    std::string path;
    std::string id;
    std::string name;
    std::string vendor;
    std::string version;
    std::string features;
};

// True for instruments (CLAP feature "instrument", VST3 category "Instrument").
bool IsInstrument(const PluginInfo& info);

struct ScanFailure {
    std::string path;
    std::string reason; // "timed out", "crashed (signal 11 SIGSEGV)", ...
};

struct ScanResult {
    std::vector<PluginInfo> plugins;
    std::vector<ScanFailure> failures;
    int filesScanned = 0; // not served from the cache
    int filesCached = 0;
};

// $CLAP_PATH entries first, then ~/.clap, /usr/lib/clap, /usr/local/lib/clap;
// then $VST3_PATH, ~/.vst3, /usr/lib/vst3, /usr/local/lib/vst3.
std::vector<std::filesystem::path> DefaultSearchPaths();

// "CLAP" or "VST3", from the file name; "CLAP Win" / "VST3 Win" for Windows plugins.
const char* FormatOf(const std::filesystem::path& file);

// Every *.clap file and *.vst3 bundle under the given folders (two levels deep).
std::vector<std::filesystem::path> FindPluginFiles(const std::vector<std::filesystem::path>& folders);

// Scans `files`, using and updating `cacheFile` (created if missing; an
// empty path disables caching). `progress`, if set, is called after each
// file with the results so far, so one slow plugin doesn't hide the others.
// Each file is scanned by the host that would run it (PluginHosts.h): Linux
// plugins by plughost, Windows plugins by the bridge under Wine.
ScanResult ScanPlugins(const PluginHosts& hosts, const std::vector<std::filesystem::path>& files,
                       const std::filesystem::path& cacheFile, int timeoutMs,
                       const std::function<void(const ScanResult&)>& progress = nullptr);

// ~/.config/rgs-daw/plugin-cache.tsv (XDG_CONFIG_HOME respected).
std::filesystem::path DefaultCacheFile();

} // namespace rgsdaw::plugins
