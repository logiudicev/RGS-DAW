// Piano Roll for the selected channel in the selected pattern: keys on the
// left with the key's root labelled on every octave, rows outside the scale
// shaded (or folded away), notes as rounded bars, velocity lane underneath.
// Note editing comes later; the key, snap, fold and fit tools work now.

#include "DawApp.h"
#include "DrawUtil.h"
#include "Theme.h"
#include "WidgetIds.h"

#include "rgsdaw/model/Edits.h"
#include "rgsdaw/model/Scales.h"
#include "rgsdaw/model/Timing.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <array>
#include <cmath>

namespace rgsdaw::app {

namespace {
bool IsBlackKey(int note) {
    const int pc = ((note % 12) + 12) % 12;
    return pc == 1 || pc == 3 || pc == 6 || pc == 8 || pc == 10;
}
std::string NoteName(int note) { return std::string(model::PitchClassName(note)) + std::to_string(note / 12 - 1); }
} // namespace

void DawApp::DrawPianoRoll(ui::Painter& p, const ui::Rect& body) {
    const float s = scale_;
    const model::Project& doc = undo_.Document();
    const model::Pattern* pat = doc.FindPattern(controller_.SelectedPattern());
    if (pat == nullptr) return;
    const std::uint32_t patternId = pat->id;
    const model::MusicalKey key = doc.KeyFor(patternId);
    const bool patternKey = pat->key.has_value();
    const ui::ControlStyle st = Style();
    const float line = std::max(1.0f, std::round(s));

    // Tool strip: key picker, snap, fold, fit.
    const float stripH = std::round(32 * s);
    const ui::Rect strip{body.x, body.y, body.w, stripH};
    p.Fill(strip, theme::Sk().panelBody);
    float x = strip.x + std::round(10 * s);
    const float bh = stripH - std::round(8 * s);
    const float by = strip.y + std::round(4 * s);
    {
        const std::string label = "Key: " + model::KeyLabel(key) + (patternKey ? "" : "  (song)");
        const float w = std::min(std::round(small_->Measure(label) + 24 * s), strip.w * 0.45f);
        const ui::Rect r{x, by, w, bh};
        const ui::WidgetId id = ui::MakeWidgetId(kWPianoKeyButton);
        Interact(id, r, [this, patternId](const ui::PointerEvent& e) {
            if (e.kind != ui::PointerEventKind::Click) return;
            // Type to filter: "e phr dom" finds E phrygian dominant.
            std::vector<PickerItem> items;
            items.push_back({"Use the song key", model::KeyLabel(undo_.Document().key), [this, patternId] {
                                 undo_.Do(model::MakeSetPatternKey(undo_.Document(), patternId, std::nullopt));
                             }});
            for (model::Scale sc : model::kAllScales) {
                for (int tonic = 0; tonic < 12; ++tonic) {
                    const model::MusicalKey k{tonic, sc};
                    items.push_back({model::KeyLabel(k), "", [this, patternId, k] {
                                         undo_.Do(model::MakeSetPatternKey(undo_.Document(), patternId, k));
                                     }});
                }
            }
            picker_.Open("Key for this pattern (type e.g. e phr dom)", std::move(items));
            SDL_StartTextInput(window_);
        });
        const ui::ControlState cs = pointer_.StateOf(id);
        p.FillRound(r, 5 * s, cs == ui::ControlState::Pressed ? theme::Sk().wellPressed : (cs == ui::ControlState::Hover ? theme::Sk().wellHover : theme::Sk().well));
        small_->Draw(list_, {r.x + std::round(10 * s), CentredY(r, *small_)}, FitText(*small_, label, r.w - 20 * s), theme::Sk().text);
        x = r.Right() + std::round(8 * s);
    }
    auto toggle = [&](std::uint32_t kind, const char* label, bool on, std::function<void()> action, const char* tip) {
        const float w = std::round(smallBold_->Measure(label) + 20 * s);
        const ui::Rect r{x, by, w, bh};
        const ui::WidgetId id = ui::MakeWidgetId(kind);
        Interact(id, r, [action](const ui::PointerEvent& e) {
            if (e.kind == ui::PointerEventKind::Click) action();
        });
        ui::ControlStyle ts = st;
        ts.radius = 5 * s;
        ui::DrawToggle(p, *smallBold_, r, label, on, theme::Sk().accent, pointer_.StateOf(id), true, ts);
        if (pointer_.StateOf(id) == ui::ControlState::Hover) DrawTooltip(p, r, tip);
        x = r.Right() + std::round(6 * s);
    };
    toggle(kWPianoSnap, "SNAP", pianoSnap_, [this] { pianoSnap_ = !pianoSnap_; }, "Snap new and moved notes to the scale");
    toggle(kWPianoFold, "FOLD", pianoFold_, [this] { pianoFold_ = !pianoFold_; }, "Show only the rows in the scale");
    const auto sel = controller_.SelectedTrack();
    // The selection belongs to the pattern and channel shown here.
    {
        const model::Pattern* pp = undo_.Document().FindPattern(patternId);
        const model::PatternChannel* pc = (pp != nullptr && sel) ? pp->Find(*sel) : nullptr;
        pianoNoteCount_ = pc != nullptr ? pc->notes.size() : 0;
        noteSel_.SyncTo(patternId, sel ? *sel : 0, pianoNoteCount_);
    }
    const std::string fitTip = noteSel_.Empty() ? "Fit all of this channel's notes to the scale"
                                                : "Fit the " + std::to_string(noteSel_.Indices().size()) + " selected note" +
                                                      (noteSel_.Indices().size() == 1 ? "" : "s") + " to the scale";
    toggle(kWPianoFit, "FIT", false,
           [this, patternId, sel] {
               if (!sel || pianoNoteCount_ == 0) return;
               undo_.Do(model::MakeFitNotesToScale(undo_.Document(), patternId, *sel, noteSel_.TargetsOrAll(pianoNoteCount_)));
           },
           fitTip.c_str());

    // Keys, grid and velocity lane.
    const float keysW = std::round(theme::Sk().pianoKeyWidth * s);
    const float velH = std::min(std::round(theme::Sk().velocityLaneHeight * s), std::round((body.h - stripH) * 0.3f));
    const float rowH = std::round(theme::Sk().pianoRowHeight * s);
    const ui::Rect keys{body.x, strip.Bottom(), keysW, body.h - stripH - velH - line};
    const ui::Rect grid{body.x + keysW, strip.Bottom(), body.w - keysW, keys.h};
    const ui::Rect vel{body.x + keysW, grid.Bottom() + line, body.w - keysW, velH};
    std::vector<int> rows;
    if (pianoFold_) {
        rows = model::FoldedRows(key);
    } else {
        for (int n = 127; n >= 0; --n) rows.push_back(n);
    }
    const float content = static_cast<float>(rows.size()) * rowH;
    // When the channel, pattern or folding changes, centre the view on the
    // channel's notes (or on C5 when it has none).
    const auto selTrack = controller_.SelectedTrack();
    const std::uint64_t viewKey = (std::uint64_t{patternId} << 33) ^ (std::uint64_t{selTrack.value_or(0)} << 1) ^ (pianoFold_ ? 1u : 0u);
    if (viewKey != pianoViewKey_) {
        pianoViewKey_ = viewKey;
        pianoScroll_ = -1.0f;
    }
    if (pianoScroll_ < 0.0f) {
        int centre = 72;
        if (selTrack) {
            if (const model::PatternChannel* pc = pat->Find(*selTrack); pc && !pc->notes.empty()) {
                int lo = 127;
                int hi = 0;
                for (const model::Note& n : pc->notes) {
                    lo = std::min(lo, n.key);
                    hi = std::max(hi, n.key);
                }
                centre = (lo + hi) / 2;
            }
        }
        for (std::size_t i = 0; i < rows.size(); ++i) {
            if (rows[i] <= centre) {
                pianoScroll_ = static_cast<float>(i) * rowH - grid.h * 0.5f + rowH * 0.5f;
                break;
            }
        }
    }
    pianoScroll_ = ui::ClampScroll(pianoScroll_, content, grid.h);
    auto wheel = [this](const ui::PointerEvent& e) {
        if (e.kind == ui::PointerEventKind::Wheel) pianoScroll_ -= e.wheel * 3 * theme::Sk().pianoRowHeight * scale_;
    };
    Interact(ui::MakeWidgetId(kWPianoGrid), grid, [this, wheel](const ui::PointerEvent& e) {
        if (e.kind == ui::PointerEventKind::Click) noteSel_.Clear(); // click empty grid: deselect
        wheel(e);
    });
    Interact(ui::MakeWidgetId(kWPianoKeys), keys, wheel);

    const std::uint32_t steps = pat->lengthSteps;
    const float pxStep = std::max(std::round(10 * s), std::floor(grid.w / static_cast<float>(std::max<std::uint32_t>(steps, 16))));
    const std::array<bool, 12> inScale = model::ScalePitchClasses(key);
    const bool chromatic = key.scale == model::Scale::Chromatic;
    const float top0 = std::round(grid.y - pianoScroll_);

    SetClip(grid);
    p.Fill(grid, theme::Sk().panelBody);
    for (std::size_t i = 0; i < rows.size(); ++i) {
        const float y = top0 + static_cast<float>(i) * rowH;
        if (y > grid.Bottom() || y + rowH < grid.y) continue;
        const int n = rows[i];
        const int pc = ((n % 12) + 12) % 12;
        // With a key, rows say in or out of the key (black keys stop mattering);
        // in chromatic every row is in, so the keyboard pattern shows instead.
        ui::Color c = IsBlackKey(n) ? theme::Sk().rowBlackKey : theme::Sk().panelBody;
        if (!chromatic) c = inScale[static_cast<std::size_t>(pc)] ? theme::Sk().rowInScale : theme::Sk().rowOutOfScale;
        if (model::IsRoot(n, key) && !chromatic) c = theme::Sk().rowRoot;
        p.Fill({grid.x, y, grid.w, rowH}, c);
        p.Fill({grid.x, y + rowH - line, grid.w, line}, theme::Sk().gap);
    }
    for (std::uint32_t st2 = 0; st2 <= steps; ++st2) {
        const float gx = std::round(grid.x + static_cast<float>(st2) * pxStep);
        const ui::Color c = st2 % (4 * doc.timeSignature.beatsPerBar) == 0 ? theme::Sk().gridBar : (st2 % 4 == 0 ? theme::Sk().gridBeat : theme::Sk().gridStep);
        p.Fill({gx, grid.y, line, grid.h}, c);
    }
    // Notes: other channels as ghosts, the selected channel in its colour.
    for (const model::PatternChannel& pc : pat->channels) {
        const model::Track* t = doc.FindTrack(pc.trackId);
        const bool mine = sel && *sel == pc.trackId;
        const ui::Color color = t ? theme::PaletteColor(t->color) : theme::Sk().face;
        for (std::size_t ni = 0; ni < pc.notes.size(); ++ni) {
            const model::Note& note = pc.notes[ni];
            const auto it = std::find(rows.begin(), rows.end(), note.key);
            if (it == rows.end()) continue; // folded away
            const float y = top0 + static_cast<float>(it - rows.begin()) * rowH;
            const ui::Rect r{std::round(grid.x + static_cast<float>(note.start) * pxStep) + line, y + line,
                             std::max(3 * s, std::round(static_cast<float>(note.length) * pxStep) - line), rowH - 2 * line};
            if (mine) {
                const ui::WidgetId nid = ui::MakeWidgetId(kWPianoNote, static_cast<std::uint32_t>(ni));
                Interact(nid, r, [this, ni, wheel](const ui::PointerEvent& e) {
                    if (e.kind == ui::PointerEventKind::Click) noteSel_.Click(ni, (e.mods & model::kModShift) != 0);
                    if (e.kind == ui::PointerEventKind::Wheel) wheel(e);
                });
                const ui::ControlState ns = pointer_.StateOf(nid);
                const ui::Color top = ns == ui::ControlState::Normal ? color : Brighten(color, 0.15f);
                p.FillRoundGradientV(r, 3 * s, top, {std::uint8_t(color.r * 4 / 5), std::uint8_t(color.g * 4 / 5), std::uint8_t(color.b * 4 / 5), 255});
                if (noteSel_.Contains(ni)) p.StrokeRound(r.Inset(-std::round(1 * s)), 4 * s, std::max(1.0f, std::round(1.5f * s)), theme::Sk().accent);
                if (r.w > smallBold_->Measure("C#0") + 8 * s) {
                    smallBold_->Draw(list_, {r.x + 3 * s, CentredY(r, *smallBold_)}, NoteName(note.key), theme::Sk().clipLabelText);
                }
            } else {
                p.FillRound(r, 3 * s, theme::WithAlpha(color, 60));
            }
        }
    }
    ClearClip();

    // Keys: white and black, with the root labelled on every octave.
    SetClip(keys);
    p.Fill(keys, theme::Sk().keyBlack);
    for (std::size_t i = 0; i < rows.size(); ++i) {
        const float y = top0 + static_cast<float>(i) * rowH;
        if (y > keys.Bottom() || y + rowH < keys.y) continue;
        const int n = rows[i];
        const bool black = IsBlackKey(n);
        const ui::Rect k{keys.x, y, black ? std::round(keys.w * 0.62f) : keys.w, rowH};
        p.Fill(k, black ? theme::Sk().keyBlack : theme::Sk().keyWhite);
        p.Fill({keys.x, y + rowH - line, keys.w, line}, black ? theme::Sk().keyBlack : theme::Sk().keyRootLabel);
        if (model::IsRoot(n, key) || (!pianoFold_ && ((n % 12) + 12) % 12 == 0 && chromatic)) {
            const std::string label = NoteName(n);
            const float lw = smallBold_->Measure(label);
            smallBold_->Draw(list_, {keys.Right() - lw - std::round(4 * s), CentredY({keys.x, y, keys.w, rowH}, *smallBold_)}, label,
                             black ? theme::Sk().text : theme::Sk().keyRootLabel);
        }
    }
    ClearClip();

    // Velocity lane.
    p.Fill(vel, theme::Sk().panelHeader);
    p.Fill({body.x, vel.y, keysW, vel.h}, theme::Sk().panelHeader);
    smallBold_->Draw(list_, {body.x + std::round(8 * s), vel.y + std::round(6 * s)}, "VEL", theme::Sk().textFaint);
    SetClip(vel);
    if (sel) {
        if (const model::PatternChannel* pc = pat->Find(*sel)) {
            const model::Track* t = doc.FindTrack(*sel);
            const ui::Color color = t ? theme::PaletteColor(t->color) : theme::Sk().face;
            for (const model::Note& note : pc->notes) {
                const float nx = std::round(vel.x + static_cast<float>(note.start) * pxStep) + 2 * s;
                const float h = (vel.h - 10 * s) * note.velocity;
                p.Fill({nx, vel.Bottom() - 4 * s - h, std::max(1.0f, std::round(2 * s)), h}, color);
                p.Circle({nx + s, vel.Bottom() - 4 * s - h}, 3 * s, color);
            }
        }
    }
    ClearClip();

    if (!sel) {
        const char* hint = "Select a channel to see its notes";
        const float hw = small_->Measure(hint);
        small_->Draw(list_, {std::round(grid.x + (grid.w - hw) * 0.5f), std::round(grid.y + grid.h * 0.5f)}, hint, theme::Sk().textDim);
    }
    if (content > grid.h) {
        const ui::Rect bar{grid.Right() - std::round(8 * s), grid.y + 2 * s, std::round(6 * s), grid.h - 4 * s};
        const ui::WidgetId sid = ui::MakeWidgetId(kWScroll, 3);
        Interact(sid, bar.Inset(-std::round(3 * s)), [this, bar, content, grid](const ui::PointerEvent& e) {
            if (e.kind == ui::PointerEventKind::DragStart) dragStartValue_ = pianoScroll_;
            if (e.kind == ui::PointerEventKind::Drag) pianoScroll_ = ui::ScrollOffsetFromDrag(dragStartValue_, e.dy, bar, content, grid.h, bar.w * 2.0f);
        });
        ui::DrawScrollbar(p, bar, content, grid.h, pianoScroll_, pointer_.StateOf(sid), st);
    }
}

} // namespace rgsdaw::app
