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
