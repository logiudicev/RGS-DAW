// Stem export in the app: the export window (what will be exported, where,
// and what's missing), and the export itself on a worker thread. While it
// runs the live session leaves the plugins out of its graph, so the export
// can drive them; our own effects and samplers get fresh copies for each
// render, so every section starts clean.

#include "DawApp.h"
#include "DrawUtil.h"
#include "Theme.h"
#include "WidgetIds.h"

#include "rgsdaw/audio/WavFile.h"
#include "rgsdaw/model/Edits.h"
#include "rgsdaw/model/Sections.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>

namespace rgsdaw::app {

namespace fs = std::filesystem;

namespace {

std::string Plural(std::size_t n, const char* one, const char* many) { return std::to_string(n) + " " + (n == 1 ? one : many); }

} // namespace

void DawApp::ExportStems() {
    if (exportWin_.running) {
        exportWin_.open = true;
        DamageAll();
        return;
    }
    exportWin_.open = true;
    exportWin_.result.reset();
    DamageAll();
}

fs::path DawApp::ExportSongFolder() const {
    if (settings_.musicFolder.empty()) return {};
    return fs::path(settings_.musicFolder) / "songs" / undo_.Document().ExportSongId();
}

void DawApp::ChooseMusicFolder(bool thenExport) {
    const char* home = std::getenv("HOME");
    const std::string suggested = !settings_.musicFolder.empty() ? settings_.musicFolder : (home != nullptr ? std::string(home) : std::string());
    AskForFolder("The game's music folder (songs go in its songs/ folder)", suggested, [this, thenExport](const std::string& folder) {
        settings_.musicFolder = folder;
        std::string error;
        if (!model::SaveUserSettings(settingsFile_, settings_, error)) settingsNote_ = "Settings not saved: " + error;
        if (thenExport) StartExport();
        DamageAll();
    });
}

// What an offline render (stem export, printing a channel) needs from the
// session, gathered on the UI thread: fresh built-in effects and samplers for
// each render, the live plugins, and takes loaded whole.
StemExportSources DawApp::RenderSources(const model::Project& project, bool& usesPlugins) {
    const double rate = device_ ? device_->SampleRate() : 48000.0;
    struct SamplerSource {
        std::shared_ptr<audio::Clip> clip;
        double rate = 48000.0;
    };
    std::map<std::uint32_t, SamplerSource> samples;
    for (const model::Track& t : project.tracks) {
        if (!t.sampler) continue;
        const LoadedSample& s = LoadSample(ResolveSample(t.sampler->sample));
        samples[t.id] = {s.clip, s.rate};
    }
    std::map<std::uint64_t, std::shared_ptr<audio::InsertProcessor>> pluginInserts;
    std::map<std::uint64_t, std::shared_ptr<audio::InstrumentProcessor>> pluginInstruments;
#if RGSDAW_HAVE_PLUGINS
    for (const auto& [key, slot] : pluginSlots_) {
        if (slot.remote->GetState() != plugins::RemotePlugin::State::Running) continue;
        if (IsInsertKey(key)) pluginInserts[key] = slot.remote;
        else pluginInstruments[key] = slot.remote;
    }
#endif
    usesPlugins = !pluginInserts.empty() || !pluginInstruments.empty();

    StemExportSources sources;
    sources.processors = [rate, samples, pluginInserts, pluginInstruments]() {
        MixProcessors m;
        m.insert = [rate, pluginInserts](model::InsertOwner, const model::InsertSlot& slot) -> std::shared_ptr<audio::InsertProcessor> {
            if (slot.IsPlugin()) {
                if (slot.bypass) return nullptr;
                const auto it = pluginInserts.find(InsertKey(slot.id));
                return it == pluginInserts.end() ? nullptr : it->second;
            }
            auto fx = dsp::CreateEffect(slot.effect);
            if (!fx) return nullptr;
            const auto params = fx->Params();
            for (std::size_t i = 0; i < params.size(); ++i) fx->SetParam(i, slot.Param(params[i].id, params[i].def));
            fx->Prepare(rate, 2048);
            fx->SetBypass(slot.bypass);
            return std::shared_ptr<audio::InsertProcessor>(std::move(fx));
        };
        m.instrument = [rate, samples, pluginInstruments](const model::Track& t) -> std::shared_ptr<audio::InstrumentProcessor> {
            if (t.sampler) {
                const auto it = samples.find(t.id);
                if (it == samples.end()) return nullptr;
                auto sampler = std::make_shared<dsp::Sampler>(it->second.clip, it->second.rate);
                const auto params = sampler->Params();
                for (std::size_t i = 0; i < params.size(); ++i) sampler->SetParam(i, t.sampler->Param(params[i].id, params[i].def));
                sampler->Prepare(rate);
                return sampler;
            }
            const auto it = pluginInstruments.find(InstrumentKey(t.id));
            return it == pluginInstruments.end() ? nullptr : it->second;
        };
        return m;
    };
    // Takes load whole for the render (the disk streamer serves playback only).
    auto takes = std::make_shared<std::map<std::string, std::shared_ptr<const audio::Clip>>>();
    const fs::path folder = projectDir_;
    sources.take = [takes, folder](const std::string& file) -> std::shared_ptr<const audio::Clip> {
        if (auto it = takes->find(file); it != takes->end()) return it->second;
        audio::WavInfo info;
        std::string error;
        std::shared_ptr<const audio::Clip> clip = audio::ReadWav(folder / file, info, error);
        (*takes)[file] = clip;
        return clip;
    };
    return sources;
}

// The live graph lets go of the plugins so a render on another thread can
// call them in its own block size; PollExport/PollPrint give them back.
void DawApp::HandPluginsToRender(StemExportSources& sources, bool usesPlugins) {
    // Wait until the audio thread has switched graphs before the render touches them.
    exporting_ = true;
    PushGraph();
    if (usesPlugins) {
        const std::uint64_t from = engine_.BlocksProcessed();
        const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
        while (engine_.BlocksProcessed() < from + 3 && std::chrono::steady_clock::now() < until) {
            engine_.CollectGarbage();
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
#if RGSDAW_HAVE_PLUGINS
        // The render calls them in its own block size (their latency), faster
        // than real time, waiting for each block.
        auto remotes = std::make_shared<std::vector<std::shared_ptr<plugins::RemotePlugin>>>();
        for (auto& [key, slot] : pluginSlots_) {
            slot.remote->SetBlockFrames(app::kStemExportBlockFrames);
            remotes->push_back(slot.remote);
        }
        sources.beforeBlock = [remotes] {
            for (const auto& r : *remotes) r->WaitForHost(5000);
        };
#endif
    }
}

void DawApp::StartExport() {
    if (exportWin_.running) return;
    const model::Project project = undo_.Document(); // the export works on a copy: editing during it is fine
    if (!PlanStemExport(project).problem.empty()) return;
    if (settings_.musicFolder.empty()) {
        ChooseMusicFolder(true);
        return;
    }
    if (engine_.IsPlaying()) TogglePlay();

    bool usesPlugins = false;
    StemExportSources sources = RenderSources(project, usesPlugins);
    const double rate = device_ ? device_->SampleRate() : 48000.0;

    StemExportSettings settings;
    settings.songFolder = ExportSongFolder();
    settings.projectFolder = projectDir_;
    settings.sampleRate = rate;
    settings.preRollSeconds = usesPlugins ? 1.0 : 0.0; // let live plugins settle into silence first

    HandPluginsToRender(sources, usesPlugins);

    PrepareExportSnapshots(project, sources); // each section renders with its plugin snapshots

    exportWin_.running = true;
    exportWin_.open = true;
    exportWin_.result.reset();
    exportWin_.progress.store(0.0);
    exportWin_.cancel.store(false);
    exportWin_.done.store(false);
    exportWin_.folder = settings.songFolder.string();
    exportWin_.worker = std::thread([this, project, settings, sources] {
        StemExportResult r = app::ExportStems(project, settings, sources, [this](double f) {
            exportWin_.progress.store(f);
            WakeUi();
            return !exportWin_.cancel.load();
        });
        {
            std::lock_guard<std::mutex> lock(exportWin_.mutex);
            exportWin_.finished = std::move(r);
        }
        exportWin_.done.store(true);
        WakeUi();
    });
    DamageAll();
}

// Called every frame: picks up a finished export.
void DawApp::PollExport() {
    if (!exportWin_.running) return;
    DamageAll(); // the progress bar moves
    if (!exportWin_.done.load()) return;
    exportWin_.worker.join();
    exportWin_.running = false;
    {
        std::lock_guard<std::mutex> lock(exportWin_.mutex);
        exportWin_.result = std::move(exportWin_.finished);
        exportWin_.finished.reset();
    }
    exporting_ = false;
    PushGraph(); // the plugins come back to the session (at the device's block size)
    const StemExportResult& r = *exportWin_.result;
    if (r.ok) pluginNote_ = "Stems exported: " + Plural(r.manifest.sections.size(), "section", "sections") + " to " + exportWin_.folder;
    else if (r.cancelled) pluginNote_ = "Stem export cancelled; the song folder is as it was";
    else pluginNote_ = "Stem export failed: " + r.error;
}

void DawApp::DrawExportWindow(ui::Painter& p) {
    const float s = scale_;
    const float W = static_cast<float>(pixelWidth_), H = static_cast<float>(pixelHeight_);
    const model::Project& doc = undo_.Document();
    const StemExportPlan plan = PlanStemExport(doc);
    // A modal window: the rest of the app dims and doesn't take clicks.
    p.Fill({0, 0, W, H}, theme::WithAlpha(theme::Sk().shadow, 110));
    Interact(ui::MakeWidgetId(kWExportWindow, 0), {0, 0, W, H}, [](const ui::PointerEvent&) {});
    const float bw = std::min(W - 24 * s, std::round(680 * s)), bh = std::min(H - 24 * s, std::round(520 * s));
    const ui::Rect box{std::round((W - bw) * 0.5f), std::round((H - bh) * 0.5f), bw, bh};
    const float radius = std::round(10 * s), line = std::max(1.0f, std::round(s));
    p.Shadow(box, radius, std::round(24 * s), theme::Sk().shadow, std::round(8 * s));
    p.FillRound(box, radius, theme::Sk().card);
    p.StrokeRound(box, radius, line, theme::Sk().border);
    Interact(ui::MakeWidgetId(kWExportWindow, 1), box, [](const ui::PointerEvent&) {});

    std::uint32_t buttons = 0;
    auto button = [&](const ui::Rect& r, const std::string& label, bool enabled, bool primary, std::function<void()> act) {
        const ui::WidgetId id = ui::MakeWidgetId(kWExportButton, buttons++);
        if (enabled) {
            Interact(id, r, [act](const ui::PointerEvent& e) {
                if (e.kind == ui::PointerEventKind::Click) act();
            });
        }
        const ui::ControlState cs = enabled ? pointer_.StateOf(id) : ui::ControlState::Normal;
        ui::Color bg = cs == ui::ControlState::Pressed ? theme::Sk().facePressed : (cs == ui::ControlState::Hover ? theme::Sk().faceHover : theme::Sk().face);
        if (primary && enabled) bg = cs == ui::ControlState::Hover ? Brighten(theme::Sk().accent, 0.12f) : theme::Sk().accent;
        if (!enabled) bg = theme::Sk().well;
        p.FillRound(r, std::round(6 * s), bg);
        const std::string text = FitText(*smallBold_, label, r.w - 12 * s);
        smallBold_->Draw(list_, {std::round(r.x + (r.w - smallBold_->Measure(text)) * 0.5f), CentredY(r, *smallBold_)}, text,
                         !enabled ? theme::Sk().textFaint : (primary ? theme::Sk().textOnColor : theme::Sk().text));
    };

    const float pad = std::round(20 * s);
    float y = box.y + std::round(16 * s);
    bold_->Draw(list_, {box.x + pad, y}, "Export stems for the game", theme::Sk().text);
    y += bold_->LineHeight() + std::round(14 * s);
    const float labelW = std::round(90 * s);
    const float rowH = std::round(26 * s);
    const bool busy = exportWin_.running;

    // Song id and where it goes.
    small_->Draw(list_, {box.x + pad, y + std::round((rowH - small_->LineHeight()) * 0.5f)}, "Song id", theme::Sk().textDim);
    button({box.x + pad + labelW, y, std::round(220 * s), rowH}, doc.ExportSongId(), !busy, false, [this] {
        picker_.OpenText("Song id (kebab-case, used by links and levels)", undo_.Document().ExportSongId(), [this](const std::string& typed) {
            const std::string id = model::ToKebab(typed);
            if (auto edit = model::MakeSetSongId(undo_.Document(), id == model::ToKebab(undo_.Document().name) ? std::string() : id)) undo_.Do(std::move(edit));
            DamageAll();
        });
        SDL_StartTextInput(window_);
    });
    y += rowH + std::round(8 * s);
    small_->Draw(list_, {box.x + pad, y + std::round((rowH - small_->LineHeight()) * 0.5f)}, "Music folder", theme::Sk().textDim);
    const std::string folder = settings_.musicFolder.empty() ? std::string("Not chosen yet") : settings_.musicFolder;
    const float changeW = std::round(90 * s);
    const float folderW = box.Right() - pad - changeW - std::round(8 * s) - (box.x + pad + labelW);
    small_->Draw(list_, {box.x + pad + labelW, y + std::round((rowH - small_->LineHeight()) * 0.5f)}, FitText(*small_, folder, folderW),
                 settings_.musicFolder.empty() ? theme::Sk().warning : theme::Sk().text);
    button({box.Right() - pad - changeW, y, changeW, rowH}, "Change...", !busy, false, [this] { ChooseMusicFolder(false); });
    y += rowH + std::round(4 * s);
    if (!settings_.musicFolder.empty()) {
        const std::string to = "Writes " + (fs::path("songs") / doc.ExportSongId() / "song.json").generic_string() + " and stems/<section>/<stem>.wav (32-bit float)";
        small_->Draw(list_, {box.x + pad + labelW, y}, FitText(*small_, to, box.w - 2 * pad - labelW), theme::Sk().textFaint);
        y += small_->LineHeight();
    }
    y += std::round(12 * s);
    p.Fill({box.x + pad, y, box.w - 2 * pad, line}, theme::Sk().borderSoft);
    y += std::round(12 * s);

    // What will be exported.
    const ui::Rect listArea{box.x + pad, y, box.w - 2 * pad, box.Bottom() - y - std::round(64 * s)};
    float ly = listArea.y;
    auto text = [&](const std::string& t, ui::Color c, bool boldText = false) {
        if (ly + small_->LineHeight() > listArea.Bottom()) return;
        auto& font = boldText ? *smallBold_ : *small_;
        font.Draw(list_, {listArea.x, ly}, FitText(font, t, listArea.w), c);
        ly += font.LineHeight() + std::round(4 * s);
    };
    if (exportWin_.result && !busy) {
        const StemExportResult& r = *exportWin_.result;
        if (r.ok) {
            text("Exported " + Plural(r.manifest.sections.size(), "section", "sections") + ", " + Plural(r.files.size() - 1, "stem file", "stem files") + ".",
                 theme::Sk().good, true);
            for (const songfile::Section& sec : r.manifest.sections) {
                const auto& audio = std::get<songfile::SectionAudio>(sec.source);
                std::string stems;
                for (const songfile::Stem& st : audio.stems) stems += (stems.empty() ? "" : ", ") + st.id.value;
                char tail[32];
                std::snprintf(tail, sizeof tail, "%.2f s tail", audio.tailSeconds);
                text("  " + sec.id.value + "  -  " + Plural(audio.barCount, "bar", "bars") + ", " + tail + "  -  " + stems, theme::Sk().text);
                // What the engine will use: the section's level, and the sung
                // bars it keeps whole (bars counted from 1, as on the Playlist).
                std::string detail = "      ";
                if (audio.loudness) {
                    char loud[64];
                    std::snprintf(loud, sizeof loud, "%.1f LUFS, peak %.1f dBTP", audio.loudness->integratedLufs, audio.loudness->truePeakDbtp);
                    detail += loud;
                } else {
                    detail += "silent";
                }
                if (!audio.vocalPhrases.empty()) {
                    detail += "  -  vocal phrases: bars ";
                    for (std::size_t i = 0; i < audio.vocalPhrases.size(); ++i) {
                        const songfile::VocalPhrase& ph = audio.vocalPhrases[i];
                        detail += (i > 0 ? ", " : "") + std::to_string(ph.startBar + 1);
                        if (ph.barCount > 1) detail += "-" + std::to_string(ph.startBar + ph.barCount);
                    }
                }
                text(detail, theme::Sk().textDim);
            }
            if (!r.libraryFile.empty()) text("The music folder's index (" + r.libraryFile.filename().string() + ") lists it for the engine.", theme::Sk().textFaint);
        } else {
            text(r.cancelled ? "Cancelled. The song folder is as it was." : "Didn't export: " + r.error, r.cancelled ? theme::Sk().textDim : theme::Sk().danger, true);
        }
        for (const std::string& w : r.warnings) text("! " + w, theme::Sk().warning);
    } else if (!plan.problem.empty()) {
        text(plan.problem, theme::Sk().warning, true);
        if (plan.stems.empty()) {
            ly += std::round(6 * s);
            button({listArea.x, ly, std::round(200 * s), rowH}, "Add the stem buses", true, true, [this] { AddStemBuses(); });
            ly += rowH + std::round(8 * s);
        }
    } else {
        std::string stems;
        for (const songfile::StemBus b : plan.stems) stems += (stems.empty() ? "" : ", ") + model::StemBusName(b);
        text(Plural(doc.sections.size(), "section", "sections") + ", each rendered per stem bus (" + stems + ") with its tail:", theme::Sk().text, true);
        const std::uint32_t perBar = std::max<std::uint32_t>(1, doc.timeSignature.beatsPerBar);
        for (std::size_t i = 0; i < doc.sections.size(); ++i) {
            const model::SongSection& sec = doc.sections[i];
            const double bars = (sec.endBeat - sec.startBeat) / perBar;
            char b[32];
            std::snprintf(b, sizeof b, std::fabs(bars - std::round(bars)) < 1e-6 ? "%.0f bars" : "%.2f bars", bars);
            std::string tags;
            for (const std::string& t : sec.tags) tags += "  #" + t;
            text("  " + plan.sectionIds[i] + "  -  " + std::string(songfile::ToString(sec.kind)) + ", bar " +
                     std::to_string(static_cast<int>(sec.startBeat / perBar) + 1) + ", " + b + tags,
                 theme::Sk().text);
        }
        ly += std::round(6 * s);
        if (!plan.unrouted.empty()) {
            std::string names;
            for (const std::string& n : plan.unrouted) names += (names.empty() ? "" : ", ") + n;
            text("Not routed to a stem bus, so left out: " + names, theme::Sk().warning);
        }
        text("Master's limiter is off for the export (the engine limits whatever plays); its other inserts stay on.", theme::Sk().textFaint);
#if RGSDAW_HAVE_PLUGINS
        if (!pluginSlots_.empty()) {
            bool anySnapshots = false;
            for (const model::SongSection& sec : undo_.Document().sections) anySnapshots = anySnapshots || !sec.snapshots.empty();
            text(anySnapshots ? "Plugins render in time with everything else; sections with snapshots use their own settings."
                              : "Plugins render with their current settings, in time with everything else.",
                 theme::Sk().textFaint);
        }
#endif
    }

    // Progress, then the buttons.
    const float by = box.Bottom() - pad - rowH;
    if (busy) {
        const float f = static_cast<float>(std::clamp(exportWin_.progress.load(), 0.0, 1.0));
        const ui::Rect bar{box.x + pad, by - std::round(20 * s), box.w - 2 * pad, std::round(8 * s)};
        p.FillRound(bar, 4 * s, theme::Sk().well);
        if (f > 0.0f) p.FillRound({bar.x, bar.y, std::max(bar.h, bar.w * f), bar.h}, 4 * s, theme::Sk().accent);
        small_->Draw(list_, {box.x + pad, by + std::round((rowH - small_->LineHeight()) * 0.5f)},
                     "Rendering " + std::to_string(static_cast<int>(std::lround(f * 100.0f))) + "%", theme::Sk().textDim);
        button({box.Right() - pad - std::round(110 * s), by, std::round(110 * s), rowH}, "Cancel", true, false, [this] { exportWin_.cancel.store(true); });
    } else {
        const float bwid = std::round(110 * s);
        button({box.Right() - pad - bwid, by, bwid, rowH}, "Close", true, false, [this] {
            exportWin_.open = false;
            DamageAll();
        });
        const bool can = plan.problem.empty();
        button({box.Right() - pad - 2 * bwid - std::round(10 * s), by, bwid, rowH}, exportWin_.result && exportWin_.result->ok ? "Export again" : "Export", can, true,
               [this] { StartExport(); });
    }
}

} // namespace rgsdaw::app
