#include "rgsdaw/songfile/SongFolder.h"

#include "rgsdaw/songfile/ManifestWriter.h"

#include <fstream>
#include <iterator>
#include <sstream>
#include <system_error>
#include <variant>

namespace rgsdaw::songfile {

namespace fs = std::filesystem;

ParseResult LoadSongFolder(const fs::path& songFolder) {
    const fs::path manifestPath = songFolder / kManifestFileName;
    std::ifstream in(manifestPath, std::ios::binary);
    if (!in) {
        ParseResult result;
        result.errors.push_back({"", "cannot open " + manifestPath.string()});
        return result;
    }
    const std::string text{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    if (in.bad()) {
        ParseResult result;
        result.errors.push_back({"", "failed reading " + manifestPath.string()});
        return result;
    }
    return ParseManifest(text);
}

SaveResult SaveSongFolder(const fs::path& songFolder, const SongManifest& manifest) {
    SaveResult result;
    result.errors = ValidateManifest(manifest);
    if (!result.Ok()) {
        return result;
    }

    std::error_code ec;
    fs::create_directories(songFolder, ec);
    if (ec) {
        result.errors.push_back({"", "cannot create folder " + songFolder.string() + ": " + ec.message()});
        return result;
    }

    const fs::path finalPath = songFolder / kManifestFileName;
    fs::path tempPath = finalPath;
    tempPath += ".tmp";
    {
        std::ofstream out(tempPath, std::ios::binary | std::ios::trunc);
        if (!out) {
            result.errors.push_back({"", "cannot write " + tempPath.string()});
            return result;
        }
        const std::string text = WriteManifest(manifest);
        out.write(text.data(), static_cast<std::streamsize>(text.size()));
        out.flush();
        if (!out) {
            result.errors.push_back({"", "failed writing " + tempPath.string()});
            fs::remove(tempPath, ec);
            return result;
        }
    }
    fs::rename(tempPath, finalPath, ec);
    if (ec) {
        result.errors.push_back({"", "cannot replace " + finalPath.string() + ": " + ec.message()});
        fs::remove(tempPath, ec);
    }
    return result;
}

std::vector<std::string> FindMissingStemFiles(const fs::path& songFolder, const SongManifest& manifest) {
    std::vector<std::string> missing;
    for (const Section& section : manifest.sections) {
        const auto* audio = std::get_if<SectionAudio>(&section.source);
        if (audio == nullptr) {
            continue;
        }
        for (const Stem& stem : audio->stems) {
            std::error_code ec;
            if (!fs::is_regular_file(songFolder / fs::path(stem.file), ec)) {
                missing.push_back(stem.file);
            }
        }
    }
    return missing;
}

} // namespace rgsdaw::songfile
