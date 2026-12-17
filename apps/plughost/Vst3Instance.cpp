// VST3 plugins in plughost, using the Steinberg VST3 SDK hosting helpers (MIT).

#include "PluginInstance.h"
#include "Platform.h"

#include "rgsdaw/plugins/Protocol.h"

#include "pluginterfaces/gui/iplugview.h"
#include "pluginterfaces/vst/ivstaudioprocessor.h"
#include "pluginterfaces/vst/ivstcomponent.h"
#include "pluginterfaces/vst/ivsteditcontroller.h"
#include "pluginterfaces/vst/ivstmessage.h"
#include "public.sdk/source/common/memorystream.h"
#include "public.sdk/source/vst/hosting/connectionproxy.h"
#include "public.sdk/source/vst/hosting/eventlist.h"
#include "public.sdk/source/vst/hosting/hostclasses.h"
#include "public.sdk/source/vst/hosting/module.h"
#include "public.sdk/source/vst/hosting/parameterchanges.h"
#include "public.sdk/source/vst/hosting/plugprovider.h"

#include <algorithm>
#include <cstdio>
#include <map>

#include <poll.h>

// VST3 interfaces are COM-style: lifetime goes through release(), so they
// have no virtual destructors by design.
#pragma GCC diagnostic ignored "-Wnon-virtual-dtor"

namespace plughost {

namespace {

using namespace Steinberg;
using rgsdaw::plugins::JoinFields;

// The host application object every plugin gets as its context.
Vst::HostApplication& HostApp() {
    static Vst::HostApplication* app = [] {
        auto* a = new Vst::HostApplication();
        Vst::PluginContextFactory::instance().setPluginContext(a);
        return a;
    }();
    return *app;
}

// IPlugFrame plus the Linux run loop, mapped onto HostLoop. Owned by the
// instance; reference counting is a no-op.
class Frame final : public IPlugFrame, public Linux::IRunLoop {
public:
    Frame(HostLoop& loop, std::function<void(int, int)> onResize) : loop_(loop), onResize_(std::move(onResize)) {}
    ~Frame() {
        for (const auto& [handler, fd] : fdHandlers_) loop_.RemoveFd(fd);
        for (const auto& [handler, id] : timers_) loop_.RemoveTimer(id);
    }

    tresult PLUGIN_API queryInterface(const TUID iid, void** obj) override {
        if (FUnknownPrivate::iidEqual(iid, IPlugFrame::iid) || FUnknownPrivate::iidEqual(iid, FUnknown::iid)) {
            *obj = static_cast<IPlugFrame*>(this);
            return kResultOk;
        }
        if (FUnknownPrivate::iidEqual(iid, Linux::IRunLoop::iid)) {
            *obj = static_cast<Linux::IRunLoop*>(this);
            return kResultOk;
        }
        *obj = nullptr;
        return kNoInterface;
    }
    uint32 PLUGIN_API addRef() override { return 1000; }
    uint32 PLUGIN_API release() override { return 1000; }

    tresult PLUGIN_API resizeView(IPlugView* view, ViewRect* size) override {
        if (view == nullptr || size == nullptr) return kInvalidArgument;
        onResize_(size->getWidth(), size->getHeight());
        view->onSize(size);
        return kResultOk;
    }

    tresult PLUGIN_API registerEventHandler(Linux::IEventHandler* handler, Linux::FileDescriptor fd) override {
        if (handler == nullptr) return kInvalidArgument;
        fdHandlers_[handler] = fd;
        loop_.AddFd(fd, POLLIN, [handler, fd](short) { handler->onFDIsSet(fd); });
        return kResultOk;
    }
    tresult PLUGIN_API unregisterEventHandler(Linux::IEventHandler* handler) override {
        const auto it = fdHandlers_.find(handler);
        if (it == fdHandlers_.end()) return kInvalidArgument;
        loop_.RemoveFd(it->second);
        fdHandlers_.erase(it);
        return kResultOk;
    }
    tresult PLUGIN_API registerTimer(Linux::ITimerHandler* handler, Linux::TimerInterval ms) override {
        if (handler == nullptr) return kInvalidArgument;
        timers_[handler] = loop_.AddTimer(static_cast<std::uint32_t>(ms), [handler] { handler->onTimer(); });
        return kResultOk;
    }
    tresult PLUGIN_API unregisterTimer(Linux::ITimerHandler* handler) override {
        const auto it = timers_.find(handler);
        if (it == timers_.end()) return kInvalidArgument;
        loop_.RemoveTimer(it->second);
        timers_.erase(it);
        return kResultOk;
    }

private:
    HostLoop& loop_;
    std::function<void(int, int)> onResize_;
    std::map<Linux::IEventHandler*, int> fdHandlers_;
    std::map<Linux::ITimerHandler*, HostLoop::TimerId> timers_;
};

class Vst3Instance final : public PluginInstance {
public:
    explicit Vst3Instance(HostLoop& loop)
        : loop_(loop), frame_(loop, [this](int w, int h) { loop_.ResizeEditorWindow(w, h); }) {}

    ~Vst3Instance() override {
        if (EditorOpen()) CloseEditor();
        if (active_) component_->setActive(false);
        if (componentCP_ && controllerCP_) {
            componentCP_->disconnect();
            controllerCP_->disconnect();
        }
        if (controller_ && separateController_) controller_->terminate();
        if (component_) component_->terminate();
        controller_ = nullptr;
        processor_ = nullptr;
        component_ = nullptr;
    }

    bool Load(const std::string& path, const std::string& id, double sampleRate, std::uint32_t maxFrames,
              std::string& error) override {
        HostApp();
        module_ = VST3::Hosting::Module::create(path, error);
        if (!module_) {
            if (error.empty()) error = "cannot open plugin";
            return false;
        }
        auto factory = module_->getFactory();
        factory.setHostContext(&HostApp());
        const auto uid = VST3::UID::fromString(id);
        if (!uid) {
            error = "bad VST3 class id " + id;
            return false;
        }
        for (const auto& info : factory.classInfos()) {
            if (info.ID() == *uid) name_ = info.name();
        }
        component_ = factory.createInstance<Vst::IComponent>(*uid);
        if (!component_) {
            error = "plugin " + id + " not found in " + path;
            return false;
        }
        if (component_->initialize(&HostApp()) != kResultOk) {
            error = "plugin failed to initialise";
            return false;
        }
        processor_ = FUnknownPtr<Vst::IAudioProcessor>(component_);
        if (!processor_) {
            error = "plugin has no audio processor";
            return false;
        }
        if (!LoadController(factory, error)) return false;
        if (!SetupBuses(error)) return false;

        Vst::ProcessSetup setup{Vst::kRealtime, Vst::kSample32, static_cast<int32>(maxFrames), sampleRate};
        if (processor_->setupProcessing(setup) != kResultOk) {
            error = "plugin rejected the sample rate or block size";
            return false;
        }
        if (component_->setActive(true) != kResultOk) {
            error = "plugin failed to activate";
            return false;
        }
        active_ = true;
        return true;
    }

    std::string Name() const override { return name_; }
    std::uint32_t InputChannels() const override { return inputChannels_; }

    bool StartProcessing() override {
        const tresult r = processor_->setProcessing(true);
        return r == kResultOk || r == kNotImplemented;
    }

    void Process(float* const* in, float* const* out, std::uint32_t frames, const rgsdaw::audio::NoteEvent* events,
                 std::uint32_t eventCount) override {
        float* inPtrs[2] = {in != nullptr ? in[0] : nullptr, in != nullptr ? in[inputChannels_ > 1 ? 1 : 0] : nullptr};
        float* outPtrs[2] = {out[0], out[1]};
        Vst::AudioBusBuffers inBus{};
        inBus.numChannels = static_cast<int32>(inputChannels_);
        inBus.channelBuffers32 = inPtrs;
        Vst::AudioBusBuffers outBus{};
        outBus.numChannels = 2;
        outBus.channelBuffers32 = outPtrs;

        inParams_.clearQueue();
        outParams_.clearQueue();
        inEvents_.clear();
        outEvents_.clear();
        for (std::uint32_t i = 0; i < eventCount && hasEventInput_; ++i) {
            const rgsdaw::audio::NoteEvent& e = events[i];
            Vst::Event ve{};
            ve.busIndex = 0;
            ve.sampleOffset = static_cast<int32>(e.frame);
            if (e.kind == rgsdaw::audio::NoteEventKind::On) {
                ve.type = Vst::Event::kNoteOnEvent;
                ve.noteOn = {0, static_cast<int16>(e.key), 0.0f, e.velocity, 0, -1};
            } else {
                ve.type = Vst::Event::kNoteOffEvent;
                ve.noteOff = {0, static_cast<int16>(e.key), 0.0f, -1, 0.0f};
            }
            inEvents_.addEvent(ve);
        }

        Vst::ProcessData data{};
        data.processMode = Vst::kRealtime;
        data.symbolicSampleSize = Vst::kSample32;
        data.numSamples = static_cast<int32>(frames);
        data.numInputs = inputChannels_ > 0 ? 1 : 0;
        data.inputs = inputChannels_ > 0 ? &inBus : nullptr;
        data.numOutputs = 1;
        data.outputs = &outBus;
        data.inputParameterChanges = &inParams_;
        data.outputParameterChanges = &outParams_;
        data.inputEvents = &inEvents_;
        data.outputEvents = &outEvents_;
        processor_->process(data);
    }

    void StopProcessing() override { processor_->setProcessing(false); }

    bool OpenEditor(std::string& error) override {
        if (!controller_) {
            error = name_ + " has no window";
            return false;
        }
        view_ = owned(controller_->createView(Vst::ViewType::kEditor));
        if (!view_) {
            error = name_ + " has no window";
            return false;
        }
        const FIDString type = Vst3PlatformType(); // X11 for Linux plugins, HWND under the Windows bridge
        if (view_->isPlatformTypeSupported(type) != kResultTrue) {
            view_ = nullptr;
            error = name_ + " has no " + type + " window";
            return false;
        }
        view_->setFrame(&frame_);
        ViewRect rect{0, 0, 640, 400};
        view_->getSize(&rect);
        std::uintptr_t handle = 0;
        if (!loop_.CreateEditorWindow(name_, rect.getWidth(), rect.getHeight(), handle, error)) {
            view_->setFrame(nullptr);
            view_ = nullptr;
            return false;
        }
        loop_.SetOnWindowClosed([this] {
            CloseEditor();
            if (onEditorClosed_) onEditorClosed_();
        });
        if (view_->attached(reinterpret_cast<void*>(handle), type) != kResultOk) {
            view_->setFrame(nullptr);
            view_ = nullptr;
            loop_.DestroyEditorWindow();
            error = name_ + " could not attach its window";
            return false;
        }
        return true;
    }

    bool EditorOpen() const override { return static_cast<bool>(view_); }

    void CloseEditor() override {
        if (view_) {
            view_->removed();
            view_->setFrame(nullptr);
            view_ = nullptr;
        }
        loop_.DestroyEditorWindow();
    }

private:
    bool LoadController(VST3::Hosting::PluginFactory& factory, std::string& error) {
        // Single-component plugins implement the controller on the component.
        controller_ = FUnknownPtr<Vst::IEditController>(component_);
        if (controller_) return true;
        TUID cid;
        if (component_->getControllerClassId(cid) != kResultOk) return true; // no controller: fine
        controller_ = factory.createInstance<Vst::IEditController>(VST3::UID::fromTUID(cid));
        if (!controller_) return true;
        if (controller_->initialize(&HostApp()) != kResultOk) {
            error = "plugin controller failed to initialise";
            controller_ = nullptr;
            return false;
        }
        separateController_ = true;
        FUnknownPtr<Vst::IConnectionPoint> compPoint(component_);
        FUnknownPtr<Vst::IConnectionPoint> ctrlPoint(controller_);
        if (compPoint && ctrlPoint) {
            componentCP_ = owned(new Vst::ConnectionProxy(compPoint));
            controllerCP_ = owned(new Vst::ConnectionProxy(ctrlPoint));
            componentCP_->connect(ctrlPoint);
            controllerCP_->connect(compPoint);
        }
        // Hand the component's state to the controller so its view matches.
        MemoryStream stream;
        if (component_->getState(&stream) == kResultOk) {
            stream.seek(0, IBStream::kIBSeekSet, nullptr);
            controller_->setComponentState(&stream);
        }
        return true;
    }

    bool SetupBuses(std::string& error) {
        const int32 outs = component_->getBusCount(Vst::kAudio, Vst::kOutput);
        const int32 ins = component_->getBusCount(Vst::kAudio, Vst::kInput);
        if (outs == 0) {
            error = "only plugins with a stereo output are supported in this version";
            return false;
        }
        std::vector<Vst::SpeakerArrangement> inArr(static_cast<std::size_t>(ins), Vst::SpeakerArr::kStereo);
        std::vector<Vst::SpeakerArrangement> outArr(static_cast<std::size_t>(outs), Vst::SpeakerArr::kStereo);
        processor_->setBusArrangements(inArr.data(), ins, outArr.data(), outs);
        Vst::BusInfo info{};
        component_->getBusInfo(Vst::kAudio, Vst::kOutput, 0, info);
        if (info.channelCount != 2) {
            error = "only plugins with a stereo output are supported in this version";
            return false;
        }
        component_->activateBus(Vst::kAudio, Vst::kOutput, 0, true);
        hasEventInput_ = component_->getBusCount(Vst::kEvent, Vst::kInput) > 0;
        if (hasEventInput_) component_->activateBus(Vst::kEvent, Vst::kInput, 0, true);
        inputChannels_ = 0;
        if (ins > 0 && component_->getBusInfo(Vst::kAudio, Vst::kInput, 0, info) == kResultOk) {
            inputChannels_ = static_cast<std::uint32_t>(std::clamp(info.channelCount, 0, 2));
            component_->activateBus(Vst::kAudio, Vst::kInput, 0, true);
        }
        return true;
    }

    HostLoop& loop_;
    Frame frame_;
    VST3::Hosting::Module::Ptr module_;
    IPtr<Vst::IComponent> component_;
    IPtr<Vst::IAudioProcessor> processor_;
    IPtr<Vst::IEditController> controller_;
    IPtr<Vst::ConnectionProxy> componentCP_;
    IPtr<Vst::ConnectionProxy> controllerCP_;
    IPtr<IPlugView> view_;
    bool separateController_ = false;
    bool active_ = false;
    std::string name_;
    std::uint32_t inputChannels_ = 2;
    Vst::ParameterChanges inParams_;
    Vst::ParameterChanges outParams_;
    bool hasEventInput_ = false;
    Vst::EventList inEvents_{static_cast<int32>(rgsdaw::audio::kMaxBlockEvents)};
    Vst::EventList outEvents_;
};

std::string Features(const std::string& subCategories) {
    std::string out = subCategories;
    std::replace(out.begin(), out.end(), '|', ',');
    return out;
}

} // namespace

std::unique_ptr<PluginInstance> CreateVst3Instance(HostLoop& loop) { return std::make_unique<Vst3Instance>(loop); }

void ScanVst3(const std::string& path) {
    std::string error;
    auto module = VST3::Hosting::Module::create(path, error);
    if (!module) {
        std::printf("%s\n", JoinFields({"error", error.empty() ? "cannot open plugin" : error}).c_str());
        return;
    }
    auto factory = module->getFactory();
    const std::string vendor = factory.info().vendor();
    for (const auto& info : factory.classInfos()) {
        if (info.category() != kVstAudioEffectClass) continue;
        std::printf("%s\n", JoinFields({"plugin", info.ID().toString(), info.name(),
                                        info.vendor().empty() ? vendor : info.vendor(), info.version(),
                                        Features(info.subCategoriesString())})
                                .c_str());
    }
}

} // namespace plughost
