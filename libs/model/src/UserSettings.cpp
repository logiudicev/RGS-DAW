#include "rgsdaw/model/UserSettings.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <system_error>

namespace rgsdaw::model {

namespace fs = std::filesystem;

namespace {
constexpr std::array<float, 8> kZoomSteps{0.75f, 0.9f, 1.0f, 1.1f, 1.25f, 1.5f, 1.75f, 2.0f};
}

fs::path DefaultUserSettingsFile() {
    fs::path base;
    if (const char* xdg = std::getenv("XDG_CONFIG_HOME"); xdg && *xdg) {
        base = xdg;
    } else if (const char* home = std::getenv("HOME")) {
        base = fs::path(home) / ".config";
    } else {
        return {};
    }
    return base / "rgs-daw" / "settings.json";
}

UserSettingsLoad ParseUserSettings(const std::string& text) {
    UserSettingsLoad out;
    const auto root = nlohmann::json::parse(text, nullptr, false);
    if (root.is_discarded() || !root.is_object()) {
        out.problems.push_back("settings file is not valid JSON; using defaults");
        return out;
    }
    if (const auto it = root.find("uiZoom"); it != root.end()) {
        if (it->is_number() && std::isfinite(it->get<double>())) {
            const float z = static_cast<float>(it->get<double>());
            out.settings.uiZoom = std::clamp(z, kMinUiZoom, kMaxUiZoom);
            if (out.settings.uiZoom != z) out.problems.push_back("UI zoom out of range; clamped");
        } else {
            out.problems.push_back("UI zoom must be a number; using 100%");
        }
    }
    if (const auto it = root.find("skin"); it != root.end()) {
        if (it->is_string() && !it->get<std::string>().empty()) {
            out.settings.skin = it->get<std::string>();
        } else {
            out.problems.push_back("skin must be a name; using the default skin");
        }
    }
    if (const auto it = root.find("metronome"); it != root.end()) {
        if (it->is_boolean()) out.settings.metronome = it->get<bool>();
        else out.problems.push_back("metronome must be true or false; it's off");
    }
    if (const auto it = root.find("metronomeDb"); it != root.end()) {
        if (it->is_number() && it->get<double>() >= -60.0 && it->get<double>() <= 6.0) out.settings.metronomeDb = it->get<float>();
        else out.problems.push_back("metronomeDb must be between -60 and 6; using -6");
    }
    if (const auto it = root.find("musicFolder"); it != root.end()) {
        if (it->is_string()) out.settings.musicFolder = it->get<std::string>();
        else out.problems.push_back("musicFolder must be a path; stem export will ask");
    }
    return out;
}

UserSettingsLoad LoadUserSettings(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    if (!in) return {}; // first run: defaults, no problem to report
    const std::string text{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    return ParseUserSettings(text);
}

std::string WriteUserSettings(const UserSettings& s) {
    nlohmann::ordered_json j;
    j["uiZoom"] = std::round(s.uiZoom * 100.0f) / 100.0f;
    j["skin"] = s.skin;
    if (!s.musicFolder.empty()) j["musicFolder"] = s.musicFolder;
    if (s.metronome) j["metronome"] = true;
    if (s.metronomeDb != -6.0f) j["metronomeDb"] = s.metronomeDb;
    return j.dump(2) + "\n";
}

bool SaveUserSettings(const fs::path& file, const UserSettings& settings, std::string& error) {
    if (file.empty()) {
        error = "no config folder";
        return false;
    }
    std::error_code ec;
    fs::create_directories(file.parent_path(), ec);
    const fs::path temp = file.string() + ".tmp";
    {
        std::ofstream out(temp, std::ios::binary | std::ios::trunc);
        out << WriteUserSettings(settings);
        if (!out) {
            error = "cannot write " + temp.string();
            return false;
        }
    }
    fs::rename(temp, file, ec);
    if (ec) {
        error = "cannot replace " + file.string() + ": " + ec.message();
        return false;
    }
    return true;
}

float NextUiZoom(float zoom) {
    for (float z : kZoomSteps) {
        if (z > zoom + 0.001f) return z;
    }
    return kMaxUiZoom;
}

float PreviousUiZoom(float zoom) {
    for (auto it = kZoomSteps.rbegin(); it != kZoomSteps.rend(); ++it) {
        if (*it < zoom - 0.001f) return *it;
    }
    return kMinUiZoom;
}

} // namespace rgsdaw::model
