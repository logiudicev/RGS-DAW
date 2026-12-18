#include "rgsdaw/model/ProjectFile.h"
#include "rgsdaw/model/Sections.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <initializer_list>
#include <iterator>
#include <set>

namespace rgsdaw::model {

namespace fs = std::filesystem;

namespace {

using Json = nlohmann::ordered_json;

std::string_view SourceName(TrackSource s) { return s == TrackSource::Input ? "input" : "tone"; }

// Collects every problem with its JSON pointer, like the song manifest reader.
class Reader {
public:
    explicit Reader(std::vector<ProjectError>& errors) : errors_(errors) {}
    void Error(std::string path, std::string message) { errors_.push_back({std::move(path), std::move(message)}); }

    void RejectUnknown(const Json& object, const std::string& path, std::initializer_list<std::string_view> allowed) {
        for (const auto& [key, value] : object.items()) {
            (void)value;
            if (std::find(allowed.begin(), allowed.end(), key) == allowed.end()) Error(path + "/" + key, "unknown field");
        }
    }
    const Json* Get(const Json& object, const std::string& path, const char* key, bool required) {
        const auto it = object.find(key);
        if (it == object.end()) {
            if (required) Error(path + "/" + key, "is required");
            return nullptr;
        }
        return &*it;
    }
    bool String(const Json* v, const std::string& path, std::string& out) {
        if (v == nullptr) return false;
        if (!v->is_string()) {
            Error(path, "must be a string");
            return false;
        }
        out = v->get<std::string>();
        return true;
    }
    bool Bool(const Json* v, const std::string& path, bool& out) {
        if (v == nullptr) return false;
        if (!v->is_boolean()) {
            Error(path, "must be true or false");
            return false;
        }
        out = v->get<bool>();
        return true;
    }
    bool Number(const Json* v, const std::string& path, double min, double max, float& out) {
        if (v == nullptr) return false;
        if (!v->is_number() || !std::isfinite(v->get<double>()) || v->get<double>() < min || v->get<double>() > max) {
            Error(path, "must be a number from " + Trim(min) + " to " + Trim(max));
            return false;
        }
        out = static_cast<float>(v->get<double>());
        return true;
    }
    bool Integer(const Json* v, const std::string& path, std::int64_t min, std::int64_t max, std::int64_t& out) {
        if (v == nullptr) return false;
        if (!v->is_number_integer() || v->get<std::int64_t>() < min || v->get<std::int64_t>() > max) {
            Error(path, "must be a whole number from " + std::to_string(min) + " to " + std::to_string(max));
            return false;
        }
        out = v->get<std::int64_t>();
        return true;
    }

private:
    static std::string Trim(double v) {
        std::string s = std::to_string(v);
        s.erase(s.find_last_not_of('0') + 1);
        if (!s.empty() && s.back() == '.') s.pop_back();
        return s;
    }
    std::vector<ProjectError>& errors_;
};

// {"path", "id", "name"} -> PluginRef; every missing field is reported.
std::optional<PluginRef> ReadPluginRef(Reader& r, const Json& p, const std::string& pp) {
    if (!p.is_object()) {
        r.Error(pp, "must be an object");
        return std::nullopt;
    }
    r.RejectUnknown(p, pp, {"path", "id", "name"});
    PluginRef ref;
    const bool hasPath = r.String(r.Get(p, pp, "path", true), pp + "/path", ref.path);
    const bool hasId = r.String(r.Get(p, pp, "id", true), pp + "/id", ref.pluginId);
    const bool hasName = r.String(r.Get(p, pp, "name", true), pp + "/name", ref.name);
    if (hasPath && hasId && hasName) return ref;
    return std::nullopt;
}

Json PluginRefJson(const PluginRef& ref) { return Json{{"path", ref.path}, {"id", ref.pluginId}, {"name", ref.name}}; }

// An insert chain: [{"id", "effect", "params": {id: value}, "bypass"} or {"id", "plugin", "bypass"}].
void ReadInserts(Reader& r, const Json* chain, const std::string& path, std::vector<InsertSlot>& out) {
    if (chain == nullptr) return;
    if (!chain->is_array() || chain->size() > kMaxInserts) {
        r.Error(path, "must be an array of at most " + std::to_string(kMaxInserts) + " slots");
        return;
    }
    for (std::size_t i = 0; i < chain->size(); ++i) {
        const std::string sp = path + "/" + std::to_string(i);
        const Json& j = (*chain)[i];
        if (!j.is_object()) {
            r.Error(sp, "must be an object");
            continue;
        }
        r.RejectUnknown(j, sp, {"id", "effect", "params", "plugin", "bypass"});
        InsertSlot slot;
        std::int64_t v = 0;
        if (r.Integer(r.Get(j, sp, "id", true), sp + "/id", 1, 0xFFFFFFFF, v)) slot.id = static_cast<std::uint32_t>(v);
        r.String(r.Get(j, sp, "effect", false), sp + "/effect", slot.effect);
        if (const Json* plug = r.Get(j, sp, "plugin", false)) slot.plugin = ReadPluginRef(r, *plug, sp + "/plugin");
        if (slot.effect.empty() == !slot.plugin.has_value()) r.Error(sp, "a slot holds either an effect or a plugin");
        if (const Json* params = r.Get(j, sp, "params", false)) {
            if (!params->is_object() || !slot.effect.size()) {
                r.Error(sp + "/params", "must be an object, on an effect slot");
            } else {
                for (auto it = params->begin(); it != params->end(); ++it) {
                    if (!it.value().is_number()) {
                        r.Error(sp + "/params/" + it.key(), "must be a number");
                        continue;
                    }
                    slot.params.emplace_back(it.key(), it.value().get<float>());
                }
            }
        }
        r.Bool(r.Get(j, sp, "bypass", false), sp + "/bypass", slot.bypass);
        out.push_back(std::move(slot));
    }
}

Json InsertsJson(const std::vector<InsertSlot>& chain) {
    Json out = Json::array();
    for (const InsertSlot& s : chain) {
        Json j{{"id", s.id}};
        if (s.plugin) {
            j["plugin"] = PluginRefJson(*s.plugin);
        } else {
            j["effect"] = s.effect;
            Json params = Json::object();
            for (const auto& [id, value] : s.params) params[id] = value;
            j["params"] = std::move(params);
        }
        if (s.bypass) j["bypass"] = true;
        out.push_back(std::move(j));
    }
    return out;
}

bool Double(Reader& r, const Json* v, const std::string& path, double min, double max, double& out);

void ReadTrack(Reader& r, const Json& j, const std::string& path, Track& t) {
    if (!j.is_object()) {
        r.Error(path, "must be an object");
        return;
    }
    r.RejectUnknown(j, path, {"id", "name", "source", "toneHz", "stereo", "inputChannel", "gainDb", "pan", "muted",
                              "armed", "monitoring", "take", "plugin", "inserts", "instrument", "sampler", "color", "output", "sends",
                              "outputRoutes", "frozen", "swingMix"});
    std::int64_t id = 0;
    if (r.Integer(r.Get(j, path, "id", true), path + "/id", 1, 0xFFFFFFFF, id)) t.id = static_cast<std::uint32_t>(id);
    if (r.String(r.Get(j, path, "name", true), path + "/name", t.name) && t.name.empty()) r.Error(path + "/name", "must not be empty");
    std::string source;
    if (r.String(r.Get(j, path, "source", true), path + "/source", source)) {
        if (source == "tone") t.source = TrackSource::TestTone;
        else if (source == "input") t.source = TrackSource::Input;
        else r.Error(path + "/source", "must be \"tone\" or \"input\"");
    }
    r.Number(r.Get(j, path, "toneHz", false), path + "/toneHz", 20.0, 20000.0, t.toneHz);
    r.Bool(r.Get(j, path, "stereo", false), path + "/stereo", t.stereo);
    r.Number(r.Get(j, path, "swingMix", false), path + "/swingMix", 0.0, 1.0, t.swingMix);
    std::int64_t channel = 0;
    if (r.Integer(r.Get(j, path, "inputChannel", false), path + "/inputChannel", 0, 1, channel)) {
        t.inputChannel = static_cast<std::uint32_t>(channel);
    }
    r.Number(r.Get(j, path, "gainDb", true), path + "/gainDb", static_cast<double>(kMinGainDb),
             static_cast<double>(kMaxGainDb), t.gainDb);
    r.Number(r.Get(j, path, "pan", false), path + "/pan", -1.0, 1.0, t.pan);
    r.Bool(r.Get(j, path, "muted", false), path + "/muted", t.muted);
    r.Bool(r.Get(j, path, "armed", false), path + "/armed", t.armed);
    r.Bool(r.Get(j, path, "monitoring", false), path + "/monitoring", t.monitoring);
    std::int64_t color = 0;
    if (r.Integer(r.Get(j, path, "color", false), path + "/color", 0, 255, color)) t.color = static_cast<std::uint8_t>(color);
    std::int64_t out = 0;
    if (r.Integer(r.Get(j, path, "output", false), path + "/output", 0, 0xFFFFFFFF, out)) t.outputBus = static_cast<std::uint32_t>(out);
    if (const Json* routes = r.Get(j, path, "outputRoutes", false)) {
        if (!routes->is_array() || routes->size() > kMaxInstrumentOutputs) {
            r.Error(path + "/outputRoutes", "must be an array of at most 15 routes");
        } else {
            for (std::size_t i = 0; i < routes->size(); ++i) {
                const std::string rp = path + "/outputRoutes/" + std::to_string(i);
                const Json& rj = (*routes)[i];
                if (!rj.is_object()) {
                    r.Error(rp, "must be an object");
                    continue;
                }
                r.RejectUnknown(rj, rp, {"output", "name", "bus"});
                OutputRoute route;
                std::int64_t v = 0;
                if (r.Integer(r.Get(rj, rp, "output", true), rp + "/output", 0, kMaxInstrumentOutputs - 1, v)) route.output = static_cast<std::uint32_t>(v);
                if (r.Integer(r.Get(rj, rp, "bus", true), rp + "/bus", 0, 0xFFFFFFFF, v)) route.bus = static_cast<std::uint32_t>(v);
                r.String(r.Get(rj, rp, "name", false), rp + "/name", route.name);
                const bool repeated = std::any_of(t.outputRoutes.begin(), t.outputRoutes.end(), [&](const OutputRoute& o) { return o.output == route.output; });
                if (repeated) r.Error(rp + "/output", "this output is routed twice");
                else t.outputRoutes.push_back(std::move(route));
            }
            std::sort(t.outputRoutes.begin(), t.outputRoutes.end(), [](const OutputRoute& a, const OutputRoute& b) { return a.output < b.output; });
        }
    }
    if (const Json* sends = r.Get(j, path, "sends", false)) {
        if (!sends->is_array() || sends->size() > kMaxSendsPerTrack) {
            r.Error(path + "/sends", "must be an array of at most 8 sends");
        } else {
            for (std::size_t i = 0; i < sends->size(); ++i) {
                const std::string sp = path + "/sends/" + std::to_string(i);
                const Json& sj = (*sends)[i];
                if (!sj.is_object()) {
                    r.Error(sp, "must be an object");
                    continue;
                }
                r.RejectUnknown(sj, sp, {"bus", "levelDb", "pre"});
                Send send;
                std::int64_t bus = 0;
                if (r.Integer(r.Get(sj, sp, "bus", true), sp + "/bus", 1, 0xFFFFFFFF, bus)) send.busId = static_cast<std::uint32_t>(bus);
                r.Number(r.Get(sj, sp, "levelDb", false), sp + "/levelDb", static_cast<double>(kMinGainDb), static_cast<double>(kMaxGainDb), send.levelDb);
                r.Bool(r.Get(sj, sp, "pre", false), sp + "/pre", send.preFader);
                t.sends.push_back(send);
            }
        }
    }
    std::string take;
    if (r.String(r.Get(j, path, "take", false), path + "/take", take)) {
        if (IsValidProjectRelativePath(take)) t.take = take;
        else r.Error(path + "/take", "must be a path inside the project folder: \"" + take + "\"");
    }
    // Format 12: a frozen channel's audio.
    if (const Json* fz = r.Get(j, path, "frozen", false)) {
        const std::string fp = path + "/frozen";
        if (!fz->is_object()) {
            r.Error(fp, "must be an object");
        } else {
            r.RejectUnknown(*fz, fp, {"file", "startBeat", "lengthBeats"});
            FrozenAudio f;
            const bool ok = r.String(r.Get(*fz, fp, "file", true), fp + "/file", f.file);
            Double(r, r.Get(*fz, fp, "startBeat", true), fp + "/startBeat", 0.0, 1e7, f.startBeat);
            Double(r, r.Get(*fz, fp, "lengthBeats", true), fp + "/lengthBeats", 0.0, 1e7, f.lengthBeats);
            if (ok && !IsValidProjectRelativePath(f.file)) {
                r.Error(fp + "/file", "must be a path inside the project folder: \"" + f.file + "\"");
            } else if (ok && f.lengthBeats <= 0.0) {
                r.Error(fp + "/lengthBeats", "must be more than 0");
            } else if (ok) {
                t.frozen = std::move(f);
            }
        }
    }
    // Format 5 and older: one insert plugin, now the chain's first slot (its id is given after reading).
    if (const Json* old = r.Get(j, path, "plugin", false)) {
        if (auto ref = ReadPluginRef(r, *old, path + "/plugin")) {
            InsertSlot slot;
            slot.plugin = *ref;
            t.inserts.push_back(std::move(slot));
        }
    }
    ReadInserts(r, r.Get(j, path, "inserts", false), path + "/inserts", t.inserts);
    if (const Json* inst = r.Get(j, path, "instrument", false)) t.instrument = ReadPluginRef(r, *inst, path + "/instrument");
    // The sampler: {"sample": "samples/kick.wav", "params": {"pitch": 2}}.
    if (const Json* sj = r.Get(j, path, "sampler", false)) {
        const std::string sp = path + "/sampler";
        if (!sj->is_object()) {
            r.Error(sp, "must be an object");
        } else {
            r.RejectUnknown(*sj, sp, {"sample", "params"});
            SamplerSettings sampler;
            if (r.String(r.Get(*sj, sp, "sample", true), sp + "/sample", sampler.sample)) {
                const bool absolute = std::filesystem::path(sampler.sample).is_absolute();
                if (!absolute && !IsValidProjectRelativePath(sampler.sample)) {
                    r.Error(sp + "/sample", "must be inside the project folder or an absolute path: \"" + sampler.sample + "\"");
                }
            }
            if (const Json* params = r.Get(*sj, sp, "params", false)) {
                if (!params->is_object()) {
                    r.Error(sp + "/params", "must be an object");
                } else {
                    for (auto it = params->begin(); it != params->end(); ++it) {
                        if (it.value().is_number()) sampler.params.emplace_back(it.key(), it.value().get<float>());
                        else r.Error(sp + "/params/" + it.key(), "must be a number");
                    }
                }
            }
            t.sampler = std::move(sampler);
        }
    }
    if (t.instrument && t.sampler) r.Error(path, "a channel has an instrument or a sampler, not both");
    if (t.source != TrackSource::Input && (t.armed || t.monitoring)) {
        r.Error(path, "only input tracks can be armed or monitored");
    }
}

Json KeyJson(const MusicalKey& k) {
    return Json{{"tonic", std::string(PitchClassName(k.tonic))}, {"scale", std::string(ScaleId(k.scale))}};
}

bool ReadKey(Reader& r, const Json* v, const std::string& path, MusicalKey& out) {
    if (v == nullptr) return false;
    if (!v->is_object()) {
        r.Error(path, "must be an object");
        return false;
    }
    r.RejectUnknown(*v, path, {"tonic", "scale"});
    std::string tonic;
    std::string scale;
    bool ok = true;
    if (r.String(r.Get(*v, path, "tonic", true), path + "/tonic", tonic)) {
        int pc = -1;
        for (int i = 0; i < 12; ++i) {
            if (PitchClassName(i) == tonic) pc = i;
        }
        if (pc < 0) {
            r.Error(path + "/tonic", "must be a note name from C to B (sharps as #)");
            ok = false;
        } else {
            out.tonic = pc;
        }
    } else {
        ok = false;
    }
    if (r.String(r.Get(*v, path, "scale", true), path + "/scale", scale)) {
        if (const auto sc = ParseScaleId(scale)) {
            out.scale = *sc;
        } else {
            r.Error(path + "/scale", "unknown scale \"" + scale + "\"");
            ok = false;
        }
    } else {
        ok = false;
    }
    return ok;
}

bool Double(Reader& r, const Json* v, const std::string& path, double min, double max, double& out) {
    if (v == nullptr) return false;
    if (!v->is_number() || !std::isfinite(v->get<double>()) || v->get<double>() < min || v->get<double>() > max) {
        r.Error(path, "must be a number from " + std::to_string(static_cast<long long>(min)) + " to " +
                          std::to_string(static_cast<long long>(max)));
        return false;
    }
    out = v->get<double>();
    return true;
}

void ReadArrangement(Reader& r, const Json& root, Project& p) {
    // All optional: version 1 files have none of these and get the defaults.
    Double(r, r.Get(root, "", "tempo", false), "/tempo", kMinTempo, kMaxTempo, p.tempo);
    r.Number(r.Get(root, "", "masterGainDb", false), "/masterGainDb", static_cast<double>(kMinGainDb),
             static_cast<double>(kMaxGainDb), p.masterGainDb);
    r.Number(r.Get(root, "", "swing", false), "/swing", 0.0, 1.0, p.swing);
    if (const Json* ts = r.Get(root, "", "timeSignature", false)) {
        if (!ts->is_object()) {
            r.Error("/timeSignature", "must be an object");
        } else {
            r.RejectUnknown(*ts, "/timeSignature", {"beatsPerBar", "beatUnit"});
            std::int64_t v = 0;
            if (r.Integer(r.Get(*ts, "/timeSignature", "beatsPerBar", true), "/timeSignature/beatsPerBar", 1, 32, v)) {
                p.timeSignature.beatsPerBar = static_cast<std::uint32_t>(v);
            }
            if (r.Integer(r.Get(*ts, "/timeSignature", "beatUnit", true), "/timeSignature/beatUnit", 2, 16, v)) {
                if (v != 2 && v != 4 && v != 8 && v != 16) r.Error("/timeSignature/beatUnit", "must be 2, 4, 8 or 16");
                else p.timeSignature.beatUnit = static_cast<std::uint32_t>(v);
            }
        }
    }
    ReadKey(r, r.Get(root, "", "key", false), "/key", p.key);
    std::int64_t next = 0;
    if (r.Integer(r.Get(root, "", "nextPatternId", false), "/nextPatternId", 1, 0xFFFFFFFF, next)) {
        p.nextPatternId = static_cast<std::uint32_t>(next);
    }
    if (r.Integer(r.Get(root, "", "nextClipId", false), "/nextClipId", 1, 0xFFFFFFFF, next)) {
        p.nextClipId = static_cast<std::uint32_t>(next);
    }
    if (const Json* pats = r.Get(root, "", "patterns", false)) {
        if (!pats->is_array() || pats->empty()) {
            r.Error("/patterns", "must be a non-empty array");
        } else {
            p.patterns.clear();
            for (std::size_t i = 0; i < pats->size(); ++i) {
                const std::string path = "/patterns/" + std::to_string(i);
                const Json& j = (*pats)[i];
                if (!j.is_object()) {
                    r.Error(path, "must be an object");
                    continue;
                }
                r.RejectUnknown(j, path, {"id", "name", "color", "lengthSteps", "key", "channels"});
                Pattern pat;
                std::int64_t v = 0;
                if (r.Integer(r.Get(j, path, "id", true), path + "/id", 1, 0xFFFFFFFF, v)) pat.id = static_cast<std::uint32_t>(v);
                if (pat.id != 0 && p.FindPattern(pat.id) != nullptr) r.Error(path + "/id", "duplicate pattern id");
                if (pat.id >= p.nextPatternId) r.Error(path + "/id", "must be below nextPatternId");
                if (r.String(r.Get(j, path, "name", true), path + "/name", pat.name) && pat.name.empty()) {
                    r.Error(path + "/name", "must not be empty");
                }
                if (r.Integer(r.Get(j, path, "color", false), path + "/color", 0, 255, v)) pat.color = static_cast<std::uint8_t>(v);
                if (r.Integer(r.Get(j, path, "lengthSteps", true), path + "/lengthSteps", 1, kMaxPatternSteps, v)) {
                    pat.lengthSteps = static_cast<std::uint32_t>(v);
                }
                MusicalKey k;
                if (ReadKey(r, r.Get(j, path, "key", false), path + "/key", k)) pat.key = k;
                if (const Json* chans = r.Get(j, path, "channels", true)) {
                    if (!chans->is_array()) {
                        r.Error(path + "/channels", "must be an array");
                    } else {
                        for (std::size_t c = 0; c < chans->size(); ++c) {
                            const std::string cp = path + "/channels/" + std::to_string(c);
                            const Json& cj = (*chans)[c];
                            if (!cj.is_object()) {
                                r.Error(cp, "must be an object");
                                continue;
                            }
                            r.RejectUnknown(cj, cp, {"track", "steps", "notes"});
                            PatternChannel ch;
                            if (r.Integer(r.Get(cj, cp, "track", true), cp + "/track", 1, 0xFFFFFFFF, v)) {
                                ch.trackId = static_cast<std::uint32_t>(v);
                                if (p.FindTrack(ch.trackId) == nullptr) r.Error(cp + "/track", "no track with id " + std::to_string(v));
                            }
                            std::string steps;
                            if (r.String(r.Get(cj, cp, "steps", true), cp + "/steps", steps)) {
                                if (steps.size() != pat.lengthSteps || steps.find_first_not_of("x.") != std::string::npos) {
                                    r.Error(cp + "/steps", "must be " + std::to_string(pat.lengthSteps) + " characters of x (on) and . (off)");
                                } else {
                                    for (char ch2 : steps) ch.steps.push_back(ch2 == 'x');
                                }
                            }
                            if (const Json* notes = r.Get(cj, cp, "notes", false)) {
                                if (!notes->is_array()) {
                                    r.Error(cp + "/notes", "must be an array");
                                } else {
                                    for (std::size_t n = 0; n < notes->size(); ++n) {
                                        const std::string np = cp + "/notes/" + std::to_string(n);
                                        const Json& nj = (*notes)[n];
                                        if (!nj.is_object()) {
                                            r.Error(np, "must be an object");
                                            continue;
                                        }
                                        r.RejectUnknown(nj, np, {"key", "start", "length", "velocity"});
                                        Note note;
                                        if (r.Integer(r.Get(nj, np, "key", true), np + "/key", 0, 127, v)) note.key = static_cast<int>(v);
                                        Double(r, r.Get(nj, np, "start", true), np + "/start", 0.0, 1e6, note.start);
                                        Double(r, r.Get(nj, np, "length", true), np + "/length", 1e-6, 1e6, note.length);
                                        r.Number(r.Get(nj, np, "velocity", false), np + "/velocity", 0.0, 1.0, note.velocity);
                                        ch.notes.push_back(note);
                                    }
                                }
                            }
                            pat.channels.push_back(std::move(ch));
                        }
                    }
                }
                p.patterns.push_back(std::move(pat));
            }
        }
    }
    if (const Json* clips = r.Get(root, "", "clips", false)) {
        if (!clips->is_array()) {
            r.Error("/clips", "must be an array");
            return;
        }
        for (std::size_t i = 0; i < clips->size(); ++i) {
            const std::string path = "/clips/" + std::to_string(i);
            const Json& j = (*clips)[i];
            if (!j.is_object()) {
                r.Error(path, "must be an object");
                continue;
            }
            r.RejectUnknown(j, path, {"id", "lane", "startBeat", "lengthBeats", "kind", "pattern", "track", "take", "offsetBeats", "muted",
                                      "automation"});
            Clip c;
            std::int64_t v = 0;
            if (r.Integer(r.Get(j, path, "id", true), path + "/id", 1, 0xFFFFFFFF, v)) c.id = static_cast<std::uint32_t>(v);
            if (c.id != 0 && p.FindClip(c.id) != nullptr) r.Error(path + "/id", "duplicate clip id");
            if (c.id >= p.nextClipId) r.Error(path + "/id", "must be below nextClipId");
            if (r.Integer(r.Get(j, path, "lane", true), path + "/lane", 0, kMaxPlaylistLanes - 1, v)) c.lane = static_cast<std::uint32_t>(v);
            Double(r, r.Get(j, path, "startBeat", true), path + "/startBeat", 0.0, 1e7, c.startBeat);
            Double(r, r.Get(j, path, "lengthBeats", true), path + "/lengthBeats", 1e-6, 1e7, c.lengthBeats);
            Double(r, r.Get(j, path, "offsetBeats", false), path + "/offsetBeats", 0.0, 1e7, c.offsetBeats);
            r.Bool(r.Get(j, path, "muted", false), path + "/muted", c.muted);
            std::string kind;
            if (r.String(r.Get(j, path, "kind", true), path + "/kind", kind)) {
                if (kind == "pattern") {
                    c.kind = ClipKind::Pattern;
                    if (r.Integer(r.Get(j, path, "pattern", true), path + "/pattern", 1, 0xFFFFFFFF, v)) {
                        c.patternId = static_cast<std::uint32_t>(v);
                        if (p.FindPattern(c.patternId) == nullptr) r.Error(path + "/pattern", "no pattern with id " + std::to_string(v));
                    }
                } else if (kind == "audio") {
                    c.kind = ClipKind::Audio;
                    if (r.Integer(r.Get(j, path, "track", true), path + "/track", 1, 0xFFFFFFFF, v)) {
                        c.trackId = static_cast<std::uint32_t>(v);
                        if (p.FindTrack(c.trackId) == nullptr) r.Error(path + "/track", "no track with id " + std::to_string(v));
                    }
                    std::string take;
                    if (r.String(r.Get(j, path, "take", false), path + "/take", take)) {
                        if (IsValidProjectRelativePath(take)) c.take = take;
                        else r.Error(path + "/take", "must be a path inside the project folder: \"" + take + "\"");
                    }
                } else if (kind == "automation") {
                    c.kind = ClipKind::Automation;
                    if (const Json* a = r.Get(j, path, "automation", true)) {
                        const std::string ap = path + "/automation";
                        if (!a->is_object()) {
                            r.Error(ap, "must be an object");
                        } else {
                            r.RejectUnknown(*a, ap, {"target", "id", "param", "points"});
                            Automation au;
                            std::string target;
                            if (r.String(r.Get(*a, ap, "target", true), ap + "/target", target)) {
                                if (const auto t = AutomationTargetFromKey(target)) au.target = *t;
                                else r.Error(ap + "/target", "must be channel-volume, channel-pan, bus-volume, bus-pan, master-volume, effect-param or instrument-param");
                            }
                            if (au.target != AutomationTarget::MasterVolume &&
                                r.Integer(r.Get(*a, ap, "id", true), ap + "/id", 1, 0xFFFFFFFF, v)) {
                                au.id = static_cast<std::uint32_t>(v);
                            }
                            if (au.target == AutomationTarget::EffectParam || au.target == AutomationTarget::InstrumentParam) {
                                r.String(r.Get(*a, ap, "param", true), ap + "/param", au.param);
                            }
                            if (const Json* pts = r.Get(*a, ap, "points", true)) {
                                if (!pts->is_array() || pts->empty()) {
                                    r.Error(ap + "/points", "must be a list of [beat, value] with at least one point");
                                } else {
                                    for (std::size_t k = 0; k < pts->size(); ++k) {
                                        const Json& pt = (*pts)[k];
                                        const std::string pp = ap + "/points/" + std::to_string(k);
                                        if (!pt.is_array() || pt.size() != 2 || !pt[0].is_number() || !pt[1].is_number()) {
                                            r.Error(pp, "must be [beat, value]");
                                            continue;
                                        }
                                        const double beat = pt[0].get<double>();
                                        const double value = pt[1].get<double>();
                                        if (!std::isfinite(beat) || beat < 0.0 || !std::isfinite(value) || value < 0.0 || value > 1.0) {
                                            r.Error(pp, "beat must be 0 or more and value between 0 and 1");
                                            continue;
                                        }
                                        if (!au.points.empty() && beat < au.points.back().beat) r.Error(pp, "points must be in order");
                                        au.points.push_back({beat, static_cast<float>(value)});
                                    }
                                }
                            }
                            c.automation = std::move(au);
                        }
                    }
                } else {
                    r.Error(path + "/kind", "must be \"pattern\", \"audio\" or \"automation\"");
                }
            }
            p.clips.push_back(c);
        }
    }
    if (const Json* lanes = r.Get(root, "", "lanes", false)) {
        if (!lanes->is_array() || lanes->size() > kMaxPlaylistLanes) {
            r.Error("/lanes", "must be an array of at most 500 lanes");
        } else {
            for (std::size_t i = 0; i < lanes->size(); ++i) {
                const std::string path = "/lanes/" + std::to_string(i);
                const Json& j = (*lanes)[i];
                PlaylistLane l;
                if (!j.is_object()) {
                    r.Error(path, "must be an object");
                    continue;
                }
                r.RejectUnknown(j, path, {"name", "color", "muted", "solo", "height"});
                r.String(r.Get(j, path, "name", false), path + "/name", l.name);
                std::int64_t v = 0;
                if (r.Integer(r.Get(j, path, "color", false), path + "/color", 0, 255, v)) l.color = static_cast<std::uint8_t>(v);
                r.Bool(r.Get(j, path, "muted", false), path + "/muted", l.muted);
                r.Bool(r.Get(j, path, "solo", false), path + "/solo", l.solo);
                if (const Json* h = r.Get(j, path, "height", false)) {
                    r.Number(h, path + "/height", 0.0, static_cast<double>(kMaxLaneHeight), l.height);
                    if (l.height != 0.0f && l.height < kMinLaneHeight) r.Error(path + "/height", "must be 0 or at least 24");
                }
                p.lanes.push_back(std::move(l));
            }
        }
    }
    if (const Json* m = r.Get(root, "", "markers", false)) {
        if (!m->is_object()) {
            r.Error("/markers", "must be an object");
        } else {
            r.RejectUnknown(*m, "/markers", {"startBeat", "endBeat", "loop", "loopStartBeat", "loopEndBeat"});
            SongMarkers& k = p.markers;
            Double(r, r.Get(*m, "/markers", "startBeat", false), "/markers/startBeat", 0.0, 1e7, k.startBeat);
            double end = 0.0;
            if (Double(r, r.Get(*m, "/markers", "endBeat", false), "/markers/endBeat", 0.0, 1e7, end)) k.endBeat = end;
            r.Bool(r.Get(*m, "/markers", "loop", false), "/markers/loop", k.loop);
            Double(r, r.Get(*m, "/markers", "loopStartBeat", false), "/markers/loopStartBeat", 0.0, 1e7, k.loopStartBeat);
            Double(r, r.Get(*m, "/markers", "loopEndBeat", false), "/markers/loopEndBeat", 0.0, 1e7, k.loopEndBeat);
            if (k.loopEndBeat <= k.loopStartBeat) r.Error("/markers/loopEndBeat", "must be after loopStartBeat");
            if (k.endBeat && *k.endBeat <= k.startBeat) r.Error("/markers/endBeat", "must be after startBeat");
        }
    }
}

} // namespace

namespace {

// Buses, then checks that every output and send points at a bus that exists
// and that bus outputs don't loop.
void ReadMixer(Reader& r, const Json& root, Project& p) {
    std::int64_t next = 1;
    if (r.Integer(r.Get(root, "", "nextBusId", false), "/nextBusId", 1, 0xFFFFFFFF, next)) p.nextBusId = static_cast<std::uint32_t>(next);
    if (const Json* buses = r.Get(root, "", "buses", false)) {
        if (!buses->is_array() || buses->size() > kMaxBuses) {
            r.Error("/buses", "must be an array of at most 64 buses");
        } else {
            for (std::size_t i = 0; i < buses->size(); ++i) {
                const std::string path = "/buses/" + std::to_string(i);
                const Json& j = (*buses)[i];
                if (!j.is_object()) {
                    r.Error(path, "must be an object");
                    continue;
                }
                r.RejectUnknown(j, path, {"id", "name", "color", "gainDb", "pan", "muted", "output", "inserts", "stem"});
                MixerBus b;
                std::int64_t v = 0;
                if (r.Integer(r.Get(j, path, "id", true), path + "/id", 1, 0xFFFFFFFF, v)) b.id = static_cast<std::uint32_t>(v);
                if (b.id != 0 && p.FindBus(b.id) != nullptr) r.Error(path + "/id", "duplicate bus id");
                if (b.id >= p.nextBusId) r.Error(path + "/id", "must be below nextBusId");
                if (r.String(r.Get(j, path, "name", true), path + "/name", b.name) && b.name.empty()) r.Error(path + "/name", "must not be empty");
                if (r.Integer(r.Get(j, path, "color", false), path + "/color", 0, 255, v)) b.color = static_cast<std::uint8_t>(v);
                r.Number(r.Get(j, path, "gainDb", false), path + "/gainDb", static_cast<double>(kMinGainDb), static_cast<double>(kMaxGainDb), b.gainDb);
                r.Number(r.Get(j, path, "pan", false), path + "/pan", -1.0, 1.0, b.pan);
                r.Bool(r.Get(j, path, "muted", false), path + "/muted", b.muted);
                if (r.Integer(r.Get(j, path, "output", false), path + "/output", 0, 0xFFFFFFFF, v)) b.outputBus = static_cast<std::uint32_t>(v);
                ReadInserts(r, r.Get(j, path, "inserts", false), path + "/inserts", b.inserts);
                std::string stem;
                if (r.String(r.Get(j, path, "stem", false), path + "/stem", stem)) {
                    if (const auto parsed = songfile::ParseStemBus(stem); parsed && *parsed != songfile::StemBus::Other) b.stem = parsed;
                    else r.Error(path + "/stem", "must be drums, guitars, bass, leads or vocals");
                    if (b.stem && p.StemBusFor(*b.stem) != nullptr) r.Error(path + "/stem", "another bus is already the " + stem + " stem");
                }
                p.buses.push_back(std::move(b));
            }
        }
    }
    auto exists = [&](std::uint32_t id) { return id == kMasterBus || p.FindBus(id) != nullptr; };
    for (std::size_t i = 0; i < p.buses.size(); ++i) {
        const std::string path = "/buses/" + std::to_string(i) + "/output";
        if (!exists(p.buses[i].outputBus)) r.Error(path, "no bus with id " + std::to_string(p.buses[i].outputBus));
        else if (p.buses[i].outputBus != kMasterBus && p.BusReaches(p.buses[i].outputBus, p.buses[i].id)) r.Error(path, "routing loops back to this bus");
    }
    for (std::size_t i = 0; i < p.tracks.size(); ++i) {
        const std::string path = "/tracks/" + std::to_string(i);
        if (!exists(p.tracks[i].outputBus)) r.Error(path + "/output", "no bus with id " + std::to_string(p.tracks[i].outputBus));
        for (std::size_t k = 0; k < p.tracks[i].sends.size(); ++k) {
            if (p.FindBus(p.tracks[i].sends[k].busId) == nullptr) r.Error(path + "/sends/" + std::to_string(k) + "/bus", "no bus with that id");
        }
        for (std::size_t k = 0; k < p.tracks[i].outputRoutes.size(); ++k) {
            if (!exists(p.tracks[i].outputRoutes[k].bus)) r.Error(path + "/outputRoutes/" + std::to_string(k) + "/bus", "no bus with that id");
        }
        if (!p.tracks[i].outputRoutes.empty() && !p.tracks[i].instrument) r.Error(path + "/outputRoutes", "only an instrument plugin has outputs to route");
    }
}

} // namespace

std::string WriteProjectJson(const Project& p) {
    Json root;
    root["schemaVersion"] = kProjectSchemaVersion;
    root["name"] = p.name;
    root["nextTrackId"] = p.nextTrackId;
    Json tracks = Json::array();
    for (const Track& t : p.tracks) {
        Json j;
        j["id"] = t.id;
        j["name"] = t.name;
        j["source"] = std::string(SourceName(t.source));
        if (t.source == TrackSource::TestTone) j["toneHz"] = t.toneHz;
        if (t.source == TrackSource::Input) {
            j["stereo"] = t.stereo;
            if (!t.stereo) j["inputChannel"] = t.inputChannel;
        }
        if (t.swingMix != 1.0f) j["swingMix"] = t.swingMix;
        j["gainDb"] = t.gainDb;
        j["pan"] = t.pan;
        j["muted"] = t.muted;
        if (t.source == TrackSource::Input) {
            j["armed"] = t.armed;
            j["monitoring"] = t.monitoring;
        }
        if (t.take) j["take"] = *t.take;
        if (t.frozen) j["frozen"] = Json{{"file", t.frozen->file}, {"startBeat", t.frozen->startBeat}, {"lengthBeats", t.frozen->lengthBeats}};
        if (!t.inserts.empty()) j["inserts"] = InsertsJson(t.inserts);
        if (t.instrument) {
            j["instrument"] = PluginRefJson(*t.instrument);
        }
        if (t.sampler) {
            Json params = Json::object();
            for (const auto& [id, value] : t.sampler->params) params[id] = value;
            j["sampler"] = Json{{"sample", t.sampler->sample}, {"params", std::move(params)}};
        }
        j["color"] = t.color;
        if (t.outputBus != kMasterBus) j["output"] = t.outputBus;
        if (!t.sends.empty()) {
            Json sends = Json::array();
            for (const Send& send : t.sends) {
                Json sj{{"bus", send.busId}, {"levelDb", send.levelDb}};
                if (send.preFader) sj["pre"] = true;
                sends.push_back(std::move(sj));
            }
            j["sends"] = std::move(sends);
        }
        if (!t.outputRoutes.empty()) {
            Json routes = Json::array();
            for (const OutputRoute& route : t.outputRoutes) {
                Json rj{{"output", route.output}, {"bus", route.bus}};
                if (!route.name.empty()) rj["name"] = route.name;
                routes.push_back(std::move(rj));
            }
            j["outputRoutes"] = std::move(routes);
        }
        tracks.push_back(std::move(j));
    }
    root["tracks"] = std::move(tracks);
    root["tempo"] = p.tempo;
    root["masterGainDb"] = p.masterGainDb;
    if (p.swing != 0.0f) root["swing"] = p.swing;
    root["timeSignature"] = Json{{"beatsPerBar", p.timeSignature.beatsPerBar}, {"beatUnit", p.timeSignature.beatUnit}};
    root["key"] = KeyJson(p.key);
    root["nextPatternId"] = p.nextPatternId;
    Json patterns = Json::array();
    for (const Pattern& pat : p.patterns) {
        Json j;
        j["id"] = pat.id;
        j["name"] = pat.name;
        j["color"] = pat.color;
        j["lengthSteps"] = pat.lengthSteps;
        if (pat.key) j["key"] = KeyJson(*pat.key);
        Json channels = Json::array();
        for (const PatternChannel& c : pat.channels) {
            std::string steps;
            for (bool b : c.steps) steps += b ? 'x' : '.';
            Json notes = Json::array();
            for (const Note& n : c.notes) {
                notes.push_back(Json{{"key", n.key}, {"start", n.start}, {"length", n.length}, {"velocity", n.velocity}});
            }
            channels.push_back(Json{{"track", c.trackId}, {"steps", steps}, {"notes", std::move(notes)}});
        }
        j["channels"] = std::move(channels);
        patterns.push_back(std::move(j));
    }
    root["patterns"] = std::move(patterns);
    root["nextClipId"] = p.nextClipId;
    Json clips = Json::array();
    for (const Clip& c : p.clips) {
        Json j{{"id", c.id}, {"lane", c.lane}, {"startBeat", c.startBeat}, {"lengthBeats", c.lengthBeats}};
        if (c.kind == ClipKind::Pattern) {
            j["kind"] = "pattern";
            j["pattern"] = c.patternId;
        } else if (c.kind == ClipKind::Automation && c.automation) {
            j["kind"] = "automation";
            Json a{{"target", std::string(AutomationTargetKey(c.automation->target))}};
            if (c.automation->target != AutomationTarget::MasterVolume) a["id"] = c.automation->id;
            if (c.automation->target == AutomationTarget::EffectParam || c.automation->target == AutomationTarget::InstrumentParam) {
                a["param"] = c.automation->param;
            }
            Json pts = Json::array();
            for (const AutomationPoint& pt : c.automation->points) pts.push_back(Json::array({pt.beat, pt.value}));
            a["points"] = std::move(pts);
            j["automation"] = std::move(a);
        } else {
            j["kind"] = "audio";
            j["track"] = c.trackId;
            if (c.take) j["take"] = *c.take;
        }
        if (c.offsetBeats != 0.0) j["offsetBeats"] = c.offsetBeats;
        if (c.muted) j["muted"] = true;
        clips.push_back(std::move(j));
    }
    root["clips"] = std::move(clips);
    Json lanes = Json::array();
    for (const PlaylistLane& l : p.lanes) {
        Json j = Json::object();
        if (!l.name.empty()) j["name"] = l.name;
        if (l.color != kNoLaneColor) j["color"] = l.color;
        if (l.muted) j["muted"] = true;
        if (l.solo) j["solo"] = true;
        if (l.height != 0.0f) j["height"] = l.height;
        lanes.push_back(std::move(j));
    }
    if (!lanes.empty()) root["lanes"] = std::move(lanes);
    Json markers{{"startBeat", p.markers.startBeat}, {"loop", p.markers.loop}, {"loopStartBeat", p.markers.loopStartBeat},
                 {"loopEndBeat", p.markers.loopEndBeat}};
    if (p.markers.endBeat) markers["endBeat"] = *p.markers.endBeat;
    root["markers"] = std::move(markers);
    root["nextBusId"] = p.nextBusId;
    Json buses = Json::array();
    for (const MixerBus& b : p.buses) {
        Json j{{"id", b.id}, {"name", b.name}, {"color", b.color}, {"gainDb", b.gainDb}, {"pan", b.pan}, {"muted", b.muted}};
        if (b.outputBus != kMasterBus) j["output"] = b.outputBus;
        if (!b.inserts.empty()) j["inserts"] = InsertsJson(b.inserts);
        if (b.stem) j["stem"] = std::string(songfile::ToString(*b.stem));
        buses.push_back(std::move(j));
    }
    if (!buses.empty()) root["buses"] = std::move(buses);
    if (!p.masterInserts.empty()) root["masterInserts"] = InsertsJson(p.masterInserts);
    root["nextInsertId"] = p.nextInsertId;
    if (!p.songId.empty()) root["songId"] = p.songId;
    root["nextSectionId"] = p.nextSectionId;
    if (!p.sections.empty()) {
        Json sections = Json::array();
        for (const SongSection& sec : p.sections) {
            Json j{{"id", sec.id}, {"name", sec.name}, {"kind", std::string(songfile::ToString(sec.kind))}, {"startBeat", sec.startBeat},
                   {"endBeat", sec.endBeat}};
            if (!sec.tags.empty()) j["tags"] = sec.tags;
            // Snapshots of slots that still hold a plugin (a gone slot's do nothing).
            Json snaps = Json::array();
            for (const SectionSnapshot& snap : sec.snapshots) {
                if (p.SnapshotPlugin(snap) == nullptr) continue;
                snaps.push_back(Json{{snap.instrument ? "instrument" : "insert", snap.id}});
            }
            if (!snaps.empty()) j["snapshots"] = std::move(snaps);
            sections.push_back(std::move(j));
        }
        root["sections"] = std::move(sections);
    }
    return root.dump(2) + "\n";
}

// Song id and sections (format 8).
void ReadSections(Reader& r, const Json& root, Project& p) {
    if (r.String(r.Get(root, "", "songId", false), "/songId", p.songId) && ToKebab(p.songId) != p.songId) {
        r.Error("/songId", "must be kebab-case (lowercase letters and digits, single dashes between)");
    }
    std::int64_t next = 1;
    if (r.Integer(r.Get(root, "", "nextSectionId", false), "/nextSectionId", 1, 0xFFFFFFFF, next)) p.nextSectionId = static_cast<std::uint32_t>(next);
    const Json* sections = r.Get(root, "", "sections", false);
    if (sections == nullptr) return;
    if (!sections->is_array()) {
        r.Error("/sections", "must be an array");
        return;
    }
    for (std::size_t i = 0; i < sections->size(); ++i) {
        const std::string path = "/sections/" + std::to_string(i);
        const Json& j = (*sections)[i];
        if (!j.is_object()) {
            r.Error(path, "must be an object");
            continue;
        }
        r.RejectUnknown(j, path, {"id", "name", "kind", "tags", "startBeat", "endBeat", "snapshots"});
        SongSection sec;
        std::int64_t v = 0;
        if (r.Integer(r.Get(j, path, "id", true), path + "/id", 1, 0xFFFFFFFF, v)) sec.id = static_cast<std::uint32_t>(v);
        if (sec.id != 0 && p.FindSection(sec.id) != nullptr) r.Error(path + "/id", "duplicate section id");
        if (sec.id >= p.nextSectionId) r.Error(path + "/id", "must be below nextSectionId");
        if (r.String(r.Get(j, path, "name", true), path + "/name", sec.name) && sec.name.empty()) r.Error(path + "/name", "must not be empty");
        std::string kind;
        if (r.String(r.Get(j, path, "kind", false), path + "/kind", kind)) {
            if (const auto k = songfile::ParseSectionKind(kind)) sec.kind = *k;
            else r.Error(path + "/kind", "unknown section kind \"" + kind + "\"");
        }
        if (const Json* tags = r.Get(j, path, "tags", false)) {
            if (!tags->is_array()) r.Error(path + "/tags", "must be an array of strings");
            else {
                for (std::size_t t = 0; t < tags->size(); ++t) {
                    const Json& tag = (*tags)[t];
                    if (!tag.is_string() || ToKebab(tag.get<std::string>()) != tag.get<std::string>() || tag.get<std::string>().empty()) {
                        r.Error(path + "/tags/" + std::to_string(t), "must be a kebab-case string");
                    } else {
                        sec.tags.push_back(tag.get<std::string>());
                    }
                }
            }
        }
        Double(r, r.Get(j, path, "startBeat", true), path + "/startBeat", 0.0, 1e7, sec.startBeat);
        Double(r, r.Get(j, path, "endBeat", true), path + "/endBeat", 0.0, 1e7, sec.endBeat);
        if (!(sec.endBeat > sec.startBeat)) r.Error(path + "/endBeat", "must be after startBeat");
        // Plugin snapshots (format 11): [{"instrument": <track id>} | {"insert": <slot id>}].
        if (const Json* snaps = r.Get(j, path, "snapshots", false)) {
            if (!snaps->is_array()) {
                r.Error(path + "/snapshots", "must be an array");
            } else {
                for (std::size_t k = 0; k < snaps->size(); ++k) {
                    const std::string sp = path + "/snapshots/" + std::to_string(k);
                    const Json& sj = (*snaps)[k];
                    if (!sj.is_object() || sj.size() != 1 || (!sj.contains("instrument") && !sj.contains("insert"))) {
                        r.Error(sp, "must be {\"instrument\": <channel id>} or {\"insert\": <slot id>}");
                        continue;
                    }
                    SectionSnapshot snap;
                    snap.instrument = sj.contains("instrument");
                    const char* key = snap.instrument ? "instrument" : "insert";
                    if (!r.Integer(r.Get(sj, sp, key, true), sp + "/" + key, 1, 0xFFFFFFFF, v)) continue;
                    snap.id = static_cast<std::uint32_t>(v);
                    if (p.SnapshotPlugin(snap) == nullptr) r.Error(sp, "no plugin in that slot");
                    else if (std::find(sec.snapshots.begin(), sec.snapshots.end(), snap) != sec.snapshots.end()) r.Error(sp, "listed twice");
                    else sec.snapshots.push_back(snap);
                }
                std::sort(sec.snapshots.begin(), sec.snapshots.end());
            }
        }
        p.sections.push_back(std::move(sec));
    }
    std::stable_sort(p.sections.begin(), p.sections.end(), [](const SongSection& a, const SongSection& b) { return a.startBeat < b.startBeat; });
}

ProjectLoadResult ParseProjectJson(std::string_view text) {
    ProjectLoadResult result;
    Reader r(result.errors);
    const Json root = Json::parse(text.begin(), text.end(), nullptr, false);
    if (root.is_discarded() || !root.is_object()) {
        r.Error("", "not a valid project file (expected a JSON object)");
        return result;
    }
    std::int64_t version = 0;
    if (!r.Integer(r.Get(root, "", "schemaVersion", true), "/schemaVersion", 1, 1000000, version)) return result;
    if (version > kProjectSchemaVersion) {
        r.Error("/schemaVersion", "this project was saved by a newer RGS-DAW (format " + std::to_string(version) +
                                      "); update the program");
        return result;
    }
    r.RejectUnknown(root, "", {"schemaVersion", "name", "nextTrackId", "tracks", "tempo", "masterGainDb", "swing", "timeSignature", "key",
                               "nextPatternId", "patterns", "nextClipId", "clips", "lanes", "markers", "nextBusId", "buses",
                               "masterInserts", "nextInsertId", "songId", "nextSectionId", "sections"});

    Project p;
    p.tracks.clear();
    if (r.String(r.Get(root, "", "name", true), "/name", p.name) && p.name.empty()) r.Error("/name", "must not be empty");
    std::int64_t next = 1;
    if (r.Integer(r.Get(root, "", "nextTrackId", true), "/nextTrackId", 1, 0xFFFFFFFF, next)) {
        p.nextTrackId = static_cast<std::uint32_t>(next);
    }
    if (const Json* tracks = r.Get(root, "", "tracks", true)) {
        if (!tracks->is_array()) {
            r.Error("/tracks", "must be an array");
        } else {
            std::set<std::uint32_t> ids;
            for (std::size_t i = 0; i < tracks->size(); ++i) {
                const std::string path = "/tracks/" + std::to_string(i);
                Track t;
                ReadTrack(r, (*tracks)[i], path, t);
                if (t.id != 0 && !ids.insert(t.id).second) r.Error(path + "/id", "duplicate track id " + std::to_string(t.id));
                if (t.id >= p.nextTrackId) r.Error(path + "/id", "must be below nextTrackId");
                p.tracks.push_back(std::move(t));
            }
        }
    }
    ReadArrangement(r, root, p);
    ReadMixer(r, root, p);
    ReadInserts(r, r.Get(root, "", "masterInserts", false), "/masterInserts", p.masterInserts);
    // Insert slot ids are unique project-wide; slots migrated from format 5 get theirs now.
    {
        std::set<std::uint32_t> slotIds;
        std::uint32_t maxId = 0;
        for (const auto& [owner, chain] : p.AllInsertChains()) {
            for (const InsertSlot& s : *chain) {
                if (s.id == 0) continue;
                if (!slotIds.insert(s.id).second) r.Error("/", "duplicate insert slot id " + std::to_string(s.id));
                maxId = std::max(maxId, s.id);
            }
        }
        std::int64_t nextInsert = 1;
        if (r.Integer(r.Get(root, "", "nextInsertId", false), "/nextInsertId", 1, 0xFFFFFFFF, nextInsert)) {
            p.nextInsertId = static_cast<std::uint32_t>(nextInsert);
            if (maxId >= p.nextInsertId) r.Error("/nextInsertId", "must be above every insert slot id");
        }
        p.nextInsertId = std::max(p.nextInsertId, maxId + 1);
        for (Track& t : p.tracks) {
            for (InsertSlot& s : t.inserts) {
                if (s.id == 0) s.id = p.nextInsertId++;
            }
        }
    }
    ReadSections(r, root, p);
    if (result.errors.empty()) result.project = std::move(p);
    return result;
}

bool IsValidProjectRelativePath(std::string_view path) {
    if (path.empty() || path.front() == '/' || path.back() == '/') return false;
    if (path.find('\\') != std::string_view::npos || path.find(':') != std::string_view::npos) return false;
    std::size_t start = 0;
    while (start <= path.size()) {
        const std::size_t end = std::min(path.find('/', start), path.size());
        const std::string_view segment = path.substr(start, end - start);
        if (segment.empty() || segment == "." || segment == "..") return false;
        start = end + 1;
    }
    return true;
}

ProjectLoadResult LoadProject(const fs::path& folder) {
    std::ifstream in(folder / kProjectFileName, std::ios::binary);
    if (!in) {
        ProjectLoadResult result;
        result.errors.push_back({"", "no " + std::string(kProjectFileName) + " in " + folder.string()});
        return result;
    }
    const std::string text{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    return ParseProjectJson(text);
}

bool SaveProject(const fs::path& folder, const Project& project, std::string& error) {
    std::error_code ec;
    fs::create_directories(folder, ec);
    if (ec) {
        error = "cannot create " + folder.string() + ": " + ec.message();
        return false;
    }
    const fs::path finalPath = folder / kProjectFileName;
    fs::path temp = finalPath;
    temp += ".tmp";
    {
        std::ofstream out(temp, std::ios::binary | std::ios::trunc);
        const std::string text = WriteProjectJson(project);
        out.write(text.data(), static_cast<std::streamsize>(text.size()));
        if (!out) {
            error = "cannot write " + temp.string();
            return false;
        }
    }
    fs::rename(temp, finalPath, ec);
    if (ec) {
        error = "cannot replace " + finalPath.string() + ": " + ec.message();
        return false;
    }
    return true;
}

fs::path DefaultProjectsRoot() {
    if (const char* forced = std::getenv("RGSDAW_PROJECTS_DIR"); forced != nullptr && *forced) return forced;
    const char* home = std::getenv("HOME");
    if (home == nullptr) home = std::getenv("USERPROFILE");
    return fs::path(home != nullptr ? home : ".") / "Music" / "RGS-DAW";
}

std::string SafeFolderName(std::string_view name) {
    std::string out;
    for (const char c : name) {
        const auto u = static_cast<unsigned char>(c);
        out += (std::isalnum(u) || c == ' ' || c == '-' || c == '_') ? c : '-';
    }
    const auto first = out.find_first_not_of(" -");
    if (first == std::string::npos) return "Untitled";
    out.erase(0, first);
    out.erase(out.find_last_not_of(' ') + 1);
    return out;
}

std::vector<fs::path> ListProjects(const fs::path& root) {
    std::vector<std::pair<fs::file_time_type, fs::path>> found;
    std::error_code ec;
    for (fs::directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
        const fs::path file = it->path() / kProjectFileName;
        if (fs::is_regular_file(file, ec)) found.emplace_back(fs::last_write_time(file, ec), it->path());
    }
    std::sort(found.begin(), found.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    std::vector<fs::path> folders;
    for (auto& f : found) folders.push_back(std::move(f.second));
    return folders;
}

} // namespace rgsdaw::model
