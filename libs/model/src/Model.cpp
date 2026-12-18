#include "rgsdaw/model/Edits.h"
#include "rgsdaw/model/Project.h"
#include "rgsdaw/model/UndoStack.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>

namespace rgsdaw::model {

// --- Project -----------------------------------------------------------------

Track* Project::FindTrack(std::uint32_t id) noexcept {
    for (Track& t : tracks) {
        if (t.id == id) return &t;
    }
    return nullptr;
}

const Track* Project::FindTrack(std::uint32_t id) const noexcept {
    for (const Track& t : tracks) {
        if (t.id == id) return &t;
    }
    return nullptr;
}

int Project::IndexOf(std::uint32_t id) const noexcept {
    for (std::size_t i = 0; i < tracks.size(); ++i) {
        if (tracks[i].id == id) return static_cast<int>(i);
    }
    return -1;
}

std::string Track::SourceLabel() const {
    if (instrument) return instrument->name;
    if (sampler) {
        // The file's name without folders or extension: "kick" for samples/kick.wav.
        std::string file = sampler->sample;
        if (const auto slash = file.find_last_of("/\\"); slash != std::string::npos) file = file.substr(slash + 1);
        if (const auto dot = file.rfind('.'); dot != std::string::npos && dot > 0) file = file.substr(0, dot);
        return file.empty() ? std::string("Sampler") : file;
    }
    if (source == TrackSource::TestTone) {
        char text[48];
        std::snprintf(text, sizeof(text), "Test tone %.0f Hz", static_cast<double>(toneHz));
        return text;
    }
    return stereo ? "Stereo in 1+2" : "Mono in " + std::to_string(inputChannel + 1);
}

// --- Edits -------------------------------------------------------------------

namespace {

// One edit type for any single Track field: holds the old and new value.
template <typename T>
class SetField final : public Edit {
public:
    using Member = T Track::*;
    SetField(std::uint32_t id, Member member, T from, T to, std::string name, bool mergeable)
        : id_(id), member_(member), from_(std::move(from)), to_(std::move(to)), name_(std::move(name)),
          mergeable_(mergeable) {}
    void Apply(Project& p) override {
        if (Track* t = p.FindTrack(id_)) t->*member_ = to_;
    }
    void Revert(Project& p) override {
        if (Track* t = p.FindTrack(id_)) t->*member_ = from_;
    }
    std::string Name() const override { return name_; }
    bool MergeWith(const Edit& next) override {
        const auto* other = dynamic_cast<const SetField*>(&next);
        if (!mergeable_ || other == nullptr || other->id_ != id_ || other->member_ != member_) return false;
        to_ = other->to_;
        name_ = other->name_;
        return true;
    }

private:
    std::uint32_t id_;
    Member member_;
    T from_;
    T to_;
    std::string name_;
    bool mergeable_;
};

// Source changes touch three fields at once, so they get their own edit.
class SetSource final : public Edit {
public:
    SetSource(std::uint32_t id, Track before, Track after) : id_(id), before_(std::move(before)), after_(std::move(after)) {}
    void Apply(Project& p) override { Copy(after_, p); }
    void Revert(Project& p) override { Copy(before_, p); }
    std::string Name() const override { return "Set " + after_.name + " input to " + after_.SourceLabel(); }

private:
    void Copy(const Track& from, Project& p) const {
        if (Track* t = p.FindTrack(id_)) {
            t->source = from.source;
            t->stereo = from.stereo;
            t->inputChannel = from.inputChannel;
            t->armed = from.armed;
            t->monitoring = from.monitoring;
        }
    }
    std::uint32_t id_;
    Track before_;
    Track after_;
};

std::string PanLabel(float pan) {
    const int percent = static_cast<int>(std::lround(std::fabs(pan) * 100.0f));
    if (percent == 0) return "C";
    return (pan < 0.0f ? "L" : "R") + std::to_string(percent);
}

class AddTrack final : public Edit {
public:
    AddTrack(Track track, int index) : track_(std::move(track)), index_(index) {}
    void Apply(Project& p) override {
        const auto at = std::clamp(index_, 0, static_cast<int>(p.tracks.size()));
        p.tracks.insert(p.tracks.begin() + at, track_);
        previousNextId_ = p.nextTrackId;
        p.nextTrackId = std::max(p.nextTrackId, track_.id + 1);
    }
    void Revert(Project& p) override {
        const int i = p.IndexOf(track_.id);
        if (i >= 0) p.tracks.erase(p.tracks.begin() + i);
        p.nextTrackId = previousNextId_; // undo must restore the document exactly
    }
    std::string Name() const override { return "Add " + track_.name; }

private:
    Track track_;
    int index_;
    std::uint32_t previousNextId_ = 0;
};


class SetGain final : public Edit {
public:
    SetGain(std::uint32_t id, std::string trackName, float from, float to)
        : id_(id), trackName_(std::move(trackName)), from_(from), to_(to) {}
    void Apply(Project& p) override {
        if (Track* t = p.FindTrack(id_)) t->gainDb = to_;
    }
    void Revert(Project& p) override {
        if (Track* t = p.FindTrack(id_)) t->gainDb = from_;
    }
    std::string Name() const override {
        char text[96];
        std::snprintf(text, sizeof(text), "Set %s gain to %+.1f dB", trackName_.c_str(), static_cast<double>(to_));
        return text;
    }
    bool MergeWith(const Edit& next) override {
        const auto* other = dynamic_cast<const SetGain*>(&next);
        if (other == nullptr || other->id_ != id_) return false;
        to_ = other->to_;
        return true;
    }

private:
    std::uint32_t id_;
    std::string trackName_;
    float from_;
    float to_;
};

class SetMute final : public Edit {
public:
    SetMute(std::uint32_t id, std::string trackName, bool from, bool to)
        : id_(id), trackName_(std::move(trackName)), from_(from), to_(to) {}
    void Apply(Project& p) override {
        if (Track* t = p.FindTrack(id_)) t->muted = to_;
    }
    void Revert(Project& p) override {
        if (Track* t = p.FindTrack(id_)) t->muted = from_;
    }
    std::string Name() const override { return (to_ ? "Mute " : "Unmute ") + trackName_; }

private:
    std::uint32_t id_;
    std::string trackName_;
    bool from_;
    bool to_;
};

class RenameTrack final : public Edit {
public:
    RenameTrack(std::uint32_t id, std::string from, std::string to)
        : id_(id), from_(std::move(from)), to_(std::move(to)) {}
    void Apply(Project& p) override {
        if (Track* t = p.FindTrack(id_)) t->name = to_;
    }
    void Revert(Project& p) override {
        if (Track* t = p.FindTrack(id_)) t->name = from_;
    }
    std::string Name() const override { return "Rename " + from_ + " to " + to_; }

private:
    std::uint32_t id_;
    std::string from_;
    std::string to_;
};


} // namespace

std::unique_ptr<Edit> MakeAddTrack(Track track, int index) {
    return std::make_unique<AddTrack>(std::move(track), index);
}

std::unique_ptr<Edit> MakeRemoveTrack(const Project& project, std::uint32_t trackId) {
    const int index = project.IndexOf(trackId);
    if (index < 0) return nullptr;
    // The channel's steps, notes and audio clips go with it (and come back on undo).
    Project after = project;
    after.tracks.erase(after.tracks.begin() + index);
    for (Pattern& p : after.patterns) {
        std::erase_if(p.channels, [&](const PatternChannel& c) { return c.trackId == trackId; });
    }
    std::erase_if(after.clips, [&](const Clip& c) { return c.kind == ClipKind::Audio && c.trackId == trackId; });
    return MakeSnapshotEdit(project, std::move(after), "Remove " + project.tracks[static_cast<std::size_t>(index)].name);
}

std::unique_ptr<Edit> MakeSetGain(const Project& project, std::uint32_t trackId, float newGainDb) {
    const Track* t = project.FindTrack(trackId);
    const float clamped = std::clamp(newGainDb, kMinGainDb, kMaxGainDb);
    if (t == nullptr || t->gainDb == clamped) return nullptr;
    return std::make_unique<SetGain>(trackId, t->name, t->gainDb, clamped);
}

std::unique_ptr<Edit> MakeSetMute(const Project& project, std::uint32_t trackId, bool muted) {
    const Track* t = project.FindTrack(trackId);
    if (t == nullptr || t->muted == muted) return nullptr;
    return std::make_unique<SetMute>(trackId, t->name, t->muted, muted);
}

std::unique_ptr<Edit> MakeRenameTrack(const Project& project, std::uint32_t trackId, std::string name) {
    const Track* t = project.FindTrack(trackId);
    if (t == nullptr || t->name == name || name.empty()) return nullptr;
    return std::make_unique<RenameTrack>(trackId, t->name, std::move(name));
}


std::unique_ptr<Edit> MakeSetInstrument(const Project& project, std::uint32_t trackId, std::optional<PluginRef> instrument) {
    const Track* t = project.FindTrack(trackId);
    if (t == nullptr) return nullptr;
    if (!instrument && t->sampler) return MakeSetSampler(project, trackId, std::nullopt); // removing: whichever it has
    if (t->instrument == instrument) return nullptr;
    Project after = project;
    Track* a = after.FindTrack(trackId);
    a->instrument = instrument;
    a->outputRoutes.clear(); // they were the old instrument's outputs
    if (instrument) {
        // The instrument makes the channel's sound: it no longer records or
        // monitors an input, and replaces a sampler.
        a->armed = false;
        a->monitoring = false;
        a->sampler.reset();
    }
    const std::string name = instrument ? "Play " + t->name + " with " + instrument->name
                                        : "Remove " + t->instrument->name + " from " + t->name;
    return MakeSnapshotEdit(project, std::move(after), name);
}

std::unique_ptr<Edit> MakeSetSampler(const Project& project, std::uint32_t trackId, std::optional<SamplerSettings> sampler) {
    const Track* t = project.FindTrack(trackId);
    if (t == nullptr || t->sampler == sampler) return nullptr;
    if (sampler && sampler->sample.empty()) return nullptr;
    Project after = project;
    Track* a = after.FindTrack(trackId);
    a->sampler = sampler;
    if (sampler) {
        a->armed = false;
        a->monitoring = false;
        a->instrument.reset();
        a->outputRoutes.clear();
    }
    Track shown = *a;
    const std::string name = sampler ? "Play " + t->name + " with " + shown.SourceLabel() : "Remove " + t->SourceLabel() + " from " + t->name;
    return MakeSnapshotEdit(project, std::move(after), name);
}

std::unique_ptr<Edit> MakeSetSamplerParam(const Project& project, std::uint32_t trackId, const std::string& paramId, float value,
                                          const std::string& label, std::string mergeKey) {
    const Track* t = project.FindTrack(trackId);
    if (t == nullptr || !t->sampler) return nullptr;
    Project after = project;
    after.FindTrack(trackId)->sampler->SetParam(paramId, value);
    if (after == project) return nullptr;
    return MakeSnapshotEdit(project, std::move(after), "Set " + t->name + " " + label, std::move(mergeKey));
}

std::unique_ptr<Edit> MakeSetPan(const Project& project, std::uint32_t trackId, float pan) {
    const Track* t = project.FindTrack(trackId);
    // Snap to 1% steps and to exact centre, so "C" really is centre.
    float clamped = std::clamp(pan, -1.0f, 1.0f);
    clamped = std::round(clamped * 100.0f) / 100.0f;
    if (std::fabs(clamped) < 0.005f) clamped = 0.0f;
    if (t == nullptr || t->pan == clamped) return nullptr;
    return std::make_unique<SetField<float>>(trackId, &Track::pan, t->pan, clamped,
                                             "Pan " + t->name + " " + PanLabel(clamped), true);
}

std::unique_ptr<Edit> MakeSetSource(const Project& project, std::uint32_t trackId, TrackSource source, bool stereo,
                                    std::uint32_t inputChannel) {
    const Track* t = project.FindTrack(trackId);
    if (t == nullptr) return nullptr;
    Track after = *t;
    after.source = source;
    after.stereo = source == TrackSource::Input && stereo;
    after.inputChannel = after.stereo ? 0 : std::min<std::uint32_t>(inputChannel, 1);
    if (source != TrackSource::Input) {
        after.armed = false;      // nothing to record from a tone
        after.monitoring = false;
    }
    if (after.source == t->source && after.stereo == t->stereo && after.inputChannel == t->inputChannel &&
        after.armed == t->armed && after.monitoring == t->monitoring) {
        return nullptr;
    }
    return std::make_unique<SetSource>(trackId, *t, std::move(after));
}

std::unique_ptr<Edit> MakeSetArmed(const Project& project, std::uint32_t trackId, bool armed) {
    const Track* t = project.FindTrack(trackId);
    if (t == nullptr || t->armed == armed || (armed && t->source != TrackSource::Input)) return nullptr;
    return std::make_unique<SetField<bool>>(trackId, &Track::armed, t->armed, armed,
                                            (armed ? "Arm " : "Disarm ") + t->name, false);
}

std::unique_ptr<Edit> MakeSetMonitoring(const Project& project, std::uint32_t trackId, bool monitoring) {
    const Track* t = project.FindTrack(trackId);
    if (t == nullptr || t->monitoring == monitoring || (monitoring && t->source != TrackSource::Input)) return nullptr;
    return std::make_unique<SetField<bool>>(trackId, &Track::monitoring, t->monitoring, monitoring,
                                            (monitoring ? "Monitor " : "Stop monitoring ") + t->name, false);
}

std::unique_ptr<Edit> MakeSetTake(const Project& project, std::uint32_t trackId, std::optional<std::string> take) {
    const Track* t = project.FindTrack(trackId);
    if (t == nullptr || t->take == take) return nullptr;
    return std::make_unique<SetField<std::optional<std::string>>>(trackId, &Track::take, t->take, take,
                                                                  take ? "Record " + t->name : "Clear take on " + t->name,
                                                                  false);
}

// --- UndoStack ---------------------------------------------------------------

std::uint64_t UndoStack::NextVersion() noexcept {
    static std::atomic<std::uint64_t> counter{1};
    return counter.fetch_add(1, std::memory_order_relaxed);
}

UndoStack::UndoStack(Project initial, std::size_t maxSteps)
    : project_(std::move(initial)), maxSteps_(std::max<std::size_t>(maxSteps, 1)) {}

void UndoStack::Do(std::unique_ptr<Edit> edit, bool allowMerge) {
    if (!edit) {
        return;
    }
    edit->Apply(project_);
    version_ = NextVersion();
    undone_.clear();
    if (allowMerge && mergeOpen_ && !done_.empty() && done_.back()->MergeWith(*edit)) {
        return;
    }
    done_.push_back(std::move(edit));
    if (done_.size() > maxSteps_) {
        done_.erase(done_.begin());
    }
    mergeOpen_ = allowMerge;
}

bool UndoStack::Undo() {
    if (done_.empty()) return false;
    done_.back()->Revert(project_);
    undone_.push_back(std::move(done_.back()));
    done_.pop_back();
    version_ = NextVersion();
    mergeOpen_ = false;
    return true;
}

bool UndoStack::Redo() {
    if (undone_.empty()) return false;
    undone_.back()->Apply(project_);
    done_.push_back(std::move(undone_.back()));
    undone_.pop_back();
    version_ = NextVersion();
    mergeOpen_ = false;
    return true;
}

} // namespace rgsdaw::model
