// Guitar helpers: print a channel through its effects (reamp), and add a
// double for recording another pass. See Edits.h.

#include "rgsdaw/model/Edits.h"
#include "rgsdaw/model/ProjectFile.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace rgsdaw::model {

std::unique_ptr<Edit> MakePrintTrack(const Project& project, const PrintedTrack& print) {
    const int index = project.IndexOf(print.sourceId);
    if (index < 0 || print.file.empty() || !IsValidProjectRelativePath(print.file)) return nullptr;
    const Clip& c = print.clip;
    if (c.lane >= kMaxPlaylistLanes || !std::isfinite(c.startBeat) || c.startBeat < 0.0 || !std::isfinite(c.lengthBeats) ||
        c.lengthBeats <= 0.0) {
        return nullptr;
    }
    Project after = project;
    Track& source = after.tracks[static_cast<std::size_t>(index)];
    Track printed;
    printed.id = after.nextTrackId++;
    printed.name = source.name + " print";
    printed.source = source.source == TrackSource::Input ? TrackSource::Input : TrackSource::TestTone;
    printed.stereo = source.stereo;
    printed.inputChannel = source.inputChannel;
    printed.gainDb = source.gainDb;
    printed.pan = source.pan;
    printed.color = source.color;
    printed.outputBus = source.outputBus;
    printed.sends = source.sends;
    printed.take = print.file;
    source.muted = true; // the DI and its amp stay, silent, to print again
    source.armed = false;

    Clip clip = c;
    clip.id = after.nextClipId++;
    clip.kind = ClipKind::Audio;
    clip.trackId = printed.id;
    clip.take = print.file;
    clip.offsetBeats = 0.0;
    clip.muted = false;
    after.clips.push_back(clip);
    const std::string name = source.name;
    after.tracks.insert(after.tracks.begin() + index + 1, std::move(printed));
    return MakeSnapshotEdit(project, std::move(after), "Print " + name + " through its effects");
}

std::unique_ptr<Edit> MakeAddDouble(const Project& project, std::uint32_t sourceId, float spread,
                                    std::vector<std::pair<std::uint32_t, std::uint32_t>>* newInsertIds) {
    const int index = project.IndexOf(sourceId);
    if (index < 0 || !std::isfinite(spread)) return nullptr;
    spread = std::clamp(spread, 0.0f, 1.0f);
    Project after = project;
    Track& source = after.tracks[static_cast<std::size_t>(index)];
    Track twin;
    twin.id = after.nextTrackId++;
    twin.name = source.name + " double";
    twin.source = source.source;
    twin.toneHz = source.toneHz;
    twin.stereo = source.stereo;
    twin.inputChannel = source.inputChannel;
    twin.gainDb = source.gainDb;
    twin.color = source.color;
    twin.outputBus = source.outputBus;
    twin.sends = source.sends;
    twin.armed = source.source == TrackSource::Input; // ready for the next pass
    twin.monitoring = source.monitoring;
    for (const InsertSlot& slot : source.inserts) {
        InsertSlot copy = slot;
        copy.id = after.nextInsertId++;
        if (newInsertIds != nullptr) newInsertIds->emplace_back(slot.id, copy.id);
        twin.inserts.push_back(std::move(copy));
    }
    // Spread the pair: an off-centre source keeps its pan and the double mirrors it.
    if (std::fabs(source.pan) > 0.01f) {
        twin.pan = -source.pan;
    } else {
        source.pan = -spread;
        twin.pan = spread;
    }
    source.armed = false; // the double records the next pass, not both
    const std::string name = source.name;
    after.tracks.insert(after.tracks.begin() + index + 1, std::move(twin));
    return MakeSnapshotEdit(project, std::move(after), "Add a double of " + name);
}

std::unique_ptr<Edit> MakeFreezeTrack(const Project& project, std::uint32_t trackId, FrozenAudio audio) {
    const Track* t = project.FindTrack(trackId);
    if (t == nullptr || t->frozen || audio.file.empty() || !IsValidProjectRelativePath(audio.file) || !std::isfinite(audio.startBeat) ||
        audio.startBeat < 0.0 || !std::isfinite(audio.lengthBeats) || audio.lengthBeats <= 0.0) {
        return nullptr;
    }
    Project after = project;
    Track& track = *after.FindTrack(trackId);
    track.frozen = std::move(audio);
    track.armed = false;
    track.monitoring = false;
    return MakeSnapshotEdit(project, std::move(after), "Freeze " + t->name);
}

std::unique_ptr<Edit> MakeUnfreezeTrack(const Project& project, std::uint32_t trackId) {
    const Track* t = project.FindTrack(trackId);
    if (t == nullptr || !t->frozen) return nullptr;
    Project after = project;
    after.FindTrack(trackId)->frozen.reset();
    return MakeSnapshotEdit(project, std::move(after), "Unfreeze " + t->name);
}

} // namespace rgsdaw::model
