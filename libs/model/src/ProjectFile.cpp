#include "rgsdaw/model/ProjectFile.h"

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

void ReadTrack(Reader& r, const Json& j, const std::string& path, Track& t) {
    if (!j.is_object()) {
        r.Error(path, "must be an object");
        return;
    }
    r.RejectUnknown(j, path, {"id", "name", "source", "toneHz", "stereo", "inputChannel", "gainDb", "pan", "muted",
                              "armed", "monitoring", "take", "plugin"});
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
    std::string take;
    if (r.String(r.Get(j, path, "take", false), path + "/take", take)) {
        if (IsValidProjectRelativePath(take)) t.take = take;
        else r.Error(path + "/take", "must be a path inside the project folder: \"" + take + "\"");
    }
    if (const Json* p = r.Get(j, path, "plugin", false)) {
        const std::string pp = path + "/plugin";
        if (!p->is_object()) {
            r.Error(pp, "must be an object");
        } else {
            r.RejectUnknown(*p, pp, {"path", "id", "name"});
            PluginRef ref;
            // Read all three so every missing field is reported, not just the first.
            const bool hasPath = r.String(r.Get(*p, pp, "path", true), pp + "/path", ref.path);
            const bool hasId = r.String(r.Get(*p, pp, "id", true), pp + "/id", ref.pluginId);
            const bool hasName = r.String(r.Get(*p, pp, "name", true), pp + "/name", ref.name);
            if (hasPath && hasId && hasName) t.plugin = ref;
        }
    }
    if (t.source != TrackSource::Input && (t.armed || t.monitoring)) {
        r.Error(path, "only input tracks can be armed or monitored");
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
        j["gainDb"] = t.gainDb;
        j["pan"] = t.pan;
        j["muted"] = t.muted;
        if (t.source == TrackSource::Input) {
            j["armed"] = t.armed;
            j["monitoring"] = t.monitoring;
        }
        if (t.take) j["take"] = *t.take;
        if (t.plugin) j["plugin"] = Json{{"path", t.plugin->path}, {"id", t.plugin->pluginId}, {"name", t.plugin->name}};
        tracks.push_back(std::move(j));
    }
    root["tracks"] = std::move(tracks);
    return root.dump(2) + "\n";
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
    r.RejectUnknown(root, "", {"schemaVersion", "name", "nextTrackId", "tracks"});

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
