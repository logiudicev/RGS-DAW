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
    virtual void ChoosePlugin(std::uint32_t trackId) { (void)trackId; }
    virtual bool CanChoosePlugin() const { return false; }
    virtual void OpenPluginEditor(std::uint32_t trackId) { (void)trackId; }
    virtual void ReloadPlugin(std::uint32_t trackId) { (void)trackId; }
    virtual bool PluginNeedsReload(std::uint32_t trackId) const { (void)trackId; return false; }
    // Recording. ToggleRecord starts recording armed tracks, or stops.
    virtual void ToggleRecord() {}
    virtual bool CanRecord() const { return false; }
    virtual void ChooseInputDevice() {}
    virtual bool HasAudioInput() const { return false; }
    // UI zoom (saved in user settings).
    virtual void ZoomIn() {}
    virtual void ZoomOut() {}
    virtual void ZoomReset() {}
    // Project files.
    virtual void NewProject() {}
    virtual void SaveProject() {}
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
    void Select(std::optional<std::uint32_t> trackId) noexcept { selected_ = trackId; }

    // Keeps the selection valid after undo/redo removed or restored tracks.
    void FixSelection();

    // Adds a track with a default name and tone; selects it.
    void AddTrack();
    void SetPluginForSelected(std::optional<PluginRef> plugin);

    // On-screen controls. Buttons run the same command as their key, on the
    // track they belong to (which becomes selected). Knob and fader drags use
    // the same edits as the nudge keys, so a drag is one undo step.
    bool RunOn(std::uint32_t trackId, std::string_view commandId);
    void SetGain(std::uint32_t trackId, float gainDb);
    void SetPan(std::uint32_t trackId, float pan);
    // Tempo drags use the same edit as the tempo keys; a drag is one undo step.
    void SetTempo(double bpm);

private:
    void RegisterAll();
    const Track* Selected() const;

    UndoStack& undo_;
    AppServices& services_;
    CommandRegistry commands_;
    std::optional<std::uint32_t> selected_;
};

} // namespace rgsdaw::model
