// Sampler channels in the app: loading samples (once per file), one sampler
// per channel, copying library samples into the song's samples/ folder, the
// browser's preview, and the sampler window (waveform, envelope, knobs).

#include "DawApp.h"
#include "DrawUtil.h"
#include "ParamFormat.h"
#include "Theme.h"
#include "WidgetIds.h"

#include "rgsdaw/audio/WavFile.h"
#include "rgsdaw/model/Edits.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <set>

namespace rgsdaw::app {

namespace fs = std::filesystem;

namespace {

constexpr std::size_t kPeakBuckets = 1024;
constexpr std::uint32_t kSamplerWidgetFlag = 0x80000000u; // sampler knobs vs effect-slot knobs

bool IsWav(const fs::path& p) {
    std::string ext = p.extension().string();
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return ext == ".wav";
}

bool Inside(const fs::path& file, const fs::path& folder) {
    std::error_code ec;
    const fs::path f = fs::weakly_canonical(file, ec);
    const fs::path d = fs::weakly_canonical(folder, ec);
    auto fi = f.begin();
    for (auto di = d.begin(); di != d.end(); ++di, ++fi) {
        if (fi == f.end() || *fi != *di) return false;
    }
    return true;
}

} // namespace

// --- Samples on disk ----------------------------------------------------------------

fs::path DawApp::ResolveSample(const std::string& sample) const {
    const fs::path p(sample);
    return p.is_absolute() ? p : projectDir_ / p;
}

// $RGSDAW_SAMPLES_DIR, else ~/Music/Samples.
fs::path DawApp::SampleLibraryDir() const {
    if (const char* env = std::getenv("RGSDAW_SAMPLES_DIR"); env != nullptr && *env != '\0') return env;
    if (const char* home = std::getenv("HOME"); home != nullptr) return fs::path(home) / "Music" / "Samples";
    return {};
}

const DawApp::LoadedSample& DawApp::LoadSample(const fs::path& file) {
    const std::string key = file.string();
    if (auto it = sampleCache_.find(key); it != sampleCache_.end()) return it->second;
    LoadedSample loaded;
    audio::WavInfo info;
    std::string error;
    if (auto clip = audio::ReadWav(file, info, error)) {
        loaded.clip = std::move(clip);
        loaded.rate = info.sampleRate > 0 ? static_cast<double>(info.sampleRate) : 48000.0;
        // The waveform: min and max of both channels per bucket.
        const std::size_t n = loaded.clip->Frames();
        loaded.peaks.assign(kPeakBuckets, {0.0f, 0.0f});
        for (std::size_t b = 0; b < kPeakBuckets && n > 0; ++b) {
            const std::size_t from = b * n / kPeakBuckets, to = std::max(from + 1, (b + 1) * n / kPeakBuckets);
            float lo = 0.0f, hi = 0.0f;
            for (std::size_t i = from; i < to && i < n; ++i) {
                const float l = loaded.clip->left[i];
                const float r = loaded.clip->IsMono() ? l : loaded.clip->right[i];
                lo = std::min({lo, l, r});
                hi = std::max({hi, l, r});
            }
            loaded.peaks[b] = {lo, hi};
        }
    } else {
        loaded.error = error;
    }
    return sampleCache_[key] = std::move(loaded);
}

std::string DawApp::AdoptSample(const fs::path& file) {
    std::error_code ec;
    if (Inside(file, projectDir_)) return fs::relative(fs::weakly_canonical(file, ec), fs::weakly_canonical(projectDir_, ec), ec).generic_string();
    // Into samples/, keeping its name; a different file of the same name gets " 2".
    const fs::path folder = projectDir_ / "samples";
    fs::create_directories(folder, ec);
    const std::string stem = file.stem().string(), ext = file.extension().string();
    fs::path dest = folder / file.filename();
    for (int n = 2; fs::exists(dest, ec); ++n) {
        if (fs::file_size(dest, ec) == fs::file_size(file, ec)) break; // the same sample, already copied
        dest = folder / (stem + " " + std::to_string(n) + ext);
    }
    if (!fs::exists(dest, ec)) fs::copy_file(file, dest, ec);
    if (ec) {
        pluginNote_ = "Couldn't copy " + file.filename().string() + " into the song: " + ec.message();
        return file.string(); // played from where it is; it won't travel with the song
    }
    sampleListStale_ = true;
    return ("samples" / dest.filename()).generic_string();
}

void DawApp::AddSampleChannel(const fs::path& file) {
    controller_.AddSamplerChannel(AdoptSample(file));
    SyncWithDocument();
    DamageAll();
}

void DawApp::PreviewSample(const fs::path& file) {
    const LoadedSample& s = LoadSample(file);
    if (!s.clip) {
        pluginNote_ = "Can't play " + file.filename().string() + ": " + s.error;
        DamageAll();
        return;
    }
    auto sampler = std::make_shared<dsp::Sampler>(s.clip, s.rate);
    sampler->Prepare(device_ ? device_->SampleRate() : 48000.0);
    sampler->Audition();
    previewSampler_ = std::move(sampler); // the old preview stops with the old graph
    PushGraph();
}

// The song's samples/ folder, then the library (two folder levels deep, at
// most 400 files), each sorted by name.
const std::vector<std::pair<fs::path, std::string>>& DawApp::SampleList() {
    if (!sampleListStale_) return sampleList_;
    sampleListStale_ = false;
    sampleList_.clear();
    auto add = [&](const fs::path& folder, const std::string& hint, bool subfolders) {
        std::error_code ec;
        if (!fs::is_directory(folder, ec)) return;
        std::vector<std::pair<fs::path, std::string>> found;
        for (fs::recursive_directory_iterator it(folder, fs::directory_options::skip_permission_denied, ec), end; it != end && found.size() < 400;
             it.increment(ec)) {
            if (ec) break;
            if (it.depth() > (subfolders ? 1 : 0)) {
                it.disable_recursion_pending();
                continue;
            }
            if (!it->is_regular_file(ec) || !IsWav(it->path())) continue;
            // The hint: "song", or the library subfolder it's in ("Kicks").
            const std::string where = it.depth() > 0 ? it->path().parent_path().filename().string() : hint;
            found.emplace_back(it->path(), where);
        }
        std::sort(found.begin(), found.end(), [](const auto& a, const auto& b) {
            return a.second != b.second ? a.second < b.second : a.first.filename() < b.first.filename();
        });
        sampleList_.insert(sampleList_.end(), found.begin(), found.end());
    };
    add(projectDir_ / "samples", "song", false);
    if (const fs::path lib = SampleLibraryDir(); !lib.empty()) add(lib, "library", true);
    return sampleList_;
}

// --- Samplers in the audio graph ---------------------------------------------------

void DawApp::SyncSamplers() {
    const double rate = device_ ? device_->SampleRate() : 48000.0;
    if (rate != samplersRate_) {
        samplers_.clear();
        samplersRate_ = rate;
    }
    std::set<std::uint32_t> seen;
    for (const model::Track& t : undo_.Document().tracks) {
        if (!t.sampler) continue;
        seen.insert(t.id);
        const fs::path file = ResolveSample(t.sampler->sample);
        SamplerEntry& entry = samplers_[t.id];
        if (!entry.sampler || entry.path != file.string()) {
            const LoadedSample& loaded = LoadSample(file);
            entry.sampler = std::make_shared<dsp::Sampler>(loaded.clip, loaded.rate);
            entry.sampler->Prepare(rate);
            entry.path = file.string();
        }
        const auto params = entry.sampler->Params();
        for (std::size_t i = 0; i < params.size(); ++i) entry.sampler->SetParam(i, t.sampler->Param(params[i].id, params[i].def));
    }
    for (auto it = samplers_.begin(); it != samplers_.end();) {
        it = seen.contains(it->first) ? std::next(it) : samplers_.erase(it);
    }
}

std::shared_ptr<dsp::Sampler> DawApp::SamplerFor(std::uint32_t trackId) const {
    const auto it = samplers_.find(trackId);
    return it == samplers_.end() ? nullptr : it->second.sampler;
}

// --- The sampler window --------------------------------------------------------------

void DawApp::OpenSamplerEditor(std::uint32_t trackId) {
    const model::Track* t = undo_.Document().FindTrack(trackId);
    if (t == nullptr || !t->sampler) return;
    if (!(effectEditor_.open && effectEditor_.sampler && effectEditor_.trackId == trackId)) {
        effectEditor_.dragParam.clear();
        effectEditor_.dragBand = -1;
    }
    effectEditor_.open = true;
    effectEditor_.sampler = true;
    effectEditor_.trackId = trackId;
    DamageAll();
}

void DawApp::SetSamplerParam(const std::string& paramId, float value, bool merge) {
    const model::Project& doc = undo_.Document();
    const model::Track* t = doc.FindTrack(effectEditor_.trackId);
    auto sampler = SamplerFor(effectEditor_.trackId);
    if (t == nullptr || !t->sampler || !sampler) return;
    const int idx = sampler->FindParam(paramId);
    if (idx < 0) return;
    const dsp::ParamInfo& info = sampler->Params()[static_cast<std::size_t>(idx)];
    value = std::clamp(value, info.min, info.max);
    if (t->sampler->Param(paramId, info.def) == value) return;
    const std::string key = merge ? "smp:" + std::to_string(t->id) + ":" + effectEditor_.dragParam : std::string();
    undo_.Do(model::MakeSetSamplerParam(doc, t->id, paramId, value, info.name, key), merge);
    sampler->SetParam(static_cast<std::size_t>(idx), value);
    DamageAll();
}

void DawApp::DrawSamplerEditor(ui::Painter& p) {
    EffectEditorState& ed = effectEditor_;
    const model::Track* track = undo_.Document().FindTrack(ed.trackId);
    std::shared_ptr<dsp::Sampler> sampler = SamplerFor(ed.trackId);
    if (track == nullptr || !track->sampler || !sampler) {
        CloseEffectEditor();
        return;
    }
    const model::SamplerSettings& settings = *track->sampler;
    const LoadedSample& loaded = LoadSample(ResolveSample(settings.sample));
    const float s = scale_;
    const float W = static_cast<float>(pixelWidth_), H = static_cast<float>(pixelHeight_);
    const float line = std::max(1.0f, std::round(s));
    const float bw = std::min(W - 16 * s, std::round(660 * s));
    const float bh = std::min(H - 16 * s, std::round(420 * s));
    float bx = std::round(W - bw - 40 * s + ed.offsetX * s);
    float by = std::round(90 * s + ed.offsetY * s);
    bx = std::clamp(bx, 0.0f, std::max(0.0f, W - bw));
    by = std::clamp(by, 0.0f, std::max(0.0f, H - bh));
    const ui::Rect box{bx, by, bw, bh};
    const float radius = std::round(10 * s);
    p.Shadow(box, radius, std::round(24 * s), theme::Sk().shadow, std::round(8 * s));
    p.FillRound(box, radius, theme::Sk().card);
    p.StrokeRound(box, radius, line, theme::Sk().border);
    Interact(ui::MakeWidgetId(kWFxWindow), box, [](const ui::PointerEvent&) {});

    // Title: drag to move; the channel and its sample; preview; close.
    const float titleH = std::round(40 * s);
    const ui::Rect title{box.x, box.y, box.w, titleH};
    Interact(ui::MakeWidgetId(kWFxTitle), title, [this](const ui::PointerEvent& e) {
        if (e.kind == ui::PointerEventKind::DragStart) {
            effectEditor_.dragFromX = effectEditor_.offsetX;
            effectEditor_.dragFromY = effectEditor_.offsetY;
        }
        if (e.kind == ui::PointerEventKind::Drag) {
            effectEditor_.offsetX = effectEditor_.dragFromX + e.dx / scale_;
            effectEditor_.offsetY = effectEditor_.dragFromY + e.dy / scale_;
            DamageAll();
        }
    });
    float tx = box.x + std::round(16 * s);
    tx += bold_->Draw(list_, {tx, CentredY(title, *bold_)}, track->name, theme::Sk().text) + std::round(10 * s);
    small_->Draw(list_, {tx, CentredY(title, *small_)}, "Sampler", theme::Sk().textDim);
    const float closeW = std::round(28 * s);
    const ui::Rect closeR{box.Right() - closeW - std::round(8 * s), title.y + std::round((titleH - closeW) * 0.5f), closeW, closeW};
    const ui::WidgetId closeId = ui::MakeWidgetId(kWFxButton, 1);
    Interact(closeId, closeR, [this](const ui::PointerEvent& e) {
        if (e.kind == ui::PointerEventKind::Click) {
            CloseEffectEditor();
            DamageAll();
        }
    });
    {
        const ui::ControlState ccs = pointer_.StateOf(closeId);
        if (ccs != ui::ControlState::Normal) p.FillRound(closeR, 6 * s, ccs == ui::ControlState::Pressed ? theme::Sk().wellPressed : theme::Sk().cardHover);
        const float c = std::round(5 * s);
        const ui::Point mid{closeR.x + closeR.w * 0.5f, closeR.y + closeR.h * 0.5f};
        const ui::Color xc = ccs == ui::ControlState::Normal ? theme::Sk().textDim : theme::Sk().text;
        p.Line({mid.x - c, mid.y - c}, {mid.x + c, mid.y + c}, std::max(1.0f, 1.6f * s), xc);
        p.Line({mid.x - c, mid.y + c}, {mid.x + c, mid.y - c}, std::max(1.0f, 1.6f * s), xc);
    }
    {
        const ui::Rect play{closeR.x - std::round(88 * s), title.y + std::round((titleH - 24 * s) * 0.5f), std::round(80 * s), std::round(24 * s)};
        const ui::WidgetId pid = ui::MakeWidgetId(kWFxButton, 3);
        Interact(pid, play, [sampler](const ui::PointerEvent& e) {
            if (e.kind == ui::PointerEventKind::Click || e.kind == ui::PointerEventKind::DoubleClick) sampler->Audition();
        });
        const ui::ControlState pcs = pointer_.StateOf(pid);
        p.FillRound(play, 5 * s, pcs == ui::ControlState::Hover ? theme::Sk().faceHover : theme::Sk().face);
        p.DrawIcon(ui::Icon::Play, {play.x + std::round(8 * s), play.y + std::round(6 * s), std::round(12 * s), std::round(12 * s)}, theme::Sk().text);
        smallBold_->Draw(list_, {play.x + std::round(26 * s), CentredY(play, *smallBold_)}, "Preview", theme::Sk().text);
    }
    p.Fill({box.x, title.Bottom(), box.w, line}, theme::Sk().borderSoft);

    const auto params = sampler->Params();
    const std::uint32_t trackId = track->id;
    const ParamGetter get = [this, trackId](const std::string& id, float fallback) {
        const model::Track* t = undo_.Document().FindTrack(trackId);
        return t != nullptr && t->sampler ? t->sampler->Param(id, fallback) : fallback;
    };
    const ParamSetter set = [this](const std::string& id, float v, bool merge) { SetSamplerParam(id, v, merge); };
    auto value = [&](std::size_t idx) { return get(params[idx].id, params[idx].def); };
    auto knob = [&](std::size_t idx, ui::Point c, float r, ui::Color color) {
        DrawParamKnob(p, params[idx], ui::MakeWidgetId(kWFxKnob, kSamplerWidgetFlag | trackId, static_cast<std::uint32_t>(idx)), c, r, color, nullptr, get, set);
    };

    const float pad = std::round(14 * s);
    const ui::Rect body{box.x + pad, title.Bottom() + pad, box.w - 2 * pad, box.h - titleH - 2 * pad};

    // The waveform, with the start point (drag it) and the playhead.
    const ui::Rect wave{body.x, body.y, body.w, std::round(body.h * 0.34f)};
    p.FillRound(wave, 6 * s, Darken(theme::Sk().well, 0.10f));
    const bool reverse = value(dsp::Sampler::kReverse) >= 0.5f;
    const float start = value(dsp::Sampler::kStart) / 100.0f;
    const ui::Color waveC = theme::PaletteColor(track->color);
    if (loaded.clip) {
        const float mid = wave.y + wave.h * 0.5f, half = wave.h * 0.5f - std::round(6 * s);
        const int cols = static_cast<int>(wave.w / std::max(1.0f, s));
        for (int c = 0; c < cols; ++c) {
            const std::size_t b0 = static_cast<std::size_t>(c) * kPeakBuckets / static_cast<std::size_t>(cols);
            const std::size_t b1 = std::max(b0 + 1, static_cast<std::size_t>(c + 1) * kPeakBuckets / static_cast<std::size_t>(cols));
            float lo = 0.0f, hi = 0.0f;
            for (std::size_t b = b0; b < b1 && b < loaded.peaks.size(); ++b) {
                lo = std::min(lo, loaded.peaks[b].first);
                hi = std::max(hi, loaded.peaks[b].second);
            }
            const float x = wave.x + static_cast<float>(c) * wave.w / static_cast<float>(cols);
            const float t = static_cast<float>(c) / static_cast<float>(cols);
            const bool skipped = reverse ? t > 1.0f - start : t < start; // the part it doesn't play
            const float y0 = mid - std::clamp(hi, -1.0f, 1.0f) * half, y1 = mid - std::clamp(lo, -1.0f, 1.0f) * half;
            p.Fill({std::round(x), std::round(y0), std::max(1.0f, std::round(s)), std::max(line, std::round(y1 - y0))},
                   skipped ? Darken(theme::Sk().textFaint, 0.4f) : waveC);
        }
        // Start marker: a draggable line.
        const float sx = std::round(wave.x + (reverse ? 1.0f - start : start) * wave.w);
        const ui::WidgetId sid = ui::MakeWidgetId(kWFxHandle, kSamplerWidgetFlag | trackId, 0);
        const dsp::ParamInfo startInfo = params[dsp::Sampler::kStart];
        Interact(sid, {sx - 6 * s, wave.y, 12 * s, wave.h}, [this, wave, reverse, startInfo](const ui::PointerEvent& e) {
            if (e.kind == ui::PointerEventKind::DragStart) {
                undo_.BreakMerge();
                effectEditor_.dragParam = "start";
            }
            if (e.kind == ui::PointerEventKind::Drag || e.kind == ui::PointerEventKind::DragStart) {
                float t = std::clamp((e.position.x - wave.x) / wave.w, 0.0f, 1.0f);
                if (reverse) t = 1.0f - t;
                SetSamplerParam("start", SnapParam(startInfo, t * 100.0f), true);
            }
            if (e.kind == ui::PointerEventKind::DoubleClick) SetSamplerParam("start", 0.0f, false);
        });
        const ui::ControlState scs = pointer_.StateOf(sid);
        p.Fill({sx - std::round(s), wave.y, std::max(2.0f, std::round(2 * s)), wave.h}, scs == ui::ControlState::Normal ? theme::Sk().text : theme::Sk().accent);
        if (scs != ui::ControlState::Normal) DrawTooltip(p, {sx - 6 * s, wave.y, 12 * s, wave.h}, "Start " + ParamText(startInfo, start * 100.0f) + "  -  drag, double-click: 0%");
        if (const float ph = sampler->Playhead(); ph >= 0.0f) {
            p.Fill({std::round(wave.x + ph * wave.w), wave.y, line, wave.h}, theme::Sk().accent);
        }
        char info[128];
        const double secs = static_cast<double>(loaded.clip->Frames()) / loaded.rate;
        std::snprintf(info, sizeof info, "%.2f s  %.1f kHz  %s", secs, loaded.rate / 1000.0, loaded.clip->IsMono() ? "mono" : "stereo");
        const std::string file = fs::path(settings.sample).filename().string();
        small_->Draw(list_, {wave.x + std::round(8 * s), wave.y + std::round(5 * s)}, file, theme::Sk().text);
        small_->Draw(list_, {wave.Right() - small_->Measure(info) - std::round(8 * s), wave.y + std::round(5 * s)}, info, theme::Sk().textDim);
    } else {
        const std::string msg = "Missing: " + settings.sample + (loaded.error.empty() ? "" : "  (" + loaded.error + ")");
        small_->Draw(list_, {wave.x + std::round(10 * s), CentredY(wave, *small_)}, FitText(*small_, msg, wave.w - 20 * s), theme::Sk().danger);
    }

    // Below: the envelope's shape on the left, knobs on the right.
    const float lowerY = wave.Bottom() + std::round(14 * s);
    const ui::Rect env{body.x, lowerY + small_->LineHeight() + std::round(4 * s), std::round(body.w * 0.30f), body.Bottom() - lowerY - small_->LineHeight() - std::round(4 * s)};
    p.FillRound(env, 6 * s, Darken(theme::Sk().well, 0.10f));
    small_->Draw(list_, {env.x, lowerY}, "Envelope", theme::Sk().textDim);
    {
        // Attack, decay to sustain, a held stretch, release; on a time axis
        // scaled to their total (log would hide the short ones).
        const float a = value(dsp::Sampler::kAttack), d = value(dsp::Sampler::kDecay), sus = value(dsp::Sampler::kSustain) / 100.0f,
                    rl = value(dsp::Sampler::kRelease);
        const float hold = std::max(100.0f, (a + d + rl) * 0.35f);
        const float total = a + d + hold + rl;
        const ui::Rect g = env.Inset(std::round(8 * s));
        auto X = [&](float ms) { return g.x + ms / total * g.w; };
        auto Y = [&](float lvl) { return g.Bottom() - lvl * g.h; };
        const ui::Color ec = theme::Sk().accent;
        const float w2 = std::max(1.5f, 2.0f * s);
        p.Line({X(0), Y(0)}, {X(a), Y(1)}, w2, ec);
        // The decay curves toward the sustain level.
        ui::Point prev{X(a), Y(1)};
        for (int i = 1; i <= 16; ++i) {
            const float t = static_cast<float>(i) / 16.0f;
            const float lvl = sus + (1.0f - sus) * std::exp(-4.6f * t);
            const ui::Point pt{X(a + d * t), Y(lvl)};
            p.Line(prev, pt, w2, ec);
            prev = pt;
        }
        p.Line(prev, {X(a + d + hold), Y(sus)}, w2, ec);
        prev = {X(a + d + hold), Y(sus)};
        for (int i = 1; i <= 16; ++i) {
            const float t = static_cast<float>(i) / 16.0f;
            const ui::Point pt{X(a + d + hold + rl * t), Y(sus * std::exp(-6.9f * t))};
            p.Line(prev, pt, w2, ec);
            prev = pt;
        }
        if (value(dsp::Sampler::kOneShot) >= 0.5f) {
            small_->Draw(list_, {g.x + std::round(6 * s), g.y}, "one-shot", theme::Sk().textFaint);
        }
    }
    const ui::Rect knobs{env.Right() + std::round(18 * s), lowerY, body.Right() - env.Right() - std::round(18 * s), body.Bottom() - lowerY};
    const float colW = knobs.w / 5.0f;
    const float r = std::round(std::min(17.0f * s, colW * 0.24f));
    const float row1 = knobs.y + small_->LineHeight() + std::round(6 * s) + r;
    const float row2 = row1 + 2 * r + small_->LineHeight() * 2 + std::round(22 * s);
    const ui::Color kc = theme::PaletteColor(track->color);
    using P = dsp::Sampler;
    const std::size_t top[] = {P::kGain, P::kPitch, P::kRoot, P::kStart, P::kVelocity};
    const std::size_t bottom[] = {P::kAttack, P::kDecay, P::kSustain, P::kRelease};
    for (int i = 0; i < 5; ++i) knob(top[i], {std::round(knobs.x + colW * (static_cast<float>(i) + 0.5f)), row1}, r, kc);
    for (int i = 0; i < 4; ++i) knob(bottom[i], {std::round(knobs.x + colW * (static_cast<float>(i) + 0.5f)), row2}, r, kc);
    // One-shot and reverse buttons stacked in the last column.
    knob(P::kOneShot, {std::round(knobs.x + colW * 4.5f), row2 - std::round(14 * s)}, r, kc);
    knob(P::kReverse, {std::round(knobs.x + colW * 4.5f), row2 + std::round(30 * s)}, r, kc);
}

} // namespace rgsdaw::app
