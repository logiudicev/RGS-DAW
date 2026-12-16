#include "rgsdaw/songfile/ManifestWriter.h"

#include <nlohmann/json.hpp>

#include <variant>

namespace rgsdaw::songfile {
namespace {

// ordered_json keeps fields in insertion order, which is the schema order.
using Json = nlohmann::ordered_json;

Json StemToJson(const Stem& stem) {
    Json out;
    out["id"] = stem.id.value;
    out["bus"] = std::string(ToString(stem.bus));
    out["file"] = stem.file;
    return out;
}

void WriteAudio(const SectionAudio& audio, Json& out) {
    out["tempoBpm"] = audio.tempoBpm;
    out["timeSignature"] = Json{{"beatsPerBar", audio.timeSignature.beatsPerBar},
                                {"beatUnit", audio.timeSignature.beatUnit}};
    if (audio.key) {
        out["key"] = Json{{"tonic", std::string(ToString(audio.key->tonic))},
                          {"mode", std::string(ToString(audio.key->mode))}};
    }
    out["bars"] = audio.barCount;
    if (audio.tailSeconds != 0.0) {
        out["tailSeconds"] = audio.tailSeconds;
    }
    Json stems = Json::array();
    for (const Stem& stem : audio.stems) {
        stems.push_back(StemToJson(stem));
    }
    out["stems"] = std::move(stems);
    if (audio.loudness) {
        out["loudness"] = Json{{"integratedLufs", audio.loudness->integratedLufs},
                               {"truePeakDbtp", audio.loudness->truePeakDbtp}};
    }
    if (!audio.vocalPhrases.empty()) {
        Json phrases = Json::array();
        for (const VocalPhrase& phrase : audio.vocalPhrases) {
            phrases.push_back(Json{{"startBar", phrase.startBar}, {"bars", phrase.barCount}});
        }
        out["vocalPhrases"] = std::move(phrases);
    }
}

Json SectionToJson(const Section& section) {
    Json out;
    out["id"] = section.id.value;
    out["kind"] = std::string(ToString(section.kind));
    if (!section.tags.empty()) {
        out["tags"] = section.tags;
    }
    if (const auto* link = std::get_if<SectionLink>(&section.source)) {
        out["link"] = Json{{"song", link->song.value}, {"section", link->section.value}};
    } else {
        WriteAudio(std::get<SectionAudio>(section.source), out);
    }
    return out;
}

} // namespace

std::string WriteManifest(const SongManifest& manifest) {
    Json root;
    root["schemaVersion"] = manifest.schemaVersion;
    root["id"] = manifest.id.value;
    root["title"] = manifest.title;
    root["sampleRate"] = manifest.sampleRate;
    Json sections = Json::array();
    for (const Section& section : manifest.sections) {
        sections.push_back(SectionToJson(section));
    }
    root["sections"] = std::move(sections);
    return root.dump(2) + "\n";
}

std::vector<ParseError> ValidateManifest(const SongManifest& manifest) {
    // One set of rules: validate by reading back what we would write.
    return ParseManifest(WriteManifest(manifest)).errors;
}

} // namespace rgsdaw::songfile
