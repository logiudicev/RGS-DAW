#pragma once
// Stem export: the song's sections, each rendered per stem bus with its tail,
// into a song folder (stems/<section>/<stem>.wav and song.json) the engine
// plays from. No UI and no live session: everything it needs comes in.
//
// For each section and stem bus:
//   - only the channels whose output reaches that stem bus play (sends still
//     reach shared buses, so a shared reverb returns only this stem's sends);
//   - notes and audio inside the section play; nothing after its end;
//   - Master's inserts stay on except limiters (the engine limits whatever
//     plays), and Master's fader applies;
//   - it renders past the end until the stem's tail has died away (below the
//     silence level) or the longest tail allowed.
// Every stem in a section is cut to one length: the section plus its longest
// tail. A stem silent all through a section isn't written or listed.
//
// The folder is written all at once: stems render into a staging folder,
// which replaces stems/ only when everything has rendered; song.json is
// written last (atomically). A failed or cancelled export leaves the old
// export as it was.

#include "MixGraph.h"

#include "rgsdaw/audio/RenderGraph.h"
#include "rgsdaw/model/Project.h"
#include "rgsdaw/songfile/SongManifest.h"

#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace rgsdaw::app {

// Exports render in blocks of this size, always (a sandboxed plugin's
// latency is one block; the app sets its plugins to this before exporting).
inline constexpr std::uint32_t kStemExportBlockFrames = 1024;

struct StemExportSettings {
    std::filesystem::path songFolder;    // <music>/songs/<song-id>
    std::filesystem::path projectFolder; // noted in source/ so the engine side can find the DAW project
    double sampleRate = 48000.0;
    double maxTailSeconds = 10.0;
    double silenceDb = -80.0; // a tail ends, and a stem counts as silent, below this
    double preRollSeconds = 0.0; // silence run through each render first (to settle plugins that carry state)
};

struct StemExportSources {
    // Called for every render: insert and instrument processors that start
    // clean (fresh effects and samplers). Plugins may be the live ones; the
    // pre-roll settles them.
    std::function<MixProcessors()> processors;
    // A take (project-relative file) whole in memory, or null.
    std::function<std::shared_ptr<const audio::Clip>(const std::string& file)> take;
    // Called before every block the export renders (on its thread): waits
    // for sandboxed plugins to finish the last one. Optional.
    std::function<void()> beforeBlock;
    // Called when a render enters a section (on the render's thread): gives
    // plugins that section's settings (per-section snapshots); null: outside
    // every section, their base settings. Optional.
    std::function<void(const model::SongSection*)> beforeSection;
    // The same for one plugin slot only, so a render that runs through
    // section lines (print, freeze) can switch each plugin when its own input
    // crosses the line: later for an effect fed by a late instrument. Optional.
    std::function<void(const model::SongSection*, const model::SectionSnapshot&)> beforeSectionSlot;
    // Called once at the end, however the export ends (done, failed,
    // cancelled): puts the plugins' settings back. Optional.
    std::function<void()> afterExport;
};

struct StemExportResult {
    bool ok = false;
    bool cancelled = false;
    std::string error;                 // why it failed
    std::vector<std::string> warnings; // it exported, but look at these
    songfile::SongManifest manifest;   // what was written
    std::vector<std::filesystem::path> files;
    std::filesystem::path libraryFile; // <music>/library.json, when refreshed
};

// Reports progress 0..1; returning false cancels.
using StemExportProgress = std::function<bool(double)>;

StemExportResult ExportStems(const model::Project& project, const StemExportSettings& settings, const StemExportSources& sources,
                             const StemExportProgress& progress = {});

// What an export would do, for the export window: the sections, the stem
// buses, and the channels that reach no stem bus (they won't be exported).
struct StemExportPlan {
    std::vector<std::string> sectionIds;
    std::vector<songfile::StemBus> stems;
    std::vector<std::string> unrouted; // channel names
    std::string problem;               // why it can't export yet, or empty
};
StemExportPlan PlanStemExport(const model::Project& project);

// How long a render has to stay below the silence level before its tail
// counts as over: `minimum`, or the longest tail any insert reports if that's
// longer (a delay's echoes have quiet gaps between them), at most `maxTail`.
// Only render time is spent on it: the quiet end isn't kept.
std::size_t QuietFrames(const audio::RenderGraph& graph, std::size_t minimum, std::size_t maxTail);

// The schedule of a whole song cut to one section: the notes sounding in it,
// ending by `end` at the latest, and the audio inside it. A note held over
// from before `start` starts at `start` if at least `minHeld` frames of it
// are left.
audio::TrackSchedule CutSchedule(const audio::TrackSchedule& schedule, std::uint64_t start, std::uint64_t end,
                                 std::uint64_t minHeld = 0);

} // namespace rgsdaw::app
