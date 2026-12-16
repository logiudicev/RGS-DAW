// Test CLAP plugins for the plugin host tests. Never shipped.
//
// rgsdaw-test-plugins.clap holds two plugins:
//   com.squashedbuggames.test.gain   halves the signal (so tests can hear it)
//   com.squashedbuggames.test.crash  passes audio through, then crashes the
//                                    host process (SIGSEGV) on its 100th block
// rgsdaw-test-bad-scan.clap: built with RGSDAW_TEST_BAD_SCAN=1 (crash on load)
// or =2 (hang on load), to test the scanner's failure handling.

#include <clap/clap.h>

#include <chrono>
#include <csignal>
#include <cstring>
#include <thread>

namespace {

const char* const kEffectFeatures[] = {CLAP_PLUGIN_FEATURE_AUDIO_EFFECT, CLAP_PLUGIN_FEATURE_STEREO, nullptr};

const clap_plugin_descriptor_t kGainDesc = {
    CLAP_VERSION_INIT, "com.squashedbuggames.test.gain", "RGS Test Gain", "Squashed Bug Games", "", "", "",
    "1.0.0", "Halves the signal", kEffectFeatures};
const clap_plugin_descriptor_t kCrashDesc = {
    CLAP_VERSION_INIT, "com.squashedbuggames.test.crash", "RGS Test Crash", "Squashed Bug Games", "", "", "",
    "1.0.0", "Crashes on its 100th block", kEffectFeatures};

struct TestPlugin {
    clap_plugin_t plugin{};
    bool crashes = false;
    int blocks = 0;
};

TestPlugin* Self(const clap_plugin_t* p) { return static_cast<TestPlugin*>(p->plugin_data); }

std::uint32_t PortCount(const clap_plugin_t*, bool) { return 1; }

bool PortGet(const clap_plugin_t*, std::uint32_t index, bool isInput, clap_audio_port_info_t* info) {
    if (index != 0) return false;
    info->id = isInput ? 0 : 1;
    std::strncpy(info->name, isInput ? "In" : "Out", sizeof(info->name));
    info->flags = CLAP_AUDIO_PORT_IS_MAIN;
    info->channel_count = 2;
    info->port_type = CLAP_PORT_STEREO;
    info->in_place_pair = CLAP_INVALID_ID;
    return true;
}

const clap_plugin_audio_ports_t kPorts = {PortCount, PortGet};

clap_process_status Process(const clap_plugin_t* p, const clap_process_t* process) {
    TestPlugin* self = Self(p);
    if (self->crashes && ++self->blocks == 100) {
        std::raise(SIGSEGV);
    }
    const float gain = self->crashes ? 1.0f : 0.5f;
    for (std::uint32_t ch = 0; ch < 2; ++ch) {
        const float* in = process->audio_inputs[0].data32[ch];
        float* out = process->audio_outputs[0].data32[ch];
        for (std::uint32_t i = 0; i < process->frames_count; ++i) {
            out[i] = in[i] * gain;
        }
    }
    return CLAP_PROCESS_CONTINUE;
}

const clap_plugin_t* Create(const clap_plugin_descriptor_t* desc, bool crashes) {
    auto* self = new TestPlugin();
    self->crashes = crashes;
    self->plugin.desc = desc;
    self->plugin.plugin_data = self;
    self->plugin.init = [](const clap_plugin_t*) { return true; };
    self->plugin.destroy = [](const clap_plugin_t* p) { delete Self(p); };
    self->plugin.activate = [](const clap_plugin_t*, double, std::uint32_t, std::uint32_t) { return true; };
    self->plugin.deactivate = [](const clap_plugin_t*) {};
    self->plugin.start_processing = [](const clap_plugin_t*) { return true; };
    self->plugin.stop_processing = [](const clap_plugin_t*) {};
    self->plugin.reset = [](const clap_plugin_t*) {};
    self->plugin.process = Process;
    self->plugin.get_extension = [](const clap_plugin_t*, const char* id) -> const void* {
        return std::strcmp(id, CLAP_EXT_AUDIO_PORTS) == 0 ? &kPorts : nullptr;
    };
    self->plugin.on_main_thread = [](const clap_plugin_t*) {};
    return &self->plugin;
}

const clap_plugin_factory_t kFactory = {
    [](const clap_plugin_factory_t*) -> std::uint32_t { return 2; },
    [](const clap_plugin_factory_t*, std::uint32_t index) -> const clap_plugin_descriptor_t* {
        return index == 0 ? &kGainDesc : (index == 1 ? &kCrashDesc : nullptr);
    },
    [](const clap_plugin_factory_t*, const clap_host_t*, const char* id) -> const clap_plugin_t* {
        if (std::strcmp(id, kGainDesc.id) == 0) return Create(&kGainDesc, false);
        if (std::strcmp(id, kCrashDesc.id) == 0) return Create(&kCrashDesc, true);
        return nullptr;
    }};

bool EntryInit(const char*) {
#if defined(RGSDAW_TEST_BAD_SCAN) && RGSDAW_TEST_BAD_SCAN == 1
    std::raise(SIGSEGV);
#elif defined(RGSDAW_TEST_BAD_SCAN) && RGSDAW_TEST_BAD_SCAN == 2
    std::this_thread::sleep_for(std::chrono::seconds(60));
#endif
    return true;
}

} // namespace

extern "C" {
const clap_plugin_entry_t clap_entry = {
    CLAP_VERSION_INIT, EntryInit, [] {},
    [](const char* id) -> const void* { return std::strcmp(id, CLAP_PLUGIN_FACTORY_ID) == 0 ? &kFactory : nullptr; }};
}
