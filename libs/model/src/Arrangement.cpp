// Patterns, playlist clips, tempo, time signature and key: lookups, timing
// and the undoable edits that change them.

#include "rgsdaw/model/Edits.h"
#include "rgsdaw/model/Project.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace rgsdaw::model {

// --- Lookups and timing ------------------------------------------------------------

const PatternChannel* Pattern::Find(std::uint32_t trackId) const noexcept {
    for (const PatternChannel& c : channels) {
        if (c.trackId == trackId) return &c;
    }
    return nullptr;
}

PatternChannel& Pattern::Ensure(std::uint32_t trackId) {
    for (PatternChannel& c : channels) {
        if (c.trackId == trackId) {
            c.steps.resize(lengthSteps, false);
            return c;
        }
    }
    channels.push_back({trackId, std::vector<bool>(lengthSteps, false), {}});
    return channels.back();
}

bool Pattern::StepOn(std::uint32_t trackId, std::uint32_t step) const noexcept {
    const PatternChannel* c = Find(trackId);
    return c != nullptr && step < c->steps.size() && c->steps[step];
}

Pattern* Project::FindPattern(std::uint32_t id) noexcept {
    for (Pattern& p : patterns) {
        if (p.id == id) return &p;
    }
    return nullptr;
}

const Pattern* Project::FindPattern(std::uint32_t id) const noexcept {
    for (const Pattern& p : patterns) {
        if (p.id == id) return &p;
    }
    return nullptr;
}

Clip* Project::FindClip(std::uint32_t id) noexcept {
    for (Clip& c : clips) {
        if (c.id == id) return &c;
    }
    return nullptr;
}

const Clip* Project::FindClip(std::uint32_t id) const noexcept {
    for (const Clip& c : clips) {
        if (c.id == id) return &c;
    }
    return nullptr;
}

MusicalKey Project::KeyFor(std::uint32_t patternId) const noexcept {
    const Pattern* p = FindPattern(patternId);
    return p != nullptr && p->key ? *p->key : key;
}

double Project::ClipStartSeconds(const Clip& clip) const noexcept { return BeatsToSeconds(clip.startBeat, tempo); }
double Project::ClipEndSeconds(const Clip& clip) const noexcept {
    return BeatsToSeconds(clip.startBeat + clip.lengthBeats, tempo);
}
std::uint64_t Project::ClipStartFrame(const Clip& clip, double sampleRate) const noexcept {
    return BeatsToFrames(clip.startBeat, tempo, sampleRate);
}
double Project::PatternBeats(const Pattern& pattern) const noexcept {
    return static_cast<double>(pattern.lengthSteps) / kStepsPerBeat;
}

// --- Snapshot edit -----------------------------------------------------------------

namespace {

class SnapshotEdit final : public Edit {
public:
    SnapshotEdit(Project before, Project after, std::string name, std::string mergeKey)
        : before_(std::move(before)), after_(std::move(after)), name_(std::move(name)), mergeKey_(std::move(mergeKey)) {}
    void Apply(Project& p) override { p = after_; }
    void Revert(Project& p) override { p = before_; }
    std::string Name() const override { return name_; }
    bool MergeWith(const Edit& next) override {
        const auto* other = dynamic_cast<const SnapshotEdit*>(&next);
        if (other == nullptr || mergeKey_.empty() || other->mergeKey_ != mergeKey_) return false;
        after_ = other->after_; // keep our `before`: one step back to where the drag began
        name_ = other->name_;
        return true;
    }

private:
    Project before_;
    Project after_;
    std::string name_;
    std::string mergeKey_;
};

std::unique_ptr<Edit> Snapshot(const Project& before, Project after, std::string name, std::string mergeKey = {}) {
    if (after == before) return nullptr;
    return std::make_unique<SnapshotEdit>(before, std::move(after), std::move(name), std::move(mergeKey));
}

std::string Trim(double v) {
    char t[32];
    std::snprintf(t, sizeof(t), "%.2f", v);
    std::string s = t;
    while (!s.empty() && s.back() == '0') s.pop_back();
    if (!s.empty() && s.back() == '.') s.pop_back();
    return s;
}

} // namespace

std::unique_ptr<Edit> MakeSnapshotEdit(Project before, Project after, std::string name, std::string mergeKey) {
    return Snapshot(before, std::move(after), std::move(name), std::move(mergeKey));
}

std::unique_ptr<Edit> MakeSetTempo(const Project& project, double bpm) {
    if (!std::isfinite(bpm)) return nullptr;
    Project after = project;
    after.tempo = std::round(std::clamp(bpm, kMinTempo, kMaxTempo) * 1000.0) / 1000.0;
    return Snapshot(project, std::move(after), "Set tempo to " + Trim(after.tempo) + " BPM", "tempo");
}

std::unique_ptr<Edit> MakeSetTimeSignature(const Project& project, TimeSignature ts) {
    const bool unitOk = ts.beatUnit == 2 || ts.beatUnit == 4 || ts.beatUnit == 8 || ts.beatUnit == 16;
    if (ts.beatsPerBar < 1 || ts.beatsPerBar > 32 || !unitOk) return nullptr;
    Project after = project;
    after.timeSignature = ts;
    return Snapshot(project, std::move(after),
                    "Set time signature to " + std::to_string(ts.beatsPerBar) + "/" + std::to_string(ts.beatUnit));
}

std::unique_ptr<Edit> MakeSetProjectKey(const Project& project, MusicalKey key) {
    key.tonic = ((key.tonic % 12) + 12) % 12;
    Project after = project;
    after.key = key;
    return Snapshot(project, std::move(after), "Set key to " + KeyLabel(key));
}

std::unique_ptr<Edit> MakeSetPatternKey(const Project& project, std::uint32_t patternId, std::optional<MusicalKey> key) {
    Project after = project;
    Pattern* p = after.FindPattern(patternId);
    if (p == nullptr) return nullptr;
    if (key) key->tonic = ((key->tonic % 12) + 12) % 12;
    p->key = key;
    return Snapshot(project, std::move(after),
                    key ? "Set " + p->name + " key to " + KeyLabel(*key) : "Use the song key for " + p->name);
}

std::unique_ptr<Edit> MakeAddPattern(const Project& project) {
    Project after = project;
    Pattern p;
    p.id = after.nextPatternId++;
    p.name = "Pattern " + std::to_string(p.id);
    p.color = static_cast<std::uint8_t>((p.id - 1) % 8);
    after.patterns.push_back(p);
    return Snapshot(project, std::move(after), "Add " + p.name);
}

std::unique_ptr<Edit> MakeRemovePattern(const Project& project, std::uint32_t patternId) {
    if (project.patterns.size() <= 1) return nullptr; // a project always has a pattern
    Project after = project;
    const Pattern* p = after.FindPattern(patternId);
    if (p == nullptr) return nullptr;
    const std::string name = p->name;
    std::erase_if(after.patterns, [&](const Pattern& x) { return x.id == patternId; });
    std::erase_if(after.clips, [&](const Clip& c) { return c.kind == ClipKind::Pattern && c.patternId == patternId; });
    return Snapshot(project, std::move(after), "Remove " + name);
}

std::unique_ptr<Edit> MakeRenamePattern(const Project& project, std::uint32_t patternId, std::string name) {
    if (name.empty()) return nullptr;
    Project after = project;
    Pattern* p = after.FindPattern(patternId);
    if (p == nullptr) return nullptr;
    const std::string old = p->name;
    p->name = std::move(name);
    return Snapshot(project, std::move(after), "Rename " + old + " to " + p->name);
}

std::unique_ptr<Edit> MakeSetPatternLength(const Project& project, std::uint32_t patternId, std::uint32_t steps) {
    if (steps < 1 || steps > kMaxPatternSteps) return nullptr;
    Project after = project;
    Pattern* p = after.FindPattern(patternId);
    if (p == nullptr) return nullptr;
    p->lengthSteps = steps;
    for (PatternChannel& c : p->channels) c.steps.resize(steps, false);
    return Snapshot(project, std::move(after), "Set " + p->name + " length to " + std::to_string(steps) + " steps");
}

std::unique_ptr<Edit> MakeToggleStep(const Project& project, std::uint32_t patternId, std::uint32_t trackId,
                                     std::uint32_t step) {
    const Track* t = project.FindTrack(trackId);
    Project after = project;
    Pattern* p = after.FindPattern(patternId);
    if (t == nullptr || p == nullptr || step >= p->lengthSteps) return nullptr;
    PatternChannel& c = p->Ensure(trackId);
    c.steps[step] = !c.steps[step];
    const bool on = c.steps[step];
    if (!on && c.notes.empty() && std::none_of(c.steps.begin(), c.steps.end(), [](bool b) { return b; })) {
        std::erase_if(p->channels, [&](const PatternChannel& x) { return x.trackId == trackId; });
    }
    return Snapshot(project, std::move(after),
                    std::string(on ? "Step on: " : "Step off: ") + t->name + " " + std::to_string(step + 1));
}

std::unique_ptr<Edit> MakeSetStep(const Project& project, std::uint32_t patternId, std::uint32_t trackId,
                                  std::uint32_t step, bool on, std::string paintKey) {
    const Pattern* pat = project.FindPattern(patternId);
    if (pat == nullptr || pat->StepOn(trackId, step) == on) return nullptr;
    auto toggle = MakeToggleStep(project, patternId, trackId, step);
    if (!toggle || paintKey.empty()) return toggle;
    Project after = project;
    toggle->Apply(after);
    const Track* t = project.FindTrack(trackId);
    return Snapshot(project, std::move(after), std::string(on ? "Paint steps: " : "Erase steps: ") + (t ? t->name : ""),
                    "paint/" + paintKey);
}

std::unique_ptr<Edit> MakeSetMasterGain(const Project& project, float gainDb) {
    if (!std::isfinite(gainDb)) return nullptr;
    Project after = project;
    after.masterGainDb = std::clamp(gainDb, kMinGainDb, kMaxGainDb);
    char t[48];
    std::snprintf(t, sizeof(t), "Set master to %+.1f dB", static_cast<double>(after.masterGainDb));
    return Snapshot(project, std::move(after), t, "master-gain");
}

namespace {
bool ValidNote(const Note& n) {
    return n.key >= 0 && n.key <= 127 && std::isfinite(n.start) && n.start >= 0.0 && std::isfinite(n.length) &&
           n.length > 0.0 && n.velocity >= 0.0f && n.velocity <= 1.0f;
}
PatternChannel* ChannelOf(Project& p, std::uint32_t patternId, std::uint32_t trackId) {
    Pattern* pat = p.FindPattern(patternId);
    if (pat == nullptr) return nullptr;
    for (PatternChannel& c : pat->channels) {
        if (c.trackId == trackId) return &c;
    }
    return nullptr;
}
} // namespace

std::unique_ptr<Edit> MakeAddNote(const Project& project, std::uint32_t patternId, std::uint32_t trackId, Note note) {
    if (!ValidNote(note) || project.FindTrack(trackId) == nullptr) return nullptr;
    Project after = project;
    Pattern* p = after.FindPattern(patternId);
    if (p == nullptr) return nullptr;
    p->Ensure(trackId).notes.push_back(note);
    return Snapshot(project, std::move(after), "Add note " + std::string(PitchClassName(note.key)) +
                                                   std::to_string(note.key / 12 - 1));
}

std::unique_ptr<Edit> MakeRemoveNote(const Project& project, std::uint32_t patternId, std::uint32_t trackId,
                                     std::size_t index) {
    Project after = project;
    PatternChannel* c = ChannelOf(after, patternId, trackId);
    if (c == nullptr || index >= c->notes.size()) return nullptr;
    c->notes.erase(c->notes.begin() + static_cast<std::ptrdiff_t>(index));
    return Snapshot(project, std::move(after), "Remove note");
}

std::unique_ptr<Edit> MakeMoveNote(const Project& project, std::uint32_t patternId, std::uint32_t trackId,
                                   std::size_t index, int key, double start) {
    Project after = project;
    PatternChannel* c = ChannelOf(after, patternId, trackId);
    if (c == nullptr || index >= c->notes.size()) return nullptr;
    Note moved = c->notes[index];
    moved.key = key;
    moved.start = start;
    if (!ValidNote(moved)) return nullptr;
    c->notes[index] = moved;
    return Snapshot(project, std::move(after), "Move note",
                    "note-move/" + std::to_string(patternId) + "/" + std::to_string(trackId) + "/" + std::to_string(index));
}

std::unique_ptr<Edit> MakeSetNoteVelocity(const Project& project, std::uint32_t patternId, std::uint32_t trackId,
                                          std::size_t index, float velocity) {
    Project after = project;
    PatternChannel* c = ChannelOf(after, patternId, trackId);
    if (c == nullptr || index >= c->notes.size() || !std::isfinite(velocity)) return nullptr;
    c->notes[index].velocity = std::clamp(velocity, 0.0f, 1.0f);
    return Snapshot(project, std::move(after), "Set note velocity",
                    "note-vel/" + std::to_string(patternId) + "/" + std::to_string(trackId) + "/" + std::to_string(index));
}

std::unique_ptr<Edit> MakeFitNotesToScale(const Project& project, std::uint32_t patternId, std::uint32_t trackId,
                                          const std::vector<std::size_t>& indices) {
    const MusicalKey key = project.KeyFor(patternId);
    Project after = project;
    PatternChannel* c = ChannelOf(after, patternId, trackId);
    if (c == nullptr) return nullptr;
    for (std::size_t i : indices) {
        if (i < c->notes.size()) c->notes[i].key = SnapToScale(c->notes[i].key, key);
    }
    return Snapshot(project, std::move(after), "Fit notes to " + KeyLabel(key));
}

std::unique_ptr<Edit> MakeAddClip(const Project& project, Clip clip) {
    if (clip.lane >= kMaxPlaylistLanes || !std::isfinite(clip.startBeat) || clip.startBeat < 0.0 ||
        !std::isfinite(clip.lengthBeats) || clip.lengthBeats <= 0.0) {
        return nullptr;
    }
    std::string what;
    if (clip.kind == ClipKind::Pattern) {
        const Pattern* p = project.FindPattern(clip.patternId);
        if (p == nullptr) return nullptr;
        what = p->name;
    } else {
        const Track* t = project.FindTrack(clip.trackId);
        if (t == nullptr || !t->take) return nullptr;
        what = t->name + " take";
    }
    Project after = project;
    clip.id = after.nextClipId++;
    after.clips.push_back(clip);
    const BarsBeatsTicks at = ToBarsBeatsTicks(clip.startBeat, project.timeSignature);
    return Snapshot(project, std::move(after), "Place " + what + " at bar " + std::to_string(at.bar));
}

std::unique_ptr<Edit> MakeMoveClip(const Project& project, std::uint32_t clipId, std::uint32_t lane, double startBeat) {
    if (lane >= kMaxPlaylistLanes || !std::isfinite(startBeat)) return nullptr;
    Project after = project;
    Clip* c = after.FindClip(clipId);
    if (c == nullptr) return nullptr;
    c->lane = lane;
    c->startBeat = std::max(0.0, startBeat);
    return Snapshot(project, std::move(after), "Move clip", "clip-move/" + std::to_string(clipId));
}

std::unique_ptr<Edit> MakeResizeClip(const Project& project, std::uint32_t clipId, double lengthBeats) {
    if (!std::isfinite(lengthBeats) || lengthBeats <= 0.0) return nullptr;
    Project after = project;
    Clip* c = after.FindClip(clipId);
    if (c == nullptr) return nullptr;
    c->lengthBeats = lengthBeats;
    return Snapshot(project, std::move(after), "Resize clip", "clip-size/" + std::to_string(clipId));
}

std::unique_ptr<Edit> MakeRemoveClip(const Project& project, std::uint32_t clipId) {
    Project after = project;
    if (std::erase_if(after.clips, [&](const Clip& c) { return c.id == clipId; }) == 0) return nullptr;
    return Snapshot(project, std::move(after), "Remove clip");
}

std::unique_ptr<Edit> MakeSetTrackColor(const Project& project, std::uint32_t trackId, std::uint8_t color) {
    Project after = project;
    Track* t = after.FindTrack(trackId);
    if (t == nullptr) return nullptr;
    t->color = color;
    return Snapshot(project, std::move(after), "Set " + t->name + " colour");
}

} // namespace rgsdaw::model
