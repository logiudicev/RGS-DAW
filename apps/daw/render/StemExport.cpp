#include "StemExport.h"

#include "rgsdaw/songfile/Loudness.h"
#include "rgsdaw/songfile/MusicLibrary.h"

#include "SongSchedule.h"

#include "rgsdaw/audio/Engine.h"
#include "rgsdaw/audio/WavFile.h"
#include "rgsdaw/model/Sections.h"
#include "rgsdaw/model/SongKeys.h"
#include "rgsdaw/songfile/ManifestWriter.h"
#include "rgsdaw/songfile/SongFolder.h"

#include <algorithm>
#include <cmath>
#include <fstream>

namespace rgsdaw::app {

namespace fs = std::filesystem;

namespace {

constexpr std::uint32_t kBlock = kStemExportBlockFrames;
constexpr double kSettleSeconds = 0.2;
constexpr double kMinHeldSeconds = 0.03; // a held-over note shorter than this in a section isn't worth a new attack // silence the tail must hold before it counts as over
constexpr double kEndFadeSeconds = 0.005;

struct Rendered {
    std::vector<float> left, right;
    std::size_t lastLoud = 0; // one past the last sample above the silence level (0: silent)
    bool tailCut = false;     // still sounding at the longest tail allowed
};

std::string StemFileName(songfile::StemBus stem) { return std::string(songfile::ToString(stem)) + ".wav"; }

} // namespace

audio::TrackSchedule CutSchedule(const audio::TrackSchedule& schedule, std::uint64_t start, std::uint64_t end,
                                 std::uint64_t minHeld) {
    audio::TrackSchedule out;
    for (const audio::ScheduledNote& n : schedule.notes) {
        if (n.start >= end || n.end <= start) continue;
        // A note held over the section line sounds in this section too, from
        // its start (as if struck there), if enough of it is left to hear.
        if (n.start < start && n.end - start < minHeld) continue;
        audio::ScheduledNote cut = n;
        cut.start = std::max(n.start, start);
        cut.end = std::min(n.end, end);
        out.notes.push_back(cut);
    }
    // Notes only got shorter, so the song's bound (release included) still holds.
    out.longestNote = schedule.longestNote;
    for (const audio::ScheduledAudio& a : schedule.audio) {
        const std::uint64_t s = std::max(a.start, start), e = std::min(a.end, end);
        if (s >= e) continue;
        out.audio.push_back({s, e, a.sourceOffset + (s - a.start), a.source});
    }
    return out;
}

std::size_t QuietFrames(const audio::RenderGraph& graph, std::size_t minimum, std::size_t maxTail) {
    std::size_t longest = 0;
    auto look = [&](const std::vector<std::shared_ptr<audio::InsertProcessor>>& chain) {
        for (const auto& p : chain) {
            if (p) longest = std::max<std::size_t>(longest, p->TailFrames());
        }
    };
    for (const audio::TrackNode& t : graph.tracks) look(t.inserts);
    for (const audio::BusNode& b : graph.buses) look(b.inserts);
    look(graph.masterInserts);
    return std::max(minimum, std::min(longest, maxTail));
}

StemExportPlan PlanStemExport(const model::Project& project) {
    StemExportPlan plan;
    plan.sectionIds = model::SectionExportIds(project);
    for (const songfile::StemBus stem : model::kStemBuses) {
        if (project.StemBusFor(stem) != nullptr) plan.stems.push_back(stem);
    }
    for (const model::Track& t : project.tracks) {
        if (!model::StemOfTrack(project, t.id)) plan.unrouted.push_back(t.name);
    }
    if (project.sections.empty()) plan.problem = "Mark at least one section on the Playlist (drag in the strip above the bars).";
    else if (plan.stems.empty()) plan.problem = "Set up the stem buses in the Mixer and route channels into them.";
    return plan;
}

StemExportResult ExportStems(const model::Project& project, const StemExportSettings& settings, const StemExportSources& sources,
                             const StemExportProgress& progress) {
    StemExportResult result;
    // However this ends, the plugins get their settings back.
    struct AfterExport {
        const std::function<void()>& call;
        ~AfterExport() {
            if (call) call();
        }
    } after{sources.afterExport};
    const StemExportPlan plan = PlanStemExport(project);
    if (!plan.problem.empty()) {
        result.error = plan.problem;
        return result;
    }
    if (!plan.unrouted.empty()) {
        std::string names;
        for (const std::string& n : plan.unrouted) names += (names.empty() ? "" : ", ") + n;
        result.warnings.push_back("Not in any stem, so not exported: " + names);
    }
    const double fs = settings.sampleRate;
    const float silence = static_cast<float>(std::pow(10.0, settings.silenceDb / 20.0));
    const auto maxTail = static_cast<std::size_t>(settings.maxTailSeconds * fs);
    const auto settle = static_cast<std::size_t>(kSettleSeconds * fs);
    const SongSchedule whole = BuildSchedule(project, fs, PlayMode::Song, 0);

    // Work, for progress: every render's section length.
    double totalWork = 0.0, doneWork = 0.0;
    for (const model::SongSection& sec : project.sections) totalWork += (sec.endBeat - sec.startBeat) * static_cast<double>(plan.stems.size());

    std::error_code ec;
    const fs::path staging = settings.songFolder / ".stems-staging";
    fs::remove_all(staging, ec);
    fs::create_directories(staging, ec);
    if (ec) {
        result.error = "Can't write to " + settings.songFolder.string() + ": " + ec.message();
        return result;
    }
    auto fail = [&](std::string why) {
        fs::remove_all(staging, ec);
        result.error = std::move(why);
        result.files.clear();
        return result;
    };

    songfile::SongManifest manifest;
    manifest.id = songfile::SongId{project.ExportSongId()};
    manifest.title = project.name;
    manifest.sampleRate = static_cast<std::uint32_t>(std::lround(fs));
    const std::uint32_t perBar = std::max<std::uint32_t>(1, project.timeSignature.beatsPerBar);

    for (std::size_t si = 0; si < project.sections.size(); ++si) {
        const model::SongSection& sec = project.sections[si];
        const std::string& sectionId = plan.sectionIds[si];
        if (sources.beforeSection) sources.beforeSection(&sec); // its plugin snapshots
        const std::uint64_t startF = BeatToFrame(project, sec.startBeat, fs);
        const std::uint64_t endF = BeatToFrame(project, sec.endBeat, fs);
        const auto bodyFrames = static_cast<std::size_t>(endF - startF);

        std::vector<std::pair<songfile::StemBus, Rendered>> renders;
        for (const songfile::StemBus stem : plan.stems) {
            MixProcessors procs = sources.processors ? sources.processors() : MixProcessors{};
            // Master: no limiter on export.
            auto innerInsert = procs.insert;
            procs.insert = [innerInsert](model::InsertOwner owner, const model::InsertSlot& slot) -> std::shared_ptr<audio::InsertProcessor> {
                if (owner.kind == model::InsertOwner::Kind::Master && !slot.IsPlugin() && slot.effect == "limiter") return nullptr;
                return innerInsert ? innerInsert(owner, slot) : nullptr;
            };
            InsertsBySlot slots;
            auto graph = BuildMixGraph(project, fs, 2048, procs, &slots);
            // Only this stem's channels; their notes and audio cut to the section.
            // A multi-output instrument counts if its main output or any routed
            // output goes to this stem; what goes to another stem is silenced.
            const auto routedHere = [&](const model::Track& t, std::uint32_t output) {
                for (const model::OutputRoute& r : t.outputRoutes) {
                    if (r.output == output) return model::StemOfBus(project, r.bus) == stem;
                }
                return false;
            };
            std::erase_if(graph->tracks, [&](const audio::TrackNode& n) {
                const model::Track* t = project.FindTrack(n.id);
                if (t == nullptr) return true;
                if (model::StemOfTrack(project, n.id) == stem) return false;
                return std::none_of(n.extraOutputs.begin(), n.extraOutputs.end(), [&](const audio::ExtraOutputNode& x) { return routedHere(*t, x.output); });
            });
            for (audio::TrackNode& n : graph->tracks) {
                const model::Track* t = project.FindTrack(n.id);
                n.mainSilent = model::StemOfTrack(project, n.id) != stem;
                for (audio::ExtraOutputNode& x : n.extraOutputs) x.silent = !routedHere(*t, x.output);
            }
            for (audio::TrackNode& node : graph->tracks) {
                const model::Track* t = project.FindTrack(node.id);
                if (t == nullptr) continue;
                node.monitor = false;
                node.armed = false;
                // Every take the channel's clips play, in the order the schedule indexes them.
                if (sources.take) {
                    const std::vector<std::string> takes = project.TakesOf(t->id);
                    for (std::size_t i = 0; i < takes.size(); ++i) {
                        auto clip = sources.take(takes[i]);
                        if (i == 0) node.take = std::move(clip);
                        else node.moreTakes.push_back(std::move(clip));
                    }
                }
                if (auto it = whole.tracks.find(node.id); it != whole.tracks.end() && it->second) {
                    node.schedule = std::make_shared<audio::TrackSchedule>(CutSchedule(*it->second, startF, endF, static_cast<std::uint64_t>(kMinHeldSeconds * fs)));
                } else {
                    node.schedule = std::make_shared<audio::TrackSchedule>();
                }
            }
            AddAutomationLanes(*graph, project, slots); // the stem moves as the song does
            graph->sequenced = true;
            graph->startFrame = startF;
            graph->endFrame = endF;
            graph->loop = false;
            // Every block the same size: a sandboxed plugin is exactly one
            // block late, and the graph's delay compensation counts on it.
            graph->blockFrames = kBlock;
            graph->Prepare();
            // The mix comes out this late (plugins, lookahead): drop that much
            // from the front so the stem starts exactly at the section.
            std::size_t skip = graph->latencyFrames;
            const std::size_t quiet = QuietFrames(*graph, settle, maxTail);

            audio::Engine engine;
            engine.SetGraph(std::move(graph));
            std::vector<float> l(kBlock), r(kBlock);
            const std::size_t preRoll = static_cast<std::size_t>(settings.preRollSeconds * fs);
            for (std::size_t pre = 0; pre < preRoll; pre += kBlock) {
                if (sources.beforeBlock) sources.beforeBlock();
                engine.Process(l.data(), r.data(), kBlock);
            }
            engine.Play(startF);
            Rendered out;
            out.left.reserve(bodyFrames + settle);
            out.right.reserve(bodyFrames + settle);
            // The section, then its tail until it has died away for a moment.
            for (;;) {
                const std::size_t at = out.left.size();
                if (at >= bodyFrames) {
                    const std::size_t tail = at - bodyFrames;
                    if (tail >= maxTail) {
                        out.tailCut = out.lastLoud + quiet > at;
                        break;
                    }
                    if (at >= std::max(out.lastLoud, bodyFrames) + quiet) break;
                }
                if (sources.beforeBlock) sources.beforeBlock();
                engine.Process(l.data(), r.data(), kBlock);
                const auto from = static_cast<std::uint32_t>(std::min<std::size_t>(skip, kBlock));
                skip -= from;
                for (std::uint32_t i = from; i < kBlock; ++i) {
                    if (std::fabs(l[i]) > silence || std::fabs(r[i]) > silence) out.lastLoud = at + (i - from) + 1;
                }
                out.left.insert(out.left.end(), l.begin() + from, l.end());
                out.right.insert(out.right.end(), r.begin() + from, r.end());
            }
            engine.Stop();
            engine.CollectGarbage();
            doneWork += sec.endBeat - sec.startBeat;
            if (progress && !progress(totalWork > 0.0 ? doneWork / totalWork : 1.0)) {
                StemExportResult cancelled = fail("Cancelled");
                cancelled.cancelled = true;
                return cancelled;
            }
            if (out.lastLoud == 0) continue; // silent here: not written
            if (out.tailCut) {
                result.warnings.push_back(model::StemBusName(stem) + " in " + sec.name + " was still sounding after " +
                                          std::to_string(static_cast<int>(settings.maxTailSeconds)) + " s; its tail is cut there");
            }
            renders.emplace_back(stem, std::move(out));
        }
        if (renders.empty()) {
            result.warnings.push_back(sec.name + " is silent in every stem, so it isn't exported");
            continue;
        }
        // One length for the section: its body and its longest tail.
        std::size_t tailFrames = 0;
        for (const auto& [stem, rd] : renders) tailFrames = std::max(tailFrames, rd.lastLoud > bodyFrames ? rd.lastLoud - bodyFrames : 0);
        const std::size_t length = bodyFrames + tailFrames;
        songfile::SectionAudio audio;
        audio.tempoBpm = project.tempo;
        audio.timeSignature = {static_cast<std::uint8_t>(project.timeSignature.beatsPerBar), static_cast<std::uint8_t>(project.timeSignature.beatUnit)};
        audio.key = model::ToSongKey(project.key);
        const double bars = (sec.endBeat - sec.startBeat) / static_cast<double>(perBar);
        audio.barCount = std::max<std::uint32_t>(1, static_cast<std::uint32_t>(std::ceil(bars - 1e-9)));
        if (std::fabs(bars - std::round(bars)) > 1e-6) {
            result.warnings.push_back(sec.name + " isn't a whole number of bars; the engine counts it as " + std::to_string(audio.barCount));
        }
        audio.tailSeconds = std::round(static_cast<double>(tailFrames) / fs * 1000.0) / 1000.0;
        // Loudness of the section as it plays (every stem together), for the
        // engine's level matching; sung bars from the vocal stem, which the
        // engine keeps whole.
        {
            std::vector<const std::vector<float>*> lefts, rights;
            for (const auto& [stem, rd] : renders) {
                lefts.push_back(&rd.left);
                rights.push_back(&rd.right);
            }
            if (auto loud = songfile::MeasureLoudness(lefts, rights, length, fs)) {
                audio.loudness = songfile::Loudness{std::round(loud->integratedLufs * 10.0) / 10.0,
                                                    std::round(loud->truePeakDbtp * 10.0) / 10.0};
            }
            const double framesPerBar = static_cast<double>(perBar) * 60.0 / project.tempo * fs;
            for (const auto& [stem, rd] : renders) {
                if (stem == songfile::StemBus::Vocals) {
                    audio.vocalPhrases = songfile::DetectVocalPhrases(rd.left, rd.right, fs, framesPerBar, audio.barCount);
                }
            }
        }
        const fs::path folder = staging / sectionId;
        fs::create_directories(folder, ec);
        for (auto& [stem, rd] : renders) {
            rd.left.resize(length, 0.0f);
            rd.right.resize(length, 0.0f);
            const auto fade = std::min(length, static_cast<std::size_t>(kEndFadeSeconds * fs));
            for (std::size_t i = 0; i < fade; ++i) {
                const float g = static_cast<float>(i) / static_cast<float>(fade);
                rd.left[length - 1 - i] *= g;
                rd.right[length - 1 - i] *= g;
            }
            audio::WavWriter writer;
            std::string error;
            const fs::path file = folder / StemFileName(stem);
            if (!writer.Open(file, manifest.sampleRate, 2, error) || !writer.Append(rd.left.data(), rd.right.data(), length) || !writer.Close()) {
                return fail("Can't write " + file.string() + ": " + error);
            }
            audio.stems.push_back({songfile::StemId{std::string(songfile::ToString(stem))}, stem, "stems/" + sectionId + "/" + StemFileName(stem)});
        }
        songfile::Section section;
        section.id = songfile::SectionId{sectionId};
        section.kind = sec.kind;
        section.tags = sec.tags;
        section.source = std::move(audio);
        manifest.sections.push_back(std::move(section));
    }
    if (manifest.sections.empty()) return fail("Every section is silent: nothing to export.");
    if (const auto problems = songfile::ValidateManifest(manifest); !problems.empty()) {
        return fail("The manifest wouldn't be valid: " + problems.front().path + ": " + problems.front().message);
    }

    // Everything rendered: the new stems replace the old, then the manifest.
    const fs::path stems = settings.songFolder / "stems";
    fs::remove_all(stems, ec);
    fs::rename(staging, stems, ec);
    if (ec) return fail("Can't move the stems into place: " + ec.message());
    if (const auto saved = songfile::SaveSongFolder(settings.songFolder, manifest); !saved.Ok()) {
        result.error = "Stems written, but song.json wasn't: " + saved.errors.front().message;
        return result;
    }
    fs::create_directories(settings.songFolder / "source", ec);
    std::ofstream(settings.songFolder / "source" / "daw-project.txt")
        << "Exported from RGS-DAW.\nProject folder: " << settings.projectFolder.string() << "\n";
    for (const songfile::Section& s : manifest.sections) {
        for (const songfile::Stem& st : std::get<songfile::SectionAudio>(s.source).stems) result.files.push_back(settings.songFolder / st.file);
    }
    result.files.push_back(settings.songFolder / songfile::kManifestFileName);
    // In a music folder (<music>/songs/<id>): refresh its index, and pass on
    // what the scan found about this song (its links, links to it).
    if (settings.songFolder.parent_path().filename() == songfile::kSongsFolderName) {
        const fs::path music = settings.songFolder.parent_path().parent_path();
        const songfile::LibraryScan scan = songfile::ScanMusicFolder(music);
        std::string error;
        if (songfile::SaveLibrary(music, scan.library, error)) {
            result.libraryFile = music / songfile::kLibraryFileName;
        } else {
            result.warnings.push_back("The music folder's index wasn't updated: " + error);
        }
        const std::string here = std::string(songfile::kSongsFolderName) + "/" + settings.songFolder.filename().string();
        for (const songfile::LibraryProblem& p : scan.problems) {
            if (p.folder == here || p.message.find(manifest.id.value + ":") != std::string::npos) result.warnings.push_back(p.message);
        }
    }
    result.manifest = std::move(manifest);
    result.ok = true;
    return result;
}

} // namespace rgsdaw::app
