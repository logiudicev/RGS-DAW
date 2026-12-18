// Automation clips in the model: the curve, adding and editing them, and the file.

#include "rgsdaw/model/Edits.h"
#include "rgsdaw/model/ProjectFile.h"

#include <doctest/doctest.h>

using namespace rgsdaw::model;

namespace {
Project Song() {
    Project p;
    Track t;
    t.id = 1;
    t.name = "Lead";
    InsertSlot eq;
    eq.id = 5;
    eq.effect = "eq";
    t.inserts = {eq};
    p.tracks = {t};
    p.nextTrackId = 2;
    p.nextInsertId = 6;
    MixerBus b;
    b.id = 3;
    b.name = "Drums";
    p.buses = {b};
    p.nextBusId = 4;
    p.nextClipId = 1;
    return p;
}

Clip AutomationClip(AutomationTarget target, std::uint32_t id, std::vector<AutomationPoint> points, std::string param = {}) {
    Clip c;
    c.kind = ClipKind::Automation;
    c.lane = 2;
    c.startBeat = 4.0;
    c.lengthBeats = 8.0;
    c.automation = Automation{target, id, std::move(param), std::move(points)};
    return c;
}
} // namespace

TEST_CASE("automation curve: straight between points, ends held") {
    const Automation a{AutomationTarget::ChannelVolume, 1, {}, {{0.0, 0.2f}, {4.0, 0.6f}, {6.0, 0.6f}, {8.0, 0.0f}}};
    CHECK(AutomationValueAt(a, -1.0) == doctest::Approx(0.2f));
    CHECK(AutomationValueAt(a, 0.0) == doctest::Approx(0.2f));
    CHECK(AutomationValueAt(a, 2.0) == doctest::Approx(0.4f));
    CHECK(AutomationValueAt(a, 5.0) == doctest::Approx(0.6f));
    CHECK(AutomationValueAt(a, 7.0) == doctest::Approx(0.3f));
    CHECK(AutomationValueAt(a, 20.0) == doctest::Approx(0.0f));
    // Two points at one beat: a jump.
    const Automation jump{AutomationTarget::ChannelPan, 1, {}, {{0.0, 0.0f}, {2.0, 0.0f}, {2.0, 1.0f}}};
    CHECK(AutomationValueAt(jump, 1.99) == doctest::Approx(0.0f));
    CHECK(AutomationValueAt(jump, 2.01) == doctest::Approx(1.0f));
}

TEST_CASE("automation clips: added when what they move exists; undo") {
    Project p = Song();
    const Project before = p;
    auto add = MakeAddClip(p, AutomationClip(AutomationTarget::ChannelVolume, 1, {{0.0, 0.5f}, {8.0, 1.0f}}));
    REQUIRE(add != nullptr);
    add->Apply(p);
    REQUIRE(p.clips.size() == 1);
    CHECK(p.clips[0].kind == ClipKind::Automation);
    add->Revert(p);
    CHECK(p == before);

    CHECK(MakeAddClip(p, AutomationClip(AutomationTarget::ChannelVolume, 9, {{0.0, 0.5f}})) == nullptr); // no channel 9
    CHECK(MakeAddClip(p, AutomationClip(AutomationTarget::BusPan, 3, {{0.0, 0.5f}})) != nullptr);
    CHECK(MakeAddClip(p, AutomationClip(AutomationTarget::MasterVolume, 0, {{0.0, 0.5f}})) != nullptr);
    CHECK(MakeAddClip(p, AutomationClip(AutomationTarget::EffectParam, 5, {{0.0, 0.5f}}, "low_gain")) != nullptr);
    CHECK(MakeAddClip(p, AutomationClip(AutomationTarget::EffectParam, 5, {{0.0, 0.5f}})) == nullptr);           // which parameter?
    CHECK(MakeAddClip(p, AutomationClip(AutomationTarget::ChannelVolume, 1, {})) == nullptr);                    // no points
    CHECK(MakeAddClip(p, AutomationClip(AutomationTarget::ChannelVolume, 1, {{2.0, 0.5f}, {1.0, 0.5f}})) == nullptr); // out of order
    CHECK(MakeAddClip(p, AutomationClip(AutomationTarget::ChannelVolume, 1, {{0.0, 1.5f}})) == nullptr);         // out of range
}

TEST_CASE("automation points: edited, merged while dragging, undone") {
    Project p = Song();
    MakeAddClip(p, AutomationClip(AutomationTarget::ChannelPan, 1, {{0.0, 0.5f}, {8.0, 0.5f}}))->Apply(p);
    const std::uint32_t id = p.clips[0].id;
    const Project before = p;
    auto e = MakeSetAutomationPoints(p, id, {{0.0, 0.5f}, {4.0, 1.0f}, {8.0, 0.5f}}, "drag-1");
    REQUIRE(e != nullptr);
    e->Apply(p);
    CHECK(p.clips[0].automation->points.size() == 3);
    e->Revert(p);
    CHECK(p == before);
    CHECK(MakeSetAutomationPoints(p, id, {{0.0, 0.5f}, {8.0, 0.5f}}) == nullptr); // unchanged
    CHECK(MakeSetAutomationPoints(p, id, {}) == nullptr);
    CHECK(MakeSetAutomationPoints(p, 999, {{0.0, 0.5f}}) == nullptr);
}

TEST_CASE("automation file: clips save and load; bad ones are reported at their path") {
    Project p = Song();
    MakeAddClip(p, AutomationClip(AutomationTarget::ChannelVolume, 1, {{0.0, 0.25f}, {8.0, 0.75f}}))->Apply(p);
    MakeAddClip(p, AutomationClip(AutomationTarget::MasterVolume, 0, {{0.0, 0.5f}}))->Apply(p);
    MakeAddClip(p, AutomationClip(AutomationTarget::EffectParam, 5, {{0.0, 0.1f}, {2.0, 0.9f}}, "low_gain"))->Apply(p);
    const auto loaded = ParseProjectJson(WriteProjectJson(p));
    REQUIRE(loaded.Ok());
    REQUIRE(loaded.project->clips.size() == 3);
    CHECK(loaded.project->clips == p.clips);

    std::string text = WriteProjectJson(p);
    const auto at = text.find("channel-volume");
    REQUIRE(at != std::string::npos);
    text.replace(at, std::string("channel-volume").size(), "channel-loudness");
    const auto bad = ParseProjectJson(text);
    REQUIRE_FALSE(bad.Ok());
    CHECK(bad.errors.front().path == "/clips/0/automation/target");

    std::string text2 = WriteProjectJson(p);
    const auto pts = text2.find("0.75");
    REQUIRE(pts != std::string::npos);
    text2.replace(pts, 4, "1.75");
    const auto bad2 = ParseProjectJson(text2);
    REQUIRE_FALSE(bad2.Ok());
    CHECK(bad2.errors.front().path == "/clips/0/automation/points/1");
}

TEST_CASE("create automation clip: flat at the control's value, on a new track, over the loop or the song") {
    Project p = Song();
    // Nothing on the Playlist: track 1 (lane 0), the song's default span.
    auto [start, length] = AutomationClipSpan(p);
    CHECK(start == 0.0);
    CHECK(length > 0.0);
    auto edit = MakeAddAutomationClip(p, AutomationTarget::ChannelVolume, 1, {}, 0.75f, 0.0, 16.0);
    REQUIRE(edit != nullptr);
    CHECK(edit->Name() == "Create automation clip");
    const std::uint32_t id = p.nextClipId;
    const Project before = p;
    edit->Apply(p);
    const Clip* c = p.FindClip(id);
    REQUIRE(c != nullptr);
    CHECK(c->lane == 0);
    CHECK(c->kind == ClipKind::Automation);
    CHECK(c->automation->points == std::vector<AutomationPoint>{{0.0, 0.75f}, {16.0, 0.75f}});
    // The next one goes below it; Master needs no id.
    auto master = MakeAddAutomationClip(p, AutomationTarget::MasterVolume, 77, {}, 2.0f, 4.0, 8.0);
    REQUIRE(master != nullptr);
    master->Apply(p);
    const Clip* m = p.FindClip(id + 1);
    REQUIRE(m != nullptr);
    CHECK(m->lane == 1);
    CHECK(m->automation->id == 0);
    CHECK(m->automation->points.front().value == 1.0f); // clamped
    // Loop on: the loop's span.
    p.markers.loop = true;
    p.markers.loopStartBeat = 8.0;
    p.markers.loopEndBeat = 12.0;
    CHECK(AutomationClipSpan(p) == std::pair<double, double>{8.0, 4.0});
    // Refused: a target that isn't there, a plugin's parameter id missing, no length.
    CHECK(MakeAddAutomationClip(p, AutomationTarget::BusPan, 99, {}, 0.5f, 0.0, 4.0) == nullptr);
    CHECK(MakeAddAutomationClip(p, AutomationTarget::EffectParam, 5, {}, 0.5f, 0.0, 4.0) == nullptr);
    CHECK(MakeAddAutomationClip(p, AutomationTarget::ChannelPan, 1, {}, 0.5f, 0.0, 0.0) == nullptr);
    CHECK(MakeAddAutomationClip(p, AutomationTarget::EffectParam, 5, "output", 0.5f, 0.0, 4.0) != nullptr);
    master->Revert(p);
    edit->Revert(p);
    p.markers = before.markers;
    CHECK(p == before);
}

TEST_CASE("automation point edits: move between neighbours, insert in order, never remove the last") {
    const std::vector<AutomationPoint> pts{{0.0, 0.2f}, {4.0, 0.8f}, {8.0, 0.5f}};
    auto moved = MoveAutomationPoint(pts, 1, 9.0, 1.5f);
    CHECK(moved[1].beat == 8.0); // stops at the next point
    CHECK(moved[1].value == 1.0f);
    moved = MoveAutomationPoint(pts, 1, -3.0, -1.0f);
    CHECK(moved[1].beat == 0.0);
    CHECK(moved[1].value == 0.0f);
    moved = MoveAutomationPoint(pts, 2, 12.0, 0.4f); // the last can go later
    CHECK(moved[2].beat == 12.0);
    moved = MoveAutomationPoint(pts, 0, 2.0, 0.3f); // the first can move right, up to the next
    CHECK(moved[0].beat == 2.0);
    CHECK(MoveAutomationPoint(pts, 7, 1.0, 0.1f) == pts);
    CHECK(ValidAutomationPoints(MoveAutomationPoint(pts, 1, 6.0, 0.4f)));

    auto [ins, at] = InsertAutomationPoint(pts, 6.0, 0.9f);
    CHECK(at == 2);
    CHECK(ins.size() == 4);
    CHECK(ins[2] == AutomationPoint{6.0, 0.9f});
    CHECK(ValidAutomationPoints(ins));
    auto [step, at2] = InsertAutomationPoint(pts, 4.0, 0.1f); // same beat: after, a step
    CHECK(at2 == 2);
    CHECK(step[1].value == 0.8f);
    CHECK(step[2].value == 0.1f);
    CHECK(AutomationValueAt(Automation{AutomationTarget::MasterVolume, 0, {}, step}, 4.0001) == doctest::Approx(0.1f).epsilon(0.01));

    auto removed = RemoveAutomationPoint(pts, 1);
    CHECK(removed == std::vector<AutomationPoint>{{0.0, 0.2f}, {8.0, 0.5f}});
    const std::vector<AutomationPoint> one{{0.0, 0.3f}};
    CHECK(RemoveAutomationPoint(one, 0) == one);
}

TEST_CASE("plugin parameters: an effect plugin's and an instrument's, by their ids; saved and loaded") {
    Project p = Song();
    // A plugin on the channel's insert chain, and a plugin instrument.
    InsertSlot plug;
    plug.id = 6;
    plug.plugin = PluginRef{"/x/a.clap", "com.x.verb", "Verb"};
    p.tracks[0].inserts.push_back(plug);
    p.nextInsertId = 7;
    CHECK(AutomationTargetExists(p, Automation{AutomationTarget::EffectParam, 6, "1234", {}}));
    CHECK_FALSE(AutomationTargetExists(p, Automation{AutomationTarget::EffectParam, 6, "", {}}));
    // No instrument on the channel yet: nothing to automate.
    CHECK_FALSE(AutomationTargetExists(p, Automation{AutomationTarget::InstrumentParam, 1, "3", {}}));
    CHECK(MakeAddAutomationClip(p, AutomationTarget::InstrumentParam, 1, "3", 0.5f, 0.0, 4.0) == nullptr);
    p.tracks[0].instrument = PluginRef{"/x/s.clap", "com.x.synth", "Synth"};
    CHECK(AutomationTargetExists(p, Automation{AutomationTarget::InstrumentParam, 1, "3", {}}));
    CHECK_FALSE(AutomationTargetExists(p, Automation{AutomationTarget::InstrumentParam, 9, "3", {}}));
    MakeAddAutomationClip(p, AutomationTarget::InstrumentParam, 1, "3", 0.5f, 0.0, 4.0)->Apply(p);
    MakeAddAutomationClip(p, AutomationTarget::EffectParam, 6, "1234", 0.2f, 4.0, 4.0)->Apply(p);
    const std::string text = WriteProjectJson(p);
    CHECK(text.find("instrument-param") != std::string::npos);
    const auto loaded = ParseProjectJson(text);
    REQUIRE(loaded.Ok());
    CHECK(loaded.project->clips == p.clips);
    CHECK(loaded.project->clips[0].automation->param == "3");
}

TEST_CASE("swing: the Channel Rack's knob and a channel's mix; edits, undo and the file") {
    Project p = Song();
    const Project before = p;
    auto set = MakeSetSwing(p, 0.354f);
    REQUIRE(set != nullptr);
    set->Apply(p);
    CHECK(p.swing == doctest::Approx(0.35f)); // whole percents
    CHECK(set->Name() == "Set swing to 35%");
    CHECK(MakeSetSwing(p, 0.35f) == nullptr); // no change
    CHECK(MakeSetSwing(p, 7.0f) != nullptr);  // clamped to 100%
    auto mix = MakeSetSwingMix(p, 1, 0.25f);
    REQUIRE(mix != nullptr);
    mix->Apply(p);
    CHECK(p.tracks[0].swingMix == 0.25f);
    CHECK(MakeSetSwingMix(p, 99, 0.5f) == nullptr);
    const auto loaded = ParseProjectJson(WriteProjectJson(p));
    REQUIRE(loaded.Ok());
    CHECK(loaded.project->swing == p.swing);
    CHECK(loaded.project->tracks[0].swingMix == 0.25f);
    mix->Revert(p);
    set->Revert(p);
    CHECK(p == before);
    // Straight songs don't write either field.
    const std::string plain = WriteProjectJson(before);
    CHECK(plain.find("swing") == std::string::npos);
}
