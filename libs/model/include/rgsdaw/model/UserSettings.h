#pragma once
// Per-user settings, saved in the user's config folder (not in projects):
// UI zoom and the chosen skin. Loading never fails hard: a missing file gives
// the defaults, and bad values fall back one by one with a message.

#include <filesystem>
#include <string>
#include <vector>

namespace rgsdaw::model {

inline constexpr float kMinUiZoom = 0.75f;
inline constexpr float kMaxUiZoom = 2.0f;

struct UserSettings {
    float uiZoom = 1.0f;          // multiplies the display scale
    std::string skin = "default"; // skin name
    std::string musicFolder;      // where stem export writes: <musicFolder>/songs/<song id>; empty = ask
    bool metronome = false;       // click on each beat while playing
    float metronomeDb = -6.0f;    // its level
    bool operator==(const UserSettings&) const = default;
};

struct UserSettingsLoad {
    UserSettings settings;
    std::vector<std::string> problems; // one line each, for the status bar
};

// $XDG_CONFIG_HOME/rgs-daw/settings.json, else ~/.config/rgs-daw/settings.json.
std::filesystem::path DefaultUserSettingsFile();
UserSettingsLoad LoadUserSettings(const std::filesystem::path& file);
UserSettingsLoad ParseUserSettings(const std::string& text);
std::string WriteUserSettings(const UserSettings& settings);
bool SaveUserSettings(const std::filesystem::path& file, const UserSettings& settings, std::string& error);

// Zoom steps: 75, 90, 100, 110, 125, 150, 175, 200 %.
float NextUiZoom(float zoom);
float PreviousUiZoom(float zoom);

} // namespace rgsdaw::model
