#pragma once
// What differs between the native plugin host (Linux plugins) and the Windows
// bridge (the same host built with winegcc, loading Windows plugins under our
// pinned Wine): opening plugin binaries, the path a plugin is told it lives
// at, and the threads that may call into a plugin.
//
// Platform_posix.cpp implements this for Linux, Platform_wine.cpp for Wine.
// Everything else in plughost - the control protocol, shared memory, the
// main loop - is the same POSIX code in both, which a Winelib program can use.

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

// Called first in main: a crashing plugin must end this process at once so the
// DAW sees the crash (under Wine, instead of Wine's crash dialog).
void InstallCrashHandling();

// "Linux" or "Windows": which plugins this host loads (for messages).
const char* PlatformName();

} // namespace plughost
