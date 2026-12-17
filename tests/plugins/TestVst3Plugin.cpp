// Test VST3 plugin for the plugin host tests. Never shipped.
// Built as the bundle rgsdaw-test-vst3.vst3/Contents/x86_64-linux/rgsdaw-test-vst3.so
// with two classes, matching the CLAP test plugins:
//   RGS Test Gain VST3   halves the signal
//   RGS Test Crash VST3  passes audio through, then crashes the host process
//                        (SIGSEGV) on its 100th block

#include "pluginterfaces/vst/ivstaudioprocessor.h"
#include "public.sdk/source/main/pluginfactory.h"
#include "public.sdk/source/vst/vstsinglecomponenteffect.h"

#include <csignal>

using namespace Steinberg;
using namespace Steinberg::Vst;

namespace {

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
            std::raise(SIGSEGV);
        }
        if (data.numSamples <= 0 || data.numInputs < 1 || data.numOutputs < 1) return kResultOk;
        const float gain = crashes_ ? 1.0f : 0.5f;
        for (int32 ch = 0; ch < 2; ++ch) {
            const float* in = data.inputs[0].channelBuffers32[ch];
            float* out = data.outputs[0].channelBuffers32[ch];
            for (int32 i = 0; i < data.numSamples; ++i) out[i] = in[i] * gain;
        }
        return kResultOk;
    }

private:
    bool crashes_;
    int blocks_ = 0;
};

} // namespace

BEGIN_FACTORY_DEF("Squashed Bug Games", "https://github.com/logiudicev/RGS-DAW", "")

DEF_CLASS2(INLINE_UID(0x52475344, 0x56535433, 0x47414E31, 0x00000001), PClassInfo::kManyInstances,
           kVstAudioEffectClass, "RGS Test Gain VST3", Vst::kDistributable, "Fx", "1.0.0", kVstVersionString,
           TestEffect::CreateGain)

DEF_CLASS2(INLINE_UID(0x52475344, 0x56535433, 0x43524153, 0x00000002), PClassInfo::kManyInstances,
           kVstAudioEffectClass, "RGS Test Crash VST3", Vst::kDistributable, "Fx", "1.0.0", kVstVersionString,
           TestEffect::CreateCrash)

END_FACTORY
