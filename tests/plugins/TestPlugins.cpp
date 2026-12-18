// Test CLAP plugins for the plugin host tests. Never shipped.
//
// rgsdaw-test-plugins.clap holds two plugins:
//   com.squashedbuggames.test.gain   halves the signal (so tests can hear it).
//                                    Parameter 7 "Gain" (0..2, default 0.5),
//                                    automatable. Saved settings: the gain. A block with
//                                    a sample above 0.99 stands in for a user
//                                    turning its knob: the gain drops to 0.25
//                                    and the plugin reports the change (a
//                                    parameter event, and the host's state
//                                    extension mark_dirty).
//   com.squashedbuggames.test.crash  passes audio through, then crashes the
//                                    host process (SIGSEGV) on its 100th block
//   com.squashedbuggames.test.synth  instrument: a sine per held note
//                                    (CLAP note events), level 0.25 x velocity;
//                                    parameter 3 "Level" (0..1) moves it live.
//                                    Saved settings: the level. Key 127 stands
//                                    in for a knob turn: the level doubles
//                                    (once) and the plugin marks itself dirty.
//   com.squashedbuggames.test.midisynth  the same, taking only MIDI events
//   com.squashedbuggames.test.latency  delays the signal by 100 frames and
//                                    says so (latency extension), with a
//                                    tail of 100 frames; a block with a
//                                    sample above 0.99 makes it 200
// rgsdaw-test-bad-scan.clap: built with RGSDAW_TEST_BAD_SCAN=1 (crash on load)
// or =2 (hang on load), to test the scanner's failure handling.

#include <clap/clap.h>

#include "TestPluginWindow.h"

#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <thread>
#include <algorithm>
#include <atomic>
#include <cstdint>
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

namespace {

const char* const kEffectFeatures[] = {CLAP_PLUGIN_FEATURE_AUDIO_EFFECT, CLAP_PLUGIN_FEATURE_STEREO, nullptr};

const clap_plugin_descriptor_t kGainDesc = {
    CLAP_VERSION_INIT, "com.squashedbuggames.test.gain", "RGS Test Gain", "Squashed Bug Games", "", "", "",
    "1.0.0", "Halves the signal", kEffectFeatures};
const clap_plugin_descriptor_t kCrashDesc = {
    CLAP_VERSION_INIT, "com.squashedbuggames.test.crash", "RGS Test Crash", "Squashed Bug Games", "", "", "",
    "1.0.0", "Crashes on its 100th block", kEffectFeatures};

constexpr clap_id kGainParam = 7;
constexpr clap_id kLevelParam = 3;

struct TestPlugin {
    clap_plugin_t plugin{};
    const clap_host_t* host = nullptr;
    bool crashes = false;
    int blocks = 0;
    std::atomic<float> gain{0.5f};
    bool turned = false; // audio thread: the knob turn was reported
};

// Settings blob shared by the test plugins: "RGST" then one float.
bool SaveFloat(const clap_ostream_t* stream, float value) {
    char data[8] = {'R', 'G', 'S', 'T'};
    std::memcpy(data + 4, &value, 4);
    return stream->write(stream, data, 8) == 8;
}

bool LoadFloat(const clap_istream_t* stream, float& value) {
    char data[8];
    std::int64_t got = 0;
    while (got < 8) {
        const std::int64_t n = stream->read(stream, data + got, static_cast<std::uint64_t>(8 - got));
        if (n <= 0) return false;
        got += n;
    }
    if (std::memcmp(data, "RGST", 4) != 0) return false;
    std::memcpy(&value, data + 4, 4);
    return std::isfinite(value);
}

void MarkDirty(const clap_host_t* host) {
    const auto* state = static_cast<const clap_host_state_t*>(host->get_extension(host, CLAP_EXT_STATE));
    if (state != nullptr) state->mark_dirty(host);
}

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
    if (!self->crashes && !self->turned) {
        bool loud = false;
        for (std::uint32_t i = 0; i < process->frames_count; ++i) {
            loud = loud || process->audio_inputs[0].data32[0][i] > 0.99f;
        }
        if (loud) {
            self->turned = true;
            self->gain.store(0.25f);
            clap_event_param_value_t e{};
            e.header = {sizeof(e), 0, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_PARAM_VALUE, 0};
            e.param_id = kGainParam;
            e.note_id = -1;
            e.port_index = -1;
            e.channel = -1;
            e.key = -1;
            e.value = 0.25;
            process->out_events->try_push(process->out_events, &e.header);
            self->host->request_callback(self->host); // mark_dirty is main thread only
        }
    }
    // Automation of "Gain" (parameter events), from its frame on.
    std::uint32_t at = 0;
    auto run = [&](std::uint32_t to) {
        const float gain = self->crashes ? 1.0f : self->gain.load();
        for (std::uint32_t ch = 0; ch < 2; ++ch) {
            const float* in = process->audio_inputs[0].data32[ch];
            float* out = process->audio_outputs[0].data32[ch];
            for (std::uint32_t i = at; i < to; ++i) out[i] = in[i] * gain;
        }
        at = to;
    };
    const std::uint32_t count = process->in_events->size(process->in_events);
    for (std::uint32_t e = 0; e < count; ++e) {
        const clap_event_header_t* h = process->in_events->get(process->in_events, e);
        if (h->space_id != CLAP_CORE_EVENT_SPACE_ID || h->type != CLAP_EVENT_PARAM_VALUE) continue;
        const auto* pv = reinterpret_cast<const clap_event_param_value_t*>(h);
        if (pv->param_id != kGainParam) continue;
        run(std::min(h->time, process->frames_count));
        self->gain.store(static_cast<float>(pv->value));
    }
    run(process->frames_count);
    return CLAP_PROCESS_CONTINUE;
}

// The gain's parameter: id 7 (not 0, so hosts can't get away with indexes).
const clap_plugin_params_t kGainParams = {
    [](const clap_plugin_t*) -> std::uint32_t { return 1; },
    [](const clap_plugin_t*, std::uint32_t index, clap_param_info_t* info) {
        if (index != 0) return false;
        *info = {};
        info->id = kGainParam;
        info->flags = CLAP_PARAM_IS_AUTOMATABLE;
        std::strncpy(info->name, "Gain", sizeof(info->name));
        info->min_value = 0.0;
        info->max_value = 2.0;
        info->default_value = 0.5;
        return true;
    },
    [](const clap_plugin_t* p, clap_id id, double* value) {
        if (id != kGainParam) return false;
        *value = Self(p)->gain.load();
        return true;
    },
    [](const clap_plugin_t*, clap_id, double value, char* out, std::uint32_t size) {
        std::snprintf(out, size, "%.2f", value);
        return true;
    },
    [](const clap_plugin_t*, clap_id, const char* text, double* value) {
        *value = std::atof(text);
        return true;
    },
    [](const clap_plugin_t* p, const clap_input_events_t* in, const clap_output_events_t*) {
        for (std::uint32_t e = 0; e < in->size(in); ++e) {
            const clap_event_header_t* h = in->get(in, e);
            if (h->space_id == CLAP_CORE_EVENT_SPACE_ID && h->type == CLAP_EVENT_PARAM_VALUE &&
                reinterpret_cast<const clap_event_param_value_t*>(h)->param_id == kGainParam) {
                Self(p)->gain.store(static_cast<float>(reinterpret_cast<const clap_event_param_value_t*>(h)->value));
            }
        }
    }};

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
#if RGSDAW_TEST_HAS_EDITOR
    void* view = nullptr; // editor (Windows and macOS builds)
#endif
    double sampleRate = 48000.0;
    Voice voices[16];
    const clap_host_t* host = nullptr;
    std::atomic<float> level{0.25f};
};

TestSynth* Synth(const clap_plugin_t* p) { return static_cast<TestSynth*>(p->plugin_data); }

void SynthNote(TestSynth* s, bool on, int key, double velocity) {
    if (on && key == 127) { // stands in for a knob turn
        if (s->level.load() < 0.3f) {
            s->level.store(0.5f);
            s->host->request_callback(s->host);
        }
        return;
    }
    if (on) {
        for (Voice& v : s->voices) {
            if (v.key < 0) {
                v = {key, 0.0, static_cast<float>(velocity), 0};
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
        const float level = s->level.load();
        for (std::uint32_t i = from; i < to && v.key >= 0; ++i) {
            float g = v.level * level;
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

#if RGSDAW_TEST_HAS_EDITOR
// Editor: an embedded child view (Win32, Cocoa or X11).
#if defined(_WIN32)
constexpr const char* kSynthWindowApi = CLAP_WINDOW_API_WIN32;
#elif defined(__APPLE__)
constexpr const char* kSynthWindowApi = CLAP_WINDOW_API_COCOA;
#else
constexpr const char* kSynthWindowApi = CLAP_WINDOW_API_X11;
#endif
// The parent as the view API takes it: a pointer, or the X11 window id in one.
void* ParentOf(const clap_window_t* window) {
#if defined(_WIN32) || defined(__APPLE__)
    return window->ptr;
#else
    return reinterpret_cast<void*>(static_cast<std::uintptr_t>(window->x11));
#endif
}
void*& ViewOf(const clap_plugin_t* p) { return Synth(p)->view; }
bool SynthApiSupported(const clap_plugin_t*, const char* api, bool floating) {
    return !floating && std::strcmp(api, kSynthWindowApi) == 0;
}
const clap_plugin_gui_t kSynthGui = {
    SynthApiSupported,
    [](const clap_plugin_t*, const char** api, bool* floating) {
        *api = kSynthWindowApi;
        *floating = false;
        return true;
    },
    SynthApiSupported,
    [](const clap_plugin_t* p) {
        rgsdaw_test::DestroyTestView(ViewOf(p));
        ViewOf(p) = nullptr;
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
        const std::string text = std::string(Synth(p)->midiOnly ? "RGS Test MIDI Synth" : "RGS Test Synth") + "\n" +
                                 rgsdaw_test::kPlatformLabel + " plugin window (CLAP)";
        ViewOf(p) = rgsdaw_test::CreateTestView(ParentOf(window), text.c_str());
        return ViewOf(p) != nullptr;
    },
    [](const clap_plugin_t*, const clap_window_t*) { return false; },
    [](const clap_plugin_t*, const char*) {},
    [](const clap_plugin_t* p) {
        rgsdaw_test::ShowTestView(ViewOf(p), true);
        return true;
    },
    [](const clap_plugin_t* p) {
        rgsdaw_test::ShowTestView(ViewOf(p), false);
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
        if (h->type == CLAP_EVENT_PARAM_VALUE && reinterpret_cast<const clap_event_param_value_t*>(h)->param_id == kLevelParam) {
            s->level.store(static_cast<float>(reinterpret_cast<const clap_event_param_value_t*>(h)->value));
        } else if (!s->midiOnly && (h->type == CLAP_EVENT_NOTE_ON || h->type == CLAP_EVENT_NOTE_OFF)) {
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

const clap_plugin_params_t kSynthParams = {
    [](const clap_plugin_t*) -> std::uint32_t { return 1; },
    [](const clap_plugin_t*, std::uint32_t index, clap_param_info_t* info) {
        if (index != 0) return false;
        *info = {};
        info->id = kLevelParam;
        info->flags = CLAP_PARAM_IS_AUTOMATABLE;
        std::strncpy(info->name, "Level", sizeof(info->name));
        info->min_value = 0.0;
        info->max_value = 1.0;
        info->default_value = 0.25;
        return true;
    },
    [](const clap_plugin_t* p, clap_id id, double* value) {
        if (id != kLevelParam) return false;
        *value = Synth(p)->level.load();
        return true;
    },
    [](const clap_plugin_t*, clap_id, double value, char* out, std::uint32_t size) {
        std::snprintf(out, size, "%.2f", value);
        return true;
    },
    [](const clap_plugin_t*, clap_id, const char* text, double* value) {
        *value = std::atof(text);
        return true;
    },
    [](const clap_plugin_t*, const clap_input_events_t*, const clap_output_events_t*) {}};

const clap_plugin_state_t kSynthState = {
    [](const clap_plugin_t* p, const clap_ostream_t* stream) { return SaveFloat(stream, Synth(p)->level.load()); },
    [](const clap_plugin_t* p, const clap_istream_t* stream) {
        float v = 0.0f;
        if (!LoadFloat(stream, v)) return false;
        Synth(p)->level.store(v);
        return true;
    }};

const clap_plugin_state_t kGainState = {
    [](const clap_plugin_t* p, const clap_ostream_t* stream) { return SaveFloat(stream, Self(p)->gain.load()); },
    [](const clap_plugin_t* p, const clap_istream_t* stream) {
        float v = 0.0f;
        if (!LoadFloat(stream, v)) return false;
        Self(p)->gain.store(v);
        return true;
    }};

const clap_plugin_t* CreateSynth(const clap_plugin_descriptor_t* desc, const clap_host_t* host, bool midiOnly) {
    auto* self = new TestSynth();
    self->host = host;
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
        if (std::strcmp(id, CLAP_EXT_STATE) == 0) return &kSynthState;
        if (std::strcmp(id, CLAP_EXT_PARAMS) == 0) return &kSynthParams;
#if RGSDAW_TEST_HAS_EDITOR
        if (std::strcmp(id, CLAP_EXT_GUI) == 0) return &kSynthGui;
#endif
        return nullptr;
    };
    self->plugin.on_main_thread = [](const clap_plugin_t* p) { MarkDirty(Synth(p)->host); };
    return &self->plugin;
}

const clap_plugin_t* Create(const clap_plugin_descriptor_t* desc, const clap_host_t* host, bool crashes) {
    auto* self = new TestPlugin();
    self->host = host;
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
    self->plugin.get_extension = [](const clap_plugin_t* p, const char* id) -> const void* {
        if (std::strcmp(id, CLAP_EXT_AUDIO_PORTS) == 0) return &kPorts;
        if (std::strcmp(id, CLAP_EXT_STATE) == 0 && !Self(p)->crashes) return &kGainState;
        if (std::strcmp(id, CLAP_EXT_PARAMS) == 0 && !Self(p)->crashes) return &kGainParams;
        return nullptr;
    };
    self->plugin.on_main_thread = [](const clap_plugin_t* p) { MarkDirty(Self(p)->host); };
    return &self->plugin;
}

// --- Latency plugin ----------------------------------------------------------

const clap_plugin_descriptor_t kLatencyDesc = {
    CLAP_VERSION_INIT, "com.squashedbuggames.test.latency", "RGS Test Latency", "Squashed Bug Games", "", "", "",
    "1.0.0", "Delays the signal and reports it", kEffectFeatures};

struct LatencyPlugin {
    clap_plugin_t plugin{};
    const clap_host_t* host = nullptr;
    std::atomic<std::uint32_t> latency{100};
    float ring[2][256]{};
    std::uint32_t pos = 0;
};

LatencyPlugin* Lat(const clap_plugin_t* p) { return static_cast<LatencyPlugin*>(p->plugin_data); }

clap_process_status LatencyProcess(const clap_plugin_t* p, const clap_process_t* process) {
    LatencyPlugin* self = Lat(p);
    for (std::uint32_t i = 0; i < process->frames_count; ++i) {
        if (process->audio_inputs[0].data32[0][i] > 0.99f && self->latency.load() == 100) {
            self->latency.store(200);
            self->host->request_callback(self->host);
        }
    }
    const std::uint32_t lat = self->latency.load();
    for (std::uint32_t i = 0; i < process->frames_count; ++i) {
        for (std::uint32_t ch = 0; ch < 2; ++ch) {
            const float x = process->audio_inputs[0].data32[ch][i];
            process->audio_outputs[0].data32[ch][i] = self->ring[ch][(self->pos + 256 - lat) % 256];
            self->ring[ch][self->pos] = x;
        }
        self->pos = (self->pos + 1) % 256;
    }
    return CLAP_PROCESS_CONTINUE;
}

const clap_plugin_latency_t kLatencyExt = {[](const clap_plugin_t* p) { return Lat(p)->latency.load(); }};
const clap_plugin_tail_t kTailExt = {[](const clap_plugin_t*) -> std::uint32_t { return 100; }};

const clap_plugin_t* CreateLatency(const clap_host_t* host) {
    auto* self = new LatencyPlugin();
    self->host = host;
    self->plugin.desc = &kLatencyDesc;
    self->plugin.plugin_data = self;
    self->plugin.init = [](const clap_plugin_t*) { return true; };
    self->plugin.destroy = [](const clap_plugin_t* p) { delete Lat(p); };
    self->plugin.activate = [](const clap_plugin_t*, double, std::uint32_t, std::uint32_t) { return true; };
    self->plugin.deactivate = [](const clap_plugin_t*) {};
    self->plugin.start_processing = [](const clap_plugin_t*) { return true; };
    self->plugin.stop_processing = [](const clap_plugin_t*) {};
    self->plugin.reset = [](const clap_plugin_t*) {};
    self->plugin.process = LatencyProcess;
    self->plugin.get_extension = [](const clap_plugin_t*, const char* id) -> const void* {
        if (std::strcmp(id, CLAP_EXT_AUDIO_PORTS) == 0) return &kPorts;
        if (std::strcmp(id, CLAP_EXT_LATENCY) == 0) return &kLatencyExt;
        if (std::strcmp(id, CLAP_EXT_TAIL) == 0) return &kTailExt;
        return nullptr;
    };
    self->plugin.on_main_thread = [](const clap_plugin_t* p) {
        const clap_host_t* h = Lat(p)->host;
        const auto* latency = static_cast<const clap_host_latency_t*>(h->get_extension(h, CLAP_EXT_LATENCY));
        if (latency != nullptr) latency->changed(h);
    };
    return &self->plugin;
}

// --- Drum kit: a multi-output instrument --------------------------------------
// A main output and 8 named ones, like a drum plugin's kit pieces. A piece's
// key plays its own pitch at 0.25 for kKitHitFrames on its own output only
// (stereo pieces in both channels); the main output stays silent, so every
// sound is somewhere a test can find it.

const clap_plugin_descriptor_t kKitDesc = {
    CLAP_VERSION_INIT, "com.squashedbuggames.test.drumkit", "RGS Test Drum Kit", "Squashed Bug Games", "", "", "",
    "1.0.0", "Eight kit pieces, each on its own output", kInstrumentFeatures};

struct KitPiece {
    const char* name;
    std::uint32_t channels;
    int key;
    double hz;
};
constexpr KitPiece kKitPieces[] = {{"Kick", 1, 36, 60.0},  {"Snare", 1, 38, 200.0}, {"Tom 1", 1, 48, 120.0},
                                   {"Tom 2", 1, 45, 90.0}, {"Hats", 1, 42, 3000.0}, {"Ride", 2, 51, 1500.0},
                                   {"OH", 2, 49, 700.0},   {"Room", 2, 47, 450.0}};
constexpr std::uint32_t kKitOutputs = 8;
constexpr std::uint32_t kKitHitFrames = 4800;

struct Kit {
    clap_plugin_t plugin{};
    const clap_host_t* host = nullptr;
    double sampleRate = 48000.0;
    std::uint32_t left[kKitOutputs]{}; // frames still to play
    double phase[kKitOutputs]{};
};

Kit* KitOf(const clap_plugin_t* p) { return static_cast<Kit*>(p->plugin_data); }

std::uint32_t KitAudioCount(const clap_plugin_t*, bool isInput) { return isInput ? 0 : 1 + kKitOutputs; }
bool KitAudioGet(const clap_plugin_t*, std::uint32_t index, bool isInput, clap_audio_port_info_t* info) {
    if (isInput || index > kKitOutputs) return false;
    info->id = index;
    info->flags = index == 0 ? CLAP_AUDIO_PORT_IS_MAIN : 0;
    info->channel_count = index == 0 ? 2 : kKitPieces[index - 1].channels;
    info->port_type = info->channel_count == 2 ? CLAP_PORT_STEREO : CLAP_PORT_MONO;
    info->in_place_pair = CLAP_INVALID_ID;
    std::snprintf(info->name, sizeof(info->name), "%s", index == 0 ? "Main" : kKitPieces[index - 1].name);
    return true;
}
const clap_plugin_audio_ports_t kKitPorts = {KitAudioCount, KitAudioGet};

void KitHit(Kit* k, int key) {
    for (std::uint32_t i = 0; i < kKitOutputs; ++i) {
        if (kKitPieces[i].key == key) {
            k->left[i] = kKitHitFrames;
            k->phase[i] = 0.0;
        }
    }
}

void KitRender(Kit* k, const clap_process_t* process, std::uint32_t from, std::uint32_t to) {
    for (std::uint32_t i = 0; i < kKitOutputs; ++i) {
        const clap_audio_buffer_t& out = process->audio_outputs[i + 1];
        const double step = 2.0 * 3.141592653589793 * kKitPieces[i].hz / k->sampleRate;
        for (std::uint32_t f = from; f < to && k->left[i] > 0; ++f, --k->left[i]) {
            const float v = 0.25f * static_cast<float>(std::sin(k->phase[i]));
            k->phase[i] += step;
            for (std::uint32_t c = 0; c < out.channel_count; ++c) out.data32[c][f] = v;
        }
    }
}

clap_process_status KitProcess(const clap_plugin_t* p, const clap_process_t* process) {
    Kit* k = KitOf(p);
    const std::uint32_t frames = process->frames_count;
    for (std::uint32_t port = 0; port < process->audio_outputs_count; ++port) {
        const clap_audio_buffer_t& out = process->audio_outputs[port];
        for (std::uint32_t c = 0; c < out.channel_count; ++c) std::memset(out.data32[c], 0, frames * sizeof(float));
    }
    if (process->audio_outputs_count < 1 + kKitOutputs) return CLAP_PROCESS_ERROR; // a host must give every port a buffer
    std::uint32_t at = 0;
    const std::uint32_t count = process->in_events->size(process->in_events);
    for (std::uint32_t e = 0; e < count; ++e) {
        const clap_event_header_t* h = process->in_events->get(process->in_events, e);
        const std::uint32_t when = std::min(h->time, frames);
        KitRender(k, process, at, when);
        at = when;
        if (h->space_id != CLAP_CORE_EVENT_SPACE_ID) continue;
        if (h->type == CLAP_EVENT_NOTE_ON) {
            KitHit(k, reinterpret_cast<const clap_event_note_t*>(h)->key);
        } else if (h->type == CLAP_EVENT_MIDI) {
            const auto* m = reinterpret_cast<const clap_event_midi_t*>(h);
            if ((m->data[0] & 0xF0) == 0x90 && m->data[2] > 0) KitHit(k, m->data[1]);
        }
    }
    KitRender(k, process, at, frames);
    return CLAP_PROCESS_CONTINUE;
}

std::uint32_t KitNoteCount(const clap_plugin_t*, bool isInput) { return isInput ? 1 : 0; }
bool KitNoteGet(const clap_plugin_t*, std::uint32_t index, bool isInput, clap_note_port_info_t* info) {
    if (!isInput || index != 0) return false;
    info->id = 0;
    info->supported_dialects = CLAP_NOTE_DIALECT_CLAP | CLAP_NOTE_DIALECT_MIDI;
    info->preferred_dialect = CLAP_NOTE_DIALECT_CLAP;
    std::strncpy(info->name, "Notes", sizeof(info->name));
    return true;
}
const clap_plugin_note_ports_t kKitNotePorts = {KitNoteCount, KitNoteGet};

const clap_plugin_t* CreateKit(const clap_host_t* host) {
    auto* self = new Kit();
    self->host = host;
    self->plugin.desc = &kKitDesc;
    self->plugin.plugin_data = self;
    self->plugin.init = [](const clap_plugin_t*) { return true; };
    self->plugin.destroy = [](const clap_plugin_t* p) { delete KitOf(p); };
    self->plugin.activate = [](const clap_plugin_t* p, double rate, std::uint32_t, std::uint32_t) {
        KitOf(p)->sampleRate = rate;
        return true;
    };
    self->plugin.deactivate = [](const clap_plugin_t*) {};
    self->plugin.start_processing = [](const clap_plugin_t*) { return true; };
    self->plugin.stop_processing = [](const clap_plugin_t*) {};
    self->plugin.reset = [](const clap_plugin_t*) {};
    self->plugin.process = KitProcess;
    self->plugin.get_extension = [](const clap_plugin_t*, const char* id) -> const void* {
        if (std::strcmp(id, CLAP_EXT_AUDIO_PORTS) == 0) return &kKitPorts;
        if (std::strcmp(id, CLAP_EXT_NOTE_PORTS) == 0) return &kKitNotePorts;
        return nullptr;
    };
    self->plugin.on_main_thread = [](const clap_plugin_t*) {};
    return &self->plugin;
}

const clap_plugin_factory_t kFactory = {
    [](const clap_plugin_factory_t*) -> std::uint32_t { return 6; },
    [](const clap_plugin_factory_t*, std::uint32_t index) -> const clap_plugin_descriptor_t* {
        const clap_plugin_descriptor_t* all[] = {&kGainDesc, &kCrashDesc, &kSynthDesc, &kMidiSynthDesc, &kLatencyDesc, &kKitDesc};
        return index < 6 ? all[index] : nullptr;
    },
    [](const clap_plugin_factory_t*, const clap_host_t* host, const char* id) -> const clap_plugin_t* {
        if (std::strcmp(id, kGainDesc.id) == 0) return Create(&kGainDesc, host, false);
        if (std::strcmp(id, kCrashDesc.id) == 0) return Create(&kCrashDesc, host, true);
        if (std::strcmp(id, kSynthDesc.id) == 0) return CreateSynth(&kSynthDesc, host, false);
        if (std::strcmp(id, kMidiSynthDesc.id) == 0) return CreateSynth(&kMidiSynthDesc, host, true);
        if (std::strcmp(id, kLatencyDesc.id) == 0) return CreateLatency(host);
        if (std::strcmp(id, kKitDesc.id) == 0) return CreateKit(host);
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
