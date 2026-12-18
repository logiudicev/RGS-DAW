// Multi-output instruments in the model: routing a drum plugin's outputs to
// Mixer buses (one at a time, or all at once to new inserts), undo, what
// removing a bus or changing the instrument does, and saving it.

#include "rgsdaw/model/Edits.h"
#include "rgsdaw/model/ProjectFile.h"
#include "rgsdaw/model/UndoStack.h"

#include <doctest/doctest.h>

#include <algorithm>

using namespace rgsdaw::model;

namespace {

const std::vector<std::string> kKitOutputs{"Kick", "Snare", "Tom 1", "Tom 2", "Hats", "Ride", "OH", "Room"};

// A drum channel (id 1, an instrument plugin, into the Drums stem bus) and a
// plain channel (id 2).
Project Base() {
    Project p;
    Track kit;
    kit.id = 1;
    kit.name = "Drums";
    kit.color = 5;
    kit.instrument = PluginRef{"/plugins/kit.clap", "com.example.kit", "Kit"};
    Track plain;
    plain.id = 2;
    plain.name = "Tone";
    p.tracks = {kit, plain};
    p.nextTrackId = 3;
    MixerBus stem;
    stem.id = 1;
    stem.name = "Drums stem";
    stem.stem = rgsdaw::songfile::StemBus::Drums;
    p.buses = {stem};
    p.nextBusId = 2;
    p.tracks[0].outputBus = 1;
    return p;
}

const OutputRoute* RouteOf(const Project& p, std::uint32_t output) {
    const auto& routes = p.FindTrack(1)->outputRoutes;
    const auto it = std::find_if(routes.begin(), routes.end(), [&](const OutputRoute& r) { return r.output == output; });
    return it == routes.end() ? nullptr : &*it;
}

} // namespace

TEST_SUITE("model/OutputRoutes") {

TEST_CASE("Route outputs to inserts: a bus per output, named after the port, going where the channel goes") {
    const Project before = Base();
    UndoStack undo(before);
    undo.Do(MakeRouteOutputsToInserts(before, 1, kKitOutputs));
    const Project& p = undo.Document();
    REQUIRE(p.buses.size() == 1 + kKitOutputs.size());
    for (std::uint32_t o = 0; o < kKitOutputs.size(); ++o) {
        CAPTURE(o);
        const OutputRoute* r = RouteOf(p, o);
        REQUIRE(r != nullptr);
        CHECK(r->name == kKitOutputs[o]);
        const MixerBus* bus = p.FindBus(r->bus);
        REQUIRE(bus != nullptr);
        CHECK(bus->name == kKitOutputs[o]);
        CHECK(bus->color == 5);        // the channel's colour
        CHECK(bus->outputBus == 1);    // into the Drums stem, like the channel
        CHECK_FALSE(bus->stem.has_value());
    }
    // Every new bus feeds the stem bus, so the whole kit still exports as drums.
    for (const OutputRoute& r : p.FindTrack(1)->outputRoutes) CHECK(p.BusReaches(r.bus, 1));
    // One step, undone exactly.
    CHECK(undo.UndoDepth() == 1);
    undo.Undo();
    CHECK(undo.Document() == before);
}

TEST_CASE("routing again only adds inserts for outputs that have none; all routed means nothing to do") {
    UndoStack undo(Base());
    undo.Do(MakeSetOutputRoute(undo.Document(), 1, 2, "Tom 1", 1)); // Tom 1 straight to the stem bus
    undo.Do(MakeRouteOutputsToInserts(undo.Document(), 1, kKitOutputs));
    const Project& p = undo.Document();
    CHECK(p.buses.size() == 1 + 7); // not one for Tom 1
    CHECK(RouteOf(p, 2)->bus == 1);
    CHECK(MakeRouteOutputsToInserts(p, 1, kKitOutputs) == nullptr);
}

TEST_CASE("one output at a time: route, re-route, back to the main output - each undoable") {
    const Project start = Base();
    UndoStack undo(start);
    undo.Do(MakeSetOutputRoute(start, 1, 6, "OH", kMasterBus));
    REQUIRE(RouteOf(undo.Document(), 6) != nullptr);
    CHECK(RouteOf(undo.Document(), 6)->bus == kMasterBus);
    undo.Do(MakeSetOutputRoute(undo.Document(), 1, 6, "OH", 1));
    CHECK(RouteOf(undo.Document(), 6)->bus == 1);
    undo.Do(MakeSetOutputRoute(undo.Document(), 1, 6, "OH", std::nullopt));
    CHECK(RouteOf(undo.Document(), 6) == nullptr); // plays through the main output again
    CHECK(undo.UndoDepth() == 3);
    undo.Undo();
    CHECK(RouteOf(undo.Document(), 6)->bus == 1);
    undo.Undo();
    CHECK(RouteOf(undo.Document(), 6)->bus == kMasterBus);
    undo.Undo();
    CHECK(undo.Document() == start);
}

TEST_CASE("routing that can't apply changes nothing") {
    const Project p = Base();
    CHECK(MakeSetOutputRoute(p, 1, 0, "Kick", 99) == nullptr);                  // no such bus
    CHECK(MakeSetOutputRoute(p, 2, 0, "Kick", 1) == nullptr);                   // not an instrument
    CHECK(MakeSetOutputRoute(p, 1, kMaxInstrumentOutputs, "x", 1) == nullptr);  // past the last output
    CHECK(MakeSetOutputRoute(p, 1, 0, "Kick", std::nullopt) == nullptr);        // isn't routed
    CHECK(MakeRouteOutputsToInserts(p, 2, kKitOutputs) == nullptr);
    CHECK(MakeRouteOutputsToInserts(p, 1, {}) == nullptr);
}

TEST_CASE("removing a bus sends its outputs back through the channel's main output") {
    UndoStack undo(Base());
    undo.Do(MakeRouteOutputsToInserts(undo.Document(), 1, kKitOutputs));
    const std::uint32_t snareBus = RouteOf(undo.Document(), 1)->bus;
    undo.Do(MakeRemoveBus(undo.Document(), snareBus));
    CHECK(RouteOf(undo.Document(), 1) == nullptr);
    CHECK(RouteOf(undo.Document(), 0) != nullptr); // the others stay
    undo.Undo();
    REQUIRE(RouteOf(undo.Document(), 1) != nullptr);
    CHECK(RouteOf(undo.Document(), 1)->bus == snareBus);
}

TEST_CASE("another instrument (or the sampler) clears the old one's routes; undo brings them back") {
    UndoStack undo(Base());
    undo.Do(MakeRouteOutputsToInserts(undo.Document(), 1, kKitOutputs));
    const Project routed = undo.Document();
    undo.Do(MakeSetInstrument(routed, 1, PluginRef{"/plugins/other.clap", "com.example.other", "Other"}));
    CHECK(undo.Document().FindTrack(1)->outputRoutes.empty());
    CHECK(undo.Document().buses.size() == routed.buses.size()); // the inserts stay, as in FL Studio
    undo.Undo();
    CHECK(undo.Document() == routed);
}

TEST_CASE("routes round-trip through project.json; bad ones are reported at their paths") {
    UndoStack undo(Base());
    undo.Do(MakeRouteOutputsToInserts(undo.Document(), 1, kKitOutputs));
    undo.Do(MakeSetOutputRoute(undo.Document(), 1, 7, "Room", kMasterBus));
    const Project& p = undo.Document();
    const std::string json = WriteProjectJson(p);
    const auto loaded = ParseProjectJson(json);
    REQUIRE_MESSAGE(loaded.Ok(), (loaded.errors.empty() ? "" : loaded.errors[0].path + " " + loaded.errors[0].message));
    CHECK(*loaded.project == p);
    CHECK(json.find(R"("name": "Snare")") != std::string::npos);

    const auto hasError = [](const ProjectLoadResult& r, const std::string& path) {
        return std::any_of(r.errors.begin(), r.errors.end(), [&](const ProjectError& e) { return e.path == path; });
    };
    // A route to a bus that isn't there.
    Project broken = p;
    broken.tracks[0].outputRoutes[0].bus = 999;
    CHECK(hasError(ParseProjectJson(WriteProjectJson(broken)), "/tracks/0/outputRoutes/0/bus"));
    // Routes on a channel with no instrument.
    Project plain = Base();
    plain.tracks[1].outputRoutes = {{0, "Kick", kMasterBus}};
    CHECK(hasError(ParseProjectJson(WriteProjectJson(plain)), "/tracks/1/outputRoutes"));
    // The same output twice.
    Project twice = Base();
    twice.tracks[0].outputRoutes = {{3, "Tom 2", kMasterBus}, {3, "Tom 2", 1}};
    CHECK(hasError(ParseProjectJson(WriteProjectJson(twice)), "/tracks/0/outputRoutes/1/output"));
}

} // TEST_SUITE
