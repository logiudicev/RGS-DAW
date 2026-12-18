#pragma once
// Undoable changes to the project. Every change to a Project goes through an
// Edit pushed onto the UndoStack; nothing else mutates the document.

#include "rgsdaw/model/Project.h"

#include <chrono>
#include <memory>
#include <optional>
#include <string>

namespace rgsdaw::model {

class Edit {
public:
    virtual ~Edit() = default;
    virtual void Apply(Project& project) = 0;
    virtual void Revert(Project& project) = 0;
    virtual std::string Name() const = 0;

    // Lets a quick run of the same edit (e.g. nudging gain five times) become
    // one undo step. Return true and absorb `next` to merge.
    virtual bool MergeWith(const Edit& next) { (void)next; return false; }
};

std::unique_ptr<Edit> MakeAddTrack(Track track, int index);
std::unique_ptr<Edit> MakeRemoveTrack(const Project& project, std::uint32_t trackId);
std::unique_ptr<Edit> MakeSetGain(const Project& project, std::uint32_t trackId, float newGainDb);
std::unique_ptr<Edit> MakeSetMute(const Project& project, std::uint32_t trackId, bool muted);
std::unique_ptr<Edit> MakeRenameTrack(const Project& project, std::uint32_t trackId, std::string name);
// --- Mixer insert chains (channels, buses, Master) -----------------------------
// `label` names the effect or plugin in the undo text ("Add EQ to Kick").
// Add: the slot's id is assigned (and returned in newId); index -1 = last.
// Refused (nullptr) when the chain is full (kMaxInserts) or the slot isn't
// exactly one of an effect and a plugin.
std::unique_ptr<Edit> MakeAddInsert(const Project& project, InsertOwner owner, InsertSlot slot, const std::string& label,
                                    int index = -1, std::uint32_t* newId = nullptr);
std::unique_ptr<Edit> MakeRemoveInsert(const Project& project, InsertOwner owner, std::uint32_t slotId,
                                       const std::string& label);
std::unique_ptr<Edit> MakeMoveInsert(const Project& project, InsertOwner owner, std::uint32_t slotId, std::size_t newIndex,
                                     const std::string& label);
std::unique_ptr<Edit> MakeSetInsertBypass(const Project& project, InsertOwner owner, std::uint32_t slotId, bool bypass,
                                          const std::string& label);
// A built-in effect's parameter; label like "EQ Mid gain". Knob drags pass one mergeKey per gesture.
std::unique_ptr<Edit> MakeSetInsertParam(const Project& project, InsertOwner owner, std::uint32_t slotId,
                                         const std::string& paramId, float value, const std::string& label,
                                         std::string mergeKey = {});
// The channel's instrument (none: the built-in voice or the input again). Setting one disarms the channel
// and replaces a sampler; none removes whichever the channel has.
std::unique_ptr<Edit> MakeSetInstrument(const Project& project, std::uint32_t trackId, std::optional<PluginRef> instrument);
// The channel's sampler (it replaces a plugin instrument), and one of its parameters
// (label like "Attack"; knob drags pass one mergeKey per gesture).
std::unique_ptr<Edit> MakeSetSampler(const Project& project, std::uint32_t trackId, std::optional<SamplerSettings> sampler);
std::unique_ptr<Edit> MakeSetSamplerParam(const Project& project, std::uint32_t trackId, const std::string& paramId, float value,
                                          const std::string& label, std::string mergeKey = {});
// Pan is clamped to -1..+1; quick runs of pan nudges merge into one undo step.
std::unique_ptr<Edit> MakeSetPan(const Project& project, std::uint32_t trackId, float pan);
// Source: test tone, mono input (channel 0 or 1), or stereo input (1+2).
std::unique_ptr<Edit> MakeSetSource(const Project& project, std::uint32_t trackId, TrackSource source, bool stereo,
                                    std::uint32_t inputChannel);
std::unique_ptr<Edit> MakeSetArmed(const Project& project, std::uint32_t trackId, bool armed);
std::unique_ptr<Edit> MakeSetMonitoring(const Project& project, std::uint32_t trackId, bool monitoring);
// Song settings, patterns and the playlist. These edits store the project
// before and after the change; a run of the same mergeable edit (a drag) is
// one undo step. Each returns null when nothing would change.
std::unique_ptr<Edit> MakeSnapshotEdit(Project before, Project after, std::string name, std::string mergeKey = {});

// Song sections (Sections.h). A section needs a name, a range with end after
// start, and kebab-case tags; its id comes from nextSectionId.
std::unique_ptr<Edit> MakeAddSection(const Project& project, SongSection section, std::uint32_t* newId = nullptr);
// Replaces the section with the same id (name, kind, tags or range); a drag passes one mergeKey.
std::unique_ptr<Edit> MakeSetSection(const Project& project, const SongSection& section, std::string mergeKey = {});
std::unique_ptr<Edit> MakeRemoveSection(const Project& project, std::uint32_t sectionId);
// Whether section `sectionId` has its own settings for a plugin slot (the
// settings bytes are the app's to keep, beside the project). Adding needs
// the slot to hold a plugin.
std::unique_ptr<Edit> MakeSetSectionSnapshot(const Project& project, std::uint32_t sectionId, SectionSnapshot snapshot, bool on);
// A bus becomes a stem bus (taking the stem from any other bus), or an ordinary one.
std::unique_ptr<Edit> MakeSetBusStem(const Project& project, std::uint32_t busId, std::optional<songfile::StemBus> stem);
// Adds the fixed stem buses (Drums, Guitars, Bass, Leads, Vocals) the song lacks.
std::unique_ptr<Edit> MakeAddStemBuses(const Project& project);
// The manifest's song id: kebab-case, or empty for "from the name".
std::unique_ptr<Edit> MakeSetSongId(const Project& project, std::string songId);
std::unique_ptr<Edit> MakeSetTempo(const Project& project, double bpm);
std::unique_ptr<Edit> MakeSetTimeSignature(const Project& project, TimeSignature ts);
std::unique_ptr<Edit> MakeSetProjectKey(const Project& project, MusicalKey key);
std::unique_ptr<Edit> MakeSetPatternKey(const Project& project, std::uint32_t patternId, std::optional<MusicalKey> key);
std::unique_ptr<Edit> MakeAddPattern(const Project& project);
std::unique_ptr<Edit> MakeRemovePattern(const Project& project, std::uint32_t patternId);
std::unique_ptr<Edit> MakeRenamePattern(const Project& project, std::uint32_t patternId, std::string name);
std::unique_ptr<Edit> MakeSetPatternLength(const Project& project, std::uint32_t patternId, std::uint32_t steps);
std::unique_ptr<Edit> MakeToggleStep(const Project& project, std::uint32_t patternId, std::uint32_t trackId,
                                     std::uint32_t step);
// Sets one step on or off. Edits with the same non-empty paintKey merge, so a
// drag that paints across steps is one undo step.
std::unique_ptr<Edit> MakeSetStep(const Project& project, std::uint32_t patternId, std::uint32_t trackId,
                                  std::uint32_t step, bool on, std::string paintKey = {});
std::unique_ptr<Edit> MakeSetMasterGain(const Project& project, float gainDb);
// Swing (0..1): the Channel Rack's knob (merges while dragging), and a
// channel's swing mix.
std::unique_ptr<Edit> MakeSetSwing(const Project& project, float swing);
std::unique_ptr<Edit> MakeSetSwingMix(const Project& project, std::uint32_t trackId, float mix);
std::unique_ptr<Edit> MakeAddNote(const Project& project, std::uint32_t patternId, std::uint32_t trackId, Note note);
std::unique_ptr<Edit> MakeRemoveNote(const Project& project, std::uint32_t patternId, std::uint32_t trackId,
                                     std::size_t index);
std::unique_ptr<Edit> MakeMoveNote(const Project& project, std::uint32_t patternId, std::uint32_t trackId,
                                   std::size_t index, int key, double start);
std::unique_ptr<Edit> MakeSetNoteVelocity(const Project& project, std::uint32_t patternId, std::uint32_t trackId,
                                          std::size_t index, float velocity);
// Several notes of one channel at once (indices into its notes). SetNotes
// replaces each indexed note (move, resize, velocity: the caller works out the
// new notes); all must be valid or nothing changes. AddNotes appends (their
// indices follow the existing notes). Duplicate copies the notes right after
// themselves, shifted by their span rounded up to gridSteps.
std::unique_ptr<Edit> MakeSetNotes(const Project& project, std::uint32_t patternId, std::uint32_t trackId,
                                   const std::vector<std::size_t>& indices, const std::vector<Note>& notes, std::string name,
                                   std::string mergeKey = {});
std::unique_ptr<Edit> MakeRemoveNotes(const Project& project, std::uint32_t patternId, std::uint32_t trackId,
                                      std::vector<std::size_t> indices);
std::unique_ptr<Edit> MakeAddNotes(const Project& project, std::uint32_t patternId, std::uint32_t trackId,
                                   const std::vector<Note>& notes, std::string name, std::string mergeKey = {});
std::unique_ptr<Edit> MakeDuplicateNotes(const Project& project, std::uint32_t patternId, std::uint32_t trackId,
                                         const std::vector<std::size_t>& indices, double gridSteps = 0.0);
// Moves the given notes (indices into one channel) onto the pattern's scale.
std::unique_ptr<Edit> MakeFitNotesToScale(const Project& project, std::uint32_t patternId, std::uint32_t trackId,
                                          const std::vector<std::size_t>& indices);
// Quantize: moves the given notes' starts toward the nearest grid line
// (gridSteps), by `strength` (1: onto it); with `ends`, their ends too (a
// note never shrinks below one grid step). Lengths are kept otherwise.
std::unique_ptr<Edit> MakeQuantizeNotes(const Project& project, std::uint32_t patternId, std::uint32_t trackId,
                                        const std::vector<std::size_t>& indices, double gridSteps, bool ends,
                                        double strength = 1.0);
// Automation clips. The value of the curve `beat` beats into the clip
// (straight between points, the end values held beyond them).
float AutomationValueAt(const Automation& automation, double beat);
// Whether what it moves is still there (a removed channel's clip does nothing).
bool AutomationTargetExists(const Project& project, const Automation& automation);
// At least one point, in order, beats 0 or more, values 0..1.
bool ValidAutomationPoints(const std::vector<AutomationPoint>& points);
// New points for an automation clip (dragging a point: one mergeKey per drag).
std::unique_ptr<Edit> MakeSetAutomationPoints(const Project& project, std::uint32_t clipId, std::vector<AutomationPoint> points,
                                              std::string mergeKey = {});
// A new automation clip, flat at `value` (the control's position now), on
// the Playlist track below the last one in use, from startBeat for
// lengthBeats. Its id is project.nextClipId.
std::unique_ptr<Edit> MakeAddAutomationClip(const Project& project, AutomationTarget target, std::uint32_t id, std::string param,
                                            float value, double startBeat, double lengthBeats);
// Point edits on a curve (no project: the Playlist turns the result into
// MakeSetAutomationPoints). A point moves only between its neighbours, values
// stay 0..1, and the last point can't be removed.
std::vector<AutomationPoint> MoveAutomationPoint(std::vector<AutomationPoint> points, std::size_t index, double beat, float value);
// Returns the new points and the new point's index.
std::pair<std::vector<AutomationPoint>, std::size_t> InsertAutomationPoint(std::vector<AutomationPoint> points, double beat, float value);
std::vector<AutomationPoint> RemoveAutomationPoint(std::vector<AutomationPoint> points, std::size_t index);
// Where an automation clip goes by default: the loop while it's on, else
// the song from its start marker to its end.
std::pair<double, double> AutomationClipSpan(const Project& project);
std::unique_ptr<Edit> MakeAddClip(const Project& project, Clip clip);
// A finished recording, one entry per recorded channel, as one step: the
// channel's existing audio clips keep playing the take they played (they
// name it), the new file becomes the channel's newest take, and `clips`
// (audio clips of that channel, e.g. one per loop pass) are placed playing it.
struct RecordedTake {
    std::uint32_t trackId = 0;
    std::string file; // project-relative
    std::vector<Clip> clips;
};
std::unique_ptr<Edit> MakeRecordTakes(const Project& project, const std::vector<RecordedTake>& takes);

// Freezing: the channel plays `audio` (rendered from its instrument and
// effects) instead of running them; it's disarmed and stops monitoring.
// Unfreezing brings the instrument and effects back. Each is one undo step.
std::unique_ptr<Edit> MakeFreezeTrack(const Project& project, std::uint32_t trackId, FrozenAudio audio);
std::unique_ptr<Edit> MakeUnfreezeTrack(const Project& project, std::uint32_t trackId);

// Guitar helpers (reamp and double-tracking).
//
// A channel printed through its effects, as one step: a new channel right
// after it plays the printed file (`file`, project-relative) in `clip` (an
// audio clip; its channel and take are filled in). The new channel has the
// source's fader, pan, sends, output and colour but no effects or instrument
// (they're in the file). The source is muted, and its DI and effects stay, so
// you can change the amp and print again.
struct PrintedTrack {
    std::uint32_t sourceId = 0;
    std::string file;
    Clip clip;
};
std::unique_ptr<Edit> MakePrintTrack(const Project& project, const PrintedTrack& print);
// A double to record another pass of the same part: a copy of the channel's
// input, effects, sends and output, with no take, armed, named "<name> double".
// The pair is spread across the stereo field: the source goes `spread` left
// and the double `spread` right (0..1), or the double mirrors the source's pan
// if it's already off centre. `newInsertIds` gets (source slot id, copy's
// slot id) for each copied effect, so the app can copy plugin settings over.
std::unique_ptr<Edit> MakeAddDouble(const Project& project, std::uint32_t sourceId, float spread,
                                    std::vector<std::pair<std::uint32_t, std::uint32_t>>* newInsertIds = nullptr);
std::unique_ptr<Edit> MakeMoveClip(const Project& project, std::uint32_t clipId, std::uint32_t lane, double startBeat);
std::unique_ptr<Edit> MakeResizeClip(const Project& project, std::uint32_t clipId, double lengthBeats);
std::unique_ptr<Edit> MakeRemoveClip(const Project& project, std::uint32_t clipId);
// Several clips at once (a selection). Moves keep the group together and stop
// at beat 0 and lane 0; drags with the same mergeKey are one undo step.
std::unique_ptr<Edit> MakeMoveClips(const Project& project, const std::vector<std::uint32_t>& ids, int laneDelta,
                                    double beatDelta, std::string mergeKey = {});
std::unique_ptr<Edit> MakeRemoveClips(const Project& project, const std::vector<std::uint32_t>& ids);
// Pastes copies of `clips` (keeping their lanes and spacing) with the first at `atBeat`.
std::unique_ptr<Edit> MakePasteClips(const Project& project, const std::vector<Clip>& clips, double atBeat);
// Copies the clips right after the selection, on the same lanes: shifted by the
// selection's length rounded up to `gridBeats` (0 = exactly), so copies stay on the grid.
std::unique_ptr<Edit> MakeDuplicateClips(const Project& project, const std::vector<std::uint32_t>& ids, double gridBeats = 0.0);
// Splits a clip in two at `atBeat` (inside it); the second continues where the first stopped.
std::unique_ptr<Edit> MakeSliceClip(const Project& project, std::uint32_t clipId, double atBeat);
// Comping: between `fromBeat` and `toBeat`, the channel plays audio clip
// `clipId`'s take and no other. Every audio clip of the same channel that
// overlaps the range is cut at its edges (what lies outside is untouched);
// inside, this clip's piece is unmuted and the others' are muted. One step;
// no audio is lost (cuts and mutes only).
std::unique_ptr<Edit> MakeCompRange(const Project& project, std::uint32_t clipId, double fromBeat, double toBeat);
std::unique_ptr<Edit> MakeSetClipsMuted(const Project& project, const std::vector<std::uint32_t>& ids, bool muted);
std::unique_ptr<Edit> MakeSetLane(const Project& project, std::uint32_t index, PlaylistLane lane, std::string mergeKey = {});
std::unique_ptr<Edit> MakeSetMarkers(const Project& project, SongMarkers markers, std::string mergeKey = {});
// Mixer buses and sends. Routing that would loop is refused (null).
// Removing a bus reroutes what fed it to where it went and drops sends to it.
std::unique_ptr<Edit> MakeAddBus(const Project& project, std::string name = {});
std::unique_ptr<Edit> MakeRemoveBus(const Project& project, std::uint32_t busId);
std::unique_ptr<Edit> MakeRenameBus(const Project& project, std::uint32_t busId, std::string name);
std::unique_ptr<Edit> MakeSetBusColor(const Project& project, std::uint32_t busId, std::uint8_t color);
std::unique_ptr<Edit> MakeSetBusGain(const Project& project, std::uint32_t busId, float gainDb);
std::unique_ptr<Edit> MakeSetBusPan(const Project& project, std::uint32_t busId, float pan);
std::unique_ptr<Edit> MakeSetBusMute(const Project& project, std::uint32_t busId, bool muted);
std::unique_ptr<Edit> MakeSetBusOutput(const Project& project, std::uint32_t busId, std::uint32_t target);
std::unique_ptr<Edit> MakeSetTrackOutput(const Project& project, std::uint32_t trackId, std::uint32_t target);
// A multi-output instrument's extra output `output` (named `name` by the
// plugin) to bus `target` (Master allowed), or unrouted (nullopt: it plays
// through the channel's main output again).
std::unique_ptr<Edit> MakeSetOutputRoute(const Project& project, std::uint32_t trackId, std::uint32_t output,
                                         const std::string& name, std::optional<std::uint32_t> target);
// The Mixer's "Route outputs to inserts" (FL Studio's): one new bus per extra
// output that has no route yet, named after the plugin's port ("Kick",
// "Snare", "OH"), in the channel's colour, going where the channel goes (so
// stem buses still catch it), with the output routed to it. One step.
// `outputNames`: the plugin's extra outputs, in order.
std::unique_ptr<Edit> MakeRouteOutputsToInserts(const Project& project, std::uint32_t trackId,
                                                const std::vector<std::string>& outputNames);
std::unique_ptr<Edit> MakeAddSend(const Project& project, std::uint32_t trackId, std::uint32_t busId, float levelDb = 0.0f);
std::unique_ptr<Edit> MakeRemoveSend(const Project& project, std::uint32_t trackId, std::uint32_t busId);
std::unique_ptr<Edit> MakeSetSendLevel(const Project& project, std::uint32_t trackId, std::uint32_t busId, float levelDb);
std::unique_ptr<Edit> MakeSetSendPreFader(const Project& project, std::uint32_t trackId, std::uint32_t busId, bool pre);
std::unique_ptr<Edit> MakeSetTrackColor(const Project& project, std::uint32_t trackId, std::uint8_t color);
std::unique_ptr<Edit> MakeSetTake(const Project& project, std::uint32_t trackId, std::optional<std::string> take);

} // namespace rgsdaw::model
