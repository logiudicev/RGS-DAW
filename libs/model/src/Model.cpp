#include "rgsdaw/model/Edits.h"
#include "rgsdaw/model/Project.h"
#include "rgsdaw/model/UndoStack.h"

#include <algorithm>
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

// --- Edits -------------------------------------------------------------------

namespace {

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

class RemoveTrack final : public Edit {
public:
    RemoveTrack(Track track, int index) : track_(std::move(track)), index_(index) {}
    void Apply(Project& p) override {
        const int i = p.IndexOf(track_.id);
        if (i >= 0) p.tracks.erase(p.tracks.begin() + i);
    }
    void Revert(Project& p) override {
        const auto at = std::clamp(index_, 0, static_cast<int>(p.tracks.size()));
        p.tracks.insert(p.tracks.begin() + at, track_);
    }
    std::string Name() const override { return "Remove " + track_.name; }

private:
    Track track_;
    int index_;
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

class SetPlugin final : public Edit {
public:
    SetPlugin(std::uint32_t id, std::string trackName, std::optional<PluginRef> from, std::optional<PluginRef> to)
        : id_(id), trackName_(std::move(trackName)), from_(std::move(from)), to_(std::move(to)) {}
    void Apply(Project& p) override {
        if (Track* t = p.FindTrack(id_)) t->plugin = to_;
    }
    void Revert(Project& p) override {
        if (Track* t = p.FindTrack(id_)) t->plugin = from_;
    }
    std::string Name() const override {
        return to_ ? "Add " + to_->name + " to " + trackName_ : "Remove plugin from " + trackName_;
    }

private:
    std::uint32_t id_;
    std::string trackName_;
    std::optional<PluginRef> from_;
    std::optional<PluginRef> to_;
};

} // namespace

std::unique_ptr<Edit> MakeAddTrack(Track track, int index) {
    return std::make_unique<AddTrack>(std::move(track), index);
}

std::unique_ptr<Edit> MakeRemoveTrack(const Project& project, std::uint32_t trackId) {
    const int index = project.IndexOf(trackId);
    if (index < 0) return nullptr;
    return std::make_unique<RemoveTrack>(project.tracks[static_cast<std::size_t>(index)], index);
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

std::unique_ptr<Edit> MakeSetPlugin(const Project& project, std::uint32_t trackId, std::optional<PluginRef> plugin) {
    const Track* t = project.FindTrack(trackId);
    if (t == nullptr || t->plugin == plugin) return nullptr;
    return std::make_unique<SetPlugin>(trackId, t->name, t->plugin, std::move(plugin));
}

// --- UndoStack ---------------------------------------------------------------

UndoStack::UndoStack(Project initial, std::size_t maxSteps)
    : project_(std::move(initial)), maxSteps_(std::max<std::size_t>(maxSteps, 1)) {}

void UndoStack::Do(std::unique_ptr<Edit> edit, bool allowMerge) {
    if (!edit) {
        return;
    }
    edit->Apply(project_);
    ++version_;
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
    ++version_;
    mergeOpen_ = false;
    return true;
}

bool UndoStack::Redo() {
    if (undone_.empty()) return false;
    undone_.back()->Apply(project_);
    done_.push_back(std::move(undone_.back()));
    undone_.pop_back();
    ++version_;
    mergeOpen_ = false;
    return true;
}

} // namespace rgsdaw::model
