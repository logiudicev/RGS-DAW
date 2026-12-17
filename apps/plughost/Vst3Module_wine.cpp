// VST3 module loading for the Windows bridge: our own implementation of the
// SDK's VST3::Hosting::Module for Windows plugins under Wine (it replaces the
// SDK's module_linux.cpp in that build).
//
//   bundle:  Name.vst3/Contents/x86_64-win/Name.vst3   (a DLL)
//   legacy:  Name.vst3                                  (the DLL itself)

#include "Platform.h"

#include "pluginterfaces/gui/iplugview.h"
#include "public.sdk/source/vst/hosting/module.h"

#include <string>

#include <sys/stat.h>

// The SDK defines this interface id only in Linux builds (commoniids.cpp);
// plughost's VST3 frame offers the interface in both builds.
namespace Steinberg {
DEF_CLASS_IID(Linux::IRunLoop)
} // namespace Steinberg

namespace VST3::Hosting {

namespace {

// No std::filesystem in the bridge: it is compiled with _WIN32 defined, so
// libstdc++'s headers would lay out std::filesystem::path the Windows way while
// the libstdc++ it links is the Linux one (see bridge/WineBuildFixes.h).
bool IsDirectory(const std::string& p) {
    struct stat st {};
    return stat(p.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}
bool IsFile(const std::string& p) {
    struct stat st {};
    return stat(p.c_str(), &st) == 0 && S_ISREG(st.st_mode);
}
std::string FileName(std::string p) {
    while (p.size() > 1 && p.back() == '/') p.pop_back();
    const auto slash = p.rfind('/');
    return slash == std::string::npos ? p : p.substr(slash + 1);
}
std::string Stem(const std::string& p) {
    std::string name = FileName(p);
    const auto dot = name.rfind('.');
    return dot == std::string::npos || dot == 0 ? name : name.substr(0, dot);
}

// Windows x64 has one calling convention; a Winelib program must ask for it
// explicitly when calling into a Windows DLL.
#define RGSDAW_MS_ABI __attribute__((ms_abi))
using InitDllProc = bool(RGSDAW_MS_ABI*)();
using ExitDllProc = bool(RGSDAW_MS_ABI*)();
using GetFactoryProc = Steinberg::IPluginFactory*(PLUGIN_API*)();

class WineModule final : public Module {
public:
    ~WineModule() noexcept override {
        factory = PluginFactory(nullptr); // release the factory before the DLL goes
        if (exitDll_ != nullptr) exitDll_();
        library_.reset();
    }

protected:
    bool load(const std::string& inPath, std::string& errorDescription) override {
        std::string dll = inPath;
        if (IsDirectory(inPath)) {
            dll = inPath + "/Contents/x86_64-win/" + FileName(inPath);
            if (!IsFile(dll)) {
                errorDescription = "not a Windows VST3 bundle (no Contents/x86_64-win/" + FileName(inPath) + ")";
                return false;
            }
        } else {
            hasBundleStructure = false;
        }
        library_ = plughost::Library::Open(dll, errorDescription);
        if (!library_) return false;
        auto getFactory = reinterpret_cast<GetFactoryProc>(library_->Symbol("GetPluginFactory"));
        if (getFactory == nullptr) {
            errorDescription = "not a VST3 plugin (no GetPluginFactory)";
            return false;
        }
        if (auto initDll = reinterpret_cast<InitDllProc>(library_->Symbol("InitDll")); initDll != nullptr && !initDll()) {
            errorDescription = "the plugin's InitDll failed";
            return false;
        }
        exitDll_ = reinterpret_cast<ExitDllProc>(library_->Symbol("ExitDll"));
        auto* f = getFactory();
        if (f == nullptr) {
            errorDescription = "the plugin returned no factory";
            return false;
        }
        factory = PluginFactory(Steinberg::owned(f));
        name = Stem(inPath);
        path = inPath;
        return true;
    }

private:
    std::unique_ptr<plughost::Library> library_;
    ExitDllProc exitDll_ = nullptr;
};

} // namespace

Module::Ptr Module::create(const std::string& path, std::string& errorDescription) {
    auto module = std::make_shared<WineModule>();
    if (!static_cast<Module&>(*module).load(path, errorDescription)) return nullptr;
    return module;
}

Module::PathList Module::getModulePaths() { return {}; }
Module::SnapshotList Module::getSnapshots(const std::string&) { return {}; }
Optional<std::string> Module::getModuleInfoPath(const std::string&) { return {}; }
bool Module::validateBundleStructure(const std::string&, std::string&) { return true; }

} // namespace VST3::Hosting
