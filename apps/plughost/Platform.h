#pragma once
// What differs between platforms in the plugin host (ADR 0011): opening
// plugin binaries, the path a plugin is told it lives at, the threads that
// may call into a plugin, and the editor's top-level window.
//
// Platform_posix.cpp implements this for Linux and macOS; Platform_win32.cpp
// for Windows, both native and under Wine (the Windows bridge on Linux, the
// same host built with winegcc). The control protocol and shared memory go
// through rgsdaw/plugins/Ipc.h; the main loop is HostLoop.cpp (poll) or
// HostLoop_win32.cpp.

// Native Windows (not the Winelib bridge, which is POSIX underneath).
#if defined(_WIN32) && !defined(__WINE__)
#define RGSDAW_PLUGHOST_WIN32 1
#else
#define RGSDAW_PLUGHOST_WIN32 0
#endif

#include <cstdint>
#include <functional>
#include <memory>
#include <string>

namespace plughost {

// A loaded plugin binary (a .so, or a Windows DLL under Wine).
class Library {
public:
    static std::unique_ptr<Library> Open(const std::string& path, std::string& error);
    ~Library();
    Library(const Library&) = delete;
    Library& operator=(const Library&) = delete;
    // The exported symbol, or nullptr.
    void* Symbol(const char* name) const;

private:
    Library() = default;
    void* handle_ = nullptr;
};

// The path to hand to the plugin itself (CLAP's entry init, for example):
// a Windows plugin is given its Windows path (Z:\...), a Linux plugin its own.
std::string PluginSidePath(const std::string& path);

// A thread that calls into the plugin. Under Wine it must be created by Wine:
// Windows code needs the thread's Windows state, which a bare pthread lacks.
class PluginThread {
public:
    PluginThread();
    ~PluginThread();
    PluginThread(const PluginThread&) = delete;
    PluginThread& operator=(const PluginThread&) = delete;
    void Start(std::function<void()> body);
    void Join();
    bool Joinable() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// The top-level window a plugin's editor is embedded in, owned by the host
// process (ADR 0003): an X11 window (SDL) on Linux, a Cocoa window (SDL) on
// macOS, a Win32 window on Windows and under Wine.
// Main thread only.
class EditorWindow {
public:
    static std::unique_ptr<EditorWindow> Create(const std::string& title, int width, int height, std::string& error);
    virtual ~EditorWindow() = default;
    // What the plugin attaches to: the X11 window id, the NSView*, or the HWND.
    virtual std::uintptr_t Handle() const = 0;
    // Client area size, as the plugin asks.
    virtual void Resize(int width, int height) = 0;
    // Handles pending window events; false once the user has asked to close it.
    virtual bool Pump() = 0;
};

// The window type plugins are asked to attach to: CLAP's window API name
// ("x11" / "cocoa" / "win32") and VST3's platform type ("X11EmbedWindowID" /
// "NSView" / "HWND").
const char* ClapWindowApi();
const char* Vst3PlatformType();

// Called first in main: a crashing plugin must end this process at once so the
// DAW sees the crash (under Wine, instead of Wine's crash dialog).
void InstallCrashHandling();

// "Linux" or "Windows": which plugins this host loads (for messages).
const char* PlatformName();

} // namespace plughost
