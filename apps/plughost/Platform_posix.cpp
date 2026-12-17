// Platform layer for the native host on Linux (.so plugins, X11 editor
// windows) and macOS (bundles, Cocoa editor windows); plain threads.

#include "Platform.h"

#include <clap/ext/gui.h>
#include <pluginterfaces/gui/iplugview.h>

#include <SDL3/SDL.h>

#include <thread>

#include <dlfcn.h>

#if defined(__APPLE__)
#include <CoreFoundation/CoreFoundation.h>
#include <objc/message.h>
#include <objc/runtime.h>
#endif

namespace plughost {

namespace {
#if defined(__APPLE__)
// A .clap bundle's binary (Contents/MacOS/<CFBundleExecutable>); a plain file
// is its own binary.
std::string BinaryOf(const std::string& path) {
    CFURLRef url = CFURLCreateFromFileSystemRepresentation(nullptr, reinterpret_cast<const UInt8*>(path.data()),
                                                           static_cast<CFIndex>(path.size()), true);
    if (url == nullptr) return path;
    std::string binary = path;
    if (CFBundleRef bundle = CFBundleCreate(nullptr, url)) {
        if (CFURLRef exe = CFBundleCopyExecutableURL(bundle)) {
            char buffer[4096];
            if (CFURLGetFileSystemRepresentation(exe, true, reinterpret_cast<UInt8*>(buffer), sizeof buffer)) binary = buffer;
            CFRelease(exe);
        }
        CFRelease(bundle);
    }
    CFRelease(url);
    return binary;
}
#else
std::string BinaryOf(const std::string& path) { return path; }
#endif
} // namespace

std::unique_ptr<Library> Library::Open(const std::string& path, std::string& error) {
    void* handle = dlopen(BinaryOf(path).c_str(), RTLD_NOW | RTLD_LOCAL);
    if (handle == nullptr) {
        const char* why = dlerror();
        error = std::string("cannot open plugin: ") + (why != nullptr ? why : path);
        return nullptr;
    }
    std::unique_ptr<Library> lib(new Library());
    lib->handle_ = handle;
    return lib;
}

Library::~Library() {
    if (handle_ != nullptr) dlclose(handle_);
}

void* Library::Symbol(const char* name) const { return dlsym(handle_, name); }

std::string PluginSidePath(const std::string& path) { return path; }

struct PluginThread::Impl {
    std::thread thread;
};

PluginThread::PluginThread() = default;
PluginThread::~PluginThread() { Join(); }

void PluginThread::Start(std::function<void()> body) {
    impl_ = std::make_unique<Impl>();
    impl_->thread = std::thread(std::move(body));
}

void PluginThread::Join() {
    if (impl_ && impl_->thread.joinable()) impl_->thread.join();
}

bool PluginThread::Joinable() const noexcept { return impl_ && impl_->thread.joinable(); }

namespace {

// A top-level window through SDL: X11 on Linux (XWayland on Wayland), Cocoa
// on macOS.
class SdlEditorWindow final : public EditorWindow {
public:
    explicit SdlEditorWindow(SDL_Window* w) : window_(w) {}
    ~SdlEditorWindow() override {
        SDL_DestroyWindow(window_);
        SDL_QuitSubSystem(SDL_INIT_VIDEO);
    }
    std::uintptr_t Handle() const override {
#if defined(__APPLE__)
        // The window's content NSView, which the plugin adds its view to.
        void* window = SDL_GetPointerProperty(SDL_GetWindowProperties(window_), SDL_PROP_WINDOW_COCOA_WINDOW_POINTER, nullptr);
        if (window == nullptr) return 0;
        using Send = void* (*)(void*, SEL);
        void* view = reinterpret_cast<Send>(objc_msgSend)(window, sel_registerName("contentView"));
        return reinterpret_cast<std::uintptr_t>(view);
#else
        return static_cast<std::uintptr_t>(
            SDL_GetNumberProperty(SDL_GetWindowProperties(window_), SDL_PROP_WINDOW_X11_WINDOW_NUMBER, 0));
#endif
    }
    void Resize(int width, int height) override { SDL_SetWindowSize(window_, width, height); }
    bool Pump() override {
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            if (e.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED || e.type == SDL_EVENT_QUIT) return false;
        }
        return true;
    }

private:
    SDL_Window* window_;
};

} // namespace

std::unique_ptr<EditorWindow> EditorWindow::Create(const std::string& title, int width, int height, std::string& error) {
#if defined(__APPLE__)
    SDL_SetHint(SDL_HINT_MAC_BACKGROUND_APP, "1"); // the editor window, but no Dock icon for the host
#else
    SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "x11"); // plugin GUIs on Linux are X11
#endif
    if (!SDL_InitSubSystem(SDL_INIT_VIDEO)) {
        error = std::string("cannot open a window: ") + SDL_GetError();
        return nullptr;
    }
    SDL_Window* w = SDL_CreateWindow(title.c_str(), width, height, 0);
    if (w == nullptr) {
        error = std::string("cannot open a window: ") + SDL_GetError();
        SDL_QuitSubSystem(SDL_INIT_VIDEO);
        return nullptr;
    }
    auto window = std::make_unique<SdlEditorWindow>(w);
    if (window->Handle() == 0) {
#if defined(__APPLE__)
        error = "the editor window has no content view";
#else
        error = "the editor window has no X11 id";
#endif
        return nullptr;
    }
    SDL_RaiseWindow(w);
    return window;
}

#if defined(__APPLE__)
const char* ClapWindowApi() { return CLAP_WINDOW_API_COCOA; }
const char* Vst3PlatformType() { return Steinberg::kPlatformTypeNSView; }
#else
const char* ClapWindowApi() { return CLAP_WINDOW_API_X11; }
const char* Vst3PlatformType() { return Steinberg::kPlatformTypeX11EmbedWindowID; }
#endif

void InstallCrashHandling() {} // a crash already kills the process with its signal

#if defined(__APPLE__)
const char* PlatformName() { return "macOS"; }
#else
const char* PlatformName() { return "Linux"; }
#endif

} // namespace plughost
