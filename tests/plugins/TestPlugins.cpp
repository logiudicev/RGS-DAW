// Test CLAP plugins for the plugin host tests. Never shipped.
//
// rgsdaw-test-plugins.clap holds two plugins:
//   com.squashedbuggames.test.gain   halves the signal (so tests can hear it)
//   com.squashedbuggames.test.crash  passes audio through, then crashes the
//                                    host process (SIGSEGV) on its 100th block
//   com.squashedbuggames.test.synth  instrument: a sine per held note
//                                    (CLAP note events), level 0.25 x velocity
//   com.squashedbuggames.test.midisynth  the same, taking only MIDI events
// rgsdaw-test-bad-scan.clap: built with RGSDAW_TEST_BAD_SCAN=1 (crash on load)
// or =2 (hang on load), to test the scanner's failure handling.

#include <clap/clap.h>

#include "TestPluginWindow.h"

#include <chrono>
#include <cmath>
#include <csignal>
#include <cstring>
#include <thread>
#include <algorithm>

// A real crash: SIGSEGV on Linux, an access violation on Windows (where
// raise(SIGSEGV) would only end the process tidily).
[[maybe_unused]] static void CrashNow() {
#if defined(_WIN32)
    *static_cast<volatile int*>(nullptr) = 0;
#else
    std::raise(SIGSEGV);
#endif
}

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
        CrashNow();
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

// --- Test synth ----------------------------------------------------------------

const char* const kInstrumentFeatures[] = {CLAP_PLUGIN_FEATURE_INSTRUMENT, CLAP_PLUGIN_FEATURE_SYNTHESIZER,
                                           CLAP_PLUGIN_FEATURE_STEREO, nullptr};
const clap_plugin_descriptor_t kSynthDesc = {
    CLAP_VERSION_INIT, "com.squashedbuggames.test.synth", "RGS Test Synth", "Squashed Bug Games", "", "", "",
    "1.0.0", "A sine per held note", kInstrumentFeatures};
const clap_plugin_descriptor_t kMidiSynthDesc = {
    CLAP_VERSION_INIT, "com.squashedbuggames.test.midisynth", "RGS Test MIDI Synth", "Squashed Bug Games", "", "", "",
    "1.0.0", "A sine per held note, MIDI input only", kInstrumentFeatures};

struct Voice {
    int key = -1;     // -1: free
    double phase = 0.0;
    float level = 0.0f;
    int fade = 0;     // >0: releasing, frames left
};

struct TestSynth {
    clap_plugin_t plugin{};
    bool midiOnly = false;
#if defined(_WIN32)
    HWND view = nullptr; // editor (Windows builds only)
#endif
    double sampleRate = 48000.0;
    Voice voices[16];
};

TestSynth* Synth(const clap_plugin_t* p) { return static_cast<TestSynth*>(p->plugin_data); }

void SynthNote(TestSynth* s, bool on, int key, double velocity) {
    if (on) {
        for (Voice& v : s->voices) {
            if (v.key < 0) {
                v = {key, 0.0, 0.25f * static_cast<float>(velocity), 0};
                return;
            }
        }
        return;
    }
    for (Voice& v : s->voices) {
        if (v.key == key && v.fade == 0) {
            v.fade = static_cast<int>(s->sampleRate * 0.005); // 5 ms release
            return;
        }
    }
}

void SynthRender(TestSynth* s, float* l, float* r, std::uint32_t from, std::uint32_t to) {
    for (Voice& v : s->voices) {
        if (v.key < 0) continue;
        const double step = 2.0 * 3.14159265358979 * 440.0 * std::pow(2.0, (v.key - 69) / 12.0) / s->sampleRate;
        const int fadeTotal = static_cast<int>(s->sampleRate * 0.005);
        for (std::uint32_t i = from; i < to && v.key >= 0; ++i) {
            float g = v.level;
            if (v.fade > 0) {
                g *= static_cast<float>(v.fade) / static_cast<float>(fadeTotal);
                if (--v.fade == 0) v.key = -1;
            }
            const float x = g * static_cast<float>(std::sin(v.phase));
            l[i] += x;
            r[i] += x;
            v.phase += step;
        }
    }
}

std::uint32_t SynthAudioCount(const clap_plugin_t*, bool isInput) { return isInput ? 0 : 1; }
bool SynthAudioGet(const clap_plugin_t*, std::uint32_t index, bool isInput, clap_audio_port_info_t* info) {
    if (isInput || index != 0) return false;
    info->id = 1;
    std::strncpy(info->name, "Out", sizeof(info->name));
    info->flags = CLAP_AUDIO_PORT_IS_MAIN;
    info->channel_count = 2;
    info->port_type = CLAP_PORT_STEREO;
    info->in_place_pair = CLAP_INVALID_ID;
    return true;
}
const clap_plugin_audio_ports_t kSynthPorts = {SynthAudioCount, SynthAudioGet};

std::uint32_t SynthNoteCount(const clap_plugin_t*, bool isInput) { return isInput ? 1 : 0; }
bool SynthNoteGet(const clap_plugin_t* p, std::uint32_t index, bool isInput, clap_note_port_info_t* info) {
    if (!isInput || index != 0) return false;
    info->id = 0;
    info->supported_dialects = Synth(p)->midiOnly ? CLAP_NOTE_DIALECT_MIDI : (CLAP_NOTE_DIALECT_CLAP | CLAP_NOTE_DIALECT_MIDI);
    info->preferred_dialect = Synth(p)->midiOnly ? CLAP_NOTE_DIALECT_MIDI : CLAP_NOTE_DIALECT_CLAP;
    std::strncpy(info->name, "Notes", sizeof(info->name));
    return true;
}
const clap_plugin_note_ports_t kSynthNotePorts = {SynthNoteCount, SynthNoteGet};

#if defined(_WIN32)
// Editor (Windows builds only): an embedded Win32 child window.
HWND& ViewOf(const clap_plugin_t* p) { return Synth(p)->view; }
const clap_plugin_gui_t kSynthGui = {
    [](const clap_plugin_t*, const char* api, bool floating) {
        return !floating && std::strcmp(api, CLAP_WINDOW_API_WIN32) == 0;
    },
    [](const clap_plugin_t*, const char** api, bool* floating) {
        *api = CLAP_WINDOW_API_WIN32;
        *floating = false;
        return true;
    },
    [](const clap_plugin_t*, const char* api, bool floating) { return !floating && std::strcmp(api, CLAP_WINDOW_API_WIN32) == 0; },
    [](const clap_plugin_t* p) {
        HWND& h = ViewOf(p);
        if (h != nullptr) DestroyWindow(h);
        h = nullptr;
    },
    [](const clap_plugin_t*, double) { return true; },
    [](const clap_plugin_t*, uint32_t* w, uint32_t* h) {
        *w = rgsdaw_test::kViewWidth;
        *h = rgsdaw_test::kViewHeight;
        return true;
    },
    [](const clap_plugin_t*) { return false; },
    [](const clap_plugin_t*, clap_gui_resize_hints_t*) { return false; },
    [](const clap_plugin_t*, uint32_t*, uint32_t*) { return false; },
    [](const clap_plugin_t*, uint32_t, uint32_t) { return false; },
    [](const clap_plugin_t* p, const clap_window_t* window) {
        const char* title = Synth(p)->midiOnly ? "RGS Test MIDI Synth\nWindows plugin window (CLAP)"
                                               : "RGS Test Synth\nWindows plugin window (CLAP)";
        ViewOf(p) = rgsdaw_test::CreateTestView(static_cast<HWND>(window->win32), title);
        return ViewOf(p) != nullptr;
    },
    [](const clap_plugin_t*, const clap_window_t*) { return false; },
    [](const clap_plugin_t*, const char*) {},
    [](const clap_plugin_t* p) {
        ShowWindow(ViewOf(p), SW_SHOW);
        return true;
    },
    [](const clap_plugin_t* p) {
        ShowWindow(ViewOf(p), SW_HIDE);
        return true;
    },
};
#endif

clap_process_status SynthProcess(const clap_plugin_t* p, const clap_process_t* process) {
    TestSynth* s = Synth(p);
    float* l = process->audio_outputs[0].data32[0];
    float* r = process->audio_outputs[0].data32[1];
    std::memset(l, 0, process->frames_count * sizeof(float));
    std::memset(r, 0, process->frames_count * sizeof(float));
    std::uint32_t at = 0;
    const std::uint32_t count = process->in_events->size(process->in_events);
    for (std::uint32_t e = 0; e < count; ++e) {
        const clap_event_header_t* h = process->in_events->get(process->in_events, e);
        const std::uint32_t when = std::min(h->time, process->frames_count);
        SynthRender(s, l, r, at, when);
        at = when;
        if (h->space_id != CLAP_CORE_EVENT_SPACE_ID) continue;
        if (!s->midiOnly && (h->type == CLAP_EVENT_NOTE_ON || h->type == CLAP_EVENT_NOTE_OFF)) {
            const auto* n = reinterpret_cast<const clap_event_note_t*>(h);
            SynthNote(s, h->type == CLAP_EVENT_NOTE_ON, n->key, n->velocity);
        } else if (h->type == CLAP_EVENT_MIDI) {
            const auto* m = reinterpret_cast<const clap_event_midi_t*>(h);
            const int status = m->data[0] & 0xF0;
            if (status == 0x90 && m->data[2] > 0) SynthNote(s, true, m->data[1], m->data[2] / 127.0);
            else if (status == 0x80 || status == 0x90) SynthNote(s, false, m->data[1], 0.0);
        }
    }
    SynthRender(s, l, r, at, process->frames_count);
    return CLAP_PROCESS_CONTINUE;
}

const clap_plugin_t* CreateSynth(const clap_plugin_descriptor_t* desc, bool midiOnly) {
    auto* self = new TestSynth();
    self->midiOnly = midiOnly;
    self->plugin.desc = desc;
    self->plugin.plugin_data = self;
    self->plugin.init = [](const clap_plugin_t*) { return true; };
    self->plugin.destroy = [](const clap_plugin_t* p) { delete Synth(p); };
    self->plugin.activate = [](const clap_plugin_t* p, double rate, std::uint32_t, std::uint32_t) {
        Synth(p)->sampleRate = rate;
        return true;
    };
    self->plugin.deactivate = [](const clap_plugin_t*) {};
    self->plugin.start_processing = [](const clap_plugin_t*) { return true; };
    self->plugin.stop_processing = [](const clap_plugin_t*) {};
    self->plugin.reset = [](const clap_plugin_t*) {};
    self->plugin.process = SynthProcess;
    self->plugin.get_extension = [](const clap_plugin_t*, const char* id) -> const void* {
        if (std::strcmp(id, CLAP_EXT_AUDIO_PORTS) == 0) return &kSynthPorts;
        if (std::strcmp(id, CLAP_EXT_NOTE_PORTS) == 0) return &kSynthNotePorts;
#if defined(_WIN32)
        if (std::strcmp(id, CLAP_EXT_GUI) == 0) return &kSynthGui;
#endif
        return nullptr;
    };
    self->plugin.on_main_thread = [](const clap_plugin_t*) {};
    return &self->plugin;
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
    [](const clap_plugin_factory_t*) -> std::uint32_t { return 4; },
    [](const clap_plugin_factory_t*, std::uint32_t index) -> const clap_plugin_descriptor_t* {
        const clap_plugin_descriptor_t* all[] = {&kGainDesc, &kCrashDesc, &kSynthDesc, &kMidiSynthDesc};
        return index < 4 ? all[index] : nullptr;
    },
    [](const clap_plugin_factory_t*, const clap_host_t*, const char* id) -> const clap_plugin_t* {
        if (std::strcmp(id, kGainDesc.id) == 0) return Create(&kGainDesc, false);
        if (std::strcmp(id, kCrashDesc.id) == 0) return Create(&kCrashDesc, true);
        if (std::strcmp(id, kSynthDesc.id) == 0) return CreateSynth(&kSynthDesc, false);
        if (std::strcmp(id, kMidiSynthDesc.id) == 0) return CreateSynth(&kMidiSynthDesc, true);
        return nullptr;
    }};

bool EntryInit(const char*) {
#if defined(RGSDAW_TEST_BAD_SCAN) && RGSDAW_TEST_BAD_SCAN == 1
    CrashNow();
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
