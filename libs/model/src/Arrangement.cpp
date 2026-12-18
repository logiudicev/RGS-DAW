// Patterns, playlist clips, tempo, time signature and key: lookups, timing
// and the undoable edits that change them.

#include "rgsdaw/model/Edits.h"
#include "rgsdaw/model/Project.h"
#include "rgsdaw/model/ProjectFile.h"

#include <algorithm>
#include <functional>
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

PlaylistLane Project::Lane(std::uint32_t index) const {
    return index < lanes.size() ? lanes[index] : PlaylistLane{};
}

std::string Project::LaneName(std::uint32_t index) const {
    const PlaylistLane l = Lane(index);
    return l.name.empty() ? "Track " + std::to_string(index + 1) : l.name;
}

double Project::SongEndBeat() const noexcept {
    if (markers.endBeat) return *markers.endBeat;
    double end = 0.0;
    for (const Clip& c : clips) end = std::max(end, c.startBeat + c.lengthBeats);
    return end;
}

const std::string* Project::TakeOf(const Clip& clip) const noexcept {
    if (clip.kind != ClipKind::Audio) return nullptr;
    if (clip.take) return &*clip.take;
    const Track* t = FindTrack(clip.trackId);
    return t != nullptr && t->take ? &*t->take : nullptr;
}

std::vector<std::string> Project::TakesOf(std::uint32_t trackId) const {
    std::vector<std::string> others;
    const Track* t = FindTrack(trackId);
    if (t != nullptr && t->frozen) return {t->frozen->file}; // a frozen channel plays only its frozen audio
    for (const Clip& c : clips) {
        if (c.kind != ClipKind::Audio || c.trackId != trackId) continue;
        const std::string* take = TakeOf(c);
        if (take == nullptr || (t != nullptr && t->take == *take)) continue;
        if (std::find(others.begin(), others.end(), *take) == others.end()) others.push_back(*take);
    }
    std::sort(others.begin(), others.end());
    std::vector<std::string> out;
    if (t != nullptr && t->take) out.push_back(*t->take);
    out.insert(out.end(), others.begin(), others.end());
    return out;
}

bool Project::ClipAudible(const Clip& clip) const noexcept {
    if (clip.muted) return false;
    const PlaylistLane lane = Lane(clip.lane);
    if (lane.muted) return false;
    const bool anySolo = std::any_of(lanes.begin(), lanes.end(), [](const PlaylistLane& l) { return l.solo; });
    return !anySolo || lane.solo;
}

MixerBus* Project::FindBus(std::uint32_t id) noexcept {
    for (MixerBus& b : buses) if (b.id == id) return &b;
    return nullptr;
}

const MixerBus* Project::FindBus(std::uint32_t id) const noexcept {
    for (const MixerBus& b : buses) if (b.id == id) return &b;
    return nullptr;
}

std::string Project::BusName(std::uint32_t id) const {
    if (id == kMasterBus) return "Master";
    const MixerBus* b = FindBus(id);
    return b ? b->name : "Master";
}

bool Project::BusReaches(std::uint32_t from, std::uint32_t to) const noexcept {
    // Follow outputs; a well-formed project has no loops, but stop anyway.
    std::uint32_t at = from;
    for (std::size_t hops = 0; hops <= buses.size() + 1; ++hops) {
        if (at == to) return true;
        if (at == kMasterBus) return false;
        const MixerBus* b = FindBus(at);
        if (b == nullptr) return false;
        at = b->outputBus;
    }
    return false;
}

std::vector<std::uint32_t> Project::BusOrder() const {
    // Depth of each bus = hops to Master; deeper buses mix first.
    std::vector<std::pair<std::size_t, std::uint32_t>> depth;
    for (std::size_t i = 0; i < buses.size(); ++i) {
        std::size_t d = 0;
        std::uint32_t at = buses[i].outputBus;
        while (at != kMasterBus && d <= buses.size()) {
            const MixerBus* b = FindBus(at);
            if (b == nullptr) break;
            at = b->outputBus;
            ++d;
        }
        depth.push_back({d, buses[i].id});
    }
    std::stable_sort(depth.begin(), depth.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    std::vector<std::uint32_t> order;
    for (const auto& [d, id] : depth) order.push_back(id);
    return order;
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

std::unique_ptr<Edit> MakeSetSwing(const Project& project, float swing) {
    if (!std::isfinite(swing)) return nullptr;
    Project after = project;
    after.swing = std::round(std::clamp(swing, 0.0f, 1.0f) * 100.0f) / 100.0f;
    if (after.swing == project.swing) return nullptr;
    return Snapshot(project, std::move(after), "Set swing to " + std::to_string(static_cast<int>(std::lround(after.swing * 100.0f))) + "%",
                    "swing");
}

std::unique_ptr<Edit> MakeSetSwingMix(const Project& project, std::uint32_t trackId, float mix) {
    const Track* t = project.FindTrack(trackId);
    if (t == nullptr || !std::isfinite(mix)) return nullptr;
    Project after = project;
    Track* at = after.FindTrack(trackId);
    at->swingMix = std::clamp(mix, 0.0f, 1.0f);
    if (at->swingMix == t->swingMix) return nullptr;
    return Snapshot(project, std::move(after),
                    "Set " + t->name + " swing mix to " + std::to_string(static_cast<int>(std::lround(at->swingMix * 100.0f))) + "%");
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

std::unique_ptr<Edit> MakeQuantizeNotes(const Project& project, std::uint32_t patternId, std::uint32_t trackId,
                                        const std::vector<std::size_t>& indices, double gridSteps, bool ends, double strength) {
    if (!std::isfinite(gridSteps) || gridSteps <= 0.0 || !std::isfinite(strength)) return nullptr;
    strength = std::clamp(strength, 0.0, 1.0);
    Project after = project;
    PatternChannel* c = ChannelOf(after, patternId, trackId);
    if (c == nullptr) return nullptr;
    auto toward = [&](double v) { return v + strength * (std::round(v / gridSteps) * gridSteps - v); };
    bool changed = false;
    for (std::size_t i : indices) {
        if (i >= c->notes.size()) continue;
        Note& n = c->notes[i];
        const double end = n.start + n.length;
        const double start = std::max(0.0, toward(n.start));
        double length = n.length;
        if (ends) {
            // A note that would collapse keeps at least a grid step (at full
            // strength), or what it had if that's shorter (partial strength).
            const double minLength = strength >= 1.0 ? gridSteps : std::min(n.length, gridSteps);
            length = std::max(toward(end) - start, minLength);
        }
        if (start != n.start || length != n.length) changed = true;
        n.start = start;
        n.length = length;
    }
    if (!changed) return nullptr;
    return Snapshot(project, std::move(after), ends ? "Quantize notes (starts and ends)" : "Quantize notes");
}

std::unique_ptr<Edit> MakeAddClip(const Project& project, Clip clip) {
    if (clip.lane >= kMaxPlaylistLanes || !std::isfinite(clip.startBeat) || clip.startBeat < 0.0 ||
        !std::isfinite(clip.lengthBeats) || clip.lengthBeats <= 0.0) {
        return nullptr;
    }
    std::string what;
    if (clip.kind == ClipKind::Automation) {
        if (!clip.automation || !ValidAutomationPoints(clip.automation->points) || !AutomationTargetExists(project, *clip.automation)) {
            return nullptr;
        }
        what = "automation";
    } else if (clip.kind == ClipKind::Pattern) {
        const Pattern* p = project.FindPattern(clip.patternId);
        if (p == nullptr) return nullptr;
        what = p->name;
    } else {
        const Track* t = project.FindTrack(clip.trackId);
        if (t == nullptr || project.TakeOf(clip) == nullptr) return nullptr;
        what = t->name + " take";
    }
    Project after = project;
    clip.id = after.nextClipId++;
    after.clips.push_back(clip);
    const BarsBeatsTicks at = ToBarsBeatsTicks(clip.startBeat, project.timeSignature);
    return Snapshot(project, std::move(after), "Place " + what + " at bar " + std::to_string(at.bar));
}

std::unique_ptr<Edit> MakeRecordTakes(const Project& project, const std::vector<RecordedTake>& takes) {
    Project after = project;
    std::size_t recorded = 0;
    std::string name;
    for (const RecordedTake& rt : takes) {
        Track* t = after.FindTrack(rt.trackId);
        if (t == nullptr || rt.file.empty() || !IsValidProjectRelativePath(rt.file)) continue;
        // Clips that followed the channel's newest take keep that take.
        if (t->take) {
            for (Clip& c : after.clips) {
                if (c.kind == ClipKind::Audio && c.trackId == rt.trackId && !c.take) c.take = t->take;
            }
        }
        t->take = rt.file;
        for (Clip c : rt.clips) {
            if (c.lane >= kMaxPlaylistLanes || !std::isfinite(c.startBeat) || c.startBeat < 0.0 || !std::isfinite(c.lengthBeats) ||
                c.lengthBeats <= 0.0) {
                continue;
            }
            c.kind = ClipKind::Audio;
            c.trackId = rt.trackId;
            c.take = rt.file;
            c.id = after.nextClipId++;
            after.clips.push_back(c);
        }
        name = t->name;
        ++recorded;
    }
    if (recorded == 0) return nullptr;
    return Snapshot(project, std::move(after), recorded == 1 ? "Record " + name : "Record " + std::to_string(recorded) + " channels");
}

std::unique_ptr<Edit> MakeCompRange(const Project& project, std::uint32_t clipId, double fromBeat, double toBeat) {
    const Clip* chosen = project.FindClip(clipId);
    if (chosen == nullptr || chosen->kind != ClipKind::Audio || !std::isfinite(fromBeat) || !std::isfinite(toBeat)) return nullptr;
    const double a = std::max(fromBeat, chosen->startBeat);
    const double b = std::min(toBeat, chosen->startBeat + chosen->lengthBeats);
    constexpr double kTiny = 1e-6;
    if (b - a <= kTiny) return nullptr; // the range must cover part of the chosen clip
    const std::uint32_t channel = chosen->trackId;
    Project after = project;
    std::vector<Clip> kept;
    kept.reserve(after.clips.size() + 4);
    for (const Clip& c : after.clips) {
        const double end = c.startBeat + c.lengthBeats;
        if (c.kind != ClipKind::Audio || c.trackId != channel || end <= a + kTiny || c.startBeat >= b - kTiny) {
            kept.push_back(c);
            continue;
        }
        // Cut at the range's edges: the piece before, the piece inside, the piece after.
        const auto piece = [&](double from, double to) {
            Clip p = c;
            p.startBeat = from;
            p.lengthBeats = to - from;
            p.offsetBeats = c.offsetBeats + (from - c.startBeat);
            return p;
        };
        bool usedId = false;
        const auto add = [&](Clip p) {
            if (usedId) p.id = after.nextClipId++;
            usedId = true;
            kept.push_back(p);
        };
        if (c.startBeat < a - kTiny) add(piece(c.startBeat, a));
        Clip inside = piece(std::max(c.startBeat, a), std::min(end, b));
        inside.muted = c.id != clipId;
        add(inside);
        if (end > b + kTiny) add(piece(b, end));
    }
    after.clips = std::move(kept);
    if (after == project) return nullptr;
    const Track* t = project.FindTrack(channel);
    return Snapshot(project, std::move(after), "Comp " + (t != nullptr ? t->name : std::string("take")));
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

// --- Arrangement: several clips, lanes, markers -----------------------------------

namespace {

std::string ClipCount(std::size_t n) { return n == 1 ? "clip" : std::to_string(n) + " clips"; }

bool Contains(const std::vector<std::uint32_t>& ids, std::uint32_t id) {
    return std::find(ids.begin(), ids.end(), id) != ids.end();
}

} // namespace

std::unique_ptr<Edit> MakeMoveClips(const Project& project, const std::vector<std::uint32_t>& ids, int laneDelta,
                                    double beatDelta, std::string mergeKey) {
    if (ids.empty() || !std::isfinite(beatDelta)) return nullptr;
    // The whole group moves together: clamp so none goes before beat 0 or lane 0.
    double minStart = 1e300;
    long long minLane = kMaxPlaylistLanes, maxLane = 0;
    std::size_t found = 0;
    for (const Clip& c : project.clips) {
        if (!Contains(ids, c.id)) continue;
        ++found;
        minStart = std::min(minStart, c.startBeat);
        minLane = std::min<long long>(minLane, c.lane);
        maxLane = std::max<long long>(maxLane, c.lane);
    }
    if (found == 0) return nullptr;
    beatDelta = std::max(beatDelta, -minStart);
    laneDelta = static_cast<int>(std::clamp<long long>(laneDelta, -minLane, static_cast<long long>(kMaxPlaylistLanes) - 1 - maxLane));
    Project after = project;
    for (Clip& c : after.clips) {
        if (!Contains(ids, c.id)) continue;
        c.startBeat = std::max(0.0, c.startBeat + beatDelta);
        c.lane = static_cast<std::uint32_t>(static_cast<long long>(c.lane) + laneDelta);
    }
    return Snapshot(project, std::move(after), "Move " + ClipCount(found), std::move(mergeKey));
}

std::unique_ptr<Edit> MakeRemoveClips(const Project& project, const std::vector<std::uint32_t>& ids) {
    Project after = project;
    const auto n = std::erase_if(after.clips, [&](const Clip& c) { return Contains(ids, c.id); });
    if (n == 0) return nullptr;
    return Snapshot(project, std::move(after), "Delete " + ClipCount(n));
}

std::unique_ptr<Edit> MakePasteClips(const Project& project, const std::vector<Clip>& clips, double atBeat) {
    if (clips.empty() || !std::isfinite(atBeat) || atBeat < 0.0) return nullptr;
    double first = 1e300;
    for (const Clip& c : clips) first = std::min(first, c.startBeat);
    Project after = project;
    std::size_t added = 0;
    for (Clip c : clips) {
        if (c.kind == ClipKind::Pattern && project.FindPattern(c.patternId) == nullptr) continue; // pattern was deleted
        if (c.kind == ClipKind::Audio && (project.FindTrack(c.trackId) == nullptr || project.TakeOf(c) == nullptr)) continue;
        if (c.kind == ClipKind::Automation && (!c.automation || !AutomationTargetExists(project, *c.automation))) continue;
        if (c.lane >= kMaxPlaylistLanes) continue;
        c.id = after.nextClipId++;
        c.startBeat = atBeat + (c.startBeat - first);
        after.clips.push_back(c);
        ++added;
    }
    if (added == 0) return nullptr;
    return Snapshot(project, std::move(after), "Paste " + ClipCount(added));
}

std::unique_ptr<Edit> MakeDuplicateClips(const Project& project, const std::vector<std::uint32_t>& ids, double gridBeats) {
    std::vector<Clip> picked;
    double start = 1e300, end = 0.0;
    for (const Clip& c : project.clips) {
        if (!Contains(ids, c.id)) continue;
        picked.push_back(c);
        start = std::min(start, c.startBeat);
        end = std::max(end, c.startBeat + c.lengthBeats);
    }
    if (picked.empty()) return nullptr;
    double span = end - start;
    if (gridBeats > 0.0 && std::isfinite(gridBeats)) span = std::ceil(span / gridBeats - 1e-9) * gridBeats;
    auto edit = MakePasteClips(project, picked, start + span); // right after the selection, same lanes
    if (!edit) return nullptr;
    Project after = project;
    edit->Apply(after);
    return Snapshot(project, std::move(after), "Duplicate " + ClipCount(picked.size()));
}

std::unique_ptr<Edit> MakeSliceClip(const Project& project, std::uint32_t clipId, double atBeat) {
    const Clip* c = project.FindClip(clipId);
    if (c == nullptr || !std::isfinite(atBeat)) return nullptr;
    const double cut = atBeat - c->startBeat;
    if (cut <= 1e-9 || cut >= c->lengthBeats - 1e-9) return nullptr; // must fall inside the clip
    Project after = project;
    Clip* first = after.FindClip(clipId);
    Clip second = *first;
    first->lengthBeats = cut;
    second.id = after.nextClipId++;
    second.startBeat = atBeat;
    second.lengthBeats = c->lengthBeats - cut;
    second.offsetBeats = c->offsetBeats + cut;
    after.clips.push_back(second);
    return Snapshot(project, std::move(after), "Slice clip");
}

std::unique_ptr<Edit> MakeSetClipsMuted(const Project& project, const std::vector<std::uint32_t>& ids, bool muted) {
    Project after = project;
    std::size_t n = 0;
    for (Clip& c : after.clips) {
        if (Contains(ids, c.id)) {
            c.muted = muted;
            ++n;
        }
    }
    if (n == 0) return nullptr;
    return Snapshot(project, std::move(after), (muted ? "Mute " : "Unmute ") + ClipCount(n));
}

std::unique_ptr<Edit> MakeSetLane(const Project& project, std::uint32_t index, PlaylistLane lane, std::string mergeKey) {
    if (index >= kMaxPlaylistLanes) return nullptr;
    if (lane.height != 0.0f) lane.height = std::clamp(lane.height, kMinLaneHeight, kMaxLaneHeight);
    if (!std::isfinite(lane.height)) return nullptr;
    if (lane.name.size() > 100) lane.name.resize(100);
    Project after = project;
    if (after.lanes.size() <= index) after.lanes.resize(index + 1);
    after.lanes[index] = lane;
    while (!after.lanes.empty() && after.lanes.back() == PlaylistLane{}) after.lanes.pop_back(); // keep it short
    const PlaylistLane old = project.Lane(index);
    std::string what = "Change " + project.LaneName(index);
    if (old.muted != lane.muted) what = (lane.muted ? "Mute " : "Unmute ") + project.LaneName(index);
    else if (old.solo != lane.solo) what = (lane.solo ? "Solo " : "Unsolo ") + project.LaneName(index);
    else if (old.name != lane.name) what = "Rename " + project.LaneName(index);
    else if (old.height != lane.height) what = "Resize " + project.LaneName(index);
    else if (old.color != lane.color) what = "Colour " + project.LaneName(index);
    return Snapshot(project, std::move(after), what, std::move(mergeKey));
}

std::unique_ptr<Edit> MakeSetMarkers(const Project& project, SongMarkers markers, std::string mergeKey) {
    auto ok = [](double b) { return std::isfinite(b) && b >= 0.0; };
    if (!ok(markers.startBeat) || !ok(markers.loopStartBeat) || !ok(markers.loopEndBeat)) return nullptr;
    if (markers.endBeat && (!ok(*markers.endBeat) || *markers.endBeat <= markers.startBeat)) return nullptr;
    if (markers.loopEndBeat <= markers.loopStartBeat) return nullptr;
    Project after = project;
    after.markers = markers;
    const SongMarkers& o = project.markers;
    std::string what = "Move song markers";
    if (o.loop != markers.loop) what = markers.loop ? "Loop on" : "Loop off";
    else if (o.loopStartBeat != markers.loopStartBeat || o.loopEndBeat != markers.loopEndBeat) what = "Set loop region";
    return Snapshot(project, std::move(after), what, std::move(mergeKey));
}

// --- Mixer buses and sends -----------------------------------------------------------

std::unique_ptr<Edit> MakeAddBus(const Project& project, std::string name) {
    if (project.buses.size() >= kMaxBuses) return nullptr;
    Project after = project;
    MixerBus b;
    b.id = after.nextBusId++;
    b.name = name.empty() ? "Bus " + std::to_string(b.id) : std::move(name);
    b.color = static_cast<std::uint8_t>((b.id + 3) % 8);
    after.buses.push_back(b);
    return Snapshot(project, std::move(after), "Add " + b.name);
}

std::unique_ptr<Edit> MakeRemoveBus(const Project& project, std::uint32_t busId) {
    const MixerBus* gone = project.FindBus(busId);
    if (gone == nullptr) return nullptr;
    Project after = project;
    const std::uint32_t downstream = gone->outputBus;
    // What fed the bus now feeds where the bus went; sends to it are dropped.
    for (Track& t : after.tracks) {
        if (t.outputBus == busId) t.outputBus = downstream;
        std::erase_if(t.sends, [&](const Send& s) { return s.busId == busId; });
        // An instrument output routed to it plays through the channel's main output again.
        std::erase_if(t.outputRoutes, [&](const OutputRoute& r) { return r.bus == busId; });
    }
    for (MixerBus& b : after.buses) if (b.outputBus == busId) b.outputBus = downstream;
    std::erase_if(after.buses, [&](const MixerBus& b) { return b.id == busId; });
    return Snapshot(project, std::move(after), "Remove " + gone->name);
}

namespace {
std::unique_ptr<Edit> EditBus(const Project& project, std::uint32_t busId, const std::function<bool(MixerBus&)>& change,
                              const std::string& what, std::string mergeKey = {}) {
    Project after = project;
    MixerBus* b = after.FindBus(busId);
    if (b == nullptr || !change(*b)) return nullptr;
    return Snapshot(project, std::move(after), what + " " + b->name, std::move(mergeKey));
}
} // namespace

std::unique_ptr<Edit> MakeRenameBus(const Project& project, std::uint32_t busId, std::string name) {
    if (name.empty()) return nullptr;
    if (name.size() > 100) name.resize(100);
    return EditBus(project, busId, [&](MixerBus& b) { b.name = name; return true; }, "Rename");
}

std::unique_ptr<Edit> MakeSetBusColor(const Project& project, std::uint32_t busId, std::uint8_t color) {
    return EditBus(project, busId, [&](MixerBus& b) { b.color = color; return true; }, "Colour");
}

std::unique_ptr<Edit> MakeSetBusGain(const Project& project, std::uint32_t busId, float gainDb) {
    if (!std::isfinite(gainDb)) return nullptr;
    gainDb = std::clamp(gainDb, kMinGainDb, kMaxGainDb);
    return EditBus(project, busId, [&](MixerBus& b) { b.gainDb = gainDb; return true; }, "Set volume of",
                   "bus-gain/" + std::to_string(busId));
}

std::unique_ptr<Edit> MakeSetBusPan(const Project& project, std::uint32_t busId, float pan) {
    if (!std::isfinite(pan)) return nullptr;
    pan = std::clamp(pan, -1.0f, 1.0f);
    return EditBus(project, busId, [&](MixerBus& b) { b.pan = pan; return true; }, "Pan", "bus-pan/" + std::to_string(busId));
}

std::unique_ptr<Edit> MakeSetBusMute(const Project& project, std::uint32_t busId, bool muted) {
    return EditBus(project, busId, [&](MixerBus& b) { b.muted = muted; return true; }, muted ? "Mute" : "Unmute");
}

std::unique_ptr<Edit> MakeSetBusOutput(const Project& project, std::uint32_t busId, std::uint32_t target) {
    if (target != kMasterBus && project.FindBus(target) == nullptr) return nullptr;
    if (target != kMasterBus && project.BusReaches(target, busId)) return nullptr; // would loop
    Project after = project;
    MixerBus* b = after.FindBus(busId);
    if (b == nullptr) return nullptr;
    b->outputBus = target;
    return Snapshot(project, std::move(after), "Route " + b->name + " to " + project.BusName(target));
}

std::unique_ptr<Edit> MakeSetTrackOutput(const Project& project, std::uint32_t trackId, std::uint32_t target) {
    if (target != kMasterBus && project.FindBus(target) == nullptr) return nullptr;
    Project after = project;
    Track* t = after.FindTrack(trackId);
    if (t == nullptr) return nullptr;
    t->outputBus = target;
    return Snapshot(project, std::move(after), "Route " + t->name + " to " + project.BusName(target));
}

std::unique_ptr<Edit> MakeSetOutputRoute(const Project& project, std::uint32_t trackId, std::uint32_t output,
                                         const std::string& name, std::optional<std::uint32_t> target) {
    if (output >= kMaxInstrumentOutputs) return nullptr;
    if (target && *target != kMasterBus && project.FindBus(*target) == nullptr) return nullptr;
    Project after = project;
    Track* t = after.FindTrack(trackId);
    if (t == nullptr || !t->instrument) return nullptr;
    auto it = std::find_if(t->outputRoutes.begin(), t->outputRoutes.end(), [&](const OutputRoute& r) { return r.output == output; });
    const std::string label = name.empty() ? "output " + std::to_string(output + 2) : name;
    if (!target) {
        if (it == t->outputRoutes.end()) return nullptr;
        t->outputRoutes.erase(it);
        return Snapshot(project, std::move(after), "Play " + t->name + " " + label + " through its main output");
    }
    if (it != t->outputRoutes.end()) {
        if (it->bus == *target) return nullptr;
        it->bus = *target;
        if (!name.empty()) it->name = name;
    } else {
        t->outputRoutes.push_back({output, name, *target});
        std::sort(t->outputRoutes.begin(), t->outputRoutes.end(), [](const OutputRoute& a, const OutputRoute& b) { return a.output < b.output; });
    }
    return Snapshot(project, std::move(after), "Route " + t->name + " " + label + " to " + project.BusName(*target));
}

std::unique_ptr<Edit> MakeRouteOutputsToInserts(const Project& project, std::uint32_t trackId,
                                                const std::vector<std::string>& outputNames) {
    const Track* t = project.FindTrack(trackId);
    if (t == nullptr || !t->instrument) return nullptr;
    Project after = project;
    Track* a = after.FindTrack(trackId);
    std::size_t made = 0;
    for (std::uint32_t o = 0; o < outputNames.size() && o < kMaxInstrumentOutputs; ++o) {
        const bool routed = std::any_of(a->outputRoutes.begin(), a->outputRoutes.end(), [&](const OutputRoute& r) { return r.output == o; });
        if (routed) continue;
        if (after.buses.size() >= kMaxBuses) break;
        MixerBus b;
        b.id = after.nextBusId++;
        b.name = outputNames[o].empty() ? t->name + " " + std::to_string(o + 2) : outputNames[o];
        if (b.name.size() > 100) b.name.resize(100);
        b.color = t->color;
        b.outputBus = t->outputBus; // where the channel goes (a stem bus keeps catching the kit)
        after.buses.push_back(b);
        a->outputRoutes.push_back({o, outputNames[o], b.id});
        ++made;
    }
    if (made == 0) return nullptr;
    std::sort(a->outputRoutes.begin(), a->outputRoutes.end(), [](const OutputRoute& x, const OutputRoute& y) { return x.output < y.output; });
    return Snapshot(project, std::move(after), "Route " + std::to_string(made) + " " + t->name + " outputs to inserts");
}

std::unique_ptr<Edit> MakeAddSend(const Project& project, std::uint32_t trackId, std::uint32_t busId, float levelDb) {
    if (project.FindBus(busId) == nullptr || !std::isfinite(levelDb)) return nullptr;
    Project after = project;
    Track* t = after.FindTrack(trackId);
    if (t == nullptr || t->sends.size() >= kMaxSendsPerTrack) return nullptr;
    if (std::any_of(t->sends.begin(), t->sends.end(), [&](const Send& s) { return s.busId == busId; })) return nullptr;
    t->sends.push_back({busId, std::clamp(levelDb, kMinGainDb, kMaxGainDb), false});
    return Snapshot(project, std::move(after), "Send " + t->name + " to " + project.BusName(busId));
}

std::unique_ptr<Edit> MakeRemoveSend(const Project& project, std::uint32_t trackId, std::uint32_t busId) {
    Project after = project;
    Track* t = after.FindTrack(trackId);
    if (t == nullptr || std::erase_if(t->sends, [&](const Send& s) { return s.busId == busId; }) == 0) return nullptr;
    return Snapshot(project, std::move(after), "Remove send from " + t->name + " to " + project.BusName(busId));
}

std::unique_ptr<Edit> MakeSetSendLevel(const Project& project, std::uint32_t trackId, std::uint32_t busId, float levelDb) {
    if (!std::isfinite(levelDb)) return nullptr;
    Project after = project;
    Track* t = after.FindTrack(trackId);
    if (t == nullptr) return nullptr;
    for (Send& s : t->sends) {
        if (s.busId != busId) continue;
        s.levelDb = std::clamp(levelDb, kMinGainDb, kMaxGainDb);
        return Snapshot(project, std::move(after), "Set " + t->name + " send to " + project.BusName(busId),
                        "send/" + std::to_string(trackId) + "/" + std::to_string(busId));
    }
    return nullptr;
}

std::unique_ptr<Edit> MakeSetSendPreFader(const Project& project, std::uint32_t trackId, std::uint32_t busId, bool pre) {
    Project after = project;
    Track* t = after.FindTrack(trackId);
    if (t == nullptr) return nullptr;
    for (Send& s : t->sends) {
        if (s.busId != busId) continue;
        s.preFader = pre;
        return Snapshot(project, std::move(after), std::string(pre ? "Pre-fader" : "Post-fader") + " send from " + t->name);
    }
    return nullptr;
}

// --- Notes, several at once (the Piano Roll's selection) ------------------------------

std::unique_ptr<Edit> MakeSetNotes(const Project& project, std::uint32_t patternId, std::uint32_t trackId,
                                   const std::vector<std::size_t>& indices, const std::vector<Note>& notes, std::string name,
                                   std::string mergeKey) {
    if (indices.size() != notes.size() || indices.empty()) return nullptr;
    Project after = project;
    PatternChannel* c = ChannelOf(after, patternId, trackId);
    if (c == nullptr) return nullptr;
    for (std::size_t k = 0; k < indices.size(); ++k) {
        if (indices[k] >= c->notes.size() || !ValidNote(notes[k])) return nullptr; // all or nothing
        c->notes[indices[k]] = notes[k];
    }
    return Snapshot(project, std::move(after), std::move(name), std::move(mergeKey));
}

std::unique_ptr<Edit> MakeRemoveNotes(const Project& project, std::uint32_t patternId, std::uint32_t trackId,
                                      std::vector<std::size_t> indices) {
    Project after = project;
    PatternChannel* c = ChannelOf(after, patternId, trackId);
    if (c == nullptr) return nullptr;
    std::sort(indices.begin(), indices.end());
    indices.erase(std::unique(indices.begin(), indices.end()), indices.end());
    std::size_t removed = 0;
    for (auto it = indices.rbegin(); it != indices.rend(); ++it) { // back to front: indices stay valid
        if (*it >= c->notes.size()) continue;
        c->notes.erase(c->notes.begin() + static_cast<std::ptrdiff_t>(*it));
        ++removed;
    }
    if (removed == 0) return nullptr;
    return Snapshot(project, std::move(after), removed == 1 ? "Delete note" : "Delete " + std::to_string(removed) + " notes");
}

std::unique_ptr<Edit> MakeAddNotes(const Project& project, std::uint32_t patternId, std::uint32_t trackId,
                                   const std::vector<Note>& notes, std::string name, std::string mergeKey) {
    if (notes.empty() || project.FindTrack(trackId) == nullptr) return nullptr;
    for (const Note& n : notes) {
        if (!ValidNote(n)) return nullptr;
    }
    Project after = project;
    Pattern* p = after.FindPattern(patternId);
    if (p == nullptr) return nullptr;
    PatternChannel& c = p->Ensure(trackId);
    c.notes.insert(c.notes.end(), notes.begin(), notes.end());
    return Snapshot(project, std::move(after), std::move(name), std::move(mergeKey));
}

std::unique_ptr<Edit> MakeDuplicateNotes(const Project& project, std::uint32_t patternId, std::uint32_t trackId,
                                         const std::vector<std::size_t>& indices, double gridSteps) {
    const Pattern* p = project.FindPattern(patternId);
    const PatternChannel* c = p ? p->Find(trackId) : nullptr;
    if (c == nullptr) return nullptr;
    std::vector<Note> picked;
    double start = 1e300, end = 0.0;
    for (std::size_t i : indices) {
        if (i >= c->notes.size()) continue;
        picked.push_back(c->notes[i]);
        start = std::min(start, c->notes[i].start);
        end = std::max(end, c->notes[i].start + c->notes[i].length);
    }
    if (picked.empty()) return nullptr;
    double span = end - start;
    if (gridSteps > 0.0) span = std::ceil(span / gridSteps - 1e-9) * gridSteps;
    for (Note& n : picked) n.start += span;
    return MakeAddNotes(project, patternId, trackId, picked,
                        picked.size() == 1 ? "Duplicate note" : "Duplicate " + std::to_string(picked.size()) + " notes");
}

} // namespace rgsdaw::model
