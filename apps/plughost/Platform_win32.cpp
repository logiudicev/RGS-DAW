// Platform layer for Windows plugins: native Windows, and the Windows bridge
// on Linux (plughost built with winegcc and run under our pinned Wine).
// Windows plugin DLLs, Windows threads, Win32 editor windows.
//
// In the bridge this is the only plughost file that includes <windows.h>;
// the rest of that host stays POSIX code, which a Winelib program can call
// directly. The two differ only in plugin paths (Z:\ under Wine) and in how
// a crash ends the process (see the __WINE__ blocks).

#include "Platform.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <csignal>
#include <vector>

#ifdef __WINE__
#include <unistd.h>
#endif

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
    // Altered search path: DLLs a plugin ships beside itself load from its own folder.
    HMODULE module = LoadLibraryExW(wide.data(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (module == nullptr) {
#if defined(__WINE__)
        error = "cannot open Windows plugin: " + LastErrorText();
#else
        error = "cannot open plugin: " + LastErrorText();
#endif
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

#ifdef __WINE__
// Our prefix maps drive Z: to the Linux root, as every Wine prefix does by
// default, so /home/me/x.clap is Z:\home\me\x.clap to the plugin.
std::string PluginSidePath(const std::string& path) {
    if (path.size() >= 2 && path[1] == ':') return path; // already a Windows path
    std::string out = "Z:";
    for (char c : path) out += c == '/' ? '\\' : c;
    return out;
}
#else
std::string PluginSidePath(const std::string& path) {
    std::string out = path;
    for (char& c : out) c = c == '/' ? '\\' : c; // a native Windows path, with backslashes
    return out;
}
#endif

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

// A top-level Win32 window the plugin's view becomes a child of. Wine shows
// it as an X11 window (XWayland on Wayland), like the Linux host's.
constexpr const char* kWindowClass = "RgsDawPluginEditor";

LRESULT CALLBACK EditorWindowProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_CLOSE) {
        // Closing is the host's decision (the plugin detaches first): just note the request.
        SetPropA(hwnd, "rgsdaw-close", reinterpret_cast<HANDLE>(1));
        return 0;
    }
    return DefWindowProcA(hwnd, msg, wp, lp);
}

constexpr DWORD kEditorStyle = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;

class Win32EditorWindow final : public EditorWindow {
public:
    explicit Win32EditorWindow(HWND hwnd) : hwnd_(hwnd) {}
    ~Win32EditorWindow() override {
        RemovePropA(hwnd_, "rgsdaw-close");
        DestroyWindow(hwnd_);
        Pump(); // let the destroy messages through
    }
    std::uintptr_t Handle() const override { return reinterpret_cast<std::uintptr_t>(hwnd_); }
    void Resize(int width, int height) override {
        RECT r{0, 0, width, height};
        AdjustWindowRectEx(&r, kEditorStyle, FALSE, 0);
        SetWindowPos(hwnd_, nullptr, 0, 0, r.right - r.left, r.bottom - r.top, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    }
    bool Pump() override {
        // Every window of this thread: ours and the plugin's children (painting, timers, input).
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        return GetPropA(hwnd_, "rgsdaw-close") == nullptr;
    }

private:
    HWND hwnd_;
};

#ifdef __WINE__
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
#else
LONG WINAPI OnUnhandledException(EXCEPTION_POINTERS* info) {
    // End at once with the exception code as the exit code (no Windows Error
    // Reporting dialog), which the DAW reports: "crashed (exception 0x...)".
    TerminateProcess(GetCurrentProcess(), info != nullptr && info->ExceptionRecord != nullptr
                                              ? info->ExceptionRecord->ExceptionCode
                                              : 0xC0000005u);
    return EXCEPTION_EXECUTE_HANDLER;
}
#endif
} // namespace

std::unique_ptr<EditorWindow> EditorWindow::Create(const std::string& title, int width, int height, std::string& error) {
    static const bool registered = [] {
        WNDCLASSA wc{};
        wc.lpfnWndProc = EditorWindowProc;
        wc.hInstance = GetModuleHandleA(nullptr);
        wc.hCursor = LoadCursorA(nullptr, reinterpret_cast<LPCSTR>(IDC_ARROW));
        wc.hbrBackground = reinterpret_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
        wc.lpszClassName = kWindowClass;
        return RegisterClassA(&wc) != 0;
    }();
    if (!registered) {
        error = "cannot open a window: " + LastErrorText();
        return nullptr;
    }
    RECT r{0, 0, width, height};
    AdjustWindowRectEx(&r, kEditorStyle, FALSE, 0);
    const std::vector<WCHAR> wideTitle = Wide(title);
    std::vector<WCHAR> wideClass = Wide(kWindowClass);
    HWND hwnd = CreateWindowExW(0, wideClass.data(), wideTitle.data(), kEditorStyle, CW_USEDEFAULT, CW_USEDEFAULT,
                                r.right - r.left, r.bottom - r.top, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (hwnd == nullptr) {
        error = "cannot open a window: " + LastErrorText();
        return nullptr;
    }
    ShowWindow(hwnd, SW_SHOWNORMAL);
    UpdateWindow(hwnd);
    return std::make_unique<Win32EditorWindow>(hwnd);
}

const char* ClapWindowApi() { return "win32"; }  // CLAP_WINDOW_API_WIN32
const char* Vst3PlatformType() { return "HWND"; } // Steinberg::kPlatformTypeHWND

void InstallCrashHandling() {
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
    SetUnhandledExceptionFilter(OnUnhandledException);
}

const char* PlatformName() { return "Windows"; }

} // namespace plughost
