// VST3 plugins in plughost, using the Steinberg VST3 SDK hosting helpers (MIT).

#include "PluginInstance.h"

#include "public.sdk/source/vst/utility/stringconvert.h"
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
#include <array>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <map>


// VST3 interfaces are COM-style: lifetime goes through release(), so they
// have no virtual destructors by design.
#if defined(__GNUC__)
#pragma GCC diagnostic ignored "-Wnon-virtual-dtor"
#endif

#if !SMTG_OS_LINUX
// The SDK defines this interface id only in Linux builds (commoniids.cpp);
// our frame offers the interface everywhere (Windows and macOS plugins never ask).
namespace Steinberg {
DEF_CLASS_IID(Linux::IRunLoop)
} // namespace Steinberg
#endif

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

    tresult PLUGIN_API queryInterface(const TUID wanted, void** obj) override {
        if (FUnknownPrivate::iidEqual(wanted, IPlugFrame::iid) || FUnknownPrivate::iidEqual(wanted, FUnknown::iid)) {
            *obj = static_cast<IPlugFrame*>(this);
            return kResultOk;
        }
        if (FUnknownPrivate::iidEqual(wanted, Linux::IRunLoop::iid)) {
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

// The controller's way to tell us about edits made in the plugin's window.
// Edits go to the processor with the next block (a single-producer queue: the
// main thread pushes, the audio thread drains) and mark the settings changed.
// Owned by the instance; reference counting is a no-op.
class ComponentHandler final : public Vst::IComponentHandler {
public:
    struct Edit {
        Vst::ParamID id;
        Vst::ParamValue value;
    };
    explicit ComponentHandler(std::function<void()> onChange, std::function<void(Vst::ParamID, Vst::ParamValue)> onEdit = {})
        : onChange_(std::move(onChange)), onEdit_(std::move(onEdit)) {}

    tresult PLUGIN_API queryInterface(const TUID wanted, void** obj) override {
        if (FUnknownPrivate::iidEqual(wanted, Vst::IComponentHandler::iid) || FUnknownPrivate::iidEqual(wanted, FUnknown::iid)) {
            *obj = static_cast<Vst::IComponentHandler*>(this);
            return kResultOk;
        }
        *obj = nullptr;
        return kNoInterface;
    }
    uint32 PLUGIN_API addRef() override { return 1000; }
    uint32 PLUGIN_API release() override { return 1000; }

    tresult PLUGIN_API beginEdit(Vst::ParamID) override { return kResultOk; }
    tresult PLUGIN_API performEdit(Vst::ParamID id, Vst::ParamValue value) override {
        Push({id, value});
        onChange_();
        if (onEdit_) onEdit_(id, value);
        return kResultOk;
    }
    tresult PLUGIN_API endEdit(Vst::ParamID) override { return kResultOk; }
    tresult PLUGIN_API restartComponent(int32 flags) override {
        if ((flags & Vst::kParamValuesChanged) != 0) onChange_();
        return kResultOk;
    }

    // The producer's side (one thread), never blocking or allocating.
    void Push(const Edit& e) noexcept {
        const std::uint32_t head = head_.load(std::memory_order_relaxed);
        if (head - tail_.load(std::memory_order_acquire) < kSize) { // full: drop (the next edit carries on)
            edits_[head % kSize] = e;
            head_.store(head + 1, std::memory_order_release);
        }
    }

    // The consumer's side (the audio thread, or the main thread for automation).
    template <typename F>
    void Drain(F&& use) {
        const std::uint32_t head = head_.load(std::memory_order_acquire);
        std::uint32_t tail = tail_.load(std::memory_order_relaxed);
        for (; tail != head; ++tail) use(edits_[tail % kSize]);
        tail_.store(tail, std::memory_order_release);
    }

private:
    static constexpr std::uint32_t kSize = 1024;
    std::function<void()> onChange_;
    std::function<void(Vst::ParamID, Vst::ParamValue)> onEdit_; // main thread: the user moved this one
    std::array<Edit, kSize> edits_{};
    std::atomic<std::uint32_t> head_{0};
    std::atomic<std::uint32_t> tail_{0};
};

// Plugin state blob for a VST3 plugin: the component's state, then the
// controller's (empty unless the controller is a separate object).
//   "RGV3" | u32 component size | component | u32 controller size | controller
constexpr char kStateMagic[4] = {'R', 'G', 'V', '3'};

void PutU32(std::string& out, std::uint32_t v) {
    for (int i = 0; i < 4; ++i) out += static_cast<char>((v >> (8 * i)) & 0xFF);
}

bool GetU32(const std::string& in, std::size_t& at, std::uint32_t& v) {
    if (in.size() - at < 4) return false;
    v = 0;
    for (std::size_t i = 0; i < 4; ++i) v |= static_cast<std::uint32_t>(static_cast<unsigned char>(in[at + i])) << (8 * i);
    at += 4;
    return true;
}

std::string StreamBytes(MemoryStream& stream) {
    return std::string(stream.getData(), static_cast<std::size_t>(stream.getSize()));
}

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
        if (controller_) controller_->setComponentHandler(nullptr);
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
        // Buffers for every output bus: set up once, not on the audio thread.
        maxFrames_ = maxFrames;
        std::uint32_t scratchChannels = 0;
        for (std::size_t b = 1; b < busChannels_.size(); ++b) scratchChannels += busChannels_[b];
        scratch_.assign(static_cast<std::size_t>(scratchChannels) * maxFrames, 0.0f);
        busPtrs_.clear();
        for (std::uint32_t channels : busChannels_) busPtrs_.emplace_back(channels, nullptr);
        outBuses_.assign(busChannels_.size(), Vst::AudioBusBuffers{});

        Vst::ProcessSetup setup{Vst::kRealtime, Vst::kSample32, static_cast<int32>(maxFrames), sampleRate};
        if (processor_->setupProcessing(setup) != kResultOk) {
            error = "plugin rejected the sample rate or block size";
            return false;
        }
        if (controller_) controller_->setComponentHandler(&handler_);
        if (component_->setActive(true) != kResultOk) {
            error = "plugin failed to activate";
            return false;
        }
        active_ = true;
        ReadParams();
        return true;
    }

    std::vector<ParamInfo> Params() const override {
        std::vector<ParamInfo> out;
        for (const Vst3Param& p : params_) {
            ParamInfo info;
            info.id = std::to_string(p.id);
            info.name = p.name;
            info.defaultValue = p.def;
            info.value = controller_ ? controller_->getParamNormalized(p.id) : p.def;
            info.steps = p.steps;
            out.push_back(std::move(info));
        }
        return out;
    }

    // Main thread: automation the processor played, told to the controller
    // so the plugin's window shows it.
    void Idle() override {
        if (!controller_) return;
        automated_.Drain([this](const ComponentHandler::Edit& e) { controller_->setParamNormalized(e.id, e.value); });
    }

    std::string Name() const override { return name_; }
    std::uint32_t InputChannels() const override { return inputChannels_; }

    bool StartProcessing() override {
        const tresult r = processor_->setProcessing(true);
        return r == kResultOk || r == kNotImplemented;
    }

    void Process(float* const* in, float* const* out, float* const* extraOut, std::uint32_t extraCount, std::uint32_t frames,
                 const rgsdaw::audio::NoteEvent* events, std::uint32_t eventCount, const rgsdaw::audio::ParamEvent* params,
                 std::uint32_t paramCount) override {
        float* inPtrs[2] = {in != nullptr ? in[0] : nullptr, in != nullptr ? in[inputChannels_ > 1 ? 1 : 0] : nullptr};
        Vst::AudioBusBuffers inBus{};
        inBus.numChannels = static_cast<int32>(inputChannels_);
        inBus.channelBuffers32 = inPtrs;
        // Main bus into out; extra buses into extraOut (as many as the DAW
        // takes), the rest into scratch.
        std::size_t scratchAt = 0;
        for (std::size_t b = 0; b < busChannels_.size(); ++b) {
            auto& ptrs = busPtrs_[b];
            for (std::uint32_t c = 0; c < busChannels_[b]; ++c) {
                if (b == 0) {
                    ptrs[c] = out[std::min<std::uint32_t>(c, 1)];
                } else if (b - 1 < extraCount && c < 2) {
                    ptrs[c] = extraOut[(b - 1) * 2 + c];
                } else {
                    ptrs[c] = scratch_.data() + scratchAt;
                    scratchAt += maxFrames_;
                }
            }
            outBuses_[b] = Vst::AudioBusBuffers{};
            outBuses_[b].numChannels = static_cast<int32>(busChannels_[b]);
            outBuses_[b].channelBuffers32 = ptrs.data();
        }

        inParams_.clearQueue();
        outParams_.clearQueue();
        handler_.Drain([this](const ComponentHandler::Edit& e) {
            int32 index = 0;
            if (Vst::IParamValueQueue* q = inParams_.addParameterData(e.id, index)) q->addPoint(0, e.value, index);
        });
        // Automation, at its frames.
        for (std::uint32_t i = 0; i < paramCount; ++i) {
            const rgsdaw::audio::ParamEvent& pe = params[i];
            if (pe.index >= params_.size()) continue;
            const Vst::ParamID id = params_[pe.index].id;
            int32 index = 0;
            if (Vst::IParamValueQueue* q = inParams_.addParameterData(id, index)) {
                q->addPoint(static_cast<int32>(std::min(pe.frame, frames ? frames - 1 : 0u)), static_cast<Vst::ParamValue>(pe.value), index);
            }
            automated_.Push({id, static_cast<Vst::ParamValue>(pe.value)});
        }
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
        data.numOutputs = static_cast<int32>(outBuses_.size());
        data.outputs = outBuses_.data();
        data.inputParameterChanges = &inParams_;
        data.outputParameterChanges = &outParams_;
        data.inputEvents = &inEvents_;
        data.outputEvents = &outEvents_;
        processor_->process(data);
        if (outParams_.getParameterCount() > 0) {
            MarkChanged();
            // The processor changed a parameter itself: the "last tweaked" one.
            for (int32 i = 0; i < outParams_.getParameterCount(); ++i) {
                Vst::IParamValueQueue* q = outParams_.getParameterData(i);
                if (q == nullptr || q->getPointCount() <= 0) continue;
                int32 offset = 0;
                Vst::ParamValue v = 0.0;
                if (q->getPoint(q->getPointCount() - 1, offset, v) != kResultOk) continue;
                const int index = IndexOf(q->getParameterId());
                if (index >= 0) MarkTouched(static_cast<std::uint32_t>(index), static_cast<float>(v));
            }
        }
        // A mono extra bus: its one channel into both.
        for (std::uint32_t o = 0; o < extraCount && o + 1 < busChannels_.size(); ++o) {
            if (busChannels_[o + 1] == 1) std::memcpy(extraOut[o * 2 + 1], extraOut[o * 2], frames * sizeof(float));
        }
    }

    std::vector<OutputInfo> Outputs() const override { return outputs_; }

    void StopProcessing() override { processor_->setProcessing(false); }

    std::uint32_t LatencyFrames() const override { return processor_ ? processor_->getLatencySamples() : 0; }

    // Many plugins never override the SDK's default of "no tail", so 0 can't
    // be trusted: treat it as unknown.
    std::uint32_t TailFrames() const override {
        if (!processor_) return kTailUnknown;
        const uint32 tail = processor_->getTailSamples();
        if (tail == Vst::kInfiniteTail) return kTailInfinite;
        return tail == Vst::kNoTail ? kTailUnknown : std::min<std::uint32_t>(tail, kTailUnknown - 1);
    }

    bool SaveState(std::string& data, std::string& error) override {
        MemoryStream comp;
        if (component_->getState(&comp) != kResultOk) {
            error = name_ + " could not save its settings";
            return false;
        }
        MemoryStream ctrl;
        if (controller_ && separateController_) controller_->getState(&ctrl); // optional for plugins
        data.assign(kStateMagic, sizeof(kStateMagic));
        const std::string c = StreamBytes(comp);
        PutU32(data, static_cast<std::uint32_t>(c.size()));
        data += c;
        const std::string k = separateController_ ? StreamBytes(ctrl) : std::string();
        PutU32(data, static_cast<std::uint32_t>(k.size()));
        data += k;
        return true;
    }

    bool LoadState(const std::string& data, std::string& error) override {
        std::size_t at = sizeof(kStateMagic);
        std::uint32_t compSize = 0;
        std::uint32_t ctrlSize = 0;
        if (data.size() < at || data.compare(0, at, kStateMagic, sizeof(kStateMagic)) != 0 || !GetU32(data, at, compSize) ||
            data.size() - at < compSize) {
            error = "saved settings for " + name_ + " are damaged";
            return false;
        }
        const std::string comp = data.substr(at, compSize);
        at += compSize;
        if (!GetU32(data, at, ctrlSize) || data.size() - at < ctrlSize) {
            error = "saved settings for " + name_ + " are damaged";
            return false;
        }
        const std::string ctrl = data.substr(at, ctrlSize);
        MemoryStream compStream(const_cast<char*>(comp.data()), static_cast<TSize>(comp.size()));
        if (component_->setState(&compStream) != kResultOk) {
            error = name_ + " rejected its saved settings";
            return false;
        }
        if (controller_) {
            MemoryStream again(const_cast<char*>(comp.data()), static_cast<TSize>(comp.size()));
            controller_->setComponentState(&again);
            if (separateController_ && !ctrl.empty()) {
                MemoryStream ctrlStream(const_cast<char*>(ctrl.data()), static_cast<TSize>(ctrl.size()));
                controller_->setState(&ctrlStream);
            }
        }
        return true;
    }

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
        // Every output bus keeps its own layout (a drum kit's mono kick, stereo
        // overheads): ask for that, the main bus stereo.
        std::vector<Vst::SpeakerArrangement> inArr(static_cast<std::size_t>(ins), Vst::SpeakerArr::kStereo);
        std::vector<Vst::SpeakerArrangement> outArr(static_cast<std::size_t>(outs), Vst::SpeakerArr::kStereo);
        for (int32 b = 1; b < outs; ++b) {
            Vst::BusInfo bi{};
            if (component_->getBusInfo(Vst::kAudio, Vst::kOutput, b, bi) == kResultOk && bi.channelCount == 1) {
                outArr[static_cast<std::size_t>(b)] = Vst::SpeakerArr::kMono;
            }
        }
        processor_->setBusArrangements(inArr.data(), ins, outArr.data(), outs);
        Vst::BusInfo info{};
        component_->getBusInfo(Vst::kAudio, Vst::kOutput, 0, info);
        if (info.channelCount != 2) {
            error = "only plugins with a stereo output are supported in this version";
            return false;
        }
        // All output buses on, each with its name and channel count (after the
        // arrangement, which may have changed them).
        outputs_.clear();
        busChannels_.clear();
        for (int32 b = 0; b < outs; ++b) {
            Vst::BusInfo bi{};
            component_->getBusInfo(Vst::kAudio, Vst::kOutput, b, bi);
            const auto channels = static_cast<std::uint32_t>(std::max<int32>(1, bi.channelCount));
            std::string busName = Steinberg::Vst::StringConvert::convert(bi.name);
            if (busName.empty()) busName = b == 0 ? "Main" : "Out " + std::to_string(b + 1);
            outputs_.push_back({busName, std::min<std::uint32_t>(channels, 2)});
            busChannels_.push_back(channels);
            component_->activateBus(Vst::kAudio, Vst::kOutput, b, true);
        }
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
    struct Vst3Param {
        Vst::ParamID id = 0;
        std::string name;
        double def = 0.0;
        std::uint32_t steps = 0;
    };
    void ReadParams() {
        params_.clear();
        paramById_.clear();
        if (!controller_) return;
        const int32 count = controller_->getParameterCount();
        for (int32 i = 0; i < count && params_.size() < 4096; ++i) {
            Vst::ParameterInfo info{};
            if (controller_->getParameterInfo(i, info) != kResultOk) continue;
            if ((info.flags & Vst::ParameterInfo::kCanAutomate) == 0 || (info.flags & Vst::ParameterInfo::kIsReadOnly) != 0) continue;
            Vst3Param p;
            p.id = info.id;
            p.name = Steinberg::Vst::StringConvert::convert(info.title);
            p.def = info.defaultNormalizedValue;
            p.steps = info.stepCount > 0 ? static_cast<std::uint32_t>(info.stepCount) : 0u;
            paramById_.emplace_back(info.id, static_cast<std::uint32_t>(params_.size()));
            params_.push_back(std::move(p));
        }
        std::sort(paramById_.begin(), paramById_.end());
    }
    // Any thread, no allocation: the index of a ParamID, or -1.
    int IndexOf(Vst::ParamID id) const noexcept {
        const auto it = std::lower_bound(paramById_.begin(), paramById_.end(), std::pair<Vst::ParamID, std::uint32_t>{id, 0});
        return it != paramById_.end() && it->first == id ? static_cast<int>(it->second) : -1;
    }
    std::vector<Vst3Param> params_;                                  // automatable, in the DAW's order
    std::vector<std::pair<Vst::ParamID, std::uint32_t>> paramById_; // sorted by id
    ComponentHandler handler_{[this] { MarkChanged(); },
                              [this](Vst::ParamID id, Vst::ParamValue v) {
                                  const int index = IndexOf(id);
                                  if (index >= 0) MarkTouched(static_cast<std::uint32_t>(index), static_cast<float>(v));
                              }};
    ComponentHandler automated_{[] {}}; // used only as a queue: audio thread pushes, main thread drains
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
    std::vector<OutputInfo> outputs_;              // every output bus, main first
    std::vector<std::uint32_t> busChannels_;       // each output bus's channel count
    std::vector<std::vector<float*>> busPtrs_;     // per bus, its channel pointers for this block
    std::vector<Vst::AudioBusBuffers> outBuses_;   // one per output bus
    std::vector<float> scratch_;                   // buses the DAW doesn't take
    std::uint32_t maxFrames_ = 0;
    Vst::ParameterChanges inParams_{64}; // preallocated: edits from the window never allocate in Process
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
