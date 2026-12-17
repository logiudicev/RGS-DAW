#include "rgsdaw/model/Commands.h"
#include "rgsdaw/model/ControlBindings.h"
#include "rgsdaw/model/Controller.h"

#include <doctest/doctest.h>

#include <set>

using namespace rgsdaw::model;

namespace {

struct FakeServices : AppServices {
    bool playing = false;
    int paletteOpened = 0;
    int quits = 0;
    int chooseCalls = 0;
    int editorCalls = 0;
    int reloadCalls = 0;
    bool needsReload = true;
    void TogglePlay() override { playing = !playing; }
    bool IsPlaying() const override { return playing; }
    void OpenPalette() override { ++paletteOpened; }
    void Quit() override { ++quits; }
    InsertOwner lastOwner;
    std::uint32_t lastSlot = 0;
    void ChooseInsert(InsertOwner owner) override {
        ++chooseCalls;
        lastOwner = owner;
    }
    bool CanChoosePlugin() const override { return true; }
    void OpenInsertEditor(InsertOwner owner, std::uint32_t slotId) override {
        ++editorCalls;
        lastOwner = owner;
        lastSlot = slotId;
    }
    void ReloadInsert(InsertOwner, std::uint32_t slotId) override {
        ++reloadCalls;
        lastSlot = slotId;
    }
    bool InsertNeedsReload(InsertOwner, std::uint32_t) const override { return needsReload; }
    int instrumentChoose = 0;
    int instrumentEditor = 0;
    int instrumentReload = 0;
    void ChooseInstrument(std::uint32_t) override { ++instrumentChoose; }
    void OpenInstrumentEditor(std::uint32_t) override { ++instrumentEditor; }
    void ReloadInstrument(std::uint32_t) override { ++instrumentReload; }
    bool InstrumentNeedsReload(std::uint32_t) const override { return needsReload; }
    int newInstrumentChannel = 0;
    void ChooseInstrumentForNewChannel() override { ++newInstrumentChannel; }
    void ToggleRecord() override {}
    bool CanRecord() const override { return true; }
    void ChooseInputDevice() override {}
    bool HasAudioInput() const override { return true; }
};

constexpr std::uint32_t kSpace = 0x20u;
constexpr std::uint32_t kUp = 0x40000052u;
constexpr std::uint32_t kDown = 0x40000051u;

InsertSlot PluginSlot() {
    InsertSlot slot;
    slot.plugin = PluginRef{"/p/gain.clap", "com.test.gain", "Test Gain"};
    return slot;
}
InsertSlot EffectSlot(const char* type) {
    InsertSlot slot;
    slot.effect = type;
    return slot;
}

// A project with two tracks (each with a plugin insert) and track 1 selected,
// so every command is enabled.
struct Fixture {
    FakeServices services;
    UndoStack undo;
    Controller controller{undo, services};
    Fixture() {
        controller.AddTrack();
        controller.AddTrack();
        controller.AddInsert(PluginSlot());
        controller.Select(undo.Document().tracks.front().id);
        controller.AddInsert(PluginSlot());
        controller.SetInstrumentForSelected(PluginRef{"/p/synth.clap", "com.test.synth", "Test Synth"});
        // An input track with a take, so arm, monitor and clear-take are enabled too.
        const std::uint32_t id = undo.Document().tracks.front().id;
        undo.Do(MakeSetSource(undo.Document(), id, TrackSource::Input, false, 0));
        undo.Do(MakeSetTake(undo.Document(), id, std::string("/takes/a.wav")));
    }
};

} // namespace

TEST_SUITE("model/Commands") {

TEST_CASE("key labels") {
    CHECK(ToLabel({'z', kModCtrl | kModShift}) == "Ctrl+Shift+Z");
    CHECK(ToLabel({kSpace, kModNone}) == "Space");
    CHECK(ToLabel({kUp, kModShift}) == "Shift+Up");
}

TEST_CASE("registry rejects duplicate ids and duplicate keys") {
    CommandRegistry r;
    CHECK(r.Add({"a.one", "One", {{'a', kModNone}}, false, nullptr, [] {}}));
    CHECK_FALSE(r.Add({"a.one", "Again", {{'b', kModNone}}, false, nullptr, [] {}}));
    CHECK_FALSE(r.Add({"a.two", "Two", {{'a', kModNone}}, false, nullptr, [] {}}));
    CHECK_FALSE(r.Add({"a.three", "No action", {}, true, nullptr, nullptr}));
}

TEST_CASE("disabled commands don't run from keys or the palette") {
    CommandRegistry r;
    int runs = 0;
    r.Add({"x.go", "Go", {{'g', kModNone}}, false, [] { return false; }, [&] { ++runs; }});
    CHECK_FALSE(r.RunKey({'g', kModNone}));
    CHECK_FALSE(r.Run("x.go"));
    CHECK(r.Search("").empty());
    CHECK(runs == 0);
}

TEST_CASE("fuzzy search finds by letters in order and ranks word starts first") {
    CHECK(FuzzyScore("mt", "Mute track").has_value());
    CHECK_FALSE(FuzzyScore("tm", "Mute").has_value());
    CHECK(*FuzzyScore("mute", "Mute or unmute track") > *FuzzyScore("mute", "Command palette mute"));

    Fixture f;
    const auto results = f.controller.Commands().Search("undo");
    REQUIRE_FALSE(results.empty());
    CHECK(results.front()->id == "edit.undo");
    CHECK(f.controller.Commands().Search("plug").size() >= 3);
}

TEST_CASE("RULE: every command has a key or is explicitly palette-only") {
    Fixture f;
    std::set<std::string> ids;
    for (const Command& c : f.controller.Commands().All()) {
        CAPTURE(c.id);
        CHECK_FALSE(c.title.empty());
        CHECK(ids.insert(c.id).second);
        CHECK((!c.keys.empty() || c.paletteOnly));
    }
    CHECK(ids.size() >= 15);
}

TEST_CASE("RULE: every command that changes the document leaves exactly one undo step") {
    // Run each command on a fresh fixture; if the document changed, there must
    // be one new undo step, and undoing it must restore the document exactly.
    Fixture probe;
    for (const Command& c : probe.controller.Commands().All()) {
        if (c.id == "edit.undo" || c.id == "edit.redo") {
            continue; // these move through history rather than adding to it
        }
        Fixture f;
        const Project before = f.undo.Document();
        const auto depth = f.undo.UndoDepth();
        CAPTURE(c.id);
        f.controller.Commands().Run(c.id);
        if (!(f.undo.Document() == before)) {
            CHECK(f.undo.UndoDepth() == depth + 1);
            f.undo.Undo();
            CHECK(f.undo.Document() == before);
        } else {
            CHECK(f.undo.UndoDepth() == depth);
        }
    }
}

TEST_CASE("RULE: every on-screen control runs a command that has a key, with the same result as the key") {
    for (const ControlBinding& b : kControlBindings) {
        CAPTURE(b.control);
        Fixture probe;
        const Command* c = probe.controller.Commands().Find(b.commandId);
        REQUIRE(c != nullptr);
        REQUIRE_FALSE(c->keys.empty());
        CHECK(CommandForControl(b.control) == b.commandId);

        // The control's track is the first (an input track with a plugin, so every
        // command is enabled); the selection starts on the other track.
        Fixture byControl;
        Fixture byKey;
        const std::uint32_t target = byControl.undo.Document().tracks[0].id;
        const std::uint32_t other = byControl.undo.Document().tracks[1].id;
        byControl.controller.Select(other);
        byKey.controller.Select(b.needsTrack ? target : other);
        if (b.needsTrack) {
            CHECK(byControl.controller.RunOn(target, b.commandId));
        } else {
            CHECK(byControl.controller.Commands().Run(b.commandId));
        }
        CHECK(byKey.controller.Commands().RunKey(c->keys.front()));
        CHECK(byControl.undo.Document() == byKey.undo.Document());
        CHECK(byControl.undo.UndoDepth() == byKey.undo.UndoDepth());
        CHECK(byControl.controller.SelectedTrack() == byKey.controller.SelectedTrack());
        CHECK(byControl.services.playing == byKey.services.playing);
        CHECK(byControl.services.paletteOpened == byKey.services.paletteOpened);
        CHECK(byControl.services.chooseCalls == byKey.services.chooseCalls);
        CHECK(byControl.services.editorCalls == byKey.services.editorCalls);
        CHECK(byControl.services.reloadCalls == byKey.services.reloadCalls);
    }
    CHECK(CommandForControl("no.such.control").empty());
}

TEST_CASE("knob and fader drags use the nudge keys' edit and are one undo step") {
    Fixture byDrag;
    Fixture byKey;
    const std::uint32_t id = byDrag.undo.Document().tracks[1].id;
    const float start = byDrag.undo.Document().FindTrack(id)->gainDb;
    byKey.controller.Select(id);
    byKey.controller.Commands().RunKey({kUp, kModShift});
    byDrag.controller.SetGain(id, start + 1.0f);
    CHECK(byDrag.undo.Document() == byKey.undo.Document());
    CHECK(byDrag.undo.UndoName() == byKey.undo.UndoName());

    // A drag sends many values; they merge into one step that undoes to the start.
    const auto depth = byDrag.undo.UndoDepth();
    for (int i = 0; i < 30; ++i) byDrag.controller.SetGain(id, start + 1.0f - 0.25f * static_cast<float>(i));
    CHECK(byDrag.undo.UndoDepth() == depth);
    byDrag.undo.Undo();
    CHECK(byDrag.undo.Document().FindTrack(id)->gainDb == start);

    Fixture pan;
    pan.controller.SetPan(id, -0.4f);
    pan.controller.SetPan(id, -0.5f);
    CHECK(pan.undo.Document().FindTrack(id)->pan == doctest::Approx(-0.5f));
    CHECK(pan.controller.RunOn(id, "track.pan_centre"));
    CHECK(pan.undo.Document().FindTrack(id)->pan == 0.0f);
    CHECK_FALSE(pan.controller.RunOn(9999, "track.mute")); // unknown track
}

TEST_CASE("patterns: F4 adds and selects one, Page Up/Down step through them, undo keeps the selection valid") {
    Fixture f;
    auto& cmds = f.controller.Commands();
    CHECK(f.controller.SelectedPattern() == 1);
    CHECK(cmds.RunKey({0x4000003Du, kModNone})); // F4
    CHECK(f.undo.Document().patterns.size() == 2);
    CHECK(f.controller.SelectedPattern() == 2);
    CHECK(cmds.RunKey({0x4000004Eu, kModNone})); // Page Down wraps to the first
    CHECK(f.controller.SelectedPattern() == 1);
    CHECK(cmds.RunKey({0x4000004Bu, kModNone})); // Page Up wraps to the last
    CHECK(f.controller.SelectedPattern() == 2);
    f.undo.Undo(); // pattern 2 goes away
    f.controller.FixSelection();
    CHECK(f.controller.SelectedPattern() == 1);
    f.controller.SelectPattern(99); // unknown: ignored
    CHECK(f.controller.SelectedPattern() == 1);
}

TEST_CASE("keys drive the controller") {
    Fixture f;
    auto& cmds = f.controller.Commands();
    const std::uint32_t first = f.undo.Document().tracks[0].id;
    const std::uint32_t second = f.undo.Document().tracks[1].id;

    CHECK(cmds.RunKey({kSpace, kModNone}));
    CHECK(f.services.playing);

    CHECK(cmds.RunKey({'m', kModNone}));
    CHECK(f.undo.Document().FindTrack(first)->muted);

    CHECK(cmds.RunKey({kDown, kModNone}));
    CHECK(f.controller.SelectedTrack() == second);
    CHECK(cmds.RunKey({kUp, kModShift}));
    CHECK(cmds.RunKey({kUp, kModShift}));
    CHECK(f.undo.Document().FindTrack(second)->gainDb == -4.0f);

    CHECK(cmds.RunKey({'z', kModCtrl})); // both nudges undo together
    CHECK(f.undo.Document().FindTrack(second)->gainDb == -6.0f);
    CHECK(cmds.RunKey({'y', kModCtrl}));
    CHECK(f.undo.Document().FindTrack(second)->gainDb == -4.0f);

    CHECK(cmds.RunKey({'k', kModCtrl}));
    CHECK(f.services.paletteOpened == 1);
    CHECK_FALSE(cmds.RunKey({'j', kModNone})); // unbound key
}

TEST_CASE("removing tracks keeps a sensible selection, and undo restores it") {
    Fixture f;
    auto& cmds = f.controller.Commands();
    REQUIRE(f.undo.Document().tracks.size() == 2);
    CHECK(cmds.Run("track.remove"));
    CHECK(f.undo.Document().tracks.size() == 1);
    CHECK(f.controller.SelectedTrack() == f.undo.Document().tracks[0].id);
    CHECK(cmds.Run("track.remove"));
    CHECK(f.undo.Document().tracks.empty());
    CHECK_FALSE(f.controller.SelectedTrack().has_value());
    CHECK_FALSE(cmds.Run("track.mute")); // disabled with no track
    CHECK(cmds.Run("edit.undo"));
    CHECK(f.controller.SelectedTrack().has_value());
}

TEST_CASE("insert commands act on the selected slot of the selected Mixer strip") {
    Fixture f;
    auto& cmds = f.controller.Commands();
    const std::uint32_t trackId = *f.controller.SelectedTrack();
    const std::uint32_t slotId = f.undo.Document().FindTrack(trackId)->inserts.at(0).id;
    // Adding selects the new slot; with none selected there's nothing to act on.
    CHECK(f.controller.SelectedInsert() == slotId);
    f.controller.SelectInsert(std::nullopt);
    CHECK_FALSE(cmds.Run("plugin.open_editor"));
    f.controller.SelectInsert(slotId);
    CHECK(cmds.Run("plugin.open_editor"));
    CHECK(f.services.editorCalls == 1);
    CHECK(f.services.lastSlot == slotId);
    CHECK(f.services.lastOwner == InsertOwner::ForTrack(trackId));
    CHECK(cmds.Run("plugin.reload"));
    f.services.needsReload = false;
    CHECK_FALSE(cmds.Run("plugin.reload"));
    CHECK(cmds.Run("insert.bypass"));
    CHECK(f.undo.Document().FindTrack(trackId)->inserts.at(0).bypass);
    CHECK(cmds.Run("insert.bypass"));
    CHECK_FALSE(f.undo.Document().FindTrack(trackId)->inserts.at(0).bypass);
    CHECK(cmds.Run("plugin.remove"));
    CHECK(f.undo.Document().FindTrack(trackId)->inserts.empty());
    CHECK_FALSE(cmds.Run("plugin.open_editor"));
    CHECK_FALSE(cmds.Run("insert.bypass"));
    CHECK(cmds.Run("plugin.choose"));
    CHECK(f.services.chooseCalls == 1);
    CHECK(f.services.lastOwner == InsertOwner::ForTrack(trackId));
}

TEST_CASE("inserts go to the selected bus or Master, after the selected slot") {
    FakeServices services;
    UndoStack undo;
    Controller controller{undo, services};
    controller.AddTrack();
    undo.Do(MakeAddBus(undo.Document()));
    const std::uint32_t busId = undo.Document().buses.at(0).id;

    controller.SelectOwner(InsertOwner::Master());
    CHECK(controller.SelectedOwner() == InsertOwner::Master());
    controller.AddInsert(EffectSlot("eq"));
    controller.AddInsert(EffectSlot("compressor"));
    REQUIRE(undo.Document().masterInserts.size() == 2);
    // The new slot is selected; adding again goes after it.
    const std::uint32_t eqId = undo.Document().masterInserts[0].id;
    controller.SelectInsert(eqId);
    controller.AddInsert(EffectSlot("compressor"));
    REQUIRE(undo.Document().masterInserts.size() == 3);
    CHECK(undo.Document().masterInserts[1].effect == "compressor");
    CHECK(controller.SelectedInsert() == undo.Document().masterInserts[1].id);
    CHECK(undo.UndoName() == "Add compressor to Master");

    controller.SelectOwner(InsertOwner::ForBus(busId));
    CHECK_FALSE(controller.SelectedInsert().has_value()); // a slot of another strip isn't "selected" here
    controller.AddInsert(EffectSlot("eq"));
    CHECK(undo.Document().FindBus(busId)->inserts.size() == 1);
    CHECK(controller.Commands().Run("plugin.choose"));
    CHECK(services.lastOwner == InsertOwner::ForBus(busId));

    // Selecting a channel (in the Rack, say) makes the Mixer follow it.
    controller.Select(undo.Document().tracks.at(0).id);
    CHECK(controller.SelectedOwner() == InsertOwner::ForTrack(undo.Document().tracks.at(0).id));
}

TEST_CASE("a full chain refuses more inserts") {
    FakeServices services;
    UndoStack undo;
    Controller controller{undo, services};
    controller.AddTrack();
    for (std::size_t i = 0; i < kMaxInserts; ++i) controller.AddInsert(EffectSlot("eq"));
    const std::uint32_t id = *controller.SelectedTrack();
    CHECK(undo.Document().FindTrack(id)->inserts.size() == kMaxInserts);
    CHECK_FALSE(controller.Commands().Run("plugin.choose"));
    controller.AddInsert(EffectSlot("eq"));
    CHECK(undo.Document().FindTrack(id)->inserts.size() == kMaxInserts);
}

TEST_CASE("adding an instrument channel names it after the instrument, in one undo step") {
    FakeServices services;
    UndoStack undo;
    Controller controller{undo, services};
    controller.AddTrack();
    const PluginRef synth{"/p/synth.clap", "com.test.synth", "Synth"};
    controller.AddInstrumentChannel(synth);
    controller.AddInstrumentChannel(synth);
    const auto& tracks = undo.Document().tracks;
    REQUIRE(tracks.size() == 3);
    CHECK(tracks[1].name == "Synth");
    CHECK(tracks[2].name == "Synth 2");
    CHECK(tracks[2].instrument == synth);
    CHECK(controller.SelectedTrack() == tracks[2].id);
    CHECK(undo.UndoName() == "Add Synth 2");
    undo.Undo();
    CHECK(undo.Document().tracks.size() == 2);
}

TEST_CASE("instrument commands are enabled only when they apply, and leave the insert alone") {
    Fixture f;
    auto& cmds = f.controller.Commands();
    CHECK(cmds.Run("instrument.open_editor"));
    CHECK(f.services.instrumentEditor == 1);
    CHECK(f.services.editorCalls == 0);
    CHECK(cmds.Run("instrument.reload"));
    CHECK(f.services.instrumentReload == 1);
    CHECK(cmds.Run("instrument.remove"));
    const Track& t = *f.undo.Document().FindTrack(*f.controller.SelectedTrack());
    CHECK_FALSE(t.instrument.has_value());
    CHECK(t.inserts.size() == 1);
    CHECK_FALSE(cmds.Run("instrument.open_editor"));
    CHECK_FALSE(cmds.Run("instrument.remove"));
    CHECK(cmds.Run("instrument.choose"));
    CHECK(f.services.instrumentChoose == 1);
    CHECK(f.services.chooseCalls == 0);
}

} // TEST_SUITE

TEST_SUITE("model/CommandScopes") {

TEST_CASE("a key can mean one thing in the Playlist and another everywhere else") {
    CommandRegistry r;
    int global = 0, playlist = 0;
    bool playlistEnabled = true;
    const KeyChord p{static_cast<std::uint32_t>('p'), kModNone};
    REQUIRE(r.Add({"plugin.choose", "Add plugin", {p}, false, nullptr, [&] { ++global; }}));
    Command draw{"playlist.tool_draw", "Draw tool", {p}, false, [&] { return playlistEnabled; }, [&] { ++playlist; }};
    draw.scope = CommandScope::Playlist;
    REQUIRE(r.Add(draw));                                     // same key, other scope: allowed
    Command again = draw;
    again.id = "playlist.other";
    CHECK_FALSE(r.Add(again));                                // same key, same scope: refused
    CHECK(r.RunKey(p));                                       // no focus: global
    CHECK(global == 1);
    CHECK(r.RunKey(p, CommandScope::Playlist));               // Playlist focus: the tool
    CHECK(playlist == 1);
    CHECK(r.FindByKey(p, CommandScope::Playlist)->id == "playlist.tool_draw");
    CHECK(r.FindByKey(p)->id == "plugin.choose");
    playlistEnabled = false;                                  // disabled in the Playlist: falls through
    CHECK(r.RunKey(p, CommandScope::Playlist));
    CHECK(global == 2);
}

TEST_CASE("the controller's Playlist commands use FL Studio's keys in the Playlist scope") {
    UndoStack undo;
    FakeServices services;
    Controller c(undo, services);
    const std::pair<const char*, char> tools[] = {{"playlist.tool_draw", 'p'}, {"playlist.tool_paint", 'b'}, {"playlist.tool_delete", 'd'},
                                                  {"playlist.tool_mute", 't'}, {"playlist.tool_slice", 'c'}, {"playlist.tool_select", 'e'},
                                                  {"playlist.tool_zoom", 'z'}};
    for (const auto& [id, key] : tools) {
        CAPTURE(id);
        const Command* cmd = c.Commands().Find(id);
        REQUIRE(cmd != nullptr);
        CHECK(cmd->scope == CommandScope::Playlist);
        CHECK(c.Commands().FindByKey({static_cast<std::uint32_t>(key), kModNone}, CommandScope::Playlist) == cmd);
    }
    CHECK(c.Commands().FindByKey({static_cast<std::uint32_t>('b'), kModCtrl}, CommandScope::Playlist)->id == "playlist.duplicate");
    CHECK(c.Commands().FindByKey({static_cast<std::uint32_t>('v'), kModCtrl}, CommandScope::Playlist)->id == "playlist.paste");
    CHECK(c.Commands().FindByKey({static_cast<std::uint32_t>('a'), kModCtrl}, CommandScope::PianoRoll)->id == "notes.select_all");
    CHECK(c.Commands().FindByKey({static_cast<std::uint32_t>('b'), kModCtrl}, CommandScope::PianoRoll)->id == "notes.duplicate");
    CHECK(c.Commands().FindByKey({0x7Fu, kModNone}, CommandScope::PianoRoll)->id == "notes.delete");
}

} // TEST_SUITE
