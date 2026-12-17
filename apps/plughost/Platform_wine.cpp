// Platform layer for the Windows bridge (plughost built with winegcc and run
// under our pinned Wine): Windows plugin DLLs, Wine-created threads.
//
// This is the only plughost file that includes <windows.h>; the rest of the
// host stays POSIX code, which a Winelib program can call directly.

#include "Platform.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <csignal>
#include <vector>

#include <unistd.h>

namespace plughost {

namespace {

// UTF-8 -> UTF-16 for the wide Windows API.
std::vector<WCHAR> Wide(const std::string& s) {
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    std::vector<WCHAR> out(static_cast<std::size_t>(n > 0 ? n : 1), 0);
    if (n > 0) MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, out.data(), n);
    return out;
}

std::string LastErrorText() {
    const DWORD code = GetLastError();
    char buffer[512] = {};
    const DWORD n = FormatMessageA(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, code, 0, buffer,
                                   sizeof(buffer), nullptr);
    std::string text = n > 0 ? std::string(buffer, n) : "error " + std::to_string(code);
    while (!text.empty() && (text.back() == '\n' || text.back() == '\r' || text.back() == '.')) text.pop_back();
    return text;
}

} // namespace

std::unique_ptr<Library> Library::Open(const std::string& path, std::string& error) {
    const std::vector<WCHAR> wide = Wide(PluginSidePath(path));
    HMODULE module = LoadLibraryW(wide.data());
    if (module == nullptr) {
        error = "cannot open Windows plugin: " + LastErrorText();
        return nullptr;
    }
    std::unique_ptr<Library> lib(new Library());
    lib->handle_ = module;
    return lib;
}

Library::~Library() {
    if (handle_ != nullptr) FreeLibrary(static_cast<HMODULE>(handle_));
}

void* Library::Symbol(const char* name) const {
    return reinterpret_cast<void*>(GetProcAddress(static_cast<HMODULE>(handle_), name));
}

// Our prefix maps drive Z: to the Linux root, as every Wine prefix does by
// default, so /home/me/x.clap is Z:\home\me\x.clap to the plugin.
std::string PluginSidePath(const std::string& path) {
    if (path.size() >= 2 && path[1] == ':') return path; // already a Windows path
    std::string out = "Z:";
    for (char c : path) out += c == '/' ? '\\' : c;
    return out;
}

struct PluginThread::Impl {
    std::function<void()> body;
    HANDLE thread = nullptr;
};

namespace {
DWORD WINAPI PluginThreadMain(LPVOID arg) {
    static_cast<std::function<void()>*>(arg)->operator()();
    return 0;
}
} // namespace

PluginThread::PluginThread() = default;
PluginThread::~PluginThread() { Join(); }

void PluginThread::Start(std::function<void()> body) {
    impl_ = std::make_unique<Impl>();
    impl_->body = std::move(body);
    impl_->thread = CreateThread(nullptr, 0, PluginThreadMain, &impl_->body, 0, nullptr);
}

void PluginThread::Join() {
    if (impl_ && impl_->thread != nullptr) {
        WaitForSingleObject(impl_->thread, INFINITE);
        CloseHandle(impl_->thread);
        impl_->thread = nullptr;
    }
}

bool PluginThread::Joinable() const noexcept { return impl_ && impl_->thread != nullptr; }

namespace {
LONG WINAPI OnUnhandledException(EXCEPTION_POINTERS*) {
    // Die by SIGSEGV, as a Linux plugin host would, so the DAW reports it the
    // same way. Wine has its own SIGSEGV handler; put the default action back
    // first so the kernel ends the process (no Wine crash dialog).
    struct sigaction dfl {};
    dfl.sa_handler = SIG_DFL;
    sigemptyset(&dfl.sa_mask);
    sigaction(SIGSEGV, &dfl, nullptr);
    raise(SIGSEGV);
    _exit(128 + SIGSEGV);
}
} // namespace

void InstallCrashHandling() {
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
    SetUnhandledExceptionFilter(OnUnhandledException);
}

const char* PlatformName() { return "Windows"; }

} // namespace plughost
