// Reamp printing (render/Print.h): a channel's clips through its effects only,
// lined up with the timeline whatever the chain's latency, pre-fader, with the
// tail. And the guitar helper edits: print a channel, add a double.

#include "Print.h"

#include "rgsdaw/dsp/Effect.h"
#include "rgsdaw/model/Edits.h"

#include <doctest/doctest.h>

#include <cmath>
#include <memory>

using namespace rgsdaw;
using namespace rgsdaw::app;

namespace {

constexpr double kRate = 48000.0;
constexpr double kPi = 3.14159265358979323846;

// Halves the sound: an "amp" whose effect is easy to check.
class Half final : public audio::InsertProcessor {
public:
    void Process(float* left, float* right, std::uint32_t frames) noexcept override {
        for (std::uint32_t i = 0; i < frames; ++i) {
            left[i] *= 0.5f;
            right[i] *= 0.5f;
        }
    }
};

// A sandboxed plugin: exactly one export block late.
class OneBlockLate final : public audio::InsertProcessor {
public:
    void Process(float* left, float* right, std::uint32_t frames) noexcept override {
        for (std::uint32_t i = 0; i < frames; ++i) {
            std::swap(left[i], ringL_[pos_]);
            std::swap(right[i], ringR_[pos_]);
            pos_ = (pos_ + 1) % ringL_.size();
        }
    }
    std::uint32_t LatencyAt(std::uint32_t) const noexcept override { return kStemExportBlockFrames; }

private:
    std::vector<float> ringL_ = std::vector<float>(kStemExportBlockFrames, 0.0f);
    std::vector<float> ringR_ = std::vector<float>(kStemExportBlockFrames, 0.0f);
    std::size_t pos_ = 0;
};

// The DI: 2.5 s of a 440 Hz sine at half scale, mono.
std::shared_ptr<const audio::Clip> DiTake() {
    auto clip = std::make_shared<audio::Clip>();
    clip->left.resize(static_cast<std::size_t>(2.5 * kRate));
    for (std::size_t i = 0; i < clip->left.size(); ++i) {
        clip->left[i] = 0.5f * static_cast<float>(std::sin(2.0 * kPi * 440.0 * static_cast<double>(i) / kRate));
    }
    return clip;
}

StemExportSources Sources() {
    StemExportSources s;
    s.processors = [] {
        MixProcessors m;
        m.insert = [](model::InsertOwner, const model::InsertSlot& slot) -> std::shared_ptr<audio::InsertProcessor> {
            if (slot.effect == "half") return std::make_shared<Half>();
            if (slot.effect == "late") return std::make_shared<OneBlockLate>();
            auto fx = dsp::CreateEffect(slot.effect);
            if (!fx) return nullptr;
            const auto params = fx->Params();
            for (std::size_t i = 0; i < params.size(); ++i) fx->SetParam(i, slot.Param(params[i].id, params[i].def));
            fx->Prepare(kRate, 2048);
            return std::shared_ptr<audio::InsertProcessor>(std::move(fx));
        };
        return m;
    };
    const auto di = DiTake();
    s.take = [di](const std::string& file) -> std::shared_ptr<const audio::Clip> { return file == "takes/di.wav" ? di : nullptr; };
    return s;
}

model::InsertSlot Effect(std::uint32_t id, const char* type) {
    model::InsertSlot slot;
    slot.id = id;
    slot.effect = type;
    return slot;
}

// A guitar DI on beats 4-8 (2 s at 120 BPM), through `inserts`.
model::Project Song(std::vector<model::InsertSlot> inserts) {
    model::Project p;
    p.tempo = 120.0;
    model::Track gtr;
    gtr.id = 1;
    gtr.name = "Guitar DI";
    gtr.source = model::TrackSource::Input;
    gtr.take = "takes/di.wav";
    gtr.inserts = std::move(inserts);
    p.tracks = {gtr};
    p.nextTrackId = 2;
    p.nextInsertId = 20;
    model::Clip c;
    c.id = 1;
    c.lane = 0;
    c.kind = model::ClipKind::Audio;
    c.trackId = 1;
    c.startBeat = 4.0;
    c.lengthBeats = 4.0;
    p.clips = {c};
    p.nextClipId = 2;
    return p;
}

double Rms(const std::vector<float>& v, std::size_t from, std::size_t to) {
    double sum = 0.0;
    for (std::size_t i = from; i < to; ++i) sum += static_cast<double>(v[i]) * static_cast<double>(v[i]);
    return std::sqrt(sum / static_cast<double>(to - from));
}

} // namespace

TEST_CASE("print: the channel's clips through its effects, from the first clip, the clips' length") {
    const PrintResult dry = PrintTrack(Song({}), 1, {}, Sources());
    REQUIRE(dry.ok);
    CHECK(dry.startBeat == doctest::Approx(4.0));
    CHECK(dry.partBeats == doctest::Approx(4.0));
    CHECK(dry.lengthBeats == doctest::Approx(4.0)); // no tail: the clip is the part
    CHECK(dry.left.size() == static_cast<std::size_t>(2.0 * kRate)); // no effects, no tail
    CHECK(Rms(dry.left, 0, 4800) > 0.1);                              // sound from the very start

    const PrintResult amp = PrintTrack(Song({Effect(5, "half")}), 1, {}, Sources());
    REQUIRE(amp.ok);
    REQUIRE(amp.left.size() == dry.left.size());
    for (std::size_t i = 0; i < 48000; i += 997) CHECK(amp.left[i] == doctest::Approx(dry.left[i] * 0.5f).epsilon(1e-4));
}

TEST_CASE("print: a late plugin in the chain doesn't shift the print") {
    const PrintResult onTime = PrintTrack(Song({Effect(5, "half")}), 1, {}, Sources());
    const PrintResult late = PrintTrack(Song({Effect(4, "late"), Effect(5, "half")}), 1, {}, Sources());
    REQUIRE(onTime.ok);
    REQUIRE(late.ok);
    REQUIRE(late.left.size() == onTime.left.size());
    float worst = 0.0f;
    for (std::size_t i = 0; i < late.left.size() - 64; ++i) worst = std::max(worst, std::fabs(late.left[i] - onTime.left[i]));
    CHECK(worst < 1e-5f);
}

TEST_CASE("print: pre-fader; fader, pan, mute, sends, buses and Master don't touch it") {
    model::Project plain = Song({Effect(5, "half")});
    model::Project busy = plain;
    model::Track& t = busy.tracks[0];
    t.gainDb = -12.0f;
    t.pan = 0.8f;
    t.muted = true; // a muted DI still prints
    model::MixerBus bus;
    bus.id = 7;
    bus.name = "Guitars";
    bus.inserts = {Effect(8, "half")};
    busy.buses = {bus};
    busy.nextBusId = 8;
    t.outputBus = 7;
    busy.masterInserts = {Effect(9, "half")};
    busy.masterGainDb = -20.0f;
    const PrintResult a = PrintTrack(plain, 1, {}, Sources());
    const PrintResult b = PrintTrack(busy, 1, {}, Sources());
    REQUIRE(a.ok);
    REQUIRE(b.ok);
    REQUIRE(a.left.size() == b.left.size());
    for (std::size_t i = 0; i < a.left.size(); i += 1009) {
        CHECK(b.left[i] == doctest::Approx(a.left[i]).epsilon(1e-5));
        CHECK(b.right[i] == doctest::Approx(a.right[i]).epsilon(1e-5));
    }
}

TEST_CASE("print: an effect's tail is kept past the clips") {
    model::InsertSlot verb = Effect(5, "reverb");
    verb.SetParam("decay", 1500.0f);
    verb.SetParam("mix", 50.0f);
    const PrintResult wet = PrintTrack(Song({verb}), 1, {}, Sources());
    REQUIRE(wet.ok);
    const auto body = static_cast<std::size_t>(2.0 * kRate);
    REQUIRE(wet.left.size() > body + static_cast<std::size_t>(0.3 * kRate));
    CHECK(Rms(wet.left, body + 2400, body + 7200) > 1e-3); // ringing on after the DI stopped
    CHECK(wet.partBeats == doctest::Approx(4.0));
    // The clip covers the tail, so playing the print rings on like the live chain.
    const double fileBeats = static_cast<double>(wet.left.size()) / kRate * 2.0; // 120 BPM: 2 beats a second
    CHECK(wet.lengthBeats == doctest::Approx(fileBeats).epsilon(1e-3));
    CHECK(wet.lengthBeats > 4.5);
}

TEST_CASE("print: nothing to print says why") {
    model::Project p = Song({});
    p.clips.clear();
    const PrintResult r = PrintTrack(p, 1, {}, Sources());
    CHECK_FALSE(r.ok);
    CHECK(r.error.find("no audio clips") != std::string::npos);
    CHECK_FALSE(PrintTrack(p, 99, {}, Sources()).ok);
}

TEST_CASE("print edit: a new channel after the source plays the print; the DI is muted; undo puts it back") {
    model::Project p = Song({Effect(5, "half")});
    p.tracks[0].gainDb = -3.0f;
    p.tracks[0].pan = -0.5f;
    p.tracks[0].armed = true;
    model::Track other;
    other.id = 2;
    other.name = "Bass";
    p.tracks.push_back(other);
    p.nextTrackId = 3;
    const model::Project before = p;
    model::Clip clip;
    clip.lane = 1;
    clip.startBeat = 4.0;
    clip.lengthBeats = 4.0;
    auto edit = model::MakePrintTrack(p, {1, "takes/guitar-di-print.wav", clip});
    REQUIRE(edit != nullptr);
    edit->Apply(p);
    REQUIRE(p.tracks.size() == 3);
    const model::Track& src = p.tracks[0];
    const model::Track& printed = p.tracks[1]; // right after the source
    CHECK(src.muted);
    CHECK_FALSE(src.armed);
    CHECK(src.inserts.size() == 1); // the amp stays on the DI
    CHECK(printed.name == "Guitar DI print");
    CHECK(printed.inserts.empty()); // it's in the file
    CHECK(printed.take == std::optional<std::string>("takes/guitar-di-print.wav"));
    CHECK(printed.gainDb == -3.0f);
    CHECK(printed.pan == -0.5f);
    CHECK_FALSE(printed.muted);
    CHECK(p.tracks[2].name == "Bass");
    const model::Clip& placed = p.clips.back();
    CHECK(placed.kind == model::ClipKind::Audio);
    CHECK(placed.trackId == printed.id);
    CHECK(placed.take == printed.take);
    CHECK(placed.lane == 1);
    CHECK(placed.startBeat == 4.0);
    edit->Revert(p);
    CHECK(p == before);

    CHECK(model::MakePrintTrack(before, {99, "takes/x.wav", clip}) == nullptr);
    CHECK(model::MakePrintTrack(before, {1, "../outside.wav", clip}) == nullptr);
}

TEST_CASE("double edit: copies the input, effects and output, spreads the pair, arms the double") {
    model::Project p = Song({Effect(5, "half"), Effect(6, "late")});
    p.tracks[0].armed = true;
    p.tracks[0].outputBus = 0;
    const model::Project before = p;
    std::vector<std::pair<std::uint32_t, std::uint32_t>> ids;
    auto edit = model::MakeAddDouble(p, 1, 0.7f, &ids);
    REQUIRE(edit != nullptr);
    edit->Apply(p);
    REQUIRE(p.tracks.size() == 2);
    const model::Track& src = p.tracks[0];
    const model::Track& twin = p.tracks[1];
    CHECK(twin.name == "Guitar DI double");
    CHECK(twin.source == model::TrackSource::Input);
    CHECK_FALSE(twin.take.has_value()); // a new pass to record
    CHECK(twin.armed);
    CHECK_FALSE(src.armed);
    CHECK(src.pan == doctest::Approx(-0.7f));
    CHECK(twin.pan == doctest::Approx(0.7f));
    REQUIRE(twin.inserts.size() == 2);
    CHECK(twin.inserts[0].effect == "half");
    CHECK(twin.inserts[0].id == 20); // new, project-wide unique ids
    CHECK(twin.inserts[1].id == 21);
    REQUIRE(ids.size() == 2);
    CHECK(ids[0] == std::pair<std::uint32_t, std::uint32_t>{5, 20});
    CHECK(ids[1] == std::pair<std::uint32_t, std::uint32_t>{6, 21});
    edit->Revert(p);
    CHECK(p == before);

    // Already off centre: the source keeps its pan and the double mirrors it.
    model::Project left = before;
    left.tracks[0].pan = -0.4f;
    model::MakeAddDouble(left, 1, 0.7f)->Apply(left);
    CHECK(left.tracks[0].pan == doctest::Approx(-0.4f));
    CHECK(left.tracks[1].pan == doctest::Approx(0.4f));
}
