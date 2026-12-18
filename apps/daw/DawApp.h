#pragma once
// The RGS-DAW application: window, event loop and top-level views.
//
// The loop sleeps in SDL_WaitEvent while nothing changes, so an idle DAW uses
// close to zero CPU. A frame is drawn only when something marked damage, and
// only the damaged area is redrawn. While audio plays, only the meter area is
// redrawn, about 30 times a second.
//
// Every user action goes through the command registry (rgsdaw::model): keys,
// the command palette and any future menus run the same commands, and every
// project change is an undoable edit.

#include "MainLayout.h"
#include "PlaylistGeometry.h"
#include "Picker.h"
#include "Skin.h"
#include "SongSchedule.h"
#include "OpenRequests.h"
#include "Snapshots.h"
#include "SkinImages.h"
#include "SkinEditorModel.h"

#include "rgsdaw/audio/AudioDevice.h"
#include "rgsdaw/audio/Engine.h"
#include "rgsdaw/audio/TakeStream.h"
#include "rgsdaw/audio/Recorder.h"
#include "rgsdaw/dsp/Effect.h"
#include "rgsdaw/dsp/Sampler.h"
#include "rgsdaw/dsp/Spectrum.h"
#include "StemExport.h"
#include "Print.h"
#include "rgsdaw/model/ControlBindings.h"
#include "rgsdaw/model/NoteSelection.h"
#include "rgsdaw/model/PluginStates.h"
#include "rgsdaw/model/PluginStatus.h"
#include "rgsdaw/songfile/Loudness.h"
#include "rgsdaw/model/Controller.h"
#include "rgsdaw/model/UndoStack.h"
#include "rgsdaw/model/UserSettings.h"
#include "rgsdaw/ui/Controls.h"
#include "rgsdaw/ui/Geometry.h"
#include "rgsdaw/ui/Painter.h"
#include "rgsdaw/ui/Renderer.h"
#include "rgsdaw/ui/Text.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <unordered_map>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#if RGSDAW_HAVE_PLUGINS
#include "rgsdaw/plugins/RemotePlugin.h"
#include "rgsdaw/plugins/Scanner.h"
#endif

struct SDL_Window;
union SDL_Event;

namespace rgsdaw::app {

struct AppOptions {
    bool exitAfterFirstFrame = false; // startup benchmark
    bool printStats = false;          // frame counts on exit (tests)
    bool noAudio = false;             // don't connect to an audio server
    std::filesystem::path openFolder; // --open: a project or exported song folder
};

class DawApp : private model::AppServices {
public:
    explicit DawApp(AppOptions options);
    ~DawApp() override;
    DawApp(const DawApp&) = delete;
    DawApp& operator=(const DawApp&) = delete;

    // Returns the process exit code.
    int Run();

private:
    // model::AppServices
    void TogglePlay() override;
    bool IsPlaying() const override;
    void OpenPalette() override;
    void Quit() override;
    void NewProject() override;
    void SaveProject() override;
    void ExportStems() override;
    void AddStemBuses() override;
    void RouteOutputsToInserts(std::uint32_t trackId) override;
    void SaveProjectAs() override;
    void OpenProject() override;
    void ToggleRecord() override;
    void ToggleMetronome() override;
    bool HasLastTweaked() const override;
    void AutomateLastTweaked() override;
    // MIDI keyboards (MidiNotes.cpp): which are connected (refreshed now and
    // then, it asks the audio server), and notes recorded from them.
    mutable std::vector<std::string> midiInputs_;
    mutable std::uint64_t midiInputsCheckedMs_ = 0;
    const std::vector<std::string>& MidiInputs() const;
    bool CanRecordNotes() const; // a keyboard, and a selected channel that plays notes
    bool noteRecording_ = false;
    void StartNoteRecording();
    void FinishNoteRecording();
    bool CanRecord() const override;
    void ChooseInputDevice() override;
    bool HasAudioInput() const override;
    void ChooseInsert(model::InsertOwner owner) override;
    bool CanChoosePlugin() const override;
    void OpenInsertEditor(model::InsertOwner owner, std::uint32_t slotId) override;
    void ReloadInsert(model::InsertOwner owner, std::uint32_t slotId) override;
    bool InsertNeedsReload(model::InsertOwner owner, std::uint32_t slotId) const override;
    std::string InsertLabel(const model::InsertSlot& slot) const override;
    void ChooseInstrument(std::uint32_t trackId) override;
    void ChooseInstrumentForNewChannel() override;
    void OpenInstrumentEditor(std::uint32_t trackId) override;
    void ReloadInstrument(std::uint32_t trackId) override;
    bool InstrumentNeedsReload(std::uint32_t trackId) const override;
    void ZoomIn() override;
    void ZoomOut() override;
    void ZoomReset() override;
    void SetZoom(float zoom);
    model::CommandScope FocusScope() const override;
    void SetPlaylistTool(int tool) override;
    void PlaylistSelectAll() override;
    void PlaylistCopy() override;
    void PlaylistCut() override;
    void PlaylistPaste() override;
    void PlaylistDuplicate() override;
    void PlaylistDelete() override;
    bool PlaylistHasSelection() const override;
    void PianoCopy() override;
    void PianoCut() override;
    void PianoPaste() override;
    void PianoDuplicate() override;
    void PianoDelete() override;
    void PianoQuantize() override { QuantizeNotes(false); }
    void PianoQuantizeEnds() override { QuantizeNotes(true); }
    void QuantizeNotes(bool ends);
    bool PianoHasSelection() const override;
    void SelectAllNotes() override;
    void ClearNoteSelection() override;
    void NextSkin() override;
    void PreviousSkin() override;
    void ToggleSkinEditor() override;
    // Makes the named skin active (live), saves the choice, and reports
    // problems in the status bar. An unknown name falls back to Default.
    void ApplySkin(const std::string& name, bool save);
    // Makes `skin` active without saving the choice (live editing).
    void ShowSkin(const Skin& skin);
    void StepSkin(int delta);
    // The skin editor (F10): a floating window over the app.
    void DrawSkinEditor(ui::Painter& p);
    void DrawSkinColorPicker(ui::Painter& p, const ui::Rect& r, ui::Color current, std::function<void(ui::Color)> set,
                             std::function<ui::Color()> reset);
    void SkinEditorApply();                 // shows the working skin live
    void SkinEditorSave();
    void SkinEditorSaveAs();
    void SkinEditorSwitch(const std::string& name);
    void SkinEditorRename();
    void SkinEditorDelete();
    void SkinEditorImport();
    void SkinEditorExport();
    void SkinEditorChooseSource(const std::string& slot);
    void SkinEditorChooseFont(bool bold);
    void SkinEditorUseImageFile(const std::string& slot, const std::filesystem::path& file);
    // Asks for a file: the system dialog where there is one, else a path prompt.
    // `done` runs on the UI thread with the chosen path.
    void AskForFolder(const std::string& title, const std::string& suggested, std::function<void(const std::string&)> done);
    void AskForFile(bool save, const std::string& title, const std::string& suggested,
                    std::function<void(const std::string&)> done);
    void PollFileDialog();
    bool LoadSkinFonts(const Skin& skin, std::string& error);
    // Builds and uploads the active skin's panel images (only those whose
    // source or blur changed).
    void UpdatePanelImages(const Skin& skin, const std::filesystem::path& folder);
    // Draws the skin's image for `slot` (kSkinImageSlots) over `r`, if any;
    // `fallback` is used when the slot has none ("panels" for the playlist).
    void DrawPanelImage(ui::Painter& p, const char* slot, const ui::Rect& r, float radius, const char* fallback = nullptr);

    // Mouse: regions and handlers are rebuilt every frame while drawing.
    using Handler = std::function<void(const ui::PointerEvent&)>;
    void Interact(ui::WidgetId id, const ui::Rect& r, Handler handler);
    // Clips drawing and hit regions (scrolling lists).
    void SetClip(const ui::Rect& r);
    void ClearClip();
    void HandleMouse(const SDL_Event& event);
    void Dispatch(const std::vector<ui::PointerEvent>& events);
    ui::Point ToPixels(float x, float y) const;
    ui::ControlStyle Style() const;
    void RunControl(std::string_view control, std::optional<std::uint32_t> trackId = std::nullopt);
    void DrawTooltip(ui::Painter& p, const ui::Rect& anchor, const std::string& text);
    void FlushTooltip(ui::Painter& p);
    std::optional<std::pair<ui::Rect, std::string>> tooltip_;

    // Plugins: scanning in the background, one sandboxed host per track slot.
    void StartPluginScan();
    void SyncPlugins();
    void LaunchPlugin(std::uint64_t key, const model::PluginRef& ref);
    // Plugin hosts by key: a channel's instrument, or a plugin in an insert
    // chain (insert slot ids are unique in the project).
    static std::uint64_t InstrumentKey(std::uint32_t trackId) { return (std::uint64_t{trackId} << 1) | 1u; }
    static std::uint64_t InsertKey(std::uint32_t slotId) { return (std::uint64_t{1} << 62) | slotId; }
    static bool IsInsertKey(std::uint64_t key) { return (key >> 62) != 0; }
    // plugin-states/ file for a slot key (model/PluginStates.h).
    static std::string PluginStateFile(std::uint64_t key);
    std::uint32_t LiveBlockFrames() const;
    // Plugin settings (ADR 0008): noticed changes count as unsaved work; Save
    // writes every slot's settings beside project.json.
    void PollPluginChanges();
    bool SavePluginStates(std::string& error);
    void ResetPlugins(); // a different song: every host and remembered setting goes
    bool pluginStatesDirty_ = false;
    // "Open this song" requests from the engine (OpenRequests.h): queued by
    // the server thread, handled on the UI thread.
    void HandleOpenRequests();
    void OpenRequested(const std::filesystem::path& project);
    std::unique_ptr<OpenServer> openServer_;
    std::mutex openMutex_;
    std::vector<std::filesystem::path> openQueue_;

    // Built-in effects in insert slots, by slot id. Each keeps its state
    // (reverb tails, compressor envelope) while its parameters change.
    std::map<std::uint32_t, std::shared_ptr<dsp::Effect>> effects_;
    void SyncEffects();
    std::shared_ptr<dsp::Effect> EffectFor(std::uint32_t slotId) const;

    // Sampler channels: one sampler per channel, made again when its sample
    // changes; samples loaded once per file (with their waveform).
    struct LoadedSample {
        std::shared_ptr<audio::Clip> clip; // null: missing or unreadable (error says why)
        double rate = 48000.0;
        std::string error;
        std::vector<std::pair<float, float>> peaks; // min/max in 1024 buckets
    };
    struct SamplerEntry {
        std::string path; // the resolved file it plays
        std::shared_ptr<dsp::Sampler> sampler;
    };
    std::map<std::uint32_t, SamplerEntry> samplers_; // by track id
    std::map<std::string, LoadedSample> sampleCache_; // by absolute path
    double samplersRate_ = 0.0;
    std::shared_ptr<dsp::Sampler> previewSampler_; // the browser's preview
    // The browser's Samples section: the song's own samples, then the library's
    // (file, and where it's from); read from disk only when it may have changed.
    std::vector<std::pair<std::filesystem::path, std::string>> sampleList_;
    bool sampleListStale_ = true;
    const std::vector<std::pair<std::filesystem::path, std::string>>& SampleList();
    void SyncSamplers();
    std::shared_ptr<dsp::Sampler> SamplerFor(std::uint32_t trackId) const;
    const LoadedSample& LoadSample(const std::filesystem::path& file);
    std::filesystem::path ResolveSample(const std::string& sample) const;
    std::filesystem::path SampleLibraryDir() const;
    // Copies a sample into the song's samples/ folder (unless it's already in
    // the song) and returns the path the song stores.
    std::string AdoptSample(const std::filesystem::path& file);
    void AddSampleChannel(const std::filesystem::path& file);
    void PreviewSample(const std::filesystem::path& file);
    void OpenSamplerEditor(std::uint32_t trackId);
    void SetSamplerParam(const std::string& paramId, float value, bool merge);
    void DrawSamplerEditor(ui::Painter& p);

    // A knob (or a button, for toggles and short choices) for one described
    // parameter: drag, Shift-drag fine, wheel, double-click for the default.
    // `get` reads its value now; `set` changes it (merge: part of one gesture).
    using ParamGetter = std::function<float(const std::string& paramId, float fallback)>;
    using ParamSetter = std::function<void(const std::string& paramId, float value, bool merge)>;
    void DrawParamKnob(ui::Painter& p, const dsp::ParamInfo& info, ui::WidgetId wid, ui::Point centre, float radius, ui::Color color,
                       const char* name, const ParamGetter& get, const ParamSetter& set);

    // The effect editor: a floating window for one built-in effect slot, or
    // (sampler) for a channel's sampler.
    struct EffectEditorState {
        bool open = false;
        bool sampler = false;   // a channel's sampler, not an insert slot
        std::uint32_t trackId = 0; // for the sampler
        model::InsertOwner owner;
        std::uint32_t slotId = 0;
        float offsetX = 0.0f, offsetY = 0.0f, dragFromX = 0.0f, dragFromY = 0.0f;
        std::string dragParam;   // the knob being dragged
        float dragFrom = 0.0f;   // its normalized value when the drag started
        int dragBand = -1;       // EQ curve: the band handle being dragged
        float dragFreq = 0.0f, dragGain = 0.0f;
        float meter0 = 0.0f, meter1 = -180.0f; // the effect's meters as last drawn
        std::uint32_t meterBlocks = 0;          // its block count when last read
        dsp::SpectrumView spectrum;             // the EQ's analyser
        std::uint64_t spectrumTicks = 0;        // SDL ticks (ns) at its last update
    } effectEditor_;
    bool effectMetersLive_ = false;
    double effectsRate_ = 0.0; // the rate effects_ were prepared at
    bool exporting_ = false;    // stem export has the plugins: the live graph leaves them out
    SnapshotSwitcher snapshots_;
    std::optional<std::uint32_t> snapshotSection_; // the section the plugins follow now
    bool snapshotSectionKnown_ = false;            // false: switch at the next sync
    std::uint64_t snapshotVersion_ = ~0ull;        // the document version last switched for
    // Reads the open effect's meters; damages if they moved. True while they show something.
    bool UpdateEffectMeters();
    void InsertMenu(model::InsertOwner owner, std::uint32_t slotId);
    void DrawEffectEditor(ui::Painter& p);
    void DrawInsertList(ui::Painter& p, const ui::Rect& area, model::InsertOwner owner);
    void SetEffectParam(const std::string& paramId, float value, bool merge);
    void CloseEffectEditor() { effectEditor_.open = false; effectEditor_.dragParam.clear(); effectEditor_.dragBand = -1; }
    void WakeUi();

    bool Init(std::string& error);
    void StartAudio();
    void HandleEvent(const SDL_Event& event);
    void HandleKey(const SDL_Event& event);
    void HandlePickerKey(const SDL_Event& event);
    void UpdateScale();
    void SyncWithDocument();
    void PushGraph();
    void StopRecording();
    bool SaveTo(const std::filesystem::path& folder, const std::string& name);
    void LoadFrom(const std::filesystem::path& folder);
    void StartUntitledProject();
    bool IsDirty() const;
    // Asks for a second press within 3 s before throwing away unsaved work.
    bool ConfirmDiscard(const std::string& commandId, const char* what);
    void UpdateWindowTitle();
    // A take, opened for streaming from disk (header only; the streamer loads it).
    std::shared_ptr<audio::TakeStream> TakeStreamFor(const std::string& file);
    std::filesystem::path TakesFolder() const;
    bool InputMetersActive() const;
    void UpdateMeter(double nowSeconds);
    // The master loudness meter (the engine's own measure, libs/songfile):
    // fed from the engine's output copy; integrated since play started.
    void DrainLoudness();
    void ResetLoudness();
    std::unique_ptr<songfile::LoudnessMeter> loudness_;
    std::vector<float> loudL_, loudR_;
    std::string loudShown_; // what the readout shows now (redraw when it changes)
    std::string LoudnessText(bool detail) const;
    void DamageAll();
    void DrawFrame();
    void DrawPicker(float s, float pad);


    // Small UI pieces shared by the track rows, status bar and picker.
    float DrawKeycap(ui::Painter& p, float x, float centreY, const std::string& key);
    // Main window (MainWindow.cpp) and its panels (one file each).
    const MainLayout& CurrentLayout();
    void ToggleView(model::View view) override;
    void ToggleSongMode() override;
    void DrawToolbar(ui::Painter& p, const MainLayout& l);
    void DrawPanelIcon(ui::Painter& p, model::View view, const ui::Rect& r, ui::Color c);
    void DrawBrowser(ui::Painter& p, const ui::Rect& r);
    void DrawPanelChrome(ui::Painter& p, const PanelRect& panel);
    void DrawChannelRack(ui::Painter& p, const ui::Rect& body);
    void DrawPlaylist(ui::Painter& p, const ui::Rect& body);
    void DrawPianoRoll(ui::Painter& p, const ui::Rect& body);
    void DrawMixer(ui::Painter& p, const ui::Rect& body);
    void DrawStatusBar(ui::Painter& p, const ui::Rect& r);
    void DrawLabelledKnob(ui::Painter& p, ui::WidgetId id, ui::Point centre, float radius, float value, bool bipolar,
                          ui::Color color, const std::string& tip, std::function<void(const ui::PointerEvent&)> handler);
    const std::vector<std::pair<float, float>>& WaveformFor(const std::string& takeFile);
    void UpdateCpu(double now);
    double PlayheadBeats() const;

    AppOptions options_;
    SDL_Window* window_ = nullptr;
    std::unique_ptr<ui::Renderer> renderer_;
    ui::TextSystem text_;
    std::unique_ptr<ui::Font> regular_;
    std::unique_ptr<ui::Font> bold_;
    std::unique_ptr<ui::Font> small_;     // captions, values
    std::unique_ptr<ui::Font> smallBold_; // labels, keycaps
    std::unique_ptr<ui::Font> time_;      // transport clock
    ui::DisplayList list_;
    ui::ShapeSprites sprites_{text_.Atlas()};
    ui::HitMap hits_;
    std::optional<ui::Rect> hitClip_;
    ui::Pointer pointer_;
    std::unordered_map<ui::WidgetId, Handler> handlers_;
    float dragStartValue_ = 0.0f;   // value of the control a drag started on
    float trackScroll_ = 0.0f;      // track list scroll offset, pixels
    int lastSelectedIndex_ = -1;    // to scroll a newly selected row into view
    model::UserSettings settings_;
    std::filesystem::path settingsFile_;
    std::string settingsNote_;      // settings problems for the status bar
    std::filesystem::path skinFolder_;
    SkinLibrary skins_;
    std::string skinNote_;          // skin problems for the status bar
    std::string loadedFontRegular_, loadedFontBold_;
    struct PanelImageState {
        std::string key;      // source + blur it was built from
        ImageLayer layer;     // metadata only; pixels are freed after upload
        bool ready = false;
    };
    std::array<PanelImageState, kSkinImageSlots.size()> panelImages_{};
    bool deferPanelImages_ = false;   // while a blur/source slider is dragged
    struct SkinEditorState {
        bool open = false;
        SkinEditorModel model;
        SkinEditorTab tab = SkinEditorTab::Colors;
        int color = -1;               // selected colour (model order); -1 = accent
        int imageSlot = 0;            // selected image slot
        Hsv hsv;                      // of the colour being edited; keeps the hue on greys
        ui::Color hsvFor{};
        float offsetX = 0, offsetY = 0; // window position, logical px from centred
        float dragFromX = 0, dragFromY = 0;
        float listScroll = 0, skinScroll = 0;
        float sliderStart = 0;
        std::string confirm;          // an action waiting for a second click
    } skinEditor_;
    std::mutex fileDialogMutex_;
    std::optional<std::string> fileDialogResult_; // path, or "" when the dialog failed
    std::function<void(const std::string&)> fileDialogDone_;
    std::string fileDialogTitle_, fileDialogSuggested_;
    std::filesystem::path activeSkinFolder_;
    float displayScale_ = 1.0f;
    std::array<float, audio::kMaxTrackMeters * 2> trackLevels_{}; // displayed L/R per meter slot
    std::array<ui::PeakHold, audio::kMaxTrackMeters> trackPeaks_{};
    ui::PeakHold masterPeakL_, masterPeakR_;
    bool clockShowsBars_ = true; // FL default: bars:beats:ticks
    LayoutInput layoutInput_;
    MainLayout layout_;
    bool songMode_ = false;
    // Browser
    std::array<bool, 6> browserOpen_{true, true, true, true, true, true}; // projects, patterns, takes, instruments, effects, samples
    float browserScroll_ = 0.0f;
    std::vector<std::filesystem::path> projectList_;
    bool projectListStale_ = true;
    // Channel Rack
    float rackScroll_ = 0.0f;
    std::uint32_t paintSession_ = 0;
    std::unordered_map<ui::WidgetId, std::pair<std::uint32_t, std::uint32_t>> stepTargets_; // step widget -> track, step
    bool paintValue_ = true;
    // Playlist
    double plScrollBeats_ = 0.0;
    float plScrollY_ = 0.0f;
    std::optional<std::uint32_t> plRevealLane_; // scroll this lane into view next draw
    struct AutomationDrag {
        std::uint32_t clip = 0;
        std::size_t point = 0;
    };
    std::optional<AutomationDrag> plAutoDrag_; // the automation point being dragged
    float plPixelsPerBeat_ = 24.0f; // logical
    // Playlist state.
    PlaylistTool plTool_ = PlaylistTool::Draw;
    Snap plSnap_ = Snap::Beat;
    std::vector<std::uint32_t> plSelection_;        // selected clip ids
    std::vector<model::Clip> plClipboard_;
    bool PlSelected(std::uint32_t id) const;
    void PlSelectOnly(std::uint32_t id);
    void PlToggleSelected(std::uint32_t id);
    // Box drags (select or zoom), in pixels.
    enum class PlBox { None, Select, Zoom } plBox_ = PlBox::None;
    ui::Point plBoxA_{}, plBoxB_{};
    // A pattern or take being dragged onto the grid from elsewhere.
    struct PlDrop {
        bool active = false;
        model::ClipKind kind = model::ClipKind::Pattern;
        std::uint32_t patternId = 0;
        std::uint32_t trackId = 0;
        ui::Point at{};
    } plDrop_;
    void PlStartDrop(model::ClipKind kind, std::uint32_t patternId, std::uint32_t trackId);
    void PlDropMoved(const ui::PointerEvent& e);
    void PlFinishDrop();
    // Last frame's grid mapping, for drops and sweeps that land between frames.
    ui::Rect plGridRect_{};
    float plPpb_ = 1.0f;
    std::vector<std::pair<std::uint32_t, ui::Rect>> plClipRects_;
    std::uint32_t PlLaneAtY(float y) const;
    double PlBeatAtX(float x) const;
    std::uint32_t PlClipAt(ui::Point at) const; // 0 = none
    // Drags in progress.
    double plDragAppliedBeats_ = 0.0;
    int plDragAppliedLanes_ = 0;
    double plDragAnchorBeat_ = 0.0;
    double plPaintNextBeat_ = 0.0;
    std::uint32_t plPaintLane_ = 0;
    std::vector<std::uint32_t> plSwept_;             // clips a Delete/Mute sweep already touched
    // Comp tool drag: the take clip and the phrase picked so far (beats), while dragging.
    std::uint32_t plCompClip_ = 0;
    double plCompFrom_ = 0.0, plCompTo_ = 0.0;
    float plLaneDragStart_ = 0.0f;
    double plRulerDragStart_ = 0.0;
    // The section strip: a section being marked (drag), or one being moved.
    bool plSectionNew_ = false;
    double plSectionFrom_ = 0.0, plSectionTo_ = 0.0;
    void DrawSectionStrip(ui::Painter& p, const ui::Rect& strip, const ui::Rect& head, float gridX, float ppb);
    void RenameSection(std::uint32_t id);

    // Stem export: the window, and the export running on a worker thread.
    struct ExportWindowState {
        bool open = false;
        bool running = false;
        std::thread worker;
        std::atomic<double> progress{0.0};
        std::atomic<bool> cancel{false};
        std::atomic<bool> done{false};
        std::mutex mutex;
        std::optional<StemExportResult> finished; // set by the worker (under mutex)
        std::optional<StemExportResult> result;   // the last export's, shown in the window
        std::string folder;                        // where it's writing
    } exportWin_;
    std::filesystem::path ExportSongFolder() const;
    void ChooseMusicFolder(bool thenExport);
    void StartExport();
    void PollExport();
    // Offline renders (export, print) share these: what to render with, and
    // the live plugins handed over to the render's thread.
    StemExportSources RenderSources(const model::Project& project, bool& usesPlugins);
    void HandPluginsToRender(StemExportSources& sources, bool usesPlugins);
    // Guitar helpers (Reamp.cpp): print a channel through its effects on a
    // worker thread (the status bar shows progress), and add a double.
    struct PrintJob {
        bool running = false;
        std::thread worker;
        std::atomic<double> progress{0.0};
        std::atomic<bool> done{false};
        std::mutex mutex;
        std::optional<PrintResult> finished; // set by the worker (under mutex)
        std::uint32_t trackId = 0;
        std::uint64_t documentVersion = 0; // the print is of the song as it was then
        bool freeze = false; // freezing the channel, not printing a new one
    } printJob_;
    void StartPrint(std::uint32_t trackId, bool freeze = false);
    void PollPrint();
    void AddDouble(std::uint32_t trackId);
    // Freezing (Reamp.cpp): render the channel's instrument and effects to
    // audio and play that instead; unfreezing brings them back.
    void FreezeTrack(std::uint32_t trackId) { StartPrint(trackId, true); }
    void UnfreezeTrack(std::uint32_t trackId);
    void DrawExportWindow(ui::Painter& p);
    void SectionMenu(std::uint32_t id);
    std::optional<PanelId> focusPanel_;              // the panel clicked last: its keys apply
    void DrawPlaylistToolbar(ui::Painter& p, const ui::Rect& r);
    // Mixer routing: a picker of where a channel (trackId) or bus (busId) can go.
    void ChooseRoute(std::uint32_t trackId, std::uint32_t busId);
    void BusMenu(std::uint32_t busId);
    // Per-section plugin snapshots (SectionSnapshots.cpp): the plugins follow
    // the section under the playhead in song mode.
    void SyncSnapshots();
    // Switches every plugin with a snapshot to `sectionId`'s settings (or its base).
    void SwitchSnapshots(std::optional<std::uint32_t> sectionId);
    // For saving: section snapshot files, and the base settings of plugins playing one now.
    std::map<std::string, model::PluginState> SnapshotFiles();
    // The section (with the latest start) under `beat`, if any.
    std::optional<std::uint32_t> SectionAt(double beat) const;
    // Stem export: fills sources.beforeSection / afterExport so each section
    // renders with its plugin snapshots (gathered now, on the UI thread).
    void PrepareExportSnapshots(const model::Project& project, StemExportSources& sources);
    // The plugins in this channel's instrument and insert slots, for the section menu.
    void SnapshotMenu(std::uint32_t sectionId);
    friend class AppSnapshotIo;
    // A channel strip's menu (right-click): its instrument's outputs and where each goes.
    void ChannelMenu(std::uint32_t trackId);
    // Automation clips (Automation.cpp): the right-click menu on a fader,
    // pan or effect knob; what a clip is called; the control's 0..1 position
    // now (the Mixer's), and on the curve at the playhead in song mode.
    void AutomationMenu(model::AutomationTarget target, std::uint32_t id, std::string param = {});
    void CreateAutomationClip(const model::Automation& a);
    std::string AutomationName(const model::Automation& a) const;
    float ControlPosition(const model::Automation& a) const;
    std::optional<float> AutomatedPosition(model::AutomationTarget target, std::uint32_t id, std::string_view param = {}) const;
    const dsp::ParamInfo* AutomatedParamInfo(const model::Automation& a) const;
    ui::Color AutomationColor(const model::Automation& a) const;
    // What a control shows: its automation at the playhead, else its own value.
    float ShownGainDb(model::AutomationTarget target, std::uint32_t id, float gainDb) const;
    float ShownPan(model::AutomationTarget target, std::uint32_t id, float pan) const;
    std::string AutomationValueText(const model::Automation& a, float position) const; // "-6.0 dB", "25% L", "1.2 kHz"
    // The channel's instrument plugin's outputs, main first (empty if none is running).
    std::vector<std::string> InstrumentOutputNames(std::uint32_t trackId) const;
    void SendMenu(std::uint32_t trackId, std::uint32_t busId);
    void DrawToolIcon(ui::Painter& p, PlaylistTool tool, const ui::Rect& r, ui::Color c);
    // Adds a clip; with a mergeKey, edits with the same key are one undo step (a paint stroke).
    void PlaceClipAt(model::ClipKind kind, std::uint32_t patternId, std::uint32_t trackId, std::uint32_t lane, double beat, bool select,
                     const std::string& mergeKey = {});
    // Each drag gets its own merge key, so two drags are two undo steps.
    std::uint32_t plGesture_ = 0;
    std::string PlKey(const char* what) const { return std::string(what) + "/" + std::to_string(plGesture_); }
    float playheadX_ = -1.0f; // where the playhead was last drawn (pixels), -1 = not drawn
    double dragClipBeat_ = 0.0;
    std::uint32_t dragClipLane_ = 0;
    // Piano Roll
    bool pianoFold_ = false;
    bool pianoSnap_ = true;
    model::NoteSelection noteSel_;
    // Piano Roll editing: the last frame's grid mapping, the time snap, and drags.
    Snap pianoSnapTime_ = Snap::Step;
    double pianoLastLength_ = 2.0;              // steps: new notes get the last length used
    std::vector<model::Note> pianoClipboard_;
    std::vector<int> pianoRows_;                // keys top to bottom
    ui::Rect pianoGrid_{};
    float pianoTop0_ = 0.0f, pianoRowH_ = 1.0f, pianoPxStep_ = 1.0f;
    std::uint32_t pianoPattern_ = 0, pianoTrack_ = 0;
    std::vector<std::size_t> pianoDragIdx_;
    std::vector<model::Note> pianoDragOrig_;
    std::size_t pianoDragAnchor_ = 0;
    int pianoLastPreviewKey_ = -1;
    std::uint32_t pianoGesture_ = 0;
    enum class PianoBox { None, Select } pianoBox_ = PianoBox::None;
    ui::Point pianoBoxA_{}, pianoBoxB_{};
    int PianoRowAt(float y) const;               // index into pianoRows_, clamped
    double PianoStepAt(float x, bool snap, bool floor) const;
    void PreviewKey(int key, float velocity);
    void PianoBeginDrag(std::size_t anchor);
    void PianoDragTo(const ui::PointerEvent& e, bool resize);
    std::size_t pianoNoteCount_ = 0; // notes of the channel the Piano Roll shows
    float pianoScroll_ = -1.0f; // pixels from the top row; -1 = centre on the notes when next drawn
    std::uint64_t pianoViewKey_ = 0; // pattern / channel / fold the scroll belongs to
    // Mixer
    float mixerScroll_ = 0.0f;
    std::map<std::string, std::vector<std::pair<float, float>>> waveforms_; // take file -> min/max per bucket
    double cpuPercent_ = 0.0;
    double cpuLastWall_ = 0.0;
    double cpuLastProc_ = 0.0;
    std::uint64_t shownClockTenths_ = ~0ull; // transport clock as last drawn, in 0.1 s
    ui::DamageTracker damage_;

    audio::Engine engine_;
    // Disk thread for streamed takes; after engine_ so it is destroyed first.
    std::unique_ptr<audio::TakeStreamer> streamer_;
    std::unique_ptr<audio::AudioDevice> device_;
    std::string audioStatus_ = "Audio off";
    bool audioRunning_ = false;

    model::UndoStack undo_;
    model::Controller controller_{undo_, *this};
    std::uint64_t syncedVersion_ = ~0ull;
    bool scheduledSongMode_ = false;          // what the engine's schedule was built for
    std::uint32_t scheduledPattern_ = 0;
    double songPositionBeat_ = 0.0;           // song mode: where Play starts (ruler click, start marker)
    double recordStartBeat_ = 0.0;
    std::uint64_t BeatFrame(double beat) const;
    // Places an audio clip for a new take where recording started.
    void PlaceTakeClip(std::uint32_t trackId, const std::string& take);
    void ReportStreamMisses();
    Picker picker_;

    // Project folder: every session has one (untitled ones are named by time).
    std::filesystem::path projectDir_;
    bool projectNamed_ = false;   // saved under a name at least once
    model::Project savedProject_; // the document as last saved or opened
    std::string pendingDiscard_;  // command waiting for its confirming second press
    std::uint64_t pendingDiscardUntil_ = 0;
    std::string windowTitle_;

    audio::Recorder recorder_;
    std::map<std::string, std::shared_ptr<audio::TakeStream>> takeStreams_; // opened takes by file
    std::uint64_t reportedMisses_ = 0; // take audio the disk didn't deliver in time, as last reported
    std::array<float, audio::kMaxInputChannels> inputMeters_{}; // displayed input levels

    float meterLeft_ = 0.0f;  // displayed master level, linear, with fall-off
    float meterRight_ = 0.0f;
    double lastMeterTime_ = 0.0;

    int pixelWidth_ = 0;
    int pixelHeight_ = 0;
    float scale_ = 1.0f;
    bool running_ = true;
    std::uint64_t framesDrawn_ = 0;
    std::uint32_t wakeEvent_ = 0; // SDL user event type posted by background threads

#if RGSDAW_HAVE_PLUGINS
    struct PluginSlot {
        model::PluginRef ref;
        std::shared_ptr<plugins::RemotePlugin> remote;
        // Settings it was launched with, or last read from it. What Save
        // keeps if the plugin has crashed.
        std::optional<model::PluginState> lastState;
        bool wasRunning = false; // PollPluginChanges: notices it starting
        std::uint64_t touchSeq = 0; // PollPluginChanges: the last touch seen
    };
    std::map<std::uint64_t, PluginSlot> pluginSlots_; // by SlotKey
    // The plugin parameter last moved in a plugin's window: its slot and index.
    struct LastTweak {
        std::uint64_t key = 0;
        std::uint32_t index = 0;
    };
    std::optional<LastTweak> lastTweak_;
#if RGSDAW_HAVE_PLUGINS
    // The running plugin an automation clip's parameter belongs to, and that parameter.
    std::shared_ptr<plugins::RemotePlugin> RemoteForAutomation(const model::Automation& a) const;
    std::optional<plugins::PluginParam> PluginParamFor(const model::Automation& a) const;
#endif
    // A menu of a plugin's parameters to automate (slot key).
    void PluginParamMenu(std::uint64_t key);
    // Settings of hosts that were stopped while the song stays open (a slot
    // deleted, or given another plugin): undo brings them back with them.
    std::map<std::uint64_t, model::PluginState> pluginStateCache_;
    std::optional<model::PluginState> CaptureState(PluginSlot& slot);
    plugins::PluginHosts pluginHosts_; // plughost, and the Windows bridge if built
    std::thread scanThread_;
    mutable std::mutex scanMutex_;
    bool scanDone_ = false;
    plugins::ScanResult scanResult_;
#endif
    std::string pluginNote_; // last plugin message for the status bar
    // The known-good plugin list (PluginStatus.h): loaded at startup, saved on change.
    model::PluginStatusList pluginStatus_;
    std::filesystem::path pluginStatusFile_;
    void LoadPluginStatus();
    void SetPluginStatus(const model::PluginRef& ref, model::PluginStatus status, std::string note);
    void PluginStatusMenu(const model::PluginRef& ref); // right-click on a plugin in the browser
    // When a project opens: missing, blocked and crashing plugins, listed so you can act on them.
    void CheckOpenedProjectPlugins();
    bool pluginCheckPending_ = false; // a project opened: check once the plugin scan is done
    std::uint64_t pluginCheckAfterMs_ = 0; // not before this (SDL ticks): the second click of a double-click would close it
    bool PluginInstalled(const model::PluginRef& ref) const;
    // Set while a plugin chooser is open: rebuilds its list as the scan finds more.
    std::function<std::vector<PickerItem>()> pickerRefresh_;
    // trackId 0: the choice becomes a new channel.
    std::vector<PickerItem> InstrumentPickerItems(std::uint32_t trackId);
    std::vector<PickerItem> InsertPickerItems(model::InsertOwner owner);
    std::vector<PickerItem> BuiltInEffectItems(model::InsertOwner owner);
    void OpenPluginSlotEditor(std::uint64_t key);
    void ReloadPluginSlot(std::uint64_t key);
public:
    // For the Channel Rack and Mixer: a plugin host's state, if it has one running or trying to.
    enum class SlotState { None, Starting, Running, Crashed, Failed };
    SlotState PluginSlotState(std::uint64_t key) const;
private:
};

} // namespace rgsdaw::app
