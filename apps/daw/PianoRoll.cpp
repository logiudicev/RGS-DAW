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

// --- Note editing helpers --------------------------------------------------------------

int DawApp::PianoRowAt(float y) const {
    if (pianoRows_.empty()) return 0;
    const int row = static_cast<int>(std::floor((y - pianoTop0_) / std::max(pianoRowH_, 1.0f)));
    return std::clamp(row, 0, static_cast<int>(pianoRows_.size()) - 1);
}

double DawApp::PianoStepAt(float x, bool snap, bool floor) const {
    const double step = std::max(0.0, static_cast<double>((x - pianoGrid_.x) / std::max(pianoPxStep_, 0.01f)));
    if (!snap) return step;
    const std::uint32_t bpb = undo_.Document().timeSignature.beatsPerBar;
    return SnapBeat(step / model::kStepsPerBeat, pianoSnapTime_, bpb, floor) * model::kStepsPerBeat;
}

void DawApp::PreviewKey(int key, float velocity) {
    // Through the channel's instrument when it has one, else the built-in voice.
    engine_.PreviewNote(pianoTrack_, key, velocity, NoteHz(key), kVoiceLevel * velocity, 0.25);
}

void DawApp::PianoBeginDrag(std::size_t anchor) {
    const model::Pattern* pat = undo_.Document().FindPattern(pianoPattern_);
    const model::PatternChannel* pc = pat ? pat->Find(pianoTrack_) : nullptr;
    if (pc == nullptr || anchor >= pc->notes.size()) return;
    if (!noteSel_.Contains(anchor)) noteSel_.Click(anchor, false);
    pianoDragIdx_ = noteSel_.Indices();
    pianoDragOrig_.clear();
    for (std::size_t i : pianoDragIdx_) pianoDragOrig_.push_back(pc->notes[i]);
    pianoDragAnchor_ = anchor;
    pianoLastPreviewKey_ = pc->notes[anchor].key;
    ++pianoGesture_;
}

void DawApp::PianoDragTo(const ui::PointerEvent& e, bool resize) {
    if (pianoDragIdx_.empty()) return;
    const auto at = std::find(pianoDragIdx_.begin(), pianoDragIdx_.end(), pianoDragAnchor_);
    if (at == pianoDragIdx_.end()) return;
    const model::Note anchor = pianoDragOrig_[static_cast<std::size_t>(at - pianoDragIdx_.begin())];
    const bool snap = (e.mods & model::kModAlt) == 0;
    const std::uint32_t bpb = undo_.Document().timeSignature.beatsPerBar;
    const double grid = snap ? SnapBeats(pianoSnapTime_, bpb) * model::kStepsPerBeat : 0.0;
    std::vector<model::Note> moved = pianoDragOrig_;
    std::string name;
    if (resize) {
        // The grabbed note's end follows the mouse; the others change by the same amount.
        double end = anchor.start + anchor.length + static_cast<double>(e.dx / pianoPxStep_);
        if (grid > 0.0) end = std::round(end / grid) * grid;
        const double minLen = grid > 0.0 ? grid : 0.25;
        const double delta = end - (anchor.start + anchor.length);
        for (model::Note& n : moved) n.length = std::max(minLen, n.length + delta);
        pianoLastLength_ = std::max(minLen, anchor.length + delta);
        name = moved.size() == 1 ? "Resize note" : "Resize " + std::to_string(moved.size()) + " notes";
    } else {
        // Time: the grabbed note's start lands on the grid; the group keeps its shape
        // and stops at step 0. Pitch: whole rows (folded rows when folding).
        double start = anchor.start + static_cast<double>(e.dx / pianoPxStep_);
        if (grid > 0.0) start = std::round(start / grid) * grid;
        double dStep = start - anchor.start;
        double minStart = 1e300;
        for (const model::Note& n : pianoDragOrig_) minStart = std::min(minStart, n.start);
        dStep = std::max(dStep, -minStart);
        const int dRow = PianoRowAt(e.position.y) - PianoRowAt(e.start.y);
        const model::MusicalKey key = undo_.Document().KeyFor(pianoPattern_);
        const bool toScale = pianoSnap_ && !pianoFold_ && key.scale != model::Scale::Chromatic;
        for (model::Note& n : moved) {
            n.start += dStep;
            const auto row = std::find(pianoRows_.begin(), pianoRows_.end(), n.key);
            if (row != pianoRows_.end()) {
                const int idx = std::clamp(static_cast<int>(row - pianoRows_.begin()) + dRow, 0, static_cast<int>(pianoRows_.size()) - 1);
                n.key = pianoRows_[static_cast<std::size_t>(idx)];
            }
            if (toScale && dRow != 0) n.key = model::SnapToScale(n.key, key);
        }
        name = moved.size() == 1 ? "Move note" : "Move " + std::to_string(moved.size()) + " notes";
        const int anchorKey = moved[static_cast<std::size_t>(at - pianoDragIdx_.begin())].key;
        if (anchorKey != pianoLastPreviewKey_) {
            pianoLastPreviewKey_ = anchorKey;
            PreviewKey(anchorKey, anchor.velocity);
        }
    }
    undo_.Do(model::MakeSetNotes(undo_.Document(), pianoPattern_, pianoTrack_, pianoDragIdx_, moved, name,
                                 "notes/" + std::to_string(pianoGesture_)),
             true);
    SyncWithDocument();
}

void DawApp::PianoCopy() {
    pianoClipboard_.clear();
    const model::Pattern* pat = undo_.Document().FindPattern(pianoPattern_);
    const model::PatternChannel* pc = pat ? pat->Find(pianoTrack_) : nullptr;
    if (pc == nullptr) return;
    for (std::size_t i : noteSel_.Indices()) {
        if (i < pc->notes.size()) pianoClipboard_.push_back(pc->notes[i]);
    }
    pluginNote_ = "Copied " + std::to_string(pianoClipboard_.size()) + (pianoClipboard_.size() == 1 ? " note" : " notes");
    DamageAll();
}

void DawApp::PianoCut() {
    PianoCopy();
    PianoDelete();
}

void DawApp::PianoPaste() {
    if (pianoClipboard_.empty() || pianoTrack_ == 0) return;
    // Pasted where they were copied from (FL Studio), into the shown pattern and channel.
    const std::size_t first = pianoNoteCount_;
    undo_.Do(model::MakeAddNotes(undo_.Document(), pianoPattern_, pianoTrack_, pianoClipboard_,
                                 pianoClipboard_.size() == 1 ? "Paste note" : "Paste " + std::to_string(pianoClipboard_.size()) + " notes"));
    noteSel_.SyncTo(pianoPattern_, pianoTrack_, first + pianoClipboard_.size());
    noteSel_.Clear();
    for (std::size_t i = 0; i < pianoClipboard_.size(); ++i) noteSel_.Click(first + i, true);
    SyncWithDocument();
}

void DawApp::PianoDuplicate() {
    const std::size_t first = pianoNoteCount_;
    const std::size_t count = noteSel_.Indices().size();
    const std::uint32_t bpb = undo_.Document().timeSignature.beatsPerBar;
    undo_.Do(model::MakeDuplicateNotes(undo_.Document(), pianoPattern_, pianoTrack_, noteSel_.Indices(),
                                       SnapBeats(Snap::Beat, bpb) * model::kStepsPerBeat));
    noteSel_.SyncTo(pianoPattern_, pianoTrack_, first + count);
    noteSel_.Clear();
    for (std::size_t i = 0; i < count; ++i) noteSel_.Click(first + i, true);
    SyncWithDocument();
}

void DawApp::QuantizeNotes(bool ends) {
    if (pianoNoteCount_ == 0) return;
    const std::uint32_t bpb = undo_.Document().timeSignature.beatsPerBar;
    double grid = SnapBeats(pianoSnapTime_, bpb) * model::kStepsPerBeat;
    if (grid <= 0.0) grid = 1.0; // snapping off: a step
    const std::size_t n = noteSel_.Empty() ? pianoNoteCount_ : noteSel_.Indices().size();
    if (auto e = model::MakeQuantizeNotes(undo_.Document(), pianoPattern_, pianoTrack_, noteSel_.TargetsOrAll(pianoNoteCount_), grid, ends)) {
        undo_.Do(std::move(e));
        pluginNote_ = "Quantized " + std::to_string(n) + (n == 1 ? " note" : " notes") + (ends ? " (starts and ends)" : "");
    } else {
        pluginNote_ = "Already on the grid";
    }
    DamageAll();
}

void DawApp::PianoDelete() {
    undo_.Do(model::MakeRemoveNotes(undo_.Document(), pianoPattern_, pianoTrack_, noteSel_.Indices()));
    noteSel_.Clear();
    SyncWithDocument();
}

bool DawApp::PianoHasSelection() const { return !noteSel_.Empty(); }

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
    {
        // Time grid for drawing, moving and resizing notes.
        const std::string label = std::string("Grid: ") + SnapName(pianoSnapTime_);
        const float w = std::round(smallBold_->Measure("Grid: 1/2 beat") + 20 * s);
        const ui::Rect r{x, by, w, bh};
        const ui::WidgetId id = ui::MakeWidgetId(kWPianoKeyButton, 1);
        Interact(id, r, [this](const ui::PointerEvent& e) {
            if (e.kind != ui::PointerEventKind::Click) return;
            std::vector<PickerItem> items;
            for (Snap sn : kAllSnaps) {
                items.push_back({std::string("Grid: ") + SnapName(sn), sn == pianoSnapTime_ ? "current" : "", [this, sn] {
                                     pianoSnapTime_ = sn;
                                     DamageAll();
                                 }});
            }
            picker_.Open("Note grid", std::move(items));
            SDL_StartTextInput(window_);
            DamageAll();
        });
        const ui::ControlState cs = pointer_.StateOf(id);
        p.FillRound(r, 5 * s, cs == ui::ControlState::Pressed ? theme::Sk().wellPressed : (cs == ui::ControlState::Hover ? theme::Sk().wellHover : theme::Sk().well));
        smallBold_->Draw(list_, {std::round(r.x + (r.w - smallBold_->Measure(label)) * 0.5f), CentredY(r, *smallBold_)}, label, theme::Sk().text);
        if (cs == ui::ControlState::Hover) DrawTooltip(p, r, "Where notes snap in time (Alt while dragging: off)");
        x = r.Right() + std::round(6 * s);
    }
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

    const std::string quantTip = (noteSel_.Empty() ? std::string("Quantize all of this channel's note starts") :
                                                      "Quantize the " + std::to_string(noteSel_.Indices().size()) + " selected note starts") +
                                 " to the grid (Q; Shift+Q: ends too)";
    toggle(kWPianoQuantize, "QUANT", false,
           [this, sel] {
               if (!sel) return;
               QuantizeNotes((SDL_GetModState() & SDL_KMOD_SHIFT) != 0);
           },
           quantTip.c_str());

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
    // Empty grid: click draws a note (with the last length used); drag draws one
    // and places it; Ctrl+drag selects with a box.
    Interact(ui::MakeWidgetId(kWPianoGrid), grid, [this, wheel](const ui::PointerEvent& e) {
        wheel(e);
        const bool ctrl = (e.mods & model::kModCtrl) != 0;
        auto draw = [this](ui::Point at, bool snap) -> std::optional<std::size_t> {
            if (pianoTrack_ == 0 || pianoRows_.empty()) return std::nullopt;
            int pitch = pianoRows_[static_cast<std::size_t>(PianoRowAt(at.y))];
            const model::MusicalKey mk = undo_.Document().KeyFor(pianoPattern_);
            if (pianoSnap_ && !pianoFold_ && mk.scale != model::Scale::Chromatic) pitch = model::SnapToScale(pitch, mk);
            const model::Note note{pitch, PianoStepAt(at.x, snap, true), pianoLastLength_, 0.8f};
            const std::size_t index = pianoNoteCount_;
            undo_.Do(model::MakeAddNotes(undo_.Document(), pianoPattern_, pianoTrack_, {note}, "Add note " + NoteName(pitch)));
            noteSel_.SyncTo(pianoPattern_, pianoTrack_, index + 1);
            noteSel_.Click(index, false);
            pianoNoteCount_ = index + 1;
            PreviewKey(pitch, note.velocity);
            SyncWithDocument();
            return index;
        };
        const bool snap = (e.mods & model::kModAlt) == 0;
        switch (e.kind) {
        case ui::PointerEventKind::Click:
            if (ctrl) break;
            if (!noteSel_.Empty() && (e.mods & model::kModShift) == 0) {
                noteSel_.Clear(); // the first click on empty space deselects, as in FL Studio
                DamageAll();
                break;
            }
            draw(e.position, snap);
            break;
        case ui::PointerEventKind::DragStart:
            if (ctrl) {
                pianoBox_ = PianoBox::Select;
                pianoBoxA_ = e.start;
                pianoBoxB_ = e.position;
            } else if (const auto index = draw(e.start, snap)) {
                PianoBeginDrag(*index);
            }
            break;
        case ui::PointerEventKind::Drag:
            if (pianoBox_ == PianoBox::Select) {
                pianoBoxB_ = e.position;
                DamageAll();
            } else {
                PianoDragTo(e, false);
            }
            break;
        case ui::PointerEventKind::DragEnd:
            if (pianoBox_ == PianoBox::Select) {
                const int r0 = PianoRowAt(std::min(pianoBoxA_.y, pianoBoxB_.y)), r1 = PianoRowAt(std::max(pianoBoxA_.y, pianoBoxB_.y));
                const double s0 = PianoStepAt(std::min(pianoBoxA_.x, pianoBoxB_.x), false, false);
                const double s1 = PianoStepAt(std::max(pianoBoxA_.x, pianoBoxB_.x), false, false);
                const model::Pattern* pt = undo_.Document().FindPattern(pianoPattern_);
                const model::PatternChannel* pc = pt ? pt->Find(pianoTrack_) : nullptr;
                if ((e.mods & model::kModShift) == 0) noteSel_.Clear();
                if (pc != nullptr) {
                    for (std::size_t i = 0; i < pc->notes.size(); ++i) {
                        const model::Note& n = pc->notes[i];
                        const auto row = std::find(pianoRows_.begin(), pianoRows_.end(), n.key);
                        if (row == pianoRows_.end()) continue;
                        const int ri = static_cast<int>(row - pianoRows_.begin());
                        if (ri >= r0 && ri <= r1 && n.start < s1 && n.start + n.length > s0 && !noteSel_.Contains(i)) noteSel_.Click(i, true);
                    }
                }
                pianoBox_ = PianoBox::None;
                DamageAll();
            }
            pianoDragIdx_.clear();
            break;
        default: break;
        }
    });
    // Keys: click to hear the note.
    Interact(ui::MakeWidgetId(kWPianoKeys), keys, [this, wheel](const ui::PointerEvent& e) {
        wheel(e);
        if (e.kind == ui::PointerEventKind::Click && !pianoRows_.empty()) PreviewKey(pianoRows_[static_cast<std::size_t>(PianoRowAt(e.position.y))], 0.8f);
    });

    const std::uint32_t steps = pat->lengthSteps;
    const float pxStep = std::max(std::round(10 * s), std::floor(grid.w / static_cast<float>(std::max<std::uint32_t>(steps, 16))));
    const std::array<bool, 12> inScale = model::ScalePitchClasses(key);
    const bool chromatic = key.scale == model::Scale::Chromatic;
    const float top0 = std::round(grid.y - pianoScroll_);
    pianoRows_ = rows;
    pianoGrid_ = grid;
    pianoTop0_ = top0;
    pianoRowH_ = rowH;
    pianoPxStep_ = pxStep;
    pianoPattern_ = patternId;
    pianoTrack_ = sel ? *sel : 0;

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
                    switch (e.kind) {
                    case ui::PointerEventKind::Click: {
                        noteSel_.Click(ni, (e.mods & (model::kModShift | model::kModCtrl)) != 0);
                        const model::Pattern* pt = undo_.Document().FindPattern(pianoPattern_);
                        const model::PatternChannel* chan = pt ? pt->Find(pianoTrack_) : nullptr;
                        if (chan != nullptr && ni < chan->notes.size()) {
                            PreviewKey(chan->notes[ni].key, chan->notes[ni].velocity);
                            pianoLastLength_ = chan->notes[ni].length; // FL: the next note gets this one's length
                        }
                        break;
                    }
                    case ui::PointerEventKind::RightClick:
                        undo_.Do(model::MakeRemoveNotes(undo_.Document(), pianoPattern_, pianoTrack_, {ni}));
                        noteSel_.Clear();
                        SyncWithDocument();
                        break;
                    case ui::PointerEventKind::DragStart: PianoBeginDrag(ni); break;
                    case ui::PointerEventKind::Drag: PianoDragTo(e, false); break;
                    case ui::PointerEventKind::DragEnd: pianoDragIdx_.clear(); break;
                    case ui::PointerEventKind::Wheel: wheel(e); break;
                    default: break;
                    }
                });
                const ui::ControlState ns = pointer_.StateOf(nid);
                const ui::Color top = ns == ui::ControlState::Normal ? color : Brighten(color, 0.15f);
                p.FillRoundGradientV(r, 3 * s, top, {std::uint8_t(color.r * 4 / 5), std::uint8_t(color.g * 4 / 5), std::uint8_t(color.b * 4 / 5), 255});
                if (noteSel_.Contains(ni)) p.StrokeRound(r.Inset(-std::round(1 * s)), 4 * s, std::max(1.0f, std::round(1.5f * s)), theme::Sk().accent);
                if (r.w > smallBold_->Measure("C#0") + 8 * s) {
                    smallBold_->Draw(list_, {r.x + 3 * s, CentredY(r, *smallBold_)}, NoteName(note.key), theme::Sk().clipLabelText);
                }
                // Right edge: drag to change the length.
                const ui::Rect edge{r.Right() - std::min(std::round(5 * s), r.w * 0.3f), r.y, std::round(7 * s), r.h};
                const ui::WidgetId eid = ui::MakeWidgetId(kWPianoNote, 0x10000u + static_cast<std::uint32_t>(ni));
                Interact(eid, edge, [this, ni](const ui::PointerEvent& e) {
                    if (e.kind == ui::PointerEventKind::DragStart) PianoBeginDrag(ni);
                    if (e.kind == ui::PointerEventKind::Drag) PianoDragTo(e, true);
                    if (e.kind == ui::PointerEventKind::DragEnd) pianoDragIdx_.clear();
                });
                if (pointer_.StateOf(eid) != ui::ControlState::Normal) {
                    p.Fill({r.Right() - std::round(2 * s), r.y, std::round(2 * s), r.h}, theme::Sk().text);
                }
            } else {
                p.FillRound(r, 3 * s, theme::WithAlpha(color, 60));
            }
        }
    }
    if (pianoBox_ == PianoBox::Select) {
        const ui::Rect box{std::min(pianoBoxA_.x, pianoBoxB_.x), std::min(pianoBoxA_.y, pianoBoxB_.y), std::fabs(pianoBoxB_.x - pianoBoxA_.x),
                           std::fabs(pianoBoxB_.y - pianoBoxA_.y)};
        p.Fill(box, theme::WithAlpha(theme::Sk().accent, 28));
        p.StrokeRound(box, 2 * s, line, theme::Sk().accent);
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
    // Velocity: drag a stem up or down (all selected notes move together when it's one of them).
    Interact(ui::MakeWidgetId(kWPianoGrid, 1), vel, [this, vel](const ui::PointerEvent& e) {
        const model::Pattern* pt = undo_.Document().FindPattern(pianoPattern_);
        const model::PatternChannel* pc = pt ? pt->Find(pianoTrack_) : nullptr;
        if (pc == nullptr) return;
        auto velocityAt = [&](float y) { return std::clamp(1.0f - (y - vel.y - 6 * scale_) / std::max(1.0f, vel.h - 10 * scale_), 0.05f, 1.0f); };
        if (e.kind == ui::PointerEventKind::DragStart || e.kind == ui::PointerEventKind::Click) {
            // The note whose stem is nearest the mouse.
            std::optional<std::size_t> best;
            float bestDx = 8 * scale_;
            for (std::size_t i = 0; i < pc->notes.size(); ++i) {
                const float nx = vel.x + static_cast<float>(pc->notes[i].start) * pianoPxStep_ + 3 * scale_;
                const float dx = std::fabs(nx - e.start.x);
                if (dx < bestDx) {
                    bestDx = dx;
                    best = i;
                }
            }
            pianoDragIdx_.clear();
            if (!best) return;
            pianoDragIdx_ = noteSel_.Contains(*best) ? noteSel_.Indices() : std::vector<std::size_t>{*best};
            ++pianoGesture_;
        }
        if (pianoDragIdx_.empty()) return;
        if (e.kind == ui::PointerEventKind::Click || e.kind == ui::PointerEventKind::DragStart || e.kind == ui::PointerEventKind::Drag) {
            const float v = std::round(velocityAt(e.position.y) * 100.0f) / 100.0f;
            std::vector<model::Note> changed;
            for (std::size_t i : pianoDragIdx_) {
                if (i >= pc->notes.size()) return;
                model::Note n = pc->notes[i];
                n.velocity = v;
                changed.push_back(n);
            }
            undo_.Do(model::MakeSetNotes(undo_.Document(), pianoPattern_, pianoTrack_, pianoDragIdx_, changed,
                                         "Set velocity to " + std::to_string(static_cast<int>(std::lround(v * 100.0f))) + "%",
                                         "vel/" + std::to_string(pianoGesture_)),
                     true);
            SyncWithDocument();
        }
        if (e.kind == ui::PointerEventKind::DragEnd || e.kind == ui::PointerEventKind::Click) pianoDragIdx_.clear();
    });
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
