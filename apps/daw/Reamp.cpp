// Guitar helpers in the app: print a channel through its effects (reamp) on
// a worker thread, then add the printed channel as one undoable step; and add
// a double to record another pass, with its plugins' settings copied over.

#include "DawApp.h"

#include "rgsdaw/audio/WavFile.h"
#include "rgsdaw/model/Edits.h"
#include "rgsdaw/model/ProjectFile.h"

#include <cctype>
#include <ctime>
#include <filesystem>
#include <string>

namespace rgsdaw::app {

namespace fs = std::filesystem;

void DawApp::StartPrint(std::uint32_t trackId, bool freeze) {
    if (printJob_.running || exportWin_.running) {
        pluginNote_ = "Wait for the render that's running to finish";
        DamageAll();
        return;
    }
    const model::Project project = undo_.Document(); // the print works on a copy
    const model::Track* t = project.FindTrack(trackId);
    if (t == nullptr) return;
    if (engine_.IsRecording()) return;
    if (engine_.IsPlaying()) TogglePlay();

    bool usesPlugins = false;
    StemExportSources sources = RenderSources(project, usesPlugins);
    if (freeze && t->frozen) return;
    PrintSettings settings;
    settings.sampleRate = device_ ? device_->SampleRate() : 48000.0;
    settings.wholeChannel = freeze;
    settings.bakePan = freeze;
    settings.preRollSeconds = usesPlugins ? 1.0 : 0.0; // live plugins settle into silence first
    HandPluginsToRender(sources, usesPlugins);
    PrepareExportSnapshots(project, sources); // plugins switch to each section's snapshot as the render crosses it

    printJob_.running = true;
    printJob_.trackId = trackId;
    printJob_.documentVersion = undo_.Version();
    printJob_.freeze = freeze;
    printJob_.progress.store(0.0);
    printJob_.done.store(false);
    pluginNote_ = (freeze ? "Freezing " : "Printing ") + t->name + "...";
    printJob_.worker = std::thread([this, project, trackId, settings, sources] {
        PrintResult r = PrintTrack(project, trackId, settings, sources, [this](double f) {
            printJob_.progress.store(f);
            WakeUi();
            return true;
        });
        {
            std::lock_guard<std::mutex> lock(printJob_.mutex);
            printJob_.finished = std::move(r);
        }
        printJob_.done.store(true);
        WakeUi();
    });
    DamageAll();
}

// Called every frame: picks up a finished print, writes it into the
// project's takes folder and adds the printed channel.
void DawApp::PollPrint() {
    if (!printJob_.running) return;
    const model::Track* t = undo_.Document().FindTrack(printJob_.trackId);
    const std::string name = t != nullptr ? t->name : std::string("the channel");
    const bool freeze = printJob_.freeze;
    if (!printJob_.done.load()) {
        pluginNote_ = (freeze ? "Freezing " : "Printing ") + name + "... " +
                      std::to_string(static_cast<int>(printJob_.progress.load() * 100.0)) + "%";
        DamageAll();
        return;
    }
    printJob_.worker.join();
    printJob_.running = false;
    std::optional<PrintResult> result;
    {
        std::lock_guard<std::mutex> lock(printJob_.mutex);
        result = std::move(printJob_.finished);
        printJob_.finished.reset();
    }
    exporting_ = false;
    PushGraph(); // the plugins come back to the session
    DamageAll();
    if (!result || !result->ok) {
        pluginNote_ = (freeze ? "Freeze failed: " : "Print failed: ") + (result ? result->error : std::string("no result"));
        return;
    }
    if (t == nullptr) {
        pluginNote_ = "The channel was removed while it rendered; nothing changed";
        return;
    }

    // takes/<channel>-print-<time>.wav, 32-bit float stereo.
    char stamp[32];
    const std::time_t now = std::time(nullptr);
    std::strftime(stamp, sizeof(stamp), "%Y%m%d-%H%M%S", std::localtime(&now));
    std::string slug = name;
    for (char& c : slug) {
        if (!std::isalnum(static_cast<unsigned char>(c))) c = '-';
    }
    const std::string relative = std::string(model::kTakesFolderName) + "/" + slug + (freeze ? "-freeze-" : "-print-") + stamp + ".wav";
    std::error_code ec;
    fs::create_directories(TakesFolder(), ec);
    audio::WavWriter writer;
    std::string error;
    const double rate = device_ ? device_->SampleRate() : 48000.0;
    if (!writer.Open(projectDir_ / relative, static_cast<std::uint32_t>(rate), 2, error) ||
        !writer.Append(result->left.data(), result->right.data(), result->left.size()) || !writer.Close()) {
        pluginNote_ = std::string(freeze ? "Freeze" : "Print") + " failed: can't write " + relative + (error.empty() ? "" : ": " + error);
        return;
    }
    if (freeze) {
        // The channel changed while it froze: the audio is of the old version, so don't use it.
        if (undo_.Version() != printJob_.documentVersion) {
            pluginNote_ = name + " changed while it froze; freeze it again";
            return;
        }
        if (auto edit = model::MakeFreezeTrack(undo_.Document(), printJob_.trackId,
                                                {relative, result->startBeat, result->lengthBeats})) {
            undo_.Do(std::move(edit));
            pluginNote_ = "Froze " + name + ": its plugins are off; unfreeze to edit it";
        } else {
            pluginNote_ = "Freeze failed: couldn't freeze " + name;
        }
        return;
    }

    // The clip: under the source's first clip, on the first lane that's free there.
    const model::Project& doc = undo_.Document();
    std::uint32_t lane = 0;
    for (const model::Clip& c : doc.clips) {
        if (c.kind == model::ClipKind::Audio && c.trackId == printJob_.trackId) {
            lane = c.lane + 1;
            break;
        }
    }
    const double from = result->startBeat, to = result->startBeat + result->lengthBeats;
    const auto busy = [&](std::uint32_t l) {
        for (const model::Clip& c : doc.clips) {
            if (c.lane == l && c.startBeat < to && c.startBeat + c.lengthBeats > from) return true;
        }
        return false;
    };
    while (lane + 1 < model::kMaxPlaylistLanes && busy(lane)) ++lane;
    model::Clip clip;
    clip.lane = lane;
    clip.startBeat = result->startBeat;
    clip.lengthBeats = result->lengthBeats;
    if (auto edit = model::MakePrintTrack(doc, {printJob_.trackId, relative, clip})) {
        undo_.Do(std::move(edit));
        pluginNote_ = "Printed " + name + " through its effects (the DI is muted; unmute it to change the sound and print again)";
    } else {
        pluginNote_ = "Print failed: couldn't add the printed channel";
    }
}

void DawApp::AddDouble(std::uint32_t trackId) {
    std::vector<std::pair<std::uint32_t, std::uint32_t>> ids;
    auto edit = model::MakeAddDouble(undo_.Document(), trackId, 0.8f, &ids);
    if (!edit) return;
#if RGSDAW_HAVE_PLUGINS
    // The double's plugins start with the source's settings (the same amp).
    for (const auto& [from, to] : ids) {
        auto it = pluginSlots_.find(InsertKey(from));
        if (it == pluginSlots_.end()) continue;
        if (auto state = CaptureState(it->second)) pluginStateCache_[InsertKey(to)] = *state;
    }
#endif
    undo_.Do(std::move(edit));
    if (const model::Track* src = undo_.Document().FindTrack(trackId)) {
        pluginNote_ = "Added " + src->name + " double: armed for the next pass, panned opposite";
    }
    DamageAll();
}

void DawApp::UnfreezeTrack(std::uint32_t trackId) {
    if (auto edit = model::MakeUnfreezeTrack(undo_.Document(), trackId)) {
        undo_.Do(std::move(edit)); // its plugins start again with the settings they had
        if (const model::Track* t = undo_.Document().FindTrack(trackId)) pluginNote_ = "Unfroze " + t->name;
        DamageAll();
    }
}

} // namespace rgsdaw::app
