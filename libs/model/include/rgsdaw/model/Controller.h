#pragma once
// The app's commands, wired to the project (through the undo stack) and to
// the transport. Lives outside the app so every command can be unit tested:
// each one is checked for a key or an explicit palette-only flag, and each
// document change is checked for an undo step.

#include "rgsdaw/model/Commands.h"
#include "rgsdaw/model/UndoStack.h"

#include <cstdint>
#include <functional>
#include <optional>
#include <string>

namespace rgsdaw::model {

// Panels of the main window (FL Studio's layout).
enum class View : std::uint8_t { Browser, ChannelRack, PianoRoll, Playlist, Mixer };

// What the controller needs from the rest of the app. The app implements it;
// tests use a fake.
class AppServices {
public:
    virtual ~AppServices() = default;
    virtual void TogglePlay() = 0;
    virtual bool IsPlaying() const = 0;
    virtual void OpenPalette() = 0;
    virtual void Quit() = 0;
    // Plugin actions (step 7). Default: not available.
    // Mixer insert chains: opens the chooser of effects and plugins for an
    // owner's chain; opens a slot's editor (our effect's panel or the plugin's
    // window); reloads a crashed plugin slot.
    virtual void ChooseInsert(InsertOwner owner) { (void)owner; }
    virtual bool CanChoosePlugin() const { return false; }
    virtual void OpenInsertEditor(InsertOwner owner, std::uint32_t slotId) { (void)owner; (void)slotId; }
    virtual void ReloadInsert(InsertOwner owner, std::uint32_t slotId) { (void)owner; (void)slotId; }
    virtual bool InsertNeedsReload(InsertOwner owner, std::uint32_t slotId) const { (void)owner; (void)slotId; return false; }
    // What a slot is called in the Mixer and in undo text ("EQ", a plugin's name).
    virtual std::string InsertLabel(const InsertSlot& slot) const { return slot.plugin ? slot.plugin->name : slot.effect; }
    // The channel's instrument: the same, for the plugin that makes its sound.
    virtual void ChooseInstrument(std::uint32_t trackId) { (void)trackId; }
    virtual void OpenInstrumentEditor(std::uint32_t trackId) { (void)trackId; }
    virtual void ReloadInstrument(std::uint32_t trackId) { (void)trackId; }
    virtual bool InstrumentNeedsReload(std::uint32_t trackId) const { (void)trackId; return false; }
    // Opens the instrument chooser; the choice becomes a new channel.
    virtual void ChooseInstrumentForNewChannel() {}
    // Recording. ToggleRecord starts recording armed tracks, or stops.
    virtual void ToggleRecord() {}
    virtual void ToggleMetronome() {}
    // Automation: whether a plugin parameter has been moved in a plugin's
    // window (FL Studio's "last tweaked"), and making a clip for it.
    virtual bool HasLastTweaked() const { return false; }
    virtual void AutomateLastTweaked() {}
    virtual bool CanRecord() const { return false; }
    virtual void ChooseInputDevice() {}
    virtual bool HasAudioInput() const { return false; }
    // Panels and song/pattern mode.
    virtual void ToggleView(View view) { (void)view; }
    virtual void ToggleSongMode() {}
    // UI zoom (saved in user settings).
    virtual void ZoomIn() {}
    virtual void ZoomOut() {}
    virtual void ZoomReset() {}
    // Playlist (keys apply while the Playlist has focus).
    virtual CommandScope FocusScope() const { return CommandScope::Global; }
    virtual void SetPlaylistTool(int tool) { (void)tool; }
    virtual void PlaylistSelectAll() {}
    virtual void PlaylistCopy() {}
    virtual void PlaylistCut() {}
    virtual void PlaylistPaste() {}
    virtual void PlaylistDuplicate() {}
    virtual void PlaylistDelete() {}
    virtual bool PlaylistHasSelection() const { return false; }
    // Piano Roll note selection.
    virtual void SelectAllNotes() {}
    virtual void ClearNoteSelection() {}
    virtual void PianoCopy() {}
    virtual void PianoCut() {}
    virtual void PianoPaste() {}
    virtual void PianoDuplicate() {}
    virtual void PianoDelete() {}
    virtual void PianoQuantize() {}     // starts onto the grid (selection, else all)
    virtual void PianoQuantizeEnds() {} // starts and ends
    virtual bool PianoHasSelection() const { return false; }
    // Skins (the choice is saved in user settings).
    virtual void NextSkin() {}
    virtual void PreviousSkin() {}
    virtual void ToggleSkinEditor() {}
    // Project files.
    virtual void NewProject() {}
    virtual void SaveProject() {}
    virtual void ExportStems() {}
    virtual void AddStemBuses() {}
    // Multi-output instruments: one Mixer insert per output of the channel's
    // instrument (FL Studio's "Route to free mixer tracks").
    virtual void RouteOutputsToInserts(std::uint32_t trackId) { (void)trackId; }
    virtual void SaveProjectAs() {}
    virtual void OpenProject() {}
};

class Controller {
public:
    Controller(UndoStack& undo, AppServices& services);

    CommandRegistry& Commands() noexcept { return commands_; }
    const CommandRegistry& Commands() const noexcept { return commands_; }

    // Selection is UI state: not saved, not undoable.
    std::optional<std::uint32_t> SelectedTrack() const noexcept { return selected_; }
    // Selecting a channel also makes it the Mixer's selected insert owner.
    void Select(std::optional<std::uint32_t> trackId) noexcept {
        selected_ = trackId;
        mixerOwner_.reset();
        selectedInsert_.reset();
    }

    // Mixer insert chains: whose chain the Mixer shows (a bus or Master when
    // picked there, else the selected channel), and the selected slot in it.
    InsertOwner SelectedOwner() const noexcept;
    void SelectOwner(InsertOwner owner) noexcept;
    std::optional<std::uint32_t> SelectedInsert() const noexcept; // only if it's in the owner's chain
    void SelectInsert(std::optional<std::uint32_t> slotId) noexcept { selectedInsert_ = slotId; }
    // Adds to the selected owner's chain (after the selected slot, else last) and selects it.
    void AddInsert(InsertSlot slot);

    // The pattern the Channel Rack and Piano Roll show (UI state).
    std::uint32_t SelectedPattern() const noexcept { return selectedPattern_; }
    void SelectPattern(std::uint32_t patternId);
    // Keeps the selection valid after undo/redo removed or restored tracks.
    void FixSelection();

    // Adds a track with a default name and tone; selects it.
    void AddTrack();
    void SetInstrumentForSelected(std::optional<PluginRef> instrument);
    // A new channel after the selected one, named after the instrument and playing it (one undo step).
    void AddInstrumentChannel(const PluginRef& instrument);
    // A new channel playing `sample` with the sampler, named after the file
    // ("kick", then "kick 2"), after the selected channel; one undo step.
    void AddSamplerChannel(const std::string& sample);

    // On-screen controls. Buttons run the same command as their key, on the
    // track they belong to (which becomes selected). Knob and fader drags use
    // the same edits as the nudge keys, so a drag is one undo step.
    bool RunOn(std::uint32_t trackId, std::string_view commandId);
    void SetGain(std::uint32_t trackId, float gainDb);
    void SetPan(std::uint32_t trackId, float pan);
    // Tempo drags use the same edit as the tempo keys; a drag is one undo step.
    void SetTempo(double bpm);
    void SetMasterGain(float gainDb);
    // Channel Rack steps in the selected pattern. A drag that paints several
    // steps passes the same paintKey and is one undo step.
    void SetStep(std::uint32_t trackId, std::uint32_t step, bool on, const std::string& paintKey = {});

private:
    void AddTrackWith(const std::optional<PluginRef>& instrument, const std::optional<SamplerSettings>& sampler = std::nullopt);
    void RegisterAll();
    const Track* Selected() const;

    UndoStack& undo_;
    AppServices& services_;
    CommandRegistry commands_;
    std::optional<std::uint32_t> selected_;
    std::optional<InsertOwner> mixerOwner_;
    std::optional<std::uint32_t> selectedInsert_;
    const InsertSlot* SelectedSlot() const noexcept;
    std::uint32_t selectedPattern_ = 1;
};

} // namespace rgsdaw::model
