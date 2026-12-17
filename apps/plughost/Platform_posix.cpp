// Platform layer for the native host: Linux plugins (.so), plain threads.

#include "Platform.h"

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

void InstallCrashHandling() {} // a crash already kills the process with its signal

const char* PlatformName() { return "Linux"; }

} // namespace plughost
