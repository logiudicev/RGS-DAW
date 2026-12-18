#pragma once
// Which plugin host process runs a plugin, and how it is started.
//
// Plugins built for the system the DAW runs on run in plughost. On Linux,
// Windows plugins (CLAP DLLs and VST3 bundles with Contents/x86_64-win) run in
// plughost-win - the same host built as a Winelib program - under our pinned
// Wine, in the DAW's own Wine prefix, never the user's
// (docs/adr/0003-plugin-hosting.md). On Windows they are native, in
// plughost.exe; macOS has no bridge. All speak the same protocol.

#include <filesystem>
#include <string>
#include <vector>

namespace rgsdaw::plugins {

// The Wine release the bridge is built and tested against. Another version
// is refused (unless RGSDAW_WINE_ANY_VERSION=1) until it passes the tests.
inline constexpr const char* kPinnedWineVersion = "wine-9.0";

struct PluginHosts {
    PluginHosts() = default;
    // Linux plugins only (tests, and builds without the bridge).
    PluginHosts(std::string nativeHost) : native(std::move(nativeHost)) {} // NOLINT: implicit on purpose
    PluginHosts(const char* nativeHost) : native(nativeHost) {}            // NOLINT

    std::string native;     // plughost
    std::string bridge;     // plughost-win.exe.so; empty: no Windows plugins
    std::string wine;       // the Wine loader (wine64)
    std::string winePrefix; // the DAW's own Wine prefix

    bool HasBridge() const { return !bridge.empty() && !wine.empty() && !winePrefix.empty(); }
};

// plughost next to the DAW; the bridge next to it if it was built; Wine from
// $RGSDAW_WINE, else the copy shipped with the DAW
// (<bin>/../share/rgs-daw/wine/lib/wine/wine64, packaging/bundle-wine.sh),
// else /usr/lib/wine/wine64; the prefix in $XDG_DATA_HOME/rgs-daw/wine.
PluginHosts DefaultPluginHosts(const std::filesystem::path& binDir);

// A Windows plugin: a .clap file that is a Windows DLL (starts with "MZ"), or
// a .vst3 bundle with Contents/x86_64-win (or a .vst3 file that is a DLL).
bool IsWindowsPlugin(const std::filesystem::path& plugin);

struct HostCommand {
    std::vector<std::string> argv; // argv[0] is the program to run
    std::vector<std::string> env;  // NAME=value, added to (or replacing) the DAW's environment
    std::string error;             // set when the plugin can't be hosted here
};

// The command that runs the right host for `plugin` with `args` after it
// ("--scan <file>" or "--host 3 4").
HostCommand HostCommandFor(const PluginHosts& hosts, const std::filesystem::path& plugin,
                           const std::vector<std::string>& args);

// Whether `plugin` runs through the Windows bridge: a Windows plugin, on Linux.
bool NeedsBridge(const std::filesystem::path& plugin);

// Creates the Wine prefix if it doesn't exist yet (wineboot; takes seconds
// the first time) and checks the Wine version. Empty on success, else why
// Windows plugins can't be used.
std::string PrepareWinePrefix(const PluginHosts& hosts, int timeoutMs);

// Where Windows plugins are installed in the prefix ("C:\Program Files\Common
// Files\CLAP" and "...\VST3"), then $RGSDAW_WIN_PLUGIN_PATH entries.
std::vector<std::filesystem::path> WindowsSearchPaths(const PluginHosts& hosts);

} // namespace rgsdaw::plugins
