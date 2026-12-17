#include "rgsdaw/songfile/ManifestParser.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <initializer_list>
#include <set>
#include <string>
#include <utility>

namespace rgsdaw::songfile {
namespace {

using Json = nlohmann::json;

// --- Limits ---------------------------------------------------------------
// Sanity ranges, wide enough for any real song and narrow enough to catch
// typos (a tempo of 1680 instead of 168). Changing one is a format change.
constexpr std::int64_t kMinSampleRate = 8000;
constexpr std::int64_t kMaxSampleRate = 384000;
constexpr double kMinTempoBpm = 20.0;
constexpr double kMaxTempoBpm = 400.0;
constexpr std::int64_t kMaxBeatsPerBar = 32;
constexpr std::int64_t kMaxBeatUnit = 32;
constexpr std::int64_t kMaxBarCount = 100000;
constexpr double kMaxTailSeconds = 30.0;
constexpr double kMinLufs = -70.0;
constexpr double kMaxLufs = 0.0;
constexpr double kMinTruePeakDbtp = -70.0;
constexpr double kMaxTruePeakDbtp = 6.0;

// JSON pointer escaping (RFC 6901) for keys we echo back in error paths.
std::string EscapePointerToken(const std::string& token) {
    std::string out;
    out.reserve(token.size());
    for (const char c : token) {
        if (c == '~') {
            out += "~0";
        } else if (c == '/') {
            out += "~1";
        } else {
            out += c;
        }
    }
    return out;
}

std::string Child(const std::string& path, const std::string& key) {
    return path + "/" + EscapePointerToken(key);
}

std::string Child(const std::string& path, std::size_t index) {
    return path + "/" + std::to_string(index);
}

// Collects errors while walking the document. Each Read* returns whether the
// value was usable; on failure it has already recorded why.
class Reader {
public:
    explicit Reader(std::vector<ParseError>& errors) : errors_(errors) {}

    void Error(std::string path, std::string message) {
        errors_.push_back({std::move(path), std::move(message)});
    }

    bool ExpectObject(const Json& value, const std::string& path) {
        if (!value.is_object()) {
            Error(path, "must be an object");
            return false;
        }
        return true;
    }

    // Strict: unknown keys are errors, so typos ("tempoBPM") never pass silently.
    void RejectUnknownKeys(const Json& object, const std::string& path,
                           std::initializer_list<std::string_view> allowed) {
        for (const auto& [key, unused] : object.items()) {
            const bool known = std::find(allowed.begin(), allowed.end(), key) != allowed.end();
            if (!known) {
                Error(Child(path, key), "unknown field");
            }
        }
    }

    const Json* Find(const Json& object, const std::string& key) {
        const auto it = object.find(key);
        return it == object.end() ? nullptr : &*it;
    }

    const Json* Require(const Json& object, const std::string& path, const std::string& key) {
        const Json* value = Find(object, key);
        if (value == nullptr) {
            Error(Child(path, key), "is required");
        }
        return value;
    }

    bool ReadString(const Json& value, const std::string& path, std::string& out) {
        if (!value.is_string()) {
            Error(path, "must be a string");
            return false;
        }
        out = value.get<std::string>();
        return true;
    }

    bool ReadId(const Json& value, const std::string& path, std::string& out) {
        if (!ReadString(value, path, out)) {
            return false;
        }
        if (!IsValidId(out)) {
            Error(path, "must be kebab-case (lowercase letters and digits, single dashes): \""
                            + out + "\"");
            return false;
        }
        return true;
    }

    bool ReadInteger(const Json& value, const std::string& path, std::int64_t min,
                     std::int64_t max, std::int64_t& out) {
        if (!value.is_number_integer()) {
            Error(path, "must be a whole number");
            return false;
        }
        if (value.is_number_unsigned() && value.get<std::uint64_t>() > static_cast<std::uint64_t>(max)) {
            Error(path, "must be between " + std::to_string(min) + " and " + std::to_string(max));
            return false;
        }
        const auto number = value.get<std::int64_t>();
        if (number < min || number > max) {
            Error(path, "must be between " + std::to_string(min) + " and " + std::to_string(max));
            return false;
        }
        out = number;
        return true;
    }

    bool ReadNumber(const Json& value, const std::string& path, double min, double max,
                    double& out) {
        if (!value.is_number()) {
            Error(path, "must be a number");
            return false;
        }
        const auto number = value.get<double>();
        if (!std::isfinite(number) || number < min || number > max) {
            Error(path, "must be between " + FormatNumber(min) + " and " + FormatNumber(max));
            return false;
        }
        out = number;
        return true;
    }

    template <typename Enum, typename ParseFn>
    bool ReadEnum(const Json& value, const std::string& path, ParseFn parse, Enum& out,
                  std::string_view allowedList) {
        std::string text;
        if (!ReadString(value, path, text)) {
            return false;
        }
        const std::optional<Enum> parsed = parse(text);
        if (!parsed) {
            Error(path, "unknown value \"" + text + "\"; expected one of: " + std::string(allowedList));
            return false;
        }
        out = *parsed;
        return true;
    }

private:
    static std::string FormatNumber(double value) {
        std::string text = std::to_string(value);
        // Trim "120.000000" to "120" and "2.500000" to "2.5".
        text.erase(text.find_last_not_of('0') + 1);
        if (!text.empty() && text.back() == '.') {
            text.pop_back();
        }
        return text;
    }

    std::vector<ParseError>& errors_;
};

constexpr std::string_view kSectionKindList =
    "intro, verse, pre-chorus, chorus, bridge, breakdown, solo, interlude, outro, other";
constexpr std::string_view kStemBusList = "drums, guitars, bass, leads, vocals, other";
constexpr std::string_view kPitchClassList = "C, C#, D, D#, E, F, F#, G, G#, A, A#, B";
constexpr std::string_view kKeyModeList =
    "major, minor, harmonic-minor, melodic-minor, dorian, phrygian, lydian, mixolydian, locrian, major-pentatonic, "
    "minor-pentatonic, blues, phrygian-dominant, chromatic";

bool ReadTimeSignature(Reader& r, const Json& value, const std::string& path, TimeSignature& out) {
    if (!r.ExpectObject(value, path)) {
        return false;
    }
    r.RejectUnknownKeys(value, path, {"beatsPerBar", "beatUnit"});

    bool ok = true;
    std::int64_t beats = 0;
    std::int64_t unit = 0;
    if (const Json* v = r.Require(value, path, "beatsPerBar")) {
        ok &= r.ReadInteger(*v, Child(path, "beatsPerBar"), 1, kMaxBeatsPerBar, beats);
    } else {
        ok = false;
    }
    if (const Json* v = r.Require(value, path, "beatUnit")) {
        const std::string unitPath = Child(path, "beatUnit");
        if (r.ReadInteger(*v, unitPath, 1, kMaxBeatUnit, unit)) {
            const bool powerOfTwo = (unit & (unit - 1)) == 0;
            if (!powerOfTwo) {
                r.Error(unitPath, "must be 1, 2, 4, 8, 16 or 32");
                ok = false;
            }
        } else {
            ok = false;
        }
    } else {
        ok = false;
    }
    if (ok) {
        out.beatsPerBar = static_cast<std::uint8_t>(beats);
        out.beatUnit = static_cast<std::uint8_t>(unit);
    }
    return ok;
}

bool ReadKey(Reader& r, const Json& value, const std::string& path, MusicalKey& out) {
    if (!r.ExpectObject(value, path)) {
        return false;
    }
    r.RejectUnknownKeys(value, path, {"tonic", "mode"});

    bool ok = true;
    if (const Json* v = r.Require(value, path, "tonic")) {
        ok &= r.ReadEnum(*v, Child(path, "tonic"), ParsePitchClass, out.tonic, kPitchClassList);
    } else {
        ok = false;
    }
    if (const Json* v = r.Require(value, path, "mode")) {
        ok &= r.ReadEnum(*v, Child(path, "mode"), ParseKeyMode, out.mode, kKeyModeList);
    } else {
        ok = false;
    }
    return ok;
}

bool ReadStem(Reader& r, const Json& value, const std::string& path, Stem& out) {
    if (!r.ExpectObject(value, path)) {
        return false;
    }
    r.RejectUnknownKeys(value, path, {"id", "bus", "file"});

    bool ok = true;
    if (const Json* v = r.Require(value, path, "id")) {
        ok &= r.ReadId(*v, Child(path, "id"), out.id.value);
    } else {
        ok = false;
    }
    if (const Json* v = r.Require(value, path, "bus")) {
        ok &= r.ReadEnum(*v, Child(path, "bus"), ParseStemBus, out.bus, kStemBusList);
    } else {
        ok = false;
    }
    if (const Json* v = r.Require(value, path, "file")) {
        const std::string filePath = Child(path, "file");
        if (r.ReadString(*v, filePath, out.file)) {
            if (!IsValidSongRelativePath(out.file)) {
                r.Error(filePath, "must be a relative path inside the song folder, using forward "
                                  "slashes and no \".\" or \"..\": \"" + out.file + "\"");
                ok = false;
            }
        } else {
            ok = false;
        }
    } else {
        ok = false;
    }
    return ok;
}

bool ReadLoudness(Reader& r, const Json& value, const std::string& path, Loudness& out) {
    if (!r.ExpectObject(value, path)) {
        return false;
    }
    r.RejectUnknownKeys(value, path, {"integratedLufs", "truePeakDbtp"});

    bool ok = true;
    if (const Json* v = r.Require(value, path, "integratedLufs")) {
        ok &= r.ReadNumber(*v, Child(path, "integratedLufs"), kMinLufs, kMaxLufs, out.integratedLufs);
    } else {
        ok = false;
    }
    if (const Json* v = r.Require(value, path, "truePeakDbtp")) {
        ok &= r.ReadNumber(*v, Child(path, "truePeakDbtp"), kMinTruePeakDbtp, kMaxTruePeakDbtp,
                           out.truePeakDbtp);
    } else {
        ok = false;
    }
    return ok;
}

bool ReadVocalPhrases(Reader& r, const Json& value, const std::string& path,
                      std::uint32_t sectionBars, std::vector<VocalPhrase>& out) {
    if (!value.is_array()) {
        r.Error(path, "must be an array");
        return false;
    }
    bool ok = true;
    for (std::size_t i = 0; i < value.size(); ++i) {
        const std::string itemPath = Child(path, i);
        const Json& item = value[i];
        if (!r.ExpectObject(item, itemPath)) {
            ok = false;
            continue;
        }
        r.RejectUnknownKeys(item, itemPath, {"startBar", "bars"});

        std::int64_t start = 0;
        std::int64_t bars = 0;
        bool itemOk = true;
        if (const Json* v = r.Require(item, itemPath, "startBar")) {
            itemOk &= r.ReadInteger(*v, Child(itemPath, "startBar"), 0, kMaxBarCount - 1, start);
        } else {
            itemOk = false;
        }
        if (const Json* v = r.Require(item, itemPath, "bars")) {
            itemOk &= r.ReadInteger(*v, Child(itemPath, "bars"), 1, kMaxBarCount, bars);
        } else {
            itemOk = false;
        }
        if (!itemOk) {
            ok = false;
            continue;
        }
        if (start + bars > static_cast<std::int64_t>(sectionBars)) {
            r.Error(itemPath, "runs past the end of the section (" + std::to_string(sectionBars)
                                  + " bars)");
            ok = false;
            continue;
        }
        if (!out.empty()) {
            const VocalPhrase& previous = out.back();
            if (static_cast<std::int64_t>(previous.startBar + previous.barCount) > start) {
                r.Error(itemPath, "overlaps or comes before the previous phrase; phrases must be "
                                  "in order and not overlap");
                ok = false;
                continue;
            }
        }
        out.push_back({static_cast<std::uint32_t>(start), static_cast<std::uint32_t>(bars)});
    }
    return ok;
}

bool ReadSectionAudio(Reader& r, const Json& section, const std::string& path, SectionAudio& out) {
    bool ok = true;

    if (const Json* v = r.Require(section, path, "tempoBpm")) {
        ok &= r.ReadNumber(*v, Child(path, "tempoBpm"), kMinTempoBpm, kMaxTempoBpm, out.tempoBpm);
    } else {
        ok = false;
    }
    if (const Json* v = r.Require(section, path, "timeSignature")) {
        ok &= ReadTimeSignature(r, *v, Child(path, "timeSignature"), out.timeSignature);
    } else {
        ok = false;
    }
    if (const Json* v = r.Find(section, "key")) {
        MusicalKey key;
        if (ReadKey(r, *v, Child(path, "key"), key)) {
            out.key = key;
        } else {
            ok = false;
        }
    }

    bool barsOk = false;
    if (const Json* v = r.Require(section, path, "bars")) {
        std::int64_t bars = 0;
        barsOk = r.ReadInteger(*v, Child(path, "bars"), 1, kMaxBarCount, bars);
        if (barsOk) {
            out.barCount = static_cast<std::uint32_t>(bars);
        }
    }
    ok &= barsOk;

    if (const Json* v = r.Find(section, "tailSeconds")) {
        ok &= r.ReadNumber(*v, Child(path, "tailSeconds"), 0.0, kMaxTailSeconds, out.tailSeconds);
    }

    if (const Json* v = r.Require(section, path, "stems")) {
        const std::string stemsPath = Child(path, "stems");
        if (!v->is_array() || v->empty()) {
            r.Error(stemsPath, "must be an array with at least one stem");
            ok = false;
        } else {
            std::set<std::string> seen;
            for (std::size_t i = 0; i < v->size(); ++i) {
                Stem stem;
                if (ReadStem(r, (*v)[i], Child(stemsPath, i), stem)) {
                    if (!seen.insert(stem.id.value).second) {
                        r.Error(Child(Child(stemsPath, i), "id"),
                                "duplicate stem id \"" + stem.id.value + "\" in this section");
                        ok = false;
                    } else {
                        out.stems.push_back(std::move(stem));
                    }
                } else {
                    ok = false;
                }
            }
        }
    } else {
        ok = false;
    }

    if (const Json* v = r.Find(section, "loudness")) {
        Loudness loudness;
        if (ReadLoudness(r, *v, Child(path, "loudness"), loudness)) {
            out.loudness = loudness;
        } else {
            ok = false;
        }
    }

    // Phrase bounds need the bar count, so skip them if bars was unusable
    // (the bars error is already recorded).
    if (const Json* v = r.Find(section, "vocalPhrases"); v != nullptr && barsOk) {
        ok &= ReadVocalPhrases(r, *v, Child(path, "vocalPhrases"), out.barCount, out.vocalPhrases);
    }
    return ok;
}

bool ReadSectionLink(Reader& r, const Json& value, const std::string& path, SectionLink& out) {
    if (!r.ExpectObject(value, path)) {
        return false;
    }
    r.RejectUnknownKeys(value, path, {"song", "section"});

    bool ok = true;
    if (const Json* v = r.Require(value, path, "song")) {
        ok &= r.ReadId(*v, Child(path, "song"), out.song.value);
    } else {
        ok = false;
    }
    if (const Json* v = r.Require(value, path, "section")) {
        ok &= r.ReadId(*v, Child(path, "section"), out.section.value);
    } else {
        ok = false;
    }
    return ok;
}

bool ReadTags(Reader& r, const Json& value, const std::string& path, std::vector<std::string>& out) {
    if (!value.is_array()) {
        r.Error(path, "must be an array of strings");
        return false;
    }
    bool ok = true;
    std::set<std::string> seen;
    for (std::size_t i = 0; i < value.size(); ++i) {
        std::string tag;
        const std::string itemPath = Child(path, i);
        if (!r.ReadId(value[i], itemPath, tag)) {
            ok = false;
            continue;
        }
        if (!seen.insert(tag).second) {
            r.Error(itemPath, "duplicate tag \"" + tag + "\"");
            ok = false;
            continue;
        }
        out.push_back(std::move(tag));
    }
    return ok;
}

bool ReadSection(Reader& r, const Json& value, const std::string& path, Section& out) {
    if (!r.ExpectObject(value, path)) {
        return false;
    }

    const bool isLink = value.contains("link");
    if (isLink) {
        r.RejectUnknownKeys(value, path, {"id", "kind", "tags", "link"});
    } else {
        r.RejectUnknownKeys(value, path,
                            {"id", "kind", "tags", "tempoBpm", "timeSignature", "key", "bars",
                             "tailSeconds", "stems", "loudness", "vocalPhrases"});
    }

    bool ok = true;
    if (const Json* v = r.Require(value, path, "id")) {
        ok &= r.ReadId(*v, Child(path, "id"), out.id.value);
    } else {
        ok = false;
    }
    if (const Json* v = r.Require(value, path, "kind")) {
        ok &= r.ReadEnum(*v, Child(path, "kind"), ParseSectionKind, out.kind, kSectionKindList);
    } else {
        ok = false;
    }
    if (const Json* v = r.Find(value, "tags")) {
        ok &= ReadTags(r, *v, Child(path, "tags"), out.tags);
    }

    if (isLink) {
        SectionLink link;
        ok &= ReadSectionLink(r, value["link"], Child(path, "link"), link);
        out.source = std::move(link);
    } else {
        SectionAudio audio;
        ok &= ReadSectionAudio(r, value, path, audio);
        out.source = std::move(audio);
    }
    return ok;
}

} // namespace

bool IsValidId(std::string_view text) noexcept {
    if (text.empty() || text.front() == '-' || text.back() == '-') {
        return false;
    }
    char previous = '\0';
    for (const char c : text) {
        const bool lowerOrDigit = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
        if (!lowerOrDigit && c != '-') {
            return false;
        }
        if (c == '-' && previous == '-') {
            return false;
        }
        previous = c;
    }
    return true;
}

bool IsValidSongRelativePath(std::string_view path) noexcept {
    if (path.empty() || path.front() == '/' || path.back() == '/') {
        return false;
    }
    if (path.find('\\') != std::string_view::npos || path.find(':') != std::string_view::npos) {
        return false;
    }
    std::size_t start = 0;
    while (start <= path.size()) {
        const std::size_t end = std::min(path.find('/', start), path.size());
        const std::string_view segment = path.substr(start, end - start);
        if (segment.empty() || segment == "." || segment == "..") {
            return false;
        }
        start = end + 1;
    }
    return true;
}

ParseResult ParseManifest(std::string_view jsonText) {
    ParseResult result;
    Reader r(result.errors);

    const Json root = Json::parse(jsonText.begin(), jsonText.end(), nullptr,
                                  /*allow_exceptions=*/false);
    if (root.is_discarded()) {
        r.Error("", "not valid JSON");
        return result;
    }
    if (!r.ExpectObject(root, "")) {
        return result;
    }

    // Check the version first: a newer file may use fields this code doesn't
    // know, and reporting those as "unknown field" would be misleading.
    const Json* versionValue = r.Require(root, "", "schemaVersion");
    if (versionValue == nullptr) {
        return result;
    }
    if (!versionValue->is_number_integer()) {
        r.Error("/schemaVersion", "must be a whole number");
        return result;
    }
    const auto version = versionValue->get<std::int64_t>();
    if (version > kCurrentSchemaVersion) {
        r.Error("/schemaVersion", "this file uses schema version " + std::to_string(version)
                                      + ", but this program reads up to version "
                                      + std::to_string(kCurrentSchemaVersion)
                                      + "; update the program");
        return result;
    }
    if (version < 1) {
        r.Error("/schemaVersion", "must be 1 or higher");
        return result;
    }

    r.RejectUnknownKeys(root, "", {"schemaVersion", "id", "title", "sampleRate", "sections"});

    SongManifest manifest;
    manifest.schemaVersion = static_cast<int>(version);

    if (const Json* v = r.Require(root, "", "id")) {
        r.ReadId(*v, "/id", manifest.id.value);
    }
    if (const Json* v = r.Require(root, "", "title")) {
        if (r.ReadString(*v, "/title", manifest.title) && manifest.title.empty()) {
            r.Error("/title", "must not be empty");
        }
    }
    if (const Json* v = r.Require(root, "", "sampleRate")) {
        std::int64_t rate = 0;
        if (r.ReadInteger(*v, "/sampleRate", kMinSampleRate, kMaxSampleRate, rate)) {
            manifest.sampleRate = static_cast<std::uint32_t>(rate);
        }
    }
    if (const Json* v = r.Require(root, "", "sections")) {
        if (!v->is_array() || v->empty()) {
            r.Error("/sections", "must be an array with at least one section");
        } else {
            std::set<std::string> seen;
            for (std::size_t i = 0; i < v->size(); ++i) {
                Section section;
                const std::string path = Child("/sections", i);
                if (!ReadSection(r, (*v)[i], path, section)) {
                    continue;
                }
                if (!seen.insert(section.id.value).second) {
                    r.Error(Child(path, "id"), "duplicate section id \"" + section.id.value + "\"");
                    continue;
                }
                manifest.sections.push_back(std::move(section));
            }
        }
    }

    if (result.errors.empty()) {
        result.manifest = std::move(manifest);
    }
    return result;
}

} // namespace rgsdaw::songfile
