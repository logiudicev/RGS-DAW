// Test VST3 plugin for the plugin host tests. Never shipped.
// Built as the bundle rgsdaw-test-vst3.vst3/Contents/x86_64-linux/rgsdaw-test-vst3.so
// with two classes, matching the CLAP test plugins:
//   RGS Test Gain VST3   halves the signal. Saved settings: the gain. A block
//                        with a sample above 0.99 stands in for a knob turn:
//                        the gain drops to 0.25 and an output parameter
//                        change reports it.
//   RGS Test Crash VST3  passes audio through, then crashes the host process
//                        (SIGSEGV) on its 100th block
//   RGS Test Synth VST3  instrument: a sine per held note, level 0.25 x velocity

#include "pluginterfaces/vst/ivstaudioprocessor.h"
#include <algorithm>
#include "public.sdk/source/main/pluginfactory.h"
#include "public.sdk/source/vst/vstsinglecomponenteffect.h"

#include "pluginterfaces/vst/ivstevents.h"
#include "pluginterfaces/vst/ivstparameterchanges.h"
#include "pluginterfaces/base/ibstream.h"
#include "public.sdk/source/common/pluginview.h"

#include "TestPluginWindow.h"

#include <atomic>
#include <cmath>
#include <csignal>
#include <cstring>
#include <string>

// A real crash: SIGSEGV on Linux, an access violation on Windows (where
// raise(SIGSEGV) would only end the process tidily).
[[maybe_unused]] static void CrashNow() {
#if defined(_WIN32)
    *static_cast<volatile int*>(nullptr) = 0;
#else
    std::raise(SIGSEGV);
#endif
}

using namespace Steinberg;
using namespace Steinberg::Vst;

namespace {

constexpr ParamID kGainParam = 7;
constexpr ParamID kLevelParam = 3;

class TestEffect : public SingleComponentEffect {
public:
    explicit TestEffect(bool crashes) : crashes_(crashes) {}

    static FUnknown* CreateGain(void*) { return static_cast<IAudioProcessor*>(new TestEffect(false)); }
    static FUnknown* CreateCrash(void*) { return static_cast<IAudioProcessor*>(new TestEffect(true)); }

    tresult PLUGIN_API initialize(FUnknown* context) override {
        const tresult result = SingleComponentEffect::initialize(context);
        if (result != kResultOk) return result;
        addAudioInput(STR16("Stereo In"), SpeakerArr::kStereo);
        addAudioOutput(STR16("Stereo Out"), SpeakerArr::kStereo);
        // "Gain": normalized 0..1 = gain 0..2 (default 0.25 = 0.5), id 7.
        if (!crashes_) parameters.addParameter(STR16("Gain"), nullptr, 0, 0.25, ParameterInfo::kCanAutomate, kGainParam);
        return kResultOk;
    }

    tresult PLUGIN_API setBusArrangements(SpeakerArrangement* inputs, int32 numIns, SpeakerArrangement* outputs,
                                          int32 numOuts) override {
        if (numIns == 1 && numOuts == 1 && inputs[0] == SpeakerArr::kStereo && outputs[0] == SpeakerArr::kStereo) {
            return SingleComponentEffect::setBusArrangements(inputs, numIns, outputs, numOuts);
        }
        return kResultFalse;
    }

    tresult PLUGIN_API canProcessSampleSize(int32 size) override {
        return size == kSample32 ? kResultTrue : kResultFalse;
    }

    tresult PLUGIN_API process(ProcessData& data) override {
        if (crashes_ && ++blocks_ == 100) {
            CrashNow();
        }
        if (data.numSamples <= 0 || data.numInputs < 1 || data.numOutputs < 1) return kResultOk;
        if (!crashes_ && !turned_) {
            bool loud = false;
            for (int32 i = 0; i < data.numSamples; ++i) loud = loud || data.inputs[0].channelBuffers32[0][i] > 0.99f;
            if (loud) {
                turned_ = true;
                gain_ = 0.25f;
                int32 index = 0;
                if (data.outputParameterChanges != nullptr) {
                    if (IParamValueQueue* q = data.outputParameterChanges->addParameterData(kGainParam, index)) {
                        q->addPoint(0, 0.125, index); // gain 0.25
                    }
                }
            }
        }
        // Automation of "Gain": its points, from their offsets on.
        int32 at = 0;
        auto run = [&](int32 to) {
            const float gain = crashes_ ? 1.0f : gain_.load();
            for (int32 ch = 0; ch < 2; ++ch) {
                const float* in = data.inputs[0].channelBuffers32[ch];
                float* out = data.outputs[0].channelBuffers32[ch];
                for (int32 i = at; i < to; ++i) out[i] = in[i] * gain;
            }
            at = to;
        };
        if (data.inputParameterChanges != nullptr) {
            for (int32 p = 0; p < data.inputParameterChanges->getParameterCount(); ++p) {
                IParamValueQueue* q = data.inputParameterChanges->getParameterData(p);
                if (q == nullptr || q->getParameterId() != kGainParam) continue;
                for (int32 k = 0; k < q->getPointCount(); ++k) {
                    int32 offset = 0;
                    ParamValue v = 0.0;
                    if (q->getPoint(k, offset, v) != kResultOk) continue;
                    run(std::min(std::max(offset, at), data.numSamples));
                    gain_ = static_cast<float>(v * 2.0);
                }
            }
        }
        run(data.numSamples);
        return kResultOk;
    }

    tresult PLUGIN_API getState(IBStream* state) override {
        if (state == nullptr) return kInvalidArgument;
        char data[8] = {'R', 'G', 'S', 'T'};
        const float g = gain_;
        std::memcpy(data + 4, &g, 4);
        int32 written = 0;
        return state->write(data, 8, &written) == kResultOk && written == 8 ? kResultOk : kResultFalse;
    }
    tresult PLUGIN_API setState(IBStream* state) override {
        if (state == nullptr) return kInvalidArgument;
        char data[8];
        int32 got = 0;
        if (state->read(data, 8, &got) != kResultOk || got != 8 || std::memcmp(data, "RGST", 4) != 0) return kResultFalse;
        float g = 0.0f;
        std::memcpy(&g, data + 4, 4);
        if (!std::isfinite(g)) return kResultFalse;
        gain_ = g;
        return kResultOk;
    }

private:
    bool crashes_;
    int blocks_ = 0;
    bool turned_ = false;
    std::atomic<float> gain_{0.5f};
};

#if RGSDAW_TEST_HAS_EDITOR
// The editor: an embedded child view (Win32, Cocoa or X11).
class TestSynthView : public CPluginView {
public:
    TestSynthView() {
        ViewRect r{0, 0, rgsdaw_test::kViewWidth, rgsdaw_test::kViewHeight};
        setRect(r);
    }
    tresult PLUGIN_API isPlatformTypeSupported(FIDString type) override {
#if SMTG_OS_WINDOWS
        const char* ours = kPlatformTypeHWND;
#elif SMTG_OS_MACOS
        const char* ours = kPlatformTypeNSView;
#else
        const char* ours = kPlatformTypeX11EmbedWindowID; // parent is the X11 window id
#endif
        return std::strcmp(type, ours) == 0 ? kResultTrue : kResultFalse;
    }
    tresult PLUGIN_API attached(void* parent, FIDString type) override {
        if (isPlatformTypeSupported(type) != kResultTrue) return kResultFalse;
        const std::string text = std::string("RGS Test Synth VST3\n") + rgsdaw_test::kPlatformLabel + " plugin window (VST3)";
        view_ = rgsdaw_test::CreateTestView(parent, text.c_str());
        return view_ != nullptr ? CPluginView::attached(parent, type) : kResultFalse;
    }
    tresult PLUGIN_API removed() override {
        rgsdaw_test::DestroyTestView(view_);
        view_ = nullptr;
        return CPluginView::removed();
    }

private:
    void* view_ = nullptr;
};
#endif

class TestSynth : public SingleComponentEffect {
public:
    static FUnknown* Create(void*) { return static_cast<IAudioProcessor*>(new TestSynth()); }

#if RGSDAW_TEST_HAS_EDITOR
    IPlugView* PLUGIN_API createView(FIDString name) override {
        return std::strcmp(name, ViewType::kEditor) == 0 ? new TestSynthView() : nullptr;
    }
#endif

    tresult PLUGIN_API initialize(FUnknown* context) override {
        const tresult result = SingleComponentEffect::initialize(context);
        if (result != kResultOk) return result;
        addAudioOutput(STR16("Stereo Out"), SpeakerArr::kStereo);
        addEventInput(STR16("Notes"), 1);
        parameters.addParameter(STR16("Level"), nullptr, 0, 0.25, ParameterInfo::kCanAutomate, kLevelParam);
        return kResultOk;
    }

    tresult PLUGIN_API setBusArrangements(SpeakerArrangement* inputs, int32 numIns, SpeakerArrangement* outputs,
                                          int32 numOuts) override {
        if (numIns == 0 && numOuts == 1 && outputs[0] == SpeakerArr::kStereo) {
            return SingleComponentEffect::setBusArrangements(inputs, numIns, outputs, numOuts);
        }
        return kResultFalse;
    }

    tresult PLUGIN_API canProcessSampleSize(int32 size) override {
        return size == kSample32 ? kResultTrue : kResultFalse;
    }

    tresult PLUGIN_API setupProcessing(ProcessSetup& setup) override {
        sampleRate_ = setup.sampleRate;
        return SingleComponentEffect::setupProcessing(setup);
    }

    tresult PLUGIN_API process(ProcessData& data) override {
        if (data.numSamples <= 0 || data.numOutputs < 1) return kResultOk;
        float* l = data.outputs[0].channelBuffers32[0];
        float* r = data.outputs[0].channelBuffers32[1];
        const auto frames = static_cast<int32>(data.numSamples);
        std::memset(l, 0, static_cast<std::size_t>(frames) * sizeof(float));
        std::memset(r, 0, static_cast<std::size_t>(frames) * sizeof(float));
        // "Level" automation: the block's last value (the test synth keeps it simple).
        if (data.inputParameterChanges != nullptr) {
            for (int32 p = 0; p < data.inputParameterChanges->getParameterCount(); ++p) {
                IParamValueQueue* q = data.inputParameterChanges->getParameterData(p);
                int32 offset = 0;
                ParamValue v = 0.0;
                if (q != nullptr && q->getParameterId() == kLevelParam && q->getPointCount() > 0 &&
                    q->getPoint(q->getPointCount() - 1, offset, v) == kResultOk) {
                    level_ = static_cast<float>(v);
                }
            }
        }
        int32 at = 0;
        const int32 count = data.inputEvents ? data.inputEvents->getEventCount() : 0;
        for (int32 i = 0; i < count; ++i) {
            Event e{};
            if (data.inputEvents->getEvent(i, e) != kResultOk) continue;
            const int32 when = std::min(std::max(e.sampleOffset, 0), frames);
            Render(l, r, at, when);
            at = when;
            if (e.type == Event::kNoteOnEvent) {
                for (Voice& v : voices_) {
                    if (v.key < 0) {
                        v = {e.noteOn.pitch, 0.0, e.noteOn.velocity};
                        break;
                    }
                }
            } else if (e.type == Event::kNoteOffEvent) {
                for (Voice& v : voices_) {
                    if (v.key == e.noteOff.pitch) {
                        v.key = -1;
                        break;
                    }
                }
            }
        }
        Render(l, r, at, frames);
        return kResultOk;
    }

private:
    struct Voice {
        int key = -1;
        double phase = 0.0;
        float level = 0.0f;
    };
    void Render(float* l, float* r, int32 from, int32 to) {
        for (Voice& v : voices_) {
            if (v.key < 0) continue;
            const double step = 2.0 * 3.14159265358979 * 440.0 * std::pow(2.0, (v.key - 69) / 12.0) / sampleRate_;
            for (int32 i = from; i < to; ++i) {
                const float x = level_ * v.level * static_cast<float>(std::sin(v.phase));
                l[i] += x;
                r[i] += x;
                v.phase += step;
            }
        }
    }
    double sampleRate_ = 48000.0;
    float level_ = 0.25f;
    Voice voices_[16];
};

// A multi-output instrument, like a drum plugin: a silent main bus and 8
// named aux buses (mono and stereo). A piece's key plays its pitch at 0.25
// for 4800 frames on its own bus only (the CLAP test kit's pieces).
class TestKit : public SingleComponentEffect {
public:
    static FUnknown* Create(void*) { return static_cast<IAudioProcessor*>(new TestKit()); }

    tresult PLUGIN_API initialize(FUnknown* context) override {
        const tresult result = SingleComponentEffect::initialize(context);
        if (result != kResultOk) return result;
        addAudioOutput(STR16("Main"), SpeakerArr::kStereo);
        for (const Piece& p : kPieces) {
            addAudioOutput(p.name, p.channels == 1 ? SpeakerArr::kMono : SpeakerArr::kStereo, BusTypes::kAux);
        }
        addEventInput(STR16("Notes"), 1);
        return kResultOk;
    }

    // Only the layout it declares.
    tresult PLUGIN_API setBusArrangements(SpeakerArrangement* inputs, int32 numIns, SpeakerArrangement* outputs,
                                          int32 numOuts) override {
        if (numIns != 0 || numOuts != 9 || outputs[0] != SpeakerArr::kStereo) return kResultFalse;
        for (int32 i = 0; i < 8; ++i) {
            if (outputs[i + 1] != (kPieces[i].channels == 1 ? SpeakerArr::kMono : SpeakerArr::kStereo)) return kResultFalse;
        }
        return SingleComponentEffect::setBusArrangements(inputs, numIns, outputs, numOuts);
    }

    tresult PLUGIN_API canProcessSampleSize(int32 size) override { return size == kSample32 ? kResultTrue : kResultFalse; }

    tresult PLUGIN_API setupProcessing(ProcessSetup& setup) override {
        sampleRate_ = setup.sampleRate;
        return SingleComponentEffect::setupProcessing(setup);
    }

    tresult PLUGIN_API process(ProcessData& data) override {
        if (data.numSamples <= 0) return kResultOk;
        const auto frames = static_cast<int32>(data.numSamples);
        for (int32 b = 0; b < data.numOutputs; ++b) {
            for (int32 c = 0; c < data.outputs[b].numChannels; ++c) {
                std::memset(data.outputs[b].channelBuffers32[c], 0, static_cast<std::size_t>(frames) * sizeof(float));
            }
        }
        if (data.numOutputs < 9) return kResultFalse; // a host must give every bus its buffers
        int32 at = 0;
        const int32 count = data.inputEvents ? data.inputEvents->getEventCount() : 0;
        for (int32 i = 0; i < count; ++i) {
            Event e{};
            if (data.inputEvents->getEvent(i, e) != kResultOk) continue;
            const int32 when = std::min(std::max(e.sampleOffset, 0), frames);
            Render(data, at, when);
            at = when;
            if (e.type == Event::kNoteOnEvent) {
                for (int p = 0; p < 8; ++p) {
                    if (kPieces[p].key == e.noteOn.pitch) {
                        left_[p] = 4800;
                        phase_[p] = 0.0;
                    }
                }
            }
        }
        Render(data, at, frames);
        return kResultOk;
    }

private:
    struct Piece {
        const char16_t* name;
        int channels;
        int key;
        double hz;
    };
    static constexpr Piece kPieces[8] = {{u"Kick", 1, 36, 60.0},  {u"Snare", 1, 38, 200.0}, {u"Tom 1", 1, 48, 120.0},
                                         {u"Tom 2", 1, 45, 90.0}, {u"Hats", 1, 42, 3000.0}, {u"Ride", 2, 51, 1500.0},
                                         {u"OH", 2, 49, 700.0},   {u"Room", 2, 47, 450.0}};
    void Render(ProcessData& data, int32 from, int32 to) {
        for (int p = 0; p < 8; ++p) {
            const AudioBusBuffers& out = data.outputs[p + 1];
            const double step = 2.0 * 3.14159265358979 * kPieces[p].hz / sampleRate_;
            for (int32 i = from; i < to && left_[p] > 0; ++i, --left_[p]) {
                const float v = 0.25f * static_cast<float>(std::sin(phase_[p]));
                phase_[p] += step;
                for (int32 c = 0; c < out.numChannels; ++c) out.channelBuffers32[c][i] = v;
            }
        }
    }
    double sampleRate_ = 48000.0;
    int left_[8]{};
    double phase_[8]{};
};

} // namespace

BEGIN_FACTORY_DEF("Squashed Bug Games", "https://github.com/logiudicev/RGS-DAW", "")

DEF_CLASS2(INLINE_UID(0x52475344, 0x56535433, 0x47414E31, 0x00000001), PClassInfo::kManyInstances,
           kVstAudioEffectClass, "RGS Test Gain VST3", Vst::kDistributable, "Fx", "1.0.0", kVstVersionString,
           TestEffect::CreateGain)

DEF_CLASS2(INLINE_UID(0x52475344, 0x56535433, 0x43524153, 0x00000002), PClassInfo::kManyInstances,
           kVstAudioEffectClass, "RGS Test Crash VST3", Vst::kDistributable, "Fx", "1.0.0", kVstVersionString,
           TestEffect::CreateCrash)

DEF_CLASS2(INLINE_UID(0x52475344, 0x56535433, 0x53594E54, 0x00000003), PClassInfo::kManyInstances,
           kVstAudioEffectClass, "RGS Test Synth VST3", Vst::kDistributable, "Instrument|Synth", "1.0.0",
           kVstVersionString, TestSynth::Create)

DEF_CLASS2(INLINE_UID(0x52475344, 0x56535433, 0x4B495433, 0x00000004), PClassInfo::kManyInstances,
           kVstAudioEffectClass, "RGS Test Drum Kit VST3", Vst::kDistributable, "Instrument|Drum", "1.0.0",
           kVstVersionString, TestKit::Create)

END_FACTORY
