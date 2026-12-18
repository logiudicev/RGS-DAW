#pragma once
// Project folders and project.json.
//
// Every project lives in its own folder:
//     <folder>/project.json   the document (tracks, settings, take references)
//     <folder>/takes/*.wav    recorded audio
// Take paths in project.json are relative to the folder, so a project can be
// moved or renamed as a whole. Untitled sessions get a folder too, so takes
// recorded before the first save are never orphaned; Save As renames it.

#include "rgsdaw/model/Project.h"

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace rgsdaw::model {

// 1: tracks. 2: adds channel colours, tempo, time signature, key, patterns
// (steps and notes) and playlist clips. 3: playlist lanes and markers.
// 4: mixer buses and sends. 5: channel instruments. 6: insert chains on channels, buses and Master
// (format 5's single "plugin" becomes slot 1). 9: audio clips name the take
// they play (comping). 10: instrument output routes (multi-output plugins).
// 11: per-section plugin snapshots.
// 12: frozen channels.
// 13: automation clips. Older files still load.
inline constexpr int kProjectSchemaVersion = 14; // 14: swing
inline constexpr std::string_view kProjectFileName = "project.json";
inline constexpr std::string_view kTakesFolderName = "takes";

struct ProjectError {
    std::string path;    // JSON pointer, e.g. "/tracks/2/pan"; empty for file errors
    std::string message;
};

struct ProjectLoadResult {
    std::optional<Project> project;
    std::vector<ProjectError> errors;
    bool Ok() const noexcept { return project.has_value(); }
};

std::string WriteProjectJson(const Project& project);
ProjectLoadResult ParseProjectJson(std::string_view text);

// Folder-level load and save. Save is atomic (temp file + rename).
ProjectLoadResult LoadProject(const std::filesystem::path& folder);
bool SaveProject(const std::filesystem::path& folder, const Project& project, std::string& error);

// True for a take path that stays inside the project folder: relative,
// forward slashes, no "." or ".." segments.
bool IsValidProjectRelativePath(std::string_view path);

// ~/Music/RGS-DAW (or $RGSDAW_PROJECTS_DIR): where projects live by default.
std::filesystem::path DefaultProjectsRoot();

// A name that is safe as a folder name on Linux, macOS and Windows:
// letters, digits, spaces, '-' and '_' kept; anything else becomes '-'.
// Empty or all-invalid names become "Untitled".
std::string SafeFolderName(std::string_view name);

// Project folders under `root` (folders that contain project.json), newest first.
std::vector<std::filesystem::path> ListProjects(const std::filesystem::path& root);

} // namespace rgsdaw::model
