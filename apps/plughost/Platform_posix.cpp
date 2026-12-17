// Platform layer for the native host: Linux plugins (.so), plain threads.

#include "Platform.h"

#include <clap/ext/gui.h>
#include <pluginterfaces/gui/iplugview.h>

#include <SDL3/SDL.h>

#include <thread>

#include <dlfcn.h>

namespace plughost {

std::unique_ptr<Library> Library::Open(const std::string& path, std::string& error) {
    void* handle = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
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

// A top-level X11 window (XWayland on Wayland), through SDL.
class SdlEditorWindow final : public EditorWindow {
public:
    explicit SdlEditorWindow(SDL_Window* w) : window_(w) {}
    ~SdlEditorWindow() override {
        SDL_DestroyWindow(window_);
        SDL_QuitSubSystem(SDL_INIT_VIDEO);
    }
    std::uintptr_t Handle() const override {
        return static_cast<std::uintptr_t>(
            SDL_GetNumberProperty(SDL_GetWindowProperties(window_), SDL_PROP_WINDOW_X11_WINDOW_NUMBER, 0));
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
    SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "x11"); // plugin GUIs on Linux are X11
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
        error = "the editor window has no X11 id";
        return nullptr;
    }
    return window;
}

const char* ClapWindowApi() { return CLAP_WINDOW_API_X11; }
const char* Vst3PlatformType() { return Steinberg::kPlatformTypeX11EmbedWindowID; }

void InstallCrashHandling() {} // a crash already kills the process with its signal

const char* PlatformName() { return "Linux"; }

} // namespace plughost
