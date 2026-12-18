// Stem export end to end: a small song with two sections and stem buses,
// rendered into a song folder, then read back: which stems each section has,
// what's in each file, tails, the manifest, no Master limiter, re-export and
// cancelling.

#include "StemExport.h"

#include "SongSchedule.h"
#include "rgsdaw/audio/WavFile.h"
#include "rgsdaw/dsp/Effect.h"
#include "rgsdaw/model/Edits.h"
#include "rgsdaw/model/FaderLaw.h"
#include "rgsdaw/model/Sections.h"
#include "rgsdaw/songfile/SongFolder.h"
#include "rgsdaw/songfile/MusicLibrary.h"

#include <doctest/doctest.h>

#include <cmath>
#include <filesystem>
#include <cstdlib>
#include <random>

using namespace rgsdaw;
using namespace rgsdaw::app;
namespace fs = std::filesystem;

namespace {

constexpr double kRate = 48000.0;
constexpr double kPi = 3.14159265358979323846;

struct TempDir {
    fs::path path;
    TempDir() {
        std::random_device rd;
        path = fs::temp_directory_path() / ("rgsdaw-stems-" + std::to_string(rd()));
        fs::create_directories(path);
    }
    ~TempDir() {
        std::error_code ec;
        if (std::getenv("RGSDAW_KEEP_TEST_FILES") == nullptr) fs::remove_all(path, ec);
        else MESSAGE("kept " << path.string());
    }
};

model::Project Apply(model::Project p, std::unique_ptr<model::Edit> edit) {
    REQUIRE(edit != nullptr);
    edit->Apply(p);
    return p;
}

// Kick (1 kHz tone) on every beat of the verse; Bass (112 Hz tone) on every
// step of both; Click (3 kHz) in the verse, routed to no stem. Verse = bars
// 1-2, Chorus = bars 3-4, at 120 BPM. A reverb on the Drums bus, a hard
// limiter on Master.
model::Project Song() {
    model::Project p;
    p.name = "Titans Main Theme";
    p.tempo = 120.0;
    model::Track kick, bass, click;
    kick.id = 1;
    kick.name = "Kick";
    kick.toneHz = 1000.0f;
    bass.id = 2;
    bass.name = "Bass";
    bass.toneHz = 112.0f; // steps restart the tone 8 times a second: a multiple of 8 Hz keeps it on one line
    click.id = 3;
    click.name = "Click";
    click.toneHz = 3000.0f;
    p.tracks = {kick, bass, click};
    p.nextTrackId = 4;
    model::Pattern verse{1, "Verse", 0, 16, std::nullopt, {}};
    model::PatternChannel& k = verse.Ensure(1);
    k.steps.assign(16, false);
    k.steps[0] = k.steps[4] = k.steps[8] = k.steps[12] = true;
    model::PatternChannel& b = verse.Ensure(2);
    b.steps.assign(16, true);
    model::PatternChannel& c = verse.Ensure(3);
    c.steps.assign(16, false);
    c.steps[2] = true;
    model::Pattern chorus{2, "Chorus", 1, 16, std::nullopt, {}};
    chorus.Ensure(2).steps.assign(16, true);
    p.patterns = {verse, chorus};
    p.nextPatternId = 3;
    auto clip = [](std::uint32_t id, double start, std::uint32_t pattern) {
        model::Clip cl;
        cl.id = id;
        cl.startBeat = start;
        cl.lengthBeats = 4.0;
        cl.patternId = pattern;
        return cl;
    };
    p.clips = {clip(1, 0, 1), clip(2, 4, 1), clip(3, 8, 2), clip(4, 12, 2)};
    p.nextClipId = 5;
    p = Apply(p, model::MakeAddStemBuses(p));
    const std::uint32_t drums = p.StemBusFor(songfile::StemBus::Drums)->id;
    const std::uint32_t bassBus = p.StemBusFor(songfile::StemBus::Bass)->id;
    p.tracks[0].outputBus = drums;
    p.tracks[1].outputBus = bassBus;
    model::InsertSlot reverb;
    reverb.effect = "reverb";
    reverb.SetParam("decay", 1500.0f);
    reverb.SetParam("mix", 50.0f);
    p = Apply(p, model::MakeAddInsert(p, model::InsertOwner::ForBus(drums), reverb, "Reverb"));
    model::InsertSlot limiter;
    limiter.effect = "limiter";
    limiter.SetParam("ceiling", -24.0f);
    p = Apply(p, model::MakeAddInsert(p, model::InsertOwner::Master(), limiter, "Limiter"));
    model::SongSection v{0, "Verse", songfile::SectionKind::Verse, {"low-intensity"}, 0.0, 8.0};
    model::SongSection ch{0, "Chorus", songfile::SectionKind::Chorus, {"high-intensity", "vocal"}, 8.0, 16.0};
    p = Apply(p, model::MakeAddSection(p, v));
    p = Apply(p, model::MakeAddSection(p, ch));
    return p;
}

// Fresh effects for each render, as the app makes them.
StemExportSources Sources() {
    StemExportSources s;
    s.processors = [] {
        MixProcessors m;
        m.insert = [](model::InsertOwner, const model::InsertSlot& slot) -> std::shared_ptr<audio::InsertProcessor> {
            auto fx = dsp::CreateEffect(slot.effect);
            if (!fx) return nullptr;
            const auto params = fx->Params();
            for (std::size_t i = 0; i < params.size(); ++i) fx->SetParam(i, slot.Param(params[i].id, params[i].def));
            fx->Prepare(kRate, 2048);
            fx->SetBypass(slot.bypass);
            return std::shared_ptr<audio::InsertProcessor>(std::move(fx));
        };
        return m;
    };
    return s;
}

// Stands in for a sandboxed plugin: one export block late, whatever the size
// of each call, and says so.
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

// Sources() plus "late" inserts: OneBlockLate.
StemExportSources SourcesWithLate() {
    StemExportSources s = Sources();
    auto inner = s.processors;
    s.processors = [inner] {
        MixProcessors m = inner();
        auto effects = m.insert;
        m.insert = [effects](model::InsertOwner owner, const model::InsertSlot& slot) -> std::shared_ptr<audio::InsertProcessor> {
            if (slot.effect == "late") return std::make_shared<OneBlockLate>();
            return effects(owner, slot);
        };
        return m;
    };
    return s;
}

// Level of one frequency in a stretch of samples (Goertzel), as amplitude.
double ToneLevel(const std::vector<float>& x, std::size_t from, std::size_t to, double hz) {
    const double w = 2 * kPi * hz / kRate, coeff = 2 * std::cos(w);
    double s1 = 0, s2 = 0;
    for (std::size_t i = from; i < to; ++i) {
        const double s0 = static_cast<double>(x[i]) + coeff * s1 - s2;
        s2 = s1;
        s1 = s0;
    }
    const double power = s1 * s1 + s2 * s2 - coeff * s1 * s2;
    return 2.0 * std::sqrt(std::max(0.0, power)) / static_cast<double>(to - from);
}

std::shared_ptr<audio::Clip> Read(const fs::path& file) {
    audio::WavInfo info;
    std::string error;
    auto clip = audio::ReadWav(file, info, error);
    REQUIRE_MESSAGE(clip != nullptr, error);
    CHECK(info.sampleRate == 48000);
    CHECK(info.channels == 2);
    return clip;
}

float Peak(const std::vector<float>& v) {
    float p = 0;
    for (float x : v) p = std::max(p, std::fabs(x));
    return p;
}

} // namespace

TEST_SUITE("daw/StemExport") {

TEST_CASE("a section's schedule keeps what sounds inside it, cut at its end; held notes carry over") {
    audio::TrackSchedule s;
    s.notes = {{100, 300, 440, 0.2f, 60, 0.8f},   // over before the section
               {400, 800, 550, 0.2f, 62, 0.8f},   // held over the section line
               {450, 520, 660, 0.2f, 64, 0.8f},   // held over, but only 20 frames left
               {900, 1500, 440, 0.2f, 60, 0.8f},  // runs past the end
               {2000, 2100, 440, 0.2f, 60, 0.8f}}; // after
    s.audio = {{0, 5000, 10}};
    s.longestNote = 600;
    const audio::TrackSchedule cut = CutSchedule(s, 500, 1200, 30);
    REQUIRE(cut.notes.size() == 2);
    CHECK(cut.notes[0].start == 500); // struck again at the section's start
    CHECK(cut.notes[0].end == 800);
    CHECK(cut.notes[0].key == 62);
    CHECK(cut.notes[1].start == 900);
    CHECK(cut.notes[1].end == 1200);
    CHECK(CutSchedule(s, 500, 1200).notes.size() == 3); // no minimum: the short leftover too
    REQUIRE(cut.audio.size() == 1);
    CHECK(cut.audio[0].start == 500);
    CHECK(cut.audio[0].end == 1200);
    CHECK(cut.audio[0].sourceOffset == 510);
}

TEST_CASE("the plan says what's missing and which channels reach no stem") {
    model::Project p;
    CHECK_FALSE(PlanStemExport(p).problem.empty());
    p = Song();
    const StemExportPlan plan = PlanStemExport(p);
    CHECK(plan.problem.empty());
    CHECK(plan.sectionIds == std::vector<std::string>{"verse", "chorus"});
    CHECK(plan.stems.size() == 5);
    CHECK(plan.unrouted == std::vector<std::string>{"Click"});
}

TEST_CASE("each section exports the stems that play in it, isolated, with tails, and a valid manifest") {
    TempDir dir;
    const model::Project p = Song();
    StemExportSettings settings;
    settings.songFolder = dir.path / "songs" / p.ExportSongId();
    settings.projectFolder = "/projects/Titans";
    std::vector<double> reported;
    const StemExportResult r = ExportStems(p, settings, Sources(), [&](double f) {
        reported.push_back(f);
        return true;
    });
    REQUIRE_MESSAGE(r.ok, r.error);
    CHECK(p.ExportSongId() == "titans-main-theme");
    CHECK(reported.back() == doctest::Approx(1.0));
    CHECK(std::is_sorted(reported.begin(), reported.end()));
    REQUIRE(r.warnings.size() == 1);
    CHECK(r.warnings[0].find("Click") != std::string::npos);

    // The manifest on disk is what was reported, and it reads back.
    const auto loaded = songfile::LoadSongFolder(settings.songFolder);
    REQUIRE(loaded.errors.empty());
    REQUIRE(loaded.manifest);
    CHECK(*loaded.manifest == r.manifest);
    CHECK(songfile::FindMissingStemFiles(settings.songFolder, *loaded.manifest).empty());
    const auto& m = *loaded.manifest;
    CHECK(m.id.value == "titans-main-theme");
    CHECK(m.title == "Titans Main Theme");
    REQUIRE(m.sections.size() == 2);
    const auto& verse = std::get<songfile::SectionAudio>(m.sections[0].source);
    const auto& chorus = std::get<songfile::SectionAudio>(m.sections[1].source);
    CHECK(m.sections[0].id.value == "verse");
    CHECK(m.sections[0].kind == songfile::SectionKind::Verse);
    CHECK(m.sections[1].tags == std::vector<std::string>{"high-intensity", "vocal"});
    CHECK(verse.barCount == 2);
    CHECK(verse.tempoBpm == 120.0);
    // The verse has drums and bass; the chorus only bass (drums are silent there).
    REQUIRE(verse.stems.size() == 2);
    CHECK(verse.stems[0].bus == songfile::StemBus::Drums);
    CHECK(verse.stems[0].file == "stems/verse/drums.wav");
    CHECK(verse.stems[1].bus == songfile::StemBus::Bass);
    REQUIRE(chorus.stems.size() == 1);
    CHECK(chorus.stems[0].bus == songfile::StemBus::Bass);
    // The drums' reverb gives the verse a long tail; the chorus only the bass's release.
    CHECK(verse.tailSeconds > 0.5);
    CHECK(verse.tailSeconds < 3.0);
    CHECK(chorus.tailSeconds < 0.3);
    // Loudness, measured on the stems together; the verse (drums and bass)
    // is louder than the chorus (bass alone). No vocals: no phrases.
    REQUIRE(verse.loudness);
    REQUIRE(chorus.loudness);
    CHECK(verse.loudness->integratedLufs > chorus.loudness->integratedLufs);
    CHECK(verse.loudness->integratedLufs < 0.0);
    CHECK(verse.loudness->truePeakDbtp > verse.loudness->integratedLufs);
    CHECK(verse.vocalPhrases.empty());

    // Files: the section's length plus its tail, every stem the same length.
    const std::size_t body = 8 * 24000; // 2 bars of 4 beats at 120 BPM
    const auto drums = Read(settings.songFolder / "stems/verse/drums.wav");
    const auto bass = Read(settings.songFolder / "stems/verse/bass.wav");
    CHECK(drums->Frames() == bass->Frames());
    CHECK(static_cast<double>(drums->Frames()) == doctest::Approx(static_cast<double>(body) + verse.tailSeconds * kRate).epsilon(0.001));
    // Isolated: the drums file has the kick, not the bass; the bass file the reverse;
    // neither has the click, which reaches no stem.
    CHECK(ToneLevel(drums->left, 0, body, 1000.0) > 0.01);
    CHECK(ToneLevel(drums->left, 0, body, 112.0) < 0.001);
    CHECK(ToneLevel(bass->left, 0, body, 112.0) > 0.01);
    CHECK(ToneLevel(bass->left, 0, body, 1000.0) < 0.001);
    CHECK(ToneLevel(drums->left, 0, body, 3000.0) < 0.001);
    // After the last bar the drums still ring (the reverb), the end fades to zero.
    CHECK(Peak(std::vector<float>(drums->left.begin() + body + 4800, drums->left.begin() + body + 9600)) > 0.001f);
    CHECK(drums->left.back() == 0.0f);
    // No Master limiter on export: the bass is far over its -24 dB ceiling.
    CHECK(Peak(bass->left) > std::pow(10.0f, -24.0f / 20.0f) * 2.0f);
    CHECK(fs::exists(settings.songFolder / "source/daw-project.txt"));
    CHECK_FALSE(fs::exists(settings.songFolder / ".stems-staging"));
    // The music folder's index lists the song.
    CHECK(r.libraryFile == dir.path / "library.json");
    std::string error;
    const auto lib = songfile::LoadLibrary(dir.path, error);
    REQUIRE_MESSAGE(lib, error);
    REQUIRE(lib->Find("titans-main-theme") != nullptr);
    CHECK(lib->Find("titans-main-theme")->folder == "songs/titans-main-theme");
    CHECK(lib->Find("titans-main-theme")->sections == std::vector<songfile::SectionId>{{"verse"}, {"chorus"}});
}

namespace {
// A multi-output drum plugin stand-in: steady tones on three extra outputs
// (Kick 200 Hz, Snare 700 Hz, Hats 3 kHz), nothing on the main output.
class ThreeOutKit final : public audio::InstrumentProcessor {
public:
    ThreeOutKit() {
        for (auto& ch : out_) ch.assign(8192, 0.0f);
    }
    void Render(const audio::NoteEvent*, std::uint32_t, float* left, float* right, std::uint32_t frames) noexcept override {
        constexpr double kHz[] = {200.0, 700.0, 3000.0};
        for (std::uint32_t i = 0; i < frames; ++i) {
            left[i] = right[i] = 0.0f;
            for (std::uint32_t o = 0; o < 3; ++o) {
                const float v = 0.2f * static_cast<float>(std::sin(2 * kPi * kHz[o] * static_cast<double>(t_ + i) / kRate));
                out_[o][i] = v;
            }
        }
        t_ += frames;
    }
    std::uint32_t ExtraOutputCount() const noexcept override { return 3; }
    const float* ExtraOutput(std::uint32_t output, std::uint32_t) const noexcept override { return output < 3 ? out_[output].data() : nullptr; }

private:
    std::uint64_t t_ = 0;
    std::vector<float> out_[3];
};
} // namespace

TEST_CASE("a multi-output instrument's outputs export in the stems they're routed to, and nowhere else") {
    TempDir dir;
    model::Project p = Song();
    // The kit plays into the Drums stem; Kick gets its own insert (feeding the
    // Drums stem), Snare goes to the Leads stem, Hats stays on the main output.
    model::Track kit;
    kit.id = p.nextTrackId++;
    kit.name = "Kit";
    kit.instrument = model::PluginRef{"/kit.clap", "com.example.kit", "Kit"};
    kit.outputBus = p.StemBusFor(songfile::StemBus::Drums)->id;
    p.tracks.push_back(kit);
    p = Apply(p, model::MakeRouteOutputsToInserts(p, kit.id, {"Kick"}));
    p = Apply(p, model::MakeSetOutputRoute(p, kit.id, 1, "Snare", p.StemBusFor(songfile::StemBus::Leads)->id));
    StemExportSources sources = Sources();
    auto inner = sources.processors;
    sources.processors = [inner, id = kit.id] {
        MixProcessors m = inner();
        m.instrument = [id](const model::Track& t) -> std::shared_ptr<audio::InstrumentProcessor> {
            return t.id == id ? std::make_shared<ThreeOutKit>() : nullptr;
        };
        return m;
    };
    StemExportSettings settings;
    settings.songFolder = dir.path / "kit";
    const auto result = ExportStems(p, settings, sources);
    REQUIRE_MESSAGE(result.ok, result.error);
    const auto drums = Read(dir.path / "kit" / "stems/chorus/drums.wav");
    const auto leads = Read(dir.path / "kit" / "stems/chorus/leads.wav");
    const std::size_t from = 4800, to = 4800 + 9600; // mid-section
    CHECK(ToneLevel(drums->left, from, to, 200.0) == doctest::Approx(0.2).epsilon(0.05));  // Kick, through its insert
    CHECK(ToneLevel(drums->left, from, to, 3000.0) == doctest::Approx(0.2).epsilon(0.05)); // Hats, the main output
    CHECK(ToneLevel(drums->left, from, to, 700.0) < 0.002);                                // not the Snare
    CHECK(ToneLevel(leads->left, from, to, 700.0) == doctest::Approx(0.2).epsilon(0.05));  // the Snare
    CHECK(ToneLevel(leads->left, from, to, 200.0) < 0.002);
    CHECK(ToneLevel(leads->left, from, to, 3000.0) < 0.002);
}

TEST_CASE("plugin latency is compensated: stems start exactly at their section") {
    TempDir dir;
    const model::Project plain = Song();
    StemExportSettings settings;
    settings.songFolder = dir.path / "plain";
    REQUIRE(ExportStems(plain, settings, SourcesWithLate()).ok);

    // The same song with a one-block-late "plugin" on the Bass channel and
    // a lookahead limiter on the Drums bus.
    model::Project late = plain;
    model::InsertSlot slot;
    slot.effect = "late";
    late = Apply(late, model::MakeAddInsert(late, model::InsertOwner::ForTrack(2), slot, "Late"));
    model::InsertSlot lim;
    lim.effect = "limiter";
    lim.SetParam("ceiling", 0.0f);
    late = Apply(late, model::MakeAddInsert(late, model::InsertOwner::ForBus(late.StemBusFor(songfile::StemBus::Drums)->id), lim, "Limiter"));
    settings.songFolder = dir.path / "late";
    StemExportSources lateSources = SourcesWithLate();
    int waits = 0;
    lateSources.beforeBlock = [&] { ++waits; };
    REQUIRE(ExportStems(late, settings, lateSources).ok);
    CHECK(waits > 100); // asked before every block

    for (const char* file : {"stems/verse/bass.wav", "stems/chorus/bass.wav", "stems/verse/drums.wav"}) {
        const std::string name = file;
        CAPTURE(name);
        const auto a = Read(dir.path / "plain" / file);
        const auto b = Read(dir.path / "late" / file);
        const std::size_t n = std::min(a->Frames(), b->Frames()) - 4800; // the end fades differ with the tail length
        float worst = 0.0f;
        std::size_t firstDiff = n;
        for (std::size_t i = 0; i < n; ++i) {
            const float d = std::fabs(a->left[i] - b->left[i]);
            if (d >= 1e-4f && firstDiff == n) firstDiff = i;
            worst = std::max(worst, d);
        }
        CAPTURE(firstDiff);
        CHECK(worst < 1e-4f); // sample for sample the same: nothing shifted
    }
}

TEST_CASE("a note held over a section line sounds at the start of the next section's stem") {
    model::Project p;
    p.name = "Held";
    p.tempo = 120.0;
    model::Track pad;
    pad.id = 1;
    pad.name = "Pad";
    pad.toneHz = 500.0f;
    p.tracks = {pad};
    p.nextTrackId = 2;
    model::Pattern pat{1, "Pad", 0, 64, std::nullopt, {}};
    pat.Ensure(1).notes.push_back({72, 24.0, 16.0, 0.8f}); // beats 6 to 10
    p.patterns = {pat};
    p.nextPatternId = 2;
    model::Clip cl;
    cl.id = 1;
    cl.startBeat = 0.0;
    cl.lengthBeats = 16.0;
    cl.patternId = 1;
    p.clips = {cl};
    p.nextClipId = 2;
    p = Apply(p, model::MakeAddStemBuses(p));
    p.tracks[0].outputBus = p.StemBusFor(songfile::StemBus::Leads)->id;
    p = Apply(p, model::MakeAddSection(p, {0, "A", songfile::SectionKind::Verse, {}, 0.0, 8.0}));
    p = Apply(p, model::MakeAddSection(p, {0, "B", songfile::SectionKind::Chorus, {}, 8.0, 16.0}));
    TempDir dir;
    StemExportSettings settings;
    settings.songFolder = dir.path / "held";
    const StemExportResult r = ExportStems(p, settings, Sources());
    REQUIRE_MESSAGE(r.ok, r.error);
    const auto a = Read(settings.songFolder / "stems/a/leads.wav");
    const auto b = Read(settings.songFolder / "stems/b/leads.wav");
    const double hz = 440.0 * std::pow(2.0, (72 - 69) / 12.0);
    CHECK(ToneLevel(a->left, 6 * 24000 + 2000, 8 * 24000 - 2000, hz) > 0.02); // beats 6-8 in A
    CHECK(ToneLevel(b->left, 0, 2000, hz) > 0.02);                            // carried into B at once
    CHECK(ToneLevel(b->left, 2 * 24000 + 4000, 2 * 24000 + 10000, hz) < 0.002); // and over after beat 10
}

TEST_CASE("the vocal stem's sung bars become the section's vocal phrases") {
    // A "voice" (a tone) routed to the Vocals stem, singing bars 1-2 and 4 of a
    // 6-bar section, every step.
    model::Project p;
    p.name = "Sung";
    p.tempo = 120.0;
    model::Track voice;
    voice.id = 1;
    voice.name = "Voice";
    voice.toneHz = 330.0f;
    p.tracks = {voice};
    p.nextTrackId = 2;
    model::Pattern pat{1, "Line", 0, 16, std::nullopt, {}};
    pat.Ensure(1).steps.assign(16, true);
    p.patterns = {pat};
    p.nextPatternId = 2;
    for (const double bar : {1.0, 2.0, 4.0}) {
        model::Clip cl;
        cl.id = static_cast<std::uint32_t>(p.clips.size() + 1);
        cl.startBeat = bar * 4.0;
        cl.lengthBeats = 4.0;
        cl.patternId = 1;
        p.clips.push_back(cl);
    }
    p.nextClipId = 4;
    p = Apply(p, model::MakeAddStemBuses(p));
    p.tracks[0].outputBus = p.StemBusFor(songfile::StemBus::Vocals)->id;
    p = Apply(p, model::MakeAddSection(p, {0, "Verse", songfile::SectionKind::Verse, {}, 0.0, 24.0}));
    TempDir dir;
    StemExportSettings settings;
    settings.songFolder = dir.path / "sung";
    const StemExportResult r = ExportStems(p, settings, Sources());
    REQUIRE_MESSAGE(r.ok, r.error);
    const auto& audio = std::get<songfile::SectionAudio>(r.manifest.sections.at(0).source);
    CHECK(audio.vocalPhrases == std::vector<songfile::VocalPhrase>{{1, 2}, {4, 1}});
    // And they survive the manifest on disk.
    const auto loaded = songfile::LoadSongFolder(settings.songFolder);
    REQUIRE(loaded.manifest);
    CHECK(std::get<songfile::SectionAudio>(loaded.manifest->sections.at(0).source).vocalPhrases == audio.vocalPhrases);
}

TEST_CASE("exporting again replaces the old stems; cancelling leaves them as they were") {
    TempDir dir;
    model::Project p = Song();
    StemExportSettings settings;
    settings.songFolder = dir.path / "song";
    REQUIRE(ExportStems(p, settings, Sources()).ok);
    REQUIRE(fs::exists(settings.songFolder / "stems/chorus/bass.wav"));

    // Cancel halfway: the folder is untouched.
    int calls = 0;
    p = Apply(p, model::MakeRemoveSection(p, p.sections[1].id));
    const StemExportResult cancelled = ExportStems(p, settings, Sources(), [&](double) { return ++calls < 2; });
    CHECK(cancelled.cancelled);
    CHECK_FALSE(cancelled.ok);
    CHECK(fs::exists(settings.songFolder / "stems/chorus/bass.wav"));
    CHECK_FALSE(fs::exists(settings.songFolder / ".stems-staging"));

    // Done for real without the chorus: its stems are gone, the manifest has one section.
    REQUIRE(ExportStems(p, settings, Sources()).ok);
    CHECK_FALSE(fs::exists(settings.songFolder / "stems/chorus"));
    CHECK(fs::exists(settings.songFolder / "stems/verse/drums.wav"));
    const auto loaded = songfile::LoadSongFolder(settings.songFolder);
    REQUIRE(loaded.manifest);
    CHECK(loaded.manifest->sections.size() == 1);
}

TEST_CASE("sections and stem buses in the model: ids, stems of channels, edits") {
    model::Project p = Song();
    CHECK(model::ToKebab("Verse A (live!)") == "verse-a-live");
    CHECK(model::ToKebab("  --  ").empty());
    model::SongSection again{0, "Verse", songfile::SectionKind::Verse, {}, 16.0, 24.0};
    p = Apply(p, model::MakeAddSection(p, again));
    CHECK(model::SectionExportIds(p) == std::vector<std::string>{"verse", "chorus", "verse-2"});
    CHECK(model::StemOfTrack(p, 1) == songfile::StemBus::Drums);
    CHECK_FALSE(model::StemOfTrack(p, 3).has_value());
    // A bus routed into a stem bus belongs to that stem.
    p = Apply(p, model::MakeAddBus(p, "Toms"));
    const std::uint32_t toms = p.buses.back().id;
    p = Apply(p, model::MakeSetBusOutput(p, toms, p.StemBusFor(songfile::StemBus::Drums)->id));
    p.tracks[2].outputBus = toms;
    CHECK(model::StemOfTrack(p, 3) == songfile::StemBus::Drums);
    // One bus per stem: giving Toms the drums stem takes it from Drums.
    const std::uint32_t drumsBus = p.StemBusFor(songfile::StemBus::Drums)->id;
    p = Apply(p, model::MakeSetBusOutput(p, toms, model::kMasterBus));
    p = Apply(p, model::MakeSetBusStem(p, toms, songfile::StemBus::Drums));
    CHECK(p.StemBusFor(songfile::StemBus::Drums)->id == toms);
    CHECK_FALSE(p.FindBus(drumsBus)->stem.has_value());
    // Stem buses aren't added twice; bad sections and ids are refused.
    p = Apply(p, model::MakeSetBusStem(p, drumsBus, songfile::StemBus::Drums));
    CHECK(model::MakeAddStemBuses(p) == nullptr);
    CHECK(model::MakeAddSection(p, {0, "Empty", songfile::SectionKind::Other, {}, 4.0, 4.0}) == nullptr);
    CHECK(model::MakeAddSection(p, {0, "Bad tag", songfile::SectionKind::Other, {"Not Kebab"}, 0.0, 4.0}) == nullptr);
    CHECK(model::MakeSetSongId(p, "Titans!") == nullptr);
    p = Apply(p, model::MakeSetSongId(p, "titans-theme"));
    CHECK(p.ExportSongId() == "titans-theme");
}

TEST_CASE("the mix graph routes as the Mixer does, with Master's fader applied") {
    model::Project p = Song();
    p.masterGainDb = -6.0f;
    const std::uint32_t vocals = p.StemBusFor(songfile::StemBus::Vocals)->id;
    p = Apply(p, model::MakeAddSend(p, 2, vocals, -12.0f));
    int inserts = 0;
    MixProcessors m;
    m.insert = [&](model::InsertOwner, const model::InsertSlot&) -> std::shared_ptr<audio::InsertProcessor> {
        ++inserts;
        return nullptr;
    };
    const auto g = BuildMixGraph(p, kRate, 2048, m);
    CHECK(g->masterGain == doctest::Approx(0.501).epsilon(0.01)); // the fader used to be left out
    REQUIRE(g->tracks.size() == 3);
    REQUIRE(g->buses.size() == 5);
    // Kick goes to the Drums bus, Click to Master; the bass sends to Vocals at -12 dB.
    CHECK(g->buses[static_cast<std::size_t>(g->tracks[0].outputIndex)].id == p.StemBusFor(songfile::StemBus::Drums)->id);
    CHECK(g->tracks[2].outputIndex == -1);
    REQUIRE(g->tracks[1].sends.size() == 1);
    CHECK(g->buses[static_cast<std::size_t>(g->tracks[1].sends[0].busIndex)].id == vocals);
    CHECK(g->tracks[1].sends[0].gain == doctest::Approx(0.251).epsilon(0.01));
    CHECK(inserts == 2); // the Drums bus reverb and Master's limiter were each asked for
}

} // TEST_SUITE


TEST_CASE("stems follow the song's automation clips") {
    model::Project p;
    p.name = "Moved";
    p.tempo = 120.0;
    model::Track pad;
    pad.id = 1;
    pad.name = "Pad";
    pad.toneHz = 500.0f;
    p.tracks = {pad};
    p.nextTrackId = 2;
    model::Pattern pat{1, "Pad", 0, 64, std::nullopt, {}};
    pat.Ensure(1).notes.push_back({72, 0.0, 64.0, 0.8f}); // the whole 16 beats
    p.patterns = {pat};
    p.nextPatternId = 2;
    model::Clip cl;
    cl.id = 1;
    cl.startBeat = 0.0;
    cl.lengthBeats = 16.0;
    cl.patternId = 1;
    model::Clip down;
    down.id = 2;
    down.lane = 1;
    down.kind = model::ClipKind::Automation;
    down.startBeat = 8.0;
    down.lengthBeats = 8.0;
    down.automation = model::Automation{model::AutomationTarget::ChannelVolume, 1, {}, {{0.0, model::DbToFaderPosition(-12.0f)}}};
    p.clips = {cl, down};
    p.nextClipId = 3;
    p = Apply(p, model::MakeAddStemBuses(p));
    p.tracks[0].outputBus = p.StemBusFor(songfile::StemBus::Leads)->id;
    p = Apply(p, model::MakeAddSection(p, {0, "A", songfile::SectionKind::Verse, {}, 0.0, 8.0}));
    p = Apply(p, model::MakeAddSection(p, {0, "B", songfile::SectionKind::Chorus, {}, 8.0, 16.0}));
    TempDir dir;
    StemExportSettings settings;
    settings.songFolder = dir.path / "moved";
    const StemExportResult r = ExportStems(p, settings, Sources());
    REQUIRE_MESSAGE(r.ok, r.error);
    const auto a = Read(settings.songFolder / "stems/a/leads.wav");
    const auto b = Read(settings.songFolder / "stems/b/leads.wav");
    const double hz = 440.0 * std::pow(2.0, (72 - 69) / 12.0);
    const double inA = ToneLevel(a->left, 2 * 24000, 6 * 24000, hz);
    const double inB = ToneLevel(b->left, 2 * 24000, 6 * 24000, hz);
    REQUIRE(inA > 0.01);
    CHECK(20.0 * std::log10(inB / inA) == doctest::Approx(-12.0).epsilon(0.02));
}
