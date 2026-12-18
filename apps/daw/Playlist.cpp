// Playlist (FL Studio style): a toolbar with tools, snap and the current
// pattern; lane headers; a ruler with the song position, loop region and song
// markers; and the clips.
//
// Tools (keys apply while the Playlist has focus):
//   Draw (P)   click empty space to place the current pattern; drag clips to
//              move them, drag a right edge to resize, right-click to delete
//   Paint (B)  drag across empty space to paint repeats of the pattern
//   Delete (D) click or sweep over clips to delete them
//   Mute (T)   click or sweep over clips to mute or unmute them
//   Slice (C)  click a clip to cut it at the snapped position
//   Select (E) drag a box to select; click to select
//   Zoom (Z)   drag a box to zoom to it; click zooms in, right-click out
// In every tool: Ctrl+drag on empty space selects with a box, Ctrl+click adds
// or removes a clip, and dragging a selected clip moves the whole selection.
// Alt while dragging turns snapping off. The wheel scrolls lanes,
// Shift+wheel scrolls time, Ctrl+wheel zooms around the mouse.

#include "DawApp.h"
#include "DrawUtil.h"
#include "Theme.h"
#include "WidgetIds.h"

#include "rgsdaw/model/Edits.h"
#include "rgsdaw/model/Sections.h"
#include "rgsdaw/model/Timing.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cmath>

namespace rgsdaw::app {

namespace {

constexpr float kPlaylistToolbarHeight = 36.0f; // logical

const char* ToolHint(PlaylistTool t) {
    switch (t) {
    case PlaylistTool::Draw: return "Click to place the pattern - drag to move - right-click to delete";
    case PlaylistTool::Paint: return "Drag across a lane to paint the pattern";
    case PlaylistTool::Delete: return "Click or sweep over clips to delete them";
    case PlaylistTool::Mute: return "Click or sweep over clips to mute them";
    case PlaylistTool::Slice: return "Click a clip to cut it at the snap line";
    case PlaylistTool::Select: return "Drag a box to select - drag a selected clip to move";
    case PlaylistTool::Zoom: return "Drag a range to zoom in - right-click to zoom out";
    case PlaylistTool::Comp: return "Drag across a take's phrase to hear that phrase from it - the channel's other takes go quiet there";
    }
    return "";
}

} // namespace

// --- Selection and editing ----------------------------------------------------------

bool DawApp::PlSelected(std::uint32_t id) const {
    return std::find(plSelection_.begin(), plSelection_.end(), id) != plSelection_.end();
}

void DawApp::PlSelectOnly(std::uint32_t id) { plSelection_.assign(1, id); }

void DawApp::PlToggleSelected(std::uint32_t id) {
    const auto it = std::find(plSelection_.begin(), plSelection_.end(), id);
    if (it != plSelection_.end()) plSelection_.erase(it);
    else plSelection_.push_back(id);
}

model::CommandScope DawApp::FocusScope() const {
    if (!focusPanel_ || !layoutInput_.panels[static_cast<std::size_t>(*focusPanel_)]) return model::CommandScope::Global;
    if (*focusPanel_ == PanelId::Playlist) return model::CommandScope::Playlist;
    if (*focusPanel_ == PanelId::PianoRoll) return model::CommandScope::PianoRoll;
    return model::CommandScope::Global;
}

void DawApp::SetPlaylistTool(int tool) {
    plTool_ = kAllTools[static_cast<std::size_t>(std::clamp(tool, 0, static_cast<int>(std::size(kAllTools)) - 1))];
    pluginNote_ = std::string("Playlist: ") + ToolName(plTool_) + " tool";
    DamageAll();
}

bool DawApp::PlaylistHasSelection() const {
    const auto& clips = undo_.Document().clips;
    return std::any_of(clips.begin(), clips.end(), [this](const model::Clip& c) { return PlSelected(c.id); });
}

void DawApp::PlaylistSelectAll() {
    plSelection_.clear();
    for (const model::Clip& c : undo_.Document().clips) plSelection_.push_back(c.id);
    DamageAll();
}

void DawApp::PlaylistCopy() {
    plClipboard_.clear();
    for (const model::Clip& c : undo_.Document().clips) {
        if (PlSelected(c.id)) plClipboard_.push_back(c);
    }
    pluginNote_ = "Copied " + std::to_string(plClipboard_.size()) + (plClipboard_.size() == 1 ? " clip" : " clips");
    DamageAll();
}

void DawApp::PlaylistCut() {
    PlaylistCopy();
    PlaylistDelete();
}

void DawApp::PlaylistPaste() {
    if (plClipboard_.empty()) {
        pluginNote_ = "Nothing to paste: copy clips with Ctrl+C";
        DamageAll();
        return;
    }
    const model::Project& doc = undo_.Document();
    const std::uint32_t first = doc.nextClipId;
    const double at = SnapBeat(songPositionBeat_, plSnap_, doc.timeSignature.beatsPerBar, true);
    undo_.Do(model::MakePasteClips(doc, plClipboard_, at));
    plSelection_.clear();
    for (std::uint32_t id = first; id < undo_.Document().nextClipId; ++id) plSelection_.push_back(id);
    SyncWithDocument();
}

void DawApp::PlaylistDuplicate() {
    const std::uint32_t first = undo_.Document().nextClipId;
    // FL Studio places the copies on the next bar (with snapping off: the next step).
    const double grid = SnapBeats(plSnap_ == Snap::None ? Snap::Step : Snap::Bar, undo_.Document().timeSignature.beatsPerBar);
    undo_.Do(model::MakeDuplicateClips(undo_.Document(), plSelection_, grid));
    if (undo_.Document().nextClipId != first) {
        plSelection_.clear();
        for (std::uint32_t id = first; id < undo_.Document().nextClipId; ++id) plSelection_.push_back(id);
    }
    SyncWithDocument();
}

void DawApp::PlaylistDelete() {
    undo_.Do(model::MakeRemoveClips(undo_.Document(), plSelection_));
    plSelection_.clear();
    SyncWithDocument();
}

void DawApp::PlaceClipAt(model::ClipKind kind, std::uint32_t patternId, std::uint32_t trackId, std::uint32_t lane, double beat,
                         bool select, const std::string& mergeKey) {
    const model::Project& doc = undo_.Document();
    model::Clip clip;
    clip.kind = kind;
    clip.lane = std::min(lane, model::kMaxPlaylistLanes - 1);
    clip.startBeat = std::max(0.0, beat);
    if (kind == model::ClipKind::Pattern) {
        const model::Pattern* pat = doc.FindPattern(patternId);
        if (pat == nullptr) return;
        clip.patternId = patternId;
        clip.lengthBeats = doc.PatternBeats(*pat);
    } else {
        const model::Track* t = doc.FindTrack(trackId);
        if (t == nullptr || !t->take) return;
        const auto take = TakeStreamFor(*t->take);
        if (!take || take->Frames() == 0) return;
        clip.trackId = trackId;
        clip.take = t->take; // keeps playing this take when the channel records again
        clip.lengthBeats = FrameToBeat(doc, take->Frames(), device_ ? device_->SampleRate() : 48000.0);
    }
    const std::uint32_t id = doc.nextClipId;
    auto edit = model::MakeAddClip(doc, clip);
    if (!edit) return;
    if (mergeKey.empty()) {
        undo_.Do(std::move(edit));
    } else {
        model::Project after = doc;
        edit->Apply(after);
        const std::string what = kind == model::ClipKind::Pattern ? doc.FindPattern(patternId)->name : "take";
        undo_.Do(model::MakeSnapshotEdit(doc, std::move(after), "Paint " + what, mergeKey), true);
    }
    if (select && undo_.Document().FindClip(id) != nullptr) PlSelectOnly(id);
}

// --- Drag and drop onto the grid -------------------------------------------------------

void DawApp::PlStartDrop(model::ClipKind kind, std::uint32_t patternId, std::uint32_t trackId) {
    plDrop_ = {true, kind, patternId, trackId, {}};
}

void DawApp::PlDropMoved(const ui::PointerEvent& e) {
    plDrop_.at = e.position;
    DamageAll();
}

void DawApp::PlFinishDrop() {
    if (!plDrop_.active) return;
    const PlDrop drop = plDrop_;
    plDrop_.active = false;
    if (!plGridRect_.Contains(drop.at)) {
        DamageAll();
        return;
    }
    const model::Project& doc = undo_.Document();
    const double beat = SnapBeat(PlBeatAtX(drop.at.x), plSnap_, doc.timeSignature.beatsPerBar, true);
    PlaceClipAt(drop.kind, drop.patternId, drop.trackId, PlLaneAtY(drop.at.y), beat, true);
    focusPanel_ = PanelId::Playlist;
    SyncWithDocument();
    DamageAll();
}

std::uint32_t DawApp::PlLaneAtY(float y) const {
    const model::Project& doc = undo_.Document();
    const LaneLayout lanes(doc, static_cast<std::uint32_t>(doc.lanes.size()), theme::Sk().playlistLaneHeight, scale_);
    return lanes.LaneAt(y - plGridRect_.y + plScrollY_);
}

double DawApp::PlBeatAtX(float x) const {
    return std::max(0.0, plScrollBeats_ + static_cast<double>((x - plGridRect_.x) / std::max(plPpb_, 0.01f)));
}

std::uint32_t DawApp::PlClipAt(ui::Point at) const {
    for (auto it = plClipRects_.rbegin(); it != plClipRects_.rend(); ++it) {
        if (it->second.Contains(at)) return it->first;
    }
    return 0;
}

// --- Toolbar ---------------------------------------------------------------------------

void DawApp::DrawToolIcon(ui::Painter& p, PlaylistTool tool, const ui::Rect& r, ui::Color c) {
    const float s = scale_;
    const float w = std::max(1.5f, 1.6f * s);
    const float x0 = r.x, y0 = r.y, x1 = r.Right(), y1 = r.Bottom();
    const float cx = r.x + r.w * 0.5f, cy = r.y + r.h * 0.5f;
    switch (tool) {
    case PlaylistTool::Draw: // pencil
        p.Line({x0 + r.w * 0.22f, y1 - r.h * 0.22f}, {x1 - r.w * 0.2f, y0 + r.h * 0.2f}, w * 1.8f, c);
        p.Line({x0 + r.w * 0.12f, y1 - r.h * 0.12f}, {x0 + r.w * 0.24f, y1 - r.h * 0.3f}, w, c);
        break;
    case PlaylistTool::Paint: // brush
        p.Line({cx + r.w * 0.05f, cy - r.h * 0.05f}, {x1 - r.w * 0.15f, y0 + r.h * 0.15f}, w * 1.3f, c);
        p.Circle({x0 + r.w * 0.33f, y1 - r.h * 0.33f}, r.w * 0.17f, c);
        break;
    case PlaylistTool::Delete: { // bin
        p.Line({x0 + r.w * 0.18f, y0 + r.h * 0.28f}, {x1 - r.w * 0.18f, y0 + r.h * 0.28f}, w, c);
        p.Line({cx - r.w * 0.1f, y0 + r.h * 0.15f}, {cx + r.w * 0.1f, y0 + r.h * 0.15f}, w, c);
        const ui::Rect body{x0 + r.w * 0.28f, y0 + r.h * 0.36f, r.w * 0.44f, r.h * 0.5f};
        p.StrokeRound(body, 2 * s, w, c);
        p.Line({cx, body.y + 3 * s}, {cx, body.Bottom() - 3 * s}, w * 0.8f, c);
        break;
    }
    case PlaylistTool::Mute: // speaker with a slash
        p.FillRound({x0 + r.w * 0.16f, cy - r.h * 0.12f, r.w * 0.16f, r.h * 0.24f}, s, c);
        p.Line({x0 + r.w * 0.32f, cy - r.h * 0.1f}, {x0 + r.w * 0.5f, cy - r.h * 0.28f}, w, c);
        p.Line({x0 + r.w * 0.32f, cy + r.h * 0.1f}, {x0 + r.w * 0.5f, cy + r.h * 0.28f}, w, c);
        p.Line({x0 + r.w * 0.5f, cy - r.h * 0.28f}, {x0 + r.w * 0.5f, cy + r.h * 0.28f}, w, c);
        p.Line({x0 + r.w * 0.62f, cy - r.h * 0.16f}, {x1 - r.w * 0.12f, cy + r.h * 0.16f}, w, c);
        p.Line({x0 + r.w * 0.62f, cy + r.h * 0.16f}, {x1 - r.w * 0.12f, cy - r.h * 0.16f}, w, c);
        break;
    case PlaylistTool::Slice: // knife through a bar
        p.StrokeRound({x0 + r.w * 0.12f, cy - r.h * 0.12f, r.w * 0.76f, r.h * 0.24f}, 2 * s, w * 0.8f, c);
        p.Line({cx, y0 + r.h * 0.1f}, {cx, y1 - r.h * 0.1f}, w * 1.4f, c);
        break;
    case PlaylistTool::Select: { // dashed box
        const ui::Rect b{x0 + r.w * 0.16f, y0 + r.h * 0.2f, r.w * 0.68f, r.h * 0.6f};
        const float d = r.w * 0.14f;
        for (float x = b.x; x < b.Right(); x += 2 * d) {
            const float e = std::min(x + d, b.Right());
            p.Line({x, b.y}, {e, b.y}, w * 0.8f, c);
            p.Line({x, b.Bottom()}, {e, b.Bottom()}, w * 0.8f, c);
        }
        for (float y = b.y; y < b.Bottom(); y += 2 * d) {
            const float e = std::min(y + d, b.Bottom());
            p.Line({b.x, y}, {b.x, e}, w * 0.8f, c);
            p.Line({b.Right(), y}, {b.Right(), e}, w * 0.8f, c);
        }
        break;
    }
    case PlaylistTool::Zoom: // magnifier
        p.Arc({cx - r.w * 0.08f, cy - r.h * 0.08f}, r.w * 0.26f, w, 0.0f, 7.0f, c);
        p.Line({cx + r.w * 0.12f, cy + r.h * 0.12f}, {x1 - r.w * 0.14f, y1 - r.h * 0.14f}, w * 1.5f, c);
        break;
    case PlaylistTool::Comp: { // stacked takes, the middle phrase picked
        const float lh = r.h * 0.16f;
        for (int i = 0; i < 3; ++i) {
            const float y = y0 + r.h * (0.18f + 0.24f * static_cast<float>(i));
            p.StrokeRound({x0 + r.w * 0.12f, y, r.w * 0.76f, lh}, s, w * 0.7f, c);
        }
        p.FillRound({cx - r.w * 0.16f, y0 + r.h * 0.42f, r.w * 0.32f, lh}, s, c);
        break;
    }
    }
}

void DawApp::DrawPlaylistToolbar(ui::Painter& p, const ui::Rect& r) {
    const float s = scale_;
    const model::Project& doc = undo_.Document();
    p.Fill(r, theme::Sk().rowAlt);
    const float pad = std::round(6 * s);
    const float bh = r.h - 2 * pad;
    float x = r.x + std::round(8 * s);
    const float radius = std::round(5 * s);
    auto stateColor = [&](ui::ControlState cs, ui::Color normal) {
        return cs == ui::ControlState::Pressed ? theme::Sk().facePressed : (cs == ui::ControlState::Hover ? theme::Sk().faceHover : normal);
    };

    // Tools.
    for (std::size_t i = 0; i < std::size(kAllTools); ++i) {
        const PlaylistTool tool = kAllTools[i];
        const ui::Rect b{x, r.y + pad, bh + std::round(4 * s), bh};
        const ui::WidgetId id = ui::MakeWidgetId(kWPlaylistTool, static_cast<std::uint32_t>(i));
        Interact(id, b, [this, i](const ui::PointerEvent& e) {
            if (e.kind == ui::PointerEventKind::Click) SetPlaylistTool(static_cast<int>(i));
        });
        const ui::ControlState cs = pointer_.StateOf(id);
        const bool on = plTool_ == tool;
        if (on) p.FillRound(b, radius, cs == ui::ControlState::Pressed ? Darken(theme::Sk().accent, 0.15f) : theme::Sk().accent);
        else if (cs != ui::ControlState::Normal) p.FillRound(b, radius, stateColor(cs, theme::Sk().face));
        const float icon = std::round(bh * 0.72f);
        DrawToolIcon(p, tool, {std::round(b.x + (b.w - icon) * 0.5f), std::round(b.y + (b.h - icon) * 0.5f), icon, icon},
                     on ? theme::Sk().textOnColor : (cs == ui::ControlState::Normal ? theme::Sk().textDim : theme::Sk().text));
        if (cs == ui::ControlState::Hover) DrawTooltip(p, b, std::string(ToolName(tool)) + " (" + ToolKey(tool) + ")");
        x = b.Right() + std::round(3 * s);
    }
    x += std::round(10 * s);

    // A labelled button: a well with text that changes shade on hover and press.
    auto button = [&](std::uint32_t idx, float w, const std::string& label, bool on, auto&& onEvent, const std::string& tip) {
        const ui::Rect b{x, r.y + pad, w, bh};
        const ui::WidgetId id = ui::MakeWidgetId(kWPlaylistTool, 100 + idx);
        Interact(id, b, onEvent);
        const ui::ControlState cs = pointer_.StateOf(id);
        p.FillRound(b, radius, on ? (cs == ui::ControlState::Pressed ? Darken(theme::Sk().accent, 0.15f) : theme::Sk().accent)
                                  : stateColor(cs, theme::Sk().well));
        smallBold_->Draw(list_, {std::round(b.x + (b.w - smallBold_->Measure(label)) * 0.5f), CentredY(b, *smallBold_)}, label,
                         on ? theme::Sk().textOnColor : theme::Sk().text);
        if (cs == ui::ControlState::Hover && !tip.empty()) DrawTooltip(p, b, tip);
        x = b.Right() + std::round(4 * s);
        return b;
    };

    // Snap menu.
    const std::string snapLabel = std::string("Snap: ") + SnapName(plSnap_);
    button(0, smallBold_->Measure("Snap: 1/2 beat") + std::round(20 * s), snapLabel, false,
           [this](const ui::PointerEvent& e) {
               if (e.kind != ui::PointerEventKind::Click) return;
               std::vector<PickerItem> items;
               for (Snap sn : kAllSnaps) {
                   items.push_back({std::string("Snap to ") + SnapName(sn), sn == plSnap_ ? "current" : "", [this, sn] {
                                        plSnap_ = sn;
                                        DamageAll();
                                    }});
               }
               picker_.Open("Snap clips to", std::move(items));
               SDL_StartTextInput(window_);
               DamageAll();
           },
           "Where clips snap when placed, moved or cut (Alt while dragging: off)");
    x += std::round(8 * s);

    // Current pattern: arrows, and a name box you can drag onto the grid.
    const model::Pattern* pat = doc.FindPattern(controller_.SelectedPattern());
    button(1, bh, "<", false, [this](const ui::PointerEvent& e) {
        if (e.kind == ui::PointerEventKind::Click) RunControl("toolbar.pattern_previous");
    }, "Previous pattern (PageUp)");
    {
        const float w = std::clamp(std::round(r.w * 0.16f), std::round(110 * s), std::round(200 * s));
        const ui::Rect b{x, r.y + pad, w, bh};
        const ui::WidgetId id = ui::MakeWidgetId(kWPlaylistTool, 120);
        Interact(id, b, [this](const ui::PointerEvent& e) {
            switch (e.kind) {
            case ui::PointerEventKind::Click: {
                std::vector<PickerItem> items;
                for (const model::Pattern& pt : undo_.Document().patterns) {
                    const std::uint32_t pid = pt.id;
                    items.push_back({pt.name, pid == controller_.SelectedPattern() ? "current" : "",
                                     [this, pid] { controller_.SelectPattern(pid); }});
                }
                picker_.Open("Choose a pattern", std::move(items));
                SDL_StartTextInput(window_);
                DamageAll();
                break;
            }
            case ui::PointerEventKind::DragStart: PlStartDrop(model::ClipKind::Pattern, controller_.SelectedPattern(), 0); break;
            case ui::PointerEventKind::Drag: PlDropMoved(e); break;
            case ui::PointerEventKind::DragEnd: PlFinishDrop(); break;
            default: break;
            }
        });
        const ui::ControlState cs = pointer_.StateOf(id);
        p.FillRound(b, radius, stateColor(cs, theme::Sk().well));
        const ui::Color pc = pat ? theme::PaletteColor(pat->color) : theme::Sk().face;
        p.FillRound({b.x + std::round(6 * s), b.y + std::round(6 * s), std::round(4 * s), b.h - std::round(12 * s)}, s, pc);
        const std::string name = pat ? pat->name : "No pattern";
        regular_->Draw(list_, {b.x + std::round(16 * s), CentredY(b, *regular_)}, FitText(*regular_, name, b.w - 24 * s), theme::Sk().text);
        if (cs == ui::ControlState::Hover) DrawTooltip(p, b, "Click to choose - drag onto a lane to place it");
        x = b.Right() + std::round(4 * s);
    }
    button(2, bh, ">", false, [this](const ui::PointerEvent& e) {
        if (e.kind == ui::PointerEventKind::Click) RunControl("toolbar.pattern_next");
    }, "Next pattern (PageDown)");
    button(3, bh, "+", false, [this](const ui::PointerEvent& e) {
        if (e.kind == ui::PointerEventKind::Click) RunControl("toolbar.pattern_new");
    }, "New pattern (F4)");
    x += std::round(8 * s);

    // Loop on/off.
    button(4, smallBold_->Measure("LOOP") + std::round(22 * s), "LOOP", doc.markers.loop,
           [this](const ui::PointerEvent& e) {
               if (e.kind != ui::PointerEventKind::Click) return;
               model::SongMarkers m = undo_.Document().markers;
               m.loop = !m.loop;
               undo_.Do(model::MakeSetMarkers(undo_.Document(), m));
               SyncWithDocument();
           },
           "Loop the region on the ruler (drag in the ruler to set it)");

    // What the tool does, on the right when there's room.
    const std::string hint = std::string(ToolName(plTool_)) + ": " + ToolHint(plTool_);
    const float room = r.Right() - x - std::round(12 * s);
    if (room > 120 * s) {
        const std::string fitted = FitText(*small_, hint, room);
        small_->Draw(list_, {r.Right() - small_->Measure(fitted) - std::round(12 * s), CentredY(r, *small_)}, fitted, theme::Sk().textDim);
    }
}

// --- The Playlist ----------------------------------------------------------------------

void DawApp::DrawPlaylist(ui::Painter& p, const ui::Rect& body) {
    const float s = scale_;
    const model::Project& doc = undo_.Document();
    const std::uint32_t bpb = std::max<std::uint32_t>(1, doc.timeSignature.beatsPerBar);
    const double perBar = bpb;

    const float toolbarH = std::min(std::round(kPlaylistToolbarHeight * s), std::round(body.h * 0.4f));
    DrawPlaylistToolbar(p, {body.x, body.y, body.w, toolbarH});
    const ui::Rect area{body.x, body.y + toolbarH, body.w, body.h - toolbarH};

    const float headerW = std::min(std::round(theme::Sk().playlistHeaderWidth * s), std::round(area.w * 0.35f));
    const float rulerH = std::round((theme::Sk().rulerHeight + 14.0f) * s);
    const float sectionH = std::round(22 * s); // the song's sections, under the ruler
    const ui::Rect ruler{area.x + headerW, area.y, area.w - headerW, rulerH};
    const ui::Rect sectionStrip{area.x + headerW, area.y + rulerH, area.w - headerW, sectionH};
    const float topH = rulerH + sectionH;
    const ui::Rect grid{area.x + headerW, area.y + topH, area.w - headerW, area.h - topH};
    const ui::Rect heads{area.x, area.y + topH, headerW, area.h - topH};
    const float ppb = std::max(2.0f, plPixelsPerBeat_ * s);
    const float line = std::max(1.0f, std::round(s));
    plScrollBeats_ = std::max(0.0, plScrollBeats_);
    plGridRect_ = grid;
    plPpb_ = ppb;

    // Lanes: enough to fill the view and a few past the last clip.
    std::uint32_t lastLane = 0;
    for (const model::Clip& c : doc.clips) lastLane = std::max(lastLane, c.lane);
    const LaneLayout lanesAll(doc, static_cast<std::uint32_t>(doc.lanes.size()), theme::Sk().playlistLaneHeight, s);
    std::uint32_t lanes = std::max<std::uint32_t>(lastLane + 4, static_cast<std::uint32_t>(doc.lanes.size()) + 1);
    while (lanes < model::kMaxPlaylistLanes && lanesAll.Top(lanes) < grid.h) ++lanes;
    const float content = lanesAll.Top(lanes);
    if (plRevealLane_) {
        // A new clip (an automation clip from the Mixer): bring its track into view.
        const float top = lanesAll.Top(*plRevealLane_), bot = top + lanesAll.Height(*plRevealLane_);
        if (top < plScrollY_) plScrollY_ = top;
        else if (bot > plScrollY_ + grid.h) plScrollY_ = bot - grid.h;
        plRevealLane_.reset();
    }
    plScrollY_ = ui::ClampScroll(plScrollY_, content, grid.h);

    auto beatToX = [&](double beat) { return grid.x + static_cast<float>((beat - plScrollBeats_) * static_cast<double>(ppb)); };
    auto xToBeat = [&](float x) { return plScrollBeats_ + static_cast<double>((x - grid.x) / ppb); };
    auto laneTop = [&](std::uint32_t lane) { return std::round(grid.y - plScrollY_ + lanesAll.Top(lane)); };
    auto laneH = [&](std::uint32_t lane) { return lanesAll.Height(lane); };

    auto wheel = [this, grid, ppb](const ui::PointerEvent& e) {
        if (e.mods & model::kModCtrl) {
            const double beatAtMouse = plScrollBeats_ + static_cast<double>((e.position.x - grid.x) / ppb);
            plPixelsPerBeat_ = std::clamp(plPixelsPerBeat_ * (e.wheel > 0 ? 1.25f : 0.8f), 3.0f, 400.0f);
            const float newPpb = plPixelsPerBeat_ * scale_;
            plScrollBeats_ = std::max(0.0, beatAtMouse - static_cast<double>((e.position.x - grid.x) / newPpb));
        } else if (e.mods & model::kModShift) {
            plScrollBeats_ = std::max(0.0, plScrollBeats_ - static_cast<double>(e.wheel * 4.0f * 24.0f / plPixelsPerBeat_));
        } else {
            plScrollY_ -= e.wheel * std::round(theme::Sk().playlistLaneHeight * scale_);
        }
        DamageAll();
    };
    // Zoom the time axis so beats [b0, b1] fill the grid, or by a factor around a beat.
    auto zoomTo = [this, grid](double b0, double b1) {
        if (b1 - b0 < 0.25) return;
        plPixelsPerBeat_ = std::clamp(static_cast<float>(static_cast<double>(grid.w / scale_) / (b1 - b0)), 3.0f, 400.0f);
        plScrollBeats_ = std::max(0.0, b0);
        DamageAll();
    };
    auto zoomBy = [this, grid](double beat, float factor) {
        const float atX = grid.x + static_cast<float>((beat - plScrollBeats_)) * plPixelsPerBeat_ * scale_;
        plPixelsPerBeat_ = std::clamp(plPixelsPerBeat_ * factor, 3.0f, 400.0f);
        plScrollBeats_ = std::max(0.0, beat - static_cast<double>((atX - grid.x) / (plPixelsPerBeat_ * scale_)));
        DamageAll();
    };

    // Backgrounds.
    p.Fill(heads, theme::Sk().panelHeader);
    p.Fill(ruler, theme::Sk().ruler);
    p.Fill({area.x, area.y, headerW, topH}, theme::Sk().ruler);

    // --- Grid (empty space): what a press does depends on the tool.
    const ui::WidgetId gridId = ui::MakeWidgetId(kWPlaylistGrid);
    Interact(gridId, grid, [this, wheel, zoomTo, zoomBy](const ui::PointerEvent& e) {
        const model::Project& d = undo_.Document();
        const std::uint32_t bp = std::max<std::uint32_t>(1, d.timeSignature.beatsPerBar);
        const Snap snap = (e.mods & model::kModAlt) ? Snap::None : plSnap_;
        const bool ctrl = (e.mods & model::kModCtrl) != 0;
        auto sweep = [this](ui::Point at) {
            const std::uint32_t id = PlClipAt(at);
            if (id == 0 || std::find(plSwept_.begin(), plSwept_.end(), id) != plSwept_.end()) return;
            plSwept_.push_back(id);
            const model::Clip* c = undo_.Document().FindClip(id);
            if (c == nullptr) return;
            if (plTool_ == PlaylistTool::Delete) undo_.Do(model::MakeRemoveClips(undo_.Document(), {id}));
            else undo_.Do(model::MakeSetClipsMuted(undo_.Document(), {id}, !c->muted));
            SyncWithDocument();
        };
        switch (e.kind) {
        case ui::PointerEventKind::Wheel: wheel(e); break;
        case ui::PointerEventKind::Click:
            if (ctrl) break;
            if (plTool_ == PlaylistTool::Draw || plTool_ == PlaylistTool::Paint) {
                PlaceClipAt(model::ClipKind::Pattern, controller_.SelectedPattern(), 0, PlLaneAtY(e.position.y),
                            SnapBeat(PlBeatAtX(e.position.x), snap, bp, true), true);
                SyncWithDocument();
            } else if (plTool_ == PlaylistTool::Zoom) {
                zoomBy(PlBeatAtX(e.position.x), 2.0f);
            } else if (plTool_ == PlaylistTool::Select) {
                plSelection_.clear();
            }
            break;
        case ui::PointerEventKind::RightClick:
            if (plTool_ == PlaylistTool::Zoom) zoomBy(PlBeatAtX(e.position.x), 0.5f);
            break;
        case ui::PointerEventKind::DragStart:
            ++plGesture_;
            plSwept_.clear();
            if (ctrl || plTool_ == PlaylistTool::Select || plTool_ == PlaylistTool::Zoom) {
                plBox_ = plTool_ == PlaylistTool::Zoom && !ctrl ? PlBox::Zoom : PlBox::Select;
                plBoxA_ = e.start;
                plBoxB_ = e.position;
            } else if (plTool_ == PlaylistTool::Paint || plTool_ == PlaylistTool::Draw) {
                // Paint: the pattern repeats behind the mouse, one length at a time.
                const model::Pattern* pat = d.FindPattern(controller_.SelectedPattern());
                if (pat == nullptr) break;
                plPaintLane_ = PlLaneAtY(e.start.y);
                const double b = SnapBeat(PlBeatAtX(e.start.x), snap, bp, true);
                PlaceClipAt(model::ClipKind::Pattern, pat->id, 0, plPaintLane_, b, true, plTool_ == PlaylistTool::Paint ? PlKey("paint") : std::string());
                plPaintNextBeat_ = b + d.PatternBeats(*pat);
                SyncWithDocument();
            } else if (plTool_ == PlaylistTool::Delete || plTool_ == PlaylistTool::Mute) {
                sweep(e.position);
            }
            break;
        case ui::PointerEventKind::Drag:
            if (plBox_ != PlBox::None) {
                plBoxB_ = e.position;
                DamageAll();
            } else if (plTool_ == PlaylistTool::Paint || plTool_ == PlaylistTool::Draw) {
                const model::Pattern* pat = d.FindPattern(controller_.SelectedPattern());
                if (pat == nullptr || plTool_ != PlaylistTool::Paint) break;
                const double len = d.PatternBeats(*pat);
                while (PlBeatAtX(e.position.x) >= plPaintNextBeat_ && len > 0.0) {
                    PlaceClipAt(model::ClipKind::Pattern, pat->id, 0, plPaintLane_, plPaintNextBeat_, false, PlKey("paint"));
                    plPaintNextBeat_ += len;
                }
                SyncWithDocument();
            } else if (plTool_ == PlaylistTool::Delete || plTool_ == PlaylistTool::Mute) {
                sweep(e.position);
            }
            break;
        case ui::PointerEventKind::DragEnd:
            if (plBox_ == PlBox::Select) {
                const double b0 = PlBeatAtX(std::min(plBoxA_.x, plBoxB_.x)), b1 = PlBeatAtX(std::max(plBoxA_.x, plBoxB_.x));
                const std::uint32_t l0 = PlLaneAtY(std::min(plBoxA_.y, plBoxB_.y)), l1 = PlLaneAtY(std::max(plBoxA_.y, plBoxB_.y));
                if (!ctrl) plSelection_.clear();
                for (std::uint32_t id : ClipsInBox(d, b0, b1, l0, l1)) {
                    if (!PlSelected(id)) plSelection_.push_back(id);
                }
            } else if (plBox_ == PlBox::Zoom) {
                zoomTo(PlBeatAtX(std::min(plBoxA_.x, plBoxB_.x)), PlBeatAtX(std::max(plBoxA_.x, plBoxB_.x)));
            }
            plBox_ = PlBox::None;
            DamageAll();
            break;
        default: break;
        }
    });

    // Bar shading, the skin's picture, lane lines, beat and bar lines.
    SetClip(grid);
    const double firstBeat = std::floor(plScrollBeats_);
    const double lastBeat = xToBeat(grid.Right()) + 1.0;
    for (double bar = std::floor(firstBeat / perBar) * perBar; bar < lastBeat; bar += perBar) {
        if (static_cast<long long>(bar / perBar) % 2 == 1) {
            p.Fill({beatToX(bar), grid.y, static_cast<float>(perBar) * ppb, grid.h}, theme::Sk().barShade);
        }
    }
    DrawPanelImage(p, "playlist", grid, 0.0f, "panels");
    if (doc.markers.loop) {
        const float lx0 = beatToX(doc.markers.loopStartBeat), lx1 = beatToX(doc.markers.loopEndBeat);
        p.Fill({lx0, grid.y, lx1 - lx0, grid.h}, theme::WithAlpha(theme::Sk().accent, 14));
    }
    for (std::uint32_t lane = 0; lane < lanes; ++lane) {
        const float top = laneTop(lane);
        if (top > grid.Bottom()) break;
        if (top + laneH(lane) < grid.y) continue;
        if (doc.Lane(lane).muted) p.Fill({grid.x, top, grid.w, laneH(lane)}, theme::WithAlpha(theme::Sk().gap, 120));
        p.Fill({grid.x, top + laneH(lane) - line, grid.w, line}, theme::Sk().gap);
    }
    if (ppb >= 10 * s) {
        const double sub = SnapBeats(plSnap_, bpb);
        const double stepLines = (sub > 0.0 && sub < 1.0 && ppb * static_cast<float>(sub) >= 8 * s) ? sub : 1.0;
        for (double b = std::floor(firstBeat / stepLines) * stepLines; b < lastBeat; b += stepLines) {
            if (std::fmod(b, perBar) == 0.0) continue;
            const bool onBeat = std::fmod(b, 1.0) == 0.0;
            p.Fill({std::round(beatToX(b)), grid.y, line, grid.h}, onBeat ? theme::Sk().gridBeat : theme::Sk().gridStep);
        }
    }
    for (double bar = std::floor(firstBeat / perBar) * perBar; bar < lastBeat; bar += perBar) {
        p.Fill({std::round(beatToX(bar)), grid.y, line, grid.h}, theme::Sk().gridBar);
    }
    ClearClip();

    // --- Ruler: bar numbers below; the loop region and song markers above.
    // Click: move the song position. Drag: set the loop region. Right-click: loop on/off.
    const float markH = std::round(ruler.h * 0.47f);
    const ui::Rect markRow{ruler.x, ruler.y, ruler.w, markH};
    Interact(ui::MakeWidgetId(kWPlaylistRuler), ruler, [this, wheel](const ui::PointerEvent& e) {
        const model::Project& d = undo_.Document();
        const std::uint32_t bp = std::max<std::uint32_t>(1, d.timeSignature.beatsPerBar);
        const Snap snap = (e.mods & model::kModAlt) ? Snap::None : plSnap_;
        switch (e.kind) {
        case ui::PointerEventKind::Wheel: wheel(e); break;
        case ui::PointerEventKind::Click:
            songPositionBeat_ = SnapBeat(PlBeatAtX(e.position.x), snap, bp, true);
            engine_.Seek(BeatFrame(songPositionBeat_));
            if (!songMode_ && engine_.IsPlaying()) engine_.Seek(0);
            DamageAll();
            break;
        case ui::PointerEventKind::RightClick: {
            model::SongMarkers m = d.markers;
            m.loop = !m.loop;
            undo_.Do(model::MakeSetMarkers(d, m));
            SyncWithDocument();
            break;
        }
        case ui::PointerEventKind::DragStart:
            ++plGesture_;
            plRulerDragStart_ = SnapBeat(PlBeatAtX(e.start.x), snap, bp);
            break;
        case ui::PointerEventKind::Drag: {
            const double b = SnapBeat(PlBeatAtX(e.position.x), snap, bp);
            if (std::fabs(b - plRulerDragStart_) < 1e-9) break;
            model::SongMarkers m = d.markers;
            m.loop = true;
            m.loopStartBeat = std::min(b, plRulerDragStart_);
            m.loopEndBeat = std::max(b, plRulerDragStart_);
            undo_.Do(model::MakeSetMarkers(d, m, PlKey("loop-make")), true);
            SyncWithDocument();
            break;
        }
        default: break;
        }
    });
    SetClip(ruler);
    // Loop region (only while looping).
    if (doc.markers.loop) {
        const float lx0 = std::round(beatToX(doc.markers.loopStartBeat)), lx1 = std::round(beatToX(doc.markers.loopEndBeat));
        const ui::Color fill = doc.markers.loop ? theme::Sk().accentSoft : theme::WithAlpha(theme::Sk().textFaint, 40);
        const ui::Color edge = doc.markers.loop ? theme::Sk().accent : theme::Sk().textFaint;
        const ui::Rect band{lx0, markRow.y + std::round(3 * s), std::max(2.0f, lx1 - lx0), markH - std::round(5 * s)};
        p.FillRound(band, 3 * s, fill);
        // Edge handles: drag to move either end.
        for (int end = 0; end < 2; ++end) {
            const float hx = end == 0 ? band.x : band.Right();
            const ui::Rect handle{hx - std::round(4 * s), band.y, std::round(8 * s), band.h};
            const ui::WidgetId hid = ui::MakeWidgetId(kWPlaylistMarker, static_cast<std::uint32_t>(end));
            Interact(hid, handle, [this, end](const ui::PointerEvent& e) {
                if (e.kind == ui::PointerEventKind::DragStart) ++plGesture_;
                if (e.kind != ui::PointerEventKind::Drag) return;
                const model::Project& d = undo_.Document();
                const Snap snap = (e.mods & model::kModAlt) ? Snap::None : plSnap_;
                const double b = SnapBeat(PlBeatAtX(e.position.x), snap, d.timeSignature.beatsPerBar);
                model::SongMarkers m = d.markers;
                if (end == 0) m.loopStartBeat = std::min(b, m.loopEndBeat - 0.25);
                else m.loopEndBeat = std::max(b, m.loopStartBeat + 0.25);
                undo_.Do(model::MakeSetMarkers(d, m, PlKey("loop-edge")), true);
                SyncWithDocument();
            });
            const bool hot = pointer_.StateOf(hid) != ui::ControlState::Normal;
            p.FillRound({hx - std::round((hot ? 2.0f : 1.0f) * s), band.y, std::round((hot ? 4.0f : 2.0f) * s), band.h}, s, edge);
        }
    }
    // Song start and end markers: drag to move; double-click the end to follow the clips again.
    auto marker = [&](std::uint32_t which, double beat, ui::Color c, const char* label, bool automatic) {
        const float mx = std::round(beatToX(beat));
        const float mw = smallBold_->Measure(label) + std::round(8 * s);
        const ui::Rect flag{which == 0 ? mx : mx - mw, markRow.y + std::round(2 * s), mw, markH - std::round(3 * s)};
        const ui::WidgetId mid = ui::MakeWidgetId(kWPlaylistMarker, 10 + which);
        Interact(mid, flag, [this, which](const ui::PointerEvent& e) {
            const model::Project& d = undo_.Document();
            model::SongMarkers m = d.markers;
            if (e.kind == ui::PointerEventKind::DoubleClick && which == 1) {
                m.endBeat.reset();
                undo_.Do(model::MakeSetMarkers(d, m));
                SyncWithDocument();
                return;
            }
            if (e.kind == ui::PointerEventKind::DragStart) ++plGesture_;
            if (e.kind != ui::PointerEventKind::Drag) return;
            const Snap snap = (e.mods & model::kModAlt) ? Snap::None : plSnap_;
            const double b = SnapBeat(PlBeatAtX(e.position.x), snap, d.timeSignature.beatsPerBar);
            if (which == 0) m.startBeat = std::max(0.0, std::min(b, d.SongEndBeat() - 0.25));
            else m.endBeat = std::max(b, m.startBeat + 0.25);
            undo_.Do(model::MakeSetMarkers(d, m, PlKey(which == 0 ? "song-start" : "song-end")), true);
            if (which == 0) songPositionBeat_ = std::max(songPositionBeat_, 0.0);
            SyncWithDocument();
        });
        const ui::ControlState cs = pointer_.StateOf(mid);
        const ui::Color fill = automatic ? theme::WithAlpha(c, cs == ui::ControlState::Normal ? 90 : 160) : (cs == ui::ControlState::Normal ? c : Brighten(c, 0.15f));
        p.FillRound(flag, 2 * s, fill);
        p.Fill({mx - (which == 0 ? 0.0f : line), flag.y, line * 1.5f, ruler.Bottom() - flag.y}, fill);
        smallBold_->Draw(list_, {flag.x + std::round(4 * s), CentredY(flag, *smallBold_)}, label, theme::Sk().textOnColor);
        if (cs == ui::ControlState::Hover) {
            DrawTooltip(p, flag, which == 0 ? "Song start: drag to move" : (automatic ? "Song end (after the last clip): drag to set" : "Song end: drag to move, double-click to follow the clips"));
        }
    };
    marker(0, doc.markers.startBeat, theme::Sk().good, "S", false);
    if (doc.SongEndBeat() > 0.0) marker(1, doc.SongEndBeat(), theme::Sk().danger, "E", !doc.markers.endBeat.has_value());
    // Bar numbers, spaced so they never crowd.
    const float barPx = static_cast<float>(perBar) * ppb;
    int every = 1;
    while (barPx * static_cast<float>(every) < smallBold_->Measure("000") + 12 * s) every *= 2;
    const float numY = markRow.Bottom() + std::round((ruler.h - markH - smallBold_->LineHeight()) * 0.5f);
    for (double bar = std::floor(firstBeat / perBar) * perBar; bar < lastBeat; bar += perBar) {
        const auto n = static_cast<long long>(bar / perBar) + 1;
        const float x = std::round(beatToX(bar));
        if ((n - 1) % every != 0) {
            p.Fill({x, ruler.Bottom() - 4 * s, line, 4 * s}, theme::Sk().gridBeat);
            continue;
        }
        p.Fill({x, markRow.Bottom(), line, ruler.Bottom() - markRow.Bottom()}, theme::Sk().gridBar);
        smallBold_->Draw(list_, {x + std::round(7 * s), numY}, std::to_string(n), theme::Sk().textDim);
    }
    ClearClip();

    DrawSectionStrip(p, sectionStrip, {area.x, sectionStrip.y, headerW, sectionH}, grid.x, ppb);

    // --- Lane headers: colour, name, mute and solo; drag the bottom edge to resize.
    SetClip(heads);
    for (std::uint32_t lane = 0; lane < lanes; ++lane) {
        const float top = laneTop(lane);
        if (top > heads.Bottom()) break;
        const float lh = laneH(lane);
        if (top + lh < heads.y) continue;
        const ui::Rect h{heads.x, top, heads.w, lh};
        const model::PlaylistLane info = doc.Lane(lane);
        const ui::WidgetId lid = ui::MakeWidgetId(kWPlaylistLane, lane);
        Interact(lid, h, [this, lane, wheel](const ui::PointerEvent& e) {
            if (e.kind == ui::PointerEventKind::Wheel) wheel(e);
            if (e.kind == ui::PointerEventKind::Click) {
                // Select the lane's clips (Ctrl adds them).
                if ((e.mods & model::kModCtrl) == 0) plSelection_.clear();
                for (const model::Clip& c : undo_.Document().clips) {
                    if (c.lane == lane && !PlSelected(c.id)) plSelection_.push_back(c.id);
                }
                DamageAll();
            }
            if (e.kind == ui::PointerEventKind::DoubleClick) {
                picker_.OpenText("Lane name", undo_.Document().LaneName(lane), [this, lane](const std::string& typed) {
                    model::PlaylistLane l = undo_.Document().Lane(lane);
                    l.name = typed == "Track " + std::to_string(lane + 1) ? std::string() : typed;
                    undo_.Do(model::MakeSetLane(undo_.Document(), lane, l));
                    DamageAll();
                });
                SDL_StartTextInput(window_);
                DamageAll();
            }
        });
        const ui::ControlState hs = pointer_.StateOf(lid);
        ui::Color bg = lane % 2 == 1 ? theme::Sk().rowAlt : theme::Sk().panelHeader;
        if (hs != ui::ControlState::Normal) bg = theme::Sk().rowHover;
        p.Fill(h, bg);
        p.Fill({h.x, h.Bottom() - line, h.w, line}, theme::Sk().gap);
        // Colour strip: click to choose the lane colour.
        const ui::Rect strip{h.x, h.y, std::round(14 * s), h.h - line};
        const ui::WidgetId cid = ui::MakeWidgetId(kWPlaylistLaneColor, lane);
        Interact(cid, strip, [this, lane](const ui::PointerEvent& e) {
            if (e.kind != ui::PointerEventKind::Click) return;
            std::vector<PickerItem> items;
            const char* names[] = {"Orange", "Blue", "Green", "Purple", "Yellow", "Teal", "Pink", "Amber"};
            items.push_back({"No colour", undo_.Document().Lane(lane).color == model::kNoLaneColor ? "current" : "", [this, lane] {
                                 model::PlaylistLane l = undo_.Document().Lane(lane);
                                 l.color = model::kNoLaneColor;
                                 undo_.Do(model::MakeSetLane(undo_.Document(), lane, l));
                             }});
            for (std::uint8_t i = 0; i < 8; ++i) {
                items.push_back({std::string("Colour: ") + names[i], i == undo_.Document().Lane(lane).color ? "current" : "", [this, lane, i] {
                                     model::PlaylistLane l = undo_.Document().Lane(lane);
                                     l.color = i;
                                     undo_.Do(model::MakeSetLane(undo_.Document(), lane, l));
                                 }});
            }
            picker_.Open(undo_.Document().LaneName(lane) + " colour", std::move(items));
            SDL_StartTextInput(window_);
            DamageAll();
        });
        const ui::Color laneColor = info.color == model::kNoLaneColor ? theme::Sk().face : theme::PaletteColor(info.color);
        const bool stripHot = pointer_.StateOf(cid) != ui::ControlState::Normal;
        p.FillRound({h.x + std::round(4 * s), h.y + std::round(4 * s), std::round((stripHot ? 6.0f : 4.0f) * s), h.h - std::round(8 * s)}, s,
                    info.muted ? theme::WithAlpha(laneColor, 90) : laneColor);
        // Mute and solo.
        const float bw = std::round(20 * s), bht = std::min(std::round(18 * s), h.h - std::round(8 * s));
        float bx = h.Right() - std::round(8 * s) - bw;
        for (int k = 1; k >= 0; --k) { // solo on the right, mute left of it
            const bool isMute = k == 0;
            const bool on = isMute ? info.muted : info.solo;
            const ui::Rect b{bx, std::round(h.y + (std::min(h.h, std::round(theme::Sk().playlistLaneHeight * s)) - bht) * 0.5f), bw, bht};
            const ui::WidgetId bid = ui::MakeWidgetId(isMute ? kWPlaylistLaneMute : kWPlaylistLaneSolo, lane);
            Interact(bid, b, [this, lane, isMute](const ui::PointerEvent& e) {
                if (e.kind != ui::PointerEventKind::Click) return;
                model::PlaylistLane l = undo_.Document().Lane(lane);
                if (isMute) l.muted = !l.muted;
                else l.solo = !l.solo;
                undo_.Do(model::MakeSetLane(undo_.Document(), lane, l));
                SyncWithDocument();
            });
            ui::DrawToggle(p, *smallBold_, b, isMute ? "M" : "S", on, isMute ? theme::Sk().warning : theme::Sk().good, pointer_.StateOf(bid), true, Style());
            if (pointer_.StateOf(bid) == ui::ControlState::Hover) DrawTooltip(p, b, isMute ? "Mute this lane" : "Solo this lane");
            bx -= bw + std::round(3 * s);
        }
        const float nameX = h.x + std::round(16 * s);
        const ui::Rect nameRow{h.x, h.y, h.w, std::min(h.h, std::round(theme::Sk().playlistLaneHeight * s))};
        small_->Draw(list_, {nameX, CentredY(nameRow, *small_)}, FitText(*small_, doc.LaneName(lane), bx - nameX - 4 * s),
                     info.muted ? theme::Sk().textFaint : (info.name.empty() ? theme::Sk().textDim : theme::Sk().text));
        // Bottom edge: drag to resize, double-click for the default height.
        const ui::Rect edge{h.x, h.Bottom() - std::round(4 * s), h.w, std::round(7 * s)};
        const ui::WidgetId eid = ui::MakeWidgetId(kWPlaylistLaneEdge, lane);
        Interact(eid, edge, [this, lane, lh](const ui::PointerEvent& e) {
            model::PlaylistLane l = undo_.Document().Lane(lane);
            if (e.kind == ui::PointerEventKind::DoubleClick) {
                l.height = 0.0f;
                undo_.Do(model::MakeSetLane(undo_.Document(), lane, l));
            }
            if (e.kind == ui::PointerEventKind::DragStart) {
                ++plGesture_;
                plLaneDragStart_ = lh / scale_;
            }
            if (e.kind == ui::PointerEventKind::Drag) {
                l.height = std::clamp(std::round(plLaneDragStart_ + e.dy / scale_), model::kMinLaneHeight, model::kMaxLaneHeight);
                undo_.Do(model::MakeSetLane(undo_.Document(), lane, l, PlKey("lane-height")), true);
            }
            DamageAll();
        });
        if (pointer_.StateOf(eid) != ui::ControlState::Normal) p.Fill({h.x, h.Bottom() - std::round(2 * s), h.w, std::round(2 * s)}, theme::Sk().accent);
    }
    ClearClip();

    // --- Clips.
    SetClip(grid);
    plClipRects_.clear();
    const double rate = device_ ? device_->SampleRate() : 48000.0;
    const float clipRadius = theme::Sk().clipRadius * theme::Sk().radiusScale * s;
    for (const model::Clip& clip : doc.clips) {
        const float x0 = beatToX(clip.startBeat);
        const float x1 = beatToX(clip.startBeat + clip.lengthBeats);
        const float top = laneTop(clip.lane);
        const float lh = laneH(clip.lane);
        if (x1 < grid.x || x0 > grid.Right() || top > grid.Bottom() || top + lh < grid.y) continue;
        const ui::Rect r{std::round(x0) + line, top + std::round(2 * s), std::max(4 * s, std::round(x1 - x0) - line), lh - std::round(4 * s)};
        plClipRects_.push_back({clip.id, r});
        std::string name;
        ui::Color color = theme::Sk().face;
        const model::Pattern* pat = nullptr;
        const model::Track* owner = nullptr;
        if (clip.kind == model::ClipKind::Pattern) {
            pat = doc.FindPattern(clip.patternId);
            if (pat) {
                name = pat->name;
                color = theme::PaletteColor(pat->color);
            }
        } else if (clip.kind == model::ClipKind::Automation && clip.automation) {
            name = AutomationName(*clip.automation);
            if (!model::AutomationTargetExists(doc, *clip.automation)) name += " (gone)";
            color = AutomationColor(*clip.automation);
        } else if (clip.kind == model::ClipKind::Audio) {
            owner = doc.FindTrack(clip.trackId);
            if (owner) {
                // "Vocal take 2": takes numbered in recording order (their file
                // names carry the time), so comped pieces say where they're from.
                name = owner->name + " take";
                std::vector<std::string> takes = doc.TakesOf(owner->id);
                if (const std::string* file = doc.TakeOf(clip); file != nullptr && takes.size() > 1) {
                    std::sort(takes.begin(), takes.end());
                    const auto at = std::find(takes.begin(), takes.end(), *file);
                    if (at != takes.end()) name += " " + std::to_string(at - takes.begin() + 1);
                }
                color = theme::PaletteColor(owner->color);
            }
        }
        const bool audible = doc.ClipAudible(clip);
        const std::uint32_t cid = clip.id;
        const ui::WidgetId wid = ui::MakeWidgetId(kWPlaylistClip, cid);
        // An automation clip's curve box (below the title), for its points.
        AutomationBox autoBox;
        {
            const float tH = std::min(r.h, std::round(15 * s));
            autoBox.left = x0;
            autoBox.top = r.y + tH + std::round(4 * s);
            autoBox.height = std::max(1.0f, r.h - tH - std::round(8 * s));
            autoBox.pxPerBeat = ppb;
            autoBox.offsetBeats = clip.offsetBeats;
            autoBox.lengthBeats = clip.lengthBeats;
        }
        Interact(wid, r, [this, cid, wheel, zoomBy, autoBox, s](const ui::PointerEvent& e) {
            const model::Project& d = undo_.Document();
            const model::Clip* c = d.FindClip(cid);
            if (c == nullptr) return;
            // Automation points (Draw, Paint, Select): drag one to move it,
            // double-click to add one, right-click one to delete it.
            const bool pointTools = plTool_ == PlaylistTool::Draw || plTool_ == PlaylistTool::Paint || plTool_ == PlaylistTool::Select;
            if (c->kind == model::ClipKind::Automation && c->automation && pointTools && (e.mods & model::kModCtrl) == 0) {
                const std::vector<model::AutomationPoint>& pts = c->automation->points;
                const float hitR = std::round(7 * s);
                const auto pointBeat = [&](float x) {
                    // Snapped on the song's grid (Alt: free), kept inside the clip.
                    const std::uint32_t bpb2 = std::max<std::uint32_t>(1, d.timeSignature.beatsPerBar);
                    const Snap snap2 = (e.mods & model::kModAlt) ? Snap::None : plSnap_;
                    const double song = SnapBeat(c->startBeat + (autoBox.BeatAt(x) - c->offsetBeats), snap2, bpb2);
                    return std::clamp(song - c->startBeat + c->offsetBeats, c->offsetBeats, c->offsetBeats + c->lengthBeats);
                };
                switch (e.kind) {
                case ui::PointerEventKind::DragStart:
                    if (auto hit = AutomationPointAt(pts, autoBox, e.start.x, e.start.y, hitR)) {
                        PlSelectOnly(cid);
                        ++plGesture_;
                        plAutoDrag_ = AutomationDrag{cid, *hit};
                        return;
                    }
                    break;
                case ui::PointerEventKind::Drag:
                    if (plAutoDrag_ && plAutoDrag_->clip == cid) {
                        auto moved = model::MoveAutomationPoint(pts, plAutoDrag_->point, pointBeat(e.position.x), autoBox.ValueAt(e.position.y));
                        undo_.Do(model::MakeSetAutomationPoints(d, cid, std::move(moved), PlKey("auto")), true);
                        SyncWithDocument();
                        return;
                    }
                    break;
                case ui::PointerEventKind::DragEnd:
                    if (plAutoDrag_ && plAutoDrag_->clip == cid) {
                        plAutoDrag_.reset();
                        DamageAll();
                        return;
                    }
                    break;
                case ui::PointerEventKind::DoubleClick:
                    if (e.position.y >= autoBox.top - std::round(4 * s)) {
                        auto [added, at] = model::InsertAutomationPoint(pts, pointBeat(e.position.x), autoBox.ValueAt(e.position.y));
                        (void)at;
                        undo_.Do(model::MakeSetAutomationPoints(d, cid, std::move(added)));
                        SyncWithDocument();
                        return;
                    }
                    break;
                case ui::PointerEventKind::RightClick:
                    if (auto hit = AutomationPointAt(pts, autoBox, e.position.x, e.position.y, hitR); hit && pts.size() > 1) {
                        undo_.Do(model::MakeSetAutomationPoints(d, cid, model::RemoveAutomationPoint(pts, *hit)));
                        SyncWithDocument();
                        return;
                    }
                    break;
                default: break;
                }
            }
            const std::uint32_t bp = std::max<std::uint32_t>(1, d.timeSignature.beatsPerBar);
            const Snap snap = (e.mods & model::kModAlt) ? Snap::None : plSnap_;
            const bool ctrl = (e.mods & model::kModCtrl) != 0;
            const bool sweeping = plTool_ == PlaylistTool::Delete || plTool_ == PlaylistTool::Mute;
            auto sweepAt = [this](ui::Point at) {
                const std::uint32_t id = PlClipAt(at);
                if (id == 0 || std::find(plSwept_.begin(), plSwept_.end(), id) != plSwept_.end()) return;
                plSwept_.push_back(id);
                const model::Clip* hit = undo_.Document().FindClip(id);
                if (hit == nullptr) return;
                if (plTool_ == PlaylistTool::Delete) undo_.Do(model::MakeRemoveClips(undo_.Document(), {id}));
                else undo_.Do(model::MakeSetClipsMuted(undo_.Document(), {id}, !hit->muted));
                std::erase(plSelection_, id);
                SyncWithDocument();
            };
            switch (e.kind) {
            case ui::PointerEventKind::Wheel: wheel(e); break;
            case ui::PointerEventKind::Click:
                if (sweeping && !ctrl) {
                    plSwept_.clear();
                    sweepAt(e.position);
                } else if (plTool_ == PlaylistTool::Slice && !ctrl) {
                    undo_.Do(model::MakeSliceClip(d, cid, SnapBeat(PlBeatAtX(e.position.x), snap, bp)));
                    SyncWithDocument();
                } else if (plTool_ == PlaylistTool::Zoom && !ctrl) {
                    zoomBy(PlBeatAtX(e.position.x), 2.0f);
                } else if (plTool_ == PlaylistTool::Comp && !ctrl) {
                    // A click picks this take for the clip's whole span (a loop pass).
                    if (c->kind == model::ClipKind::Audio) {
                        undo_.Do(model::MakeCompRange(d, cid, c->startBeat, c->startBeat + c->lengthBeats));
                        SyncWithDocument();
                    }
                } else if (ctrl) {
                    PlToggleSelected(cid);
                } else {
                    PlSelectOnly(cid);
                }
                break;
            case ui::PointerEventKind::DoubleClick:
                if (c->kind == model::ClipKind::Pattern) {
                    controller_.SelectPattern(c->patternId);
                    layoutInput_.panels[static_cast<std::size_t>(PanelId::ChannelRack)] = true;
                } else if (c->kind == model::ClipKind::Automation && c->automation) {
                    // On the title: show what it moves (the Mixer, or the effect).
                    const model::Automation& a = *c->automation;
                    if (a.target == model::AutomationTarget::ChannelVolume || a.target == model::AutomationTarget::ChannelPan) controller_.Select(a.id);
                    layoutInput_.panels[static_cast<std::size_t>(PanelId::Mixer)] = true;
                } else {
                    controller_.Select(c->trackId);
                }
                break;
            case ui::PointerEventKind::RightClick:
                if (plTool_ == PlaylistTool::Mute) {
                    undo_.Do(model::MakeSetClipsMuted(d, {cid}, !c->muted));
                } else if (plTool_ == PlaylistTool::Zoom) {
                    zoomBy(PlBeatAtX(e.position.x), 0.5f);
                } else {
                    undo_.Do(model::MakeRemoveClips(d, {cid}));
                    std::erase(plSelection_, cid);
                }
                SyncWithDocument();
                break;
            case ui::PointerEventKind::DragStart:
                if (sweeping) {
                    plSwept_.clear();
                    sweepAt(e.start);
                    break;
                }
                if (plTool_ == PlaylistTool::Comp) {
                    plCompClip_ = c->kind == model::ClipKind::Audio ? cid : 0;
                    plCompFrom_ = plCompTo_ = SnapBeat(PlBeatAtX(e.start.x), snap, bp);
                    break;
                }
                if (plTool_ == PlaylistTool::Slice || plTool_ == PlaylistTool::Zoom) break;
                if (!PlSelected(cid)) PlSelectOnly(cid);
                ++plGesture_;
                plDragAnchorBeat_ = c->startBeat;
                plDragAppliedBeats_ = 0.0;
                plDragAppliedLanes_ = 0;
                dragClipLane_ = c->lane;
                break;
            case ui::PointerEventKind::Drag: {
                if (sweeping) {
                    sweepAt(e.position);
                    break;
                }
                if (plTool_ == PlaylistTool::Comp) {
                    plCompTo_ = SnapBeat(PlBeatAtX(e.position.x), snap, bp);
                    DamageAll();
                    break;
                }
                if (plTool_ == PlaylistTool::Slice || plTool_ == PlaylistTool::Zoom) break;
                // Move the selection by whole snap steps, keeping the grabbed clip on the grid.
                const double wantStart = SnapBeat(plDragAnchorBeat_ + static_cast<double>(e.dx / plPpb_), snap, bp);
                const double wantBeats = wantStart - plDragAnchorBeat_;
                const int wantLanes = static_cast<int>(PlLaneAtY(e.position.y)) - static_cast<int>(PlLaneAtY(e.start.y));
                undo_.Do(model::MakeMoveClips(d, plSelection_, wantLanes - plDragAppliedLanes_, wantBeats - plDragAppliedBeats_, PlKey("move")), true);
                if (const model::Clip* moved = undo_.Document().FindClip(cid)) {
                    plDragAppliedBeats_ = moved->startBeat - plDragAnchorBeat_;
                    plDragAppliedLanes_ = static_cast<int>(moved->lane) - static_cast<int>(dragClipLane_);
                }
                SyncWithDocument();
                break;
            }
            case ui::PointerEventKind::DragEnd:
                if (plTool_ == PlaylistTool::Comp && plCompClip_ == cid) {
                    const double from = std::min(plCompFrom_, plCompTo_), to = std::max(plCompFrom_, plCompTo_);
                    if (auto edit = model::MakeCompRange(d, cid, from, to)) {
                        undo_.Do(std::move(edit));
                        SyncWithDocument();
                    }
                    plCompClip_ = 0;
                    DamageAll();
                }
                break;
            default: break;
            }
        });
        const ui::ControlState cs = pointer_.StateOf(wid);
        const bool selected = PlSelected(cid);
        const float titleH = std::min(r.h, std::round(15 * s));
        ui::Color titleC = color;
        ui::Color bodyC = ClipBodyColor(theme::Sk(), color, cs == ui::ControlState::Hover);
        if (!audible) { // muted (or its lane is): faded
            titleC = MixColor(theme::Sk().panelBody, color, 0.35f);
            bodyC = MixColor(theme::Sk().panelBody, color, 0.12f);
        }
        // Automation: a dark body, so the filled curve reads (as in FL Studio).
        if (clip.kind == model::ClipKind::Automation) {
            bodyC = MixColor(theme::Sk().panelBody, color, audible ? (cs == ui::ControlState::Hover ? 0.22f : 0.16f) : 0.06f);
        }
        p.FillRound(r, clipRadius, bodyC);
        p.FillRound({r.x, r.y, r.w, titleH + clipRadius}, clipRadius, titleC);
        p.Fill({r.x, r.y + titleH, r.w, clipRadius}, bodyC);
        if (r.w > 24 * s) {
            const std::string label = clip.muted ? name + " (muted)" : name;
            smallBold_->Draw(list_, {r.x + std::round(5 * s), std::round(r.y + (titleH - smallBold_->LineHeight()) * 0.5f)},
                             FitText(*smallBold_, label, r.w - 10 * s), audible ? theme::Sk().clipLabelText : theme::Sk().textDim);
        }
        const ui::Rect inner{r.x + 2 * s, r.y + titleH + 2 * s, r.w - 4 * s, r.h - titleH - 4 * s};
        const ui::Color ink = audible ? theme::Sk().clipContent : theme::WithAlpha(theme::Sk().clipContent, 70);
        if (pat != nullptr && inner.h > 4 * s) {
            // Pattern preview: each channel's steps and notes, repeated across the clip from its offset.
            const double patBeats = std::max(0.25, doc.PatternBeats(*pat));
            const std::size_t rowsN = std::max<std::size_t>(1, pat->channels.size());
            const float rh = std::max(1.0f, std::floor(inner.h / static_cast<float>(rowsN)));
            const double firstRep = -std::fmod(clip.offsetBeats, patBeats);
            for (std::size_t ci = 0; ci < pat->channels.size(); ++ci) {
                const model::PatternChannel& pc = pat->channels[ci];
                const model::Track* t = doc.FindTrack(pc.trackId);
                const ui::Color dotC = t ? theme::PaletteColor(t->color) : ink;
                const float ry = inner.y + static_cast<float>(ci) * rh;
                int lo = 127, hi = 0;
                for (const model::Note& n : pc.notes) {
                    lo = std::min(lo, n.key);
                    hi = std::max(hi, n.key);
                }
                const float span = static_cast<float>(std::max(hi - lo, 1));
                const float noteH = std::max(1.0f, std::min(std::round(3 * s), rh / (span + 1.0f) * 1.5f));
                for (double rep = firstRep; rep < clip.lengthBeats; rep += patBeats) {
                    for (std::size_t si = 0; si < pc.steps.size(); ++si) {
                        if (!pc.steps[si]) continue;
                        const double b = rep + static_cast<double>(si) / model::kStepsPerBeat;
                        if (b < 0.0) continue;
                        if (b >= clip.lengthBeats) break;
                        p.Fill({std::round(beatToX(clip.startBeat + b)), ry, std::max(1.0f, std::round(ppb / 4.0f - s)), std::max(1.0f, rh - line)},
                               audible ? theme::WithAlpha(dotC, 220) : theme::WithAlpha(dotC, 60));
                    }
                    for (const model::Note& n : pc.notes) {
                        const double b = rep + n.start / model::kStepsPerBeat;
                        if (b < 0.0 || b >= clip.lengthBeats) continue;
                        const float nx = beatToX(clip.startBeat + b);
                        const float nw = std::min(static_cast<float>(n.length / model::kStepsPerBeat) * ppb, beatToX(clip.startBeat + clip.lengthBeats) - nx);
                        const float ny = ry + (rh - noteH) * (1.0f - static_cast<float>(n.key - lo) / span);
                        p.Fill({std::round(nx), std::round(ny), std::max(1.0f, nw - line), noteH}, ink);
                    }
                }
            }
        } else if (const std::string* takeFile = doc.TakeOf(clip); owner != nullptr && takeFile != nullptr && inner.h > 4 * s) {
            // The clip's take's waveform from the clip's offset, at this tempo.
            const auto& peaks = WaveformFor(*takeFile);
            const auto takeClip = TakeStreamFor(*takeFile);
            if (!peaks.empty() && takeClip) {
                const double takeBeats = model::FramesToBeats(takeClip->Frames(), doc.tempo, rate);
                const float mid = inner.y + inner.h * 0.5f;
                const float half = inner.h * 0.48f;
                const float x0c = std::max(inner.x, grid.x);
                const float x1c = std::min(inner.Right(), grid.Right());
                const float stepPx = std::max(1.0f, std::round(s));
                for (float px = x0c; px < x1c; px += stepPx) {
                    const double b = xToBeat(px) - clip.startBeat + clip.offsetBeats;
                    if (b < 0 || b >= takeBeats) continue;
                    const double b2 = xToBeat(px + stepPx) - clip.startBeat + clip.offsetBeats;
                    const auto i0 = static_cast<std::size_t>(b / takeBeats * static_cast<double>(peaks.size()));
                    const auto i1 = std::max(i0 + 1, static_cast<std::size_t>(b2 / takeBeats * static_cast<double>(peaks.size())));
                    float lo = 0.0f, hi = 0.0f;
                    for (std::size_t i = i0; i < i1 && i < peaks.size(); ++i) {
                        lo = std::min(lo, peaks[i].first);
                        hi = std::max(hi, peaks[i].second);
                    }
                    const float wTop = mid - std::min(1.0f, hi) * half;
                    const float bot = mid - std::max(-1.0f, lo) * half;
                    p.Fill({std::round(px), std::round(wTop), stepPx, std::max(1.0f, std::round(bot - wTop))}, ink);
                }
            }
        }
        if (clip.kind == model::ClipKind::Automation && clip.automation && autoBox.height > 3 * s) {
            // The curve: filled beneath, a line through the points, the points.
            const model::Automation& a = *clip.automation;
            const ui::Color lineC = audible ? Brighten(color, 0.3f) : theme::WithAlpha(color, 90);
            const ui::Color fillC = theme::WithAlpha(color, audible ? 95 : 30);
            const float bottom = autoBox.top + autoBox.height;
            const float x0c = std::max(inner.x, grid.x), x1c = std::min(inner.Right(), grid.Right());
            const float stepPx = std::max(1.0f, std::round(s));
            for (float px = x0c; px < x1c; px += stepPx) {
                const float y = autoBox.Y(model::AutomationValueAt(a, autoBox.BeatAt(px + stepPx * 0.5f)));
                p.Fill({std::round(px), std::round(y), stepPx, std::max(0.0f, std::round(bottom - y))}, fillC);
            }
            std::vector<ui::Point> curve;
            curve.push_back({autoBox.X(clip.offsetBeats), autoBox.Y(model::AutomationValueAt(a, clip.offsetBeats))});
            for (const model::AutomationPoint& pt : a.points) {
                if (pt.beat > clip.offsetBeats && pt.beat < clip.offsetBeats + clip.lengthBeats) curve.push_back({autoBox.X(pt.beat), autoBox.Y(pt.value)});
            }
            const double endB = clip.offsetBeats + clip.lengthBeats;
            curve.push_back({autoBox.X(endB), autoBox.Y(model::AutomationValueAt(a, endB))});
            const float lw = std::max(1.5f, std::round(1.5f * s));
            for (std::size_t i = 1; i < curve.size(); ++i) p.Line(curve[i - 1], curve[i], lw, lineC);
            // Points: hollow-looking dots; the hovered or dragged one larger.
            std::optional<std::size_t> hot;
            if (plAutoDrag_ && plAutoDrag_->clip == cid) hot = plAutoDrag_->point;
            else if (cs != ui::ControlState::Normal) hot = AutomationPointAt(a.points, autoBox, pointer_.Position().x, pointer_.Position().y, std::round(7 * s));
            for (std::size_t i = 0; i < a.points.size(); ++i) {
                const model::AutomationPoint& pt = a.points[i];
                if (pt.beat < clip.offsetBeats || pt.beat > endB) continue;
                const ui::Point c{autoBox.X(pt.beat), autoBox.Y(pt.value)};
                const float pr = std::round((hot == i ? 4.5f : 3.0f) * s);
                p.Circle(c, pr + std::round(1.5f * s), theme::WithAlpha(theme::Sk().panelBody, 220));
                p.Circle(c, pr, hot == i ? theme::Sk().text : lineC);
            }
            if (hot && cs != ui::ControlState::Normal) {
                const model::AutomationPoint& pt = a.points[*hot];
                const ui::Rect tipAt{autoBox.X(pt.beat) - 4 * s, autoBox.Y(pt.value) - 4 * s, 8 * s, 8 * s};
                DrawTooltip(p, tipAt, AutomationValueText(a, pt.value) + "  -  drag to move, right-click to delete");
            } else if (cs == ui::ControlState::Hover) {
                const ui::Point at = pointer_.Position();
                if (at.y >= autoBox.top) {
                    DrawTooltip(p, {at.x - 4 * s, at.y - 4 * s, 8 * s, 8 * s},
                                AutomationValueText(a, model::AutomationValueAt(a, autoBox.BeatAt(at.x))) + "  -  double-click to add a point");
                }
            }
        }
        if (selected) p.StrokeRound(r.Inset(-std::round(1 * s)), clipRadius + s, std::max(1.5f, std::round(1.5f * s)), theme::Sk().accent);
        // Comp tool: the phrase being picked on this take.
        if (plTool_ == PlaylistTool::Comp && plCompClip_ == cid) {
            const float a = std::max(r.x, std::round(beatToX(std::min(plCompFrom_, plCompTo_))));
            const float b = std::min(r.Right(), std::round(beatToX(std::max(plCompFrom_, plCompTo_))));
            if (b > a) {
                p.Fill({a, r.y, b - a, r.h}, theme::WithAlpha(theme::Sk().accent, 70));
                const float edge = std::max(1.0f, std::round(1.5f * s));
                p.Fill({a, r.y, edge, r.h}, theme::Sk().accent);
                p.Fill({b - edge, r.y, edge, r.h}, theme::Sk().accent);
            }
        }
        // Slice tool: show where the cut would go.
        if (plTool_ == PlaylistTool::Slice && cs == ui::ControlState::Hover) {
            const double cut = SnapBeat(PlBeatAtX(pointer_.Position().x), plSnap_, bpb);
            const float cx = std::round(beatToX(cut));
            if (cx > r.x && cx < r.Right()) p.Fill({cx, r.y, std::max(1.0f, std::round(1.5f * s)), r.h}, theme::Sk().text);
        }

        // Right edge: drag to resize (Draw, Paint, Select).
        if (plTool_ == PlaylistTool::Draw || plTool_ == PlaylistTool::Paint || plTool_ == PlaylistTool::Select) {
            // On an automation clip only the title bar resizes, so its end point
            // (on the clip's edge) can still be dragged.
            const float edgeH = clip.kind == model::ClipKind::Automation ? std::min(r.h, titleH) : r.h;
            const ui::Rect edge{r.Right() - std::round(6 * s), r.y, std::round(8 * s), edgeH};
            const ui::WidgetId eid = ui::MakeWidgetId(kWPlaylistClipEdge, cid);
            Interact(eid, edge, [this, cid](const ui::PointerEvent& e) {
                const model::Project& d = undo_.Document();
                const model::Clip* c = d.FindClip(cid);
                if (c == nullptr) return;
                const Snap snap = (e.mods & model::kModAlt) ? Snap::None : plSnap_;
                const std::uint32_t bp = std::max<std::uint32_t>(1, d.timeSignature.beatsPerBar);
                if (e.kind == ui::PointerEventKind::DragStart) {
                    PlSelectOnly(cid);
                    dragClipBeat_ = c->startBeat + c->lengthBeats;
                }
                if (e.kind == ui::PointerEventKind::Drag) {
                    const double minLen = std::max(0.25, SnapBeats(snap, bp));
                    const double end = SnapBeat(dragClipBeat_ + static_cast<double>(e.dx / plPpb_), snap, bp);
                    undo_.Do(model::MakeResizeClip(d, cid, std::max(minLen, end - c->startBeat)), true);
                    SyncWithDocument();
                }
                if (e.kind == ui::PointerEventKind::RightClick) {
                    undo_.Do(model::MakeRemoveClips(d, {cid}));
                    std::erase(plSelection_, cid);
                    SyncWithDocument();
                }
            });
            if (pointer_.StateOf(eid) != ui::ControlState::Normal) {
                p.Fill({r.Right() - std::round(3 * s), r.y + titleH, std::round(2 * s), r.h - titleH}, theme::Sk().text);
            }
        }
    }
    // A pattern or take being dragged in: where it would land.
    if (plDrop_.active && grid.Contains(plDrop_.at)) {
        const double b = SnapBeat(PlBeatAtX(plDrop_.at.x), plSnap_, bpb, true);
        const std::uint32_t lane = PlLaneAtY(plDrop_.at.y);
        double len = 4.0;
        std::string name;
        ui::Color c = theme::Sk().accent;
        if (plDrop_.kind == model::ClipKind::Pattern) {
            if (const model::Pattern* pt = doc.FindPattern(plDrop_.patternId)) {
                len = doc.PatternBeats(*pt);
                name = pt->name;
                c = theme::PaletteColor(pt->color);
            }
        } else if (const model::Track* t = doc.FindTrack(plDrop_.trackId); t && t->take) {
            if (const auto take = TakeStreamFor(*t->take)) len = FrameToBeat(doc, take->Frames(), rate);
            name = t->name + " take";
            c = theme::PaletteColor(t->color);
        }
        const float gx0 = beatToX(b), gx1 = beatToX(b + len);
        const ui::Rect ghost{std::round(gx0) + line, laneTop(lane) + std::round(2 * s), std::max(4 * s, gx1 - gx0 - line), laneH(lane) - std::round(4 * s)};
        p.FillRound(ghost, clipRadius, theme::WithAlpha(c, 110));
        p.StrokeRound(ghost, clipRadius, std::max(1.0f, std::round(1.5f * s)), c);
        smallBold_->Draw(list_, {ghost.x + std::round(5 * s), ghost.y + std::round(2 * s)}, FitText(*smallBold_, name, ghost.w - 8 * s), theme::Sk().text);
    }
    // The selection or zoom box.
    if (plBox_ != PlBox::None) {
        const ui::Rect box{std::min(plBoxA_.x, plBoxB_.x), std::min(plBoxA_.y, plBoxB_.y), std::fabs(plBoxB_.x - plBoxA_.x), std::fabs(plBoxB_.y - plBoxA_.y)};
        const ui::Color c = plBox_ == PlBox::Zoom ? theme::Sk().text : theme::Sk().accent;
        p.Fill(box, theme::WithAlpha(c, 28));
        p.StrokeRound(box, 2 * s, line, c);
    }
    ClearClip();

    // Playhead (the song position while stopped in song mode).
    const double head = PlayheadBeats();
    const float hx = std::round(beatToX(head));
    playheadX_ = hx;
    if (hx >= grid.x && hx <= grid.Right()) {
        SetClip({grid.x, ruler.y, grid.w, area.Bottom() - ruler.y});
        p.Fill({hx, ruler.y + markH, std::max(1.0f, std::round(1.5f * s)), area.Bottom() - ruler.y - markH}, theme::Sk().playhead);
        const float a = std::round(5 * s);
        const float ty = ruler.y + markH;
        p.Line({hx - a, ty}, {hx + 1, ty + a}, std::max(1.5f, 2 * s), theme::Sk().playhead);
        p.Line({hx + a + 1, ty}, {hx + 1, ty + a}, std::max(1.5f, 2 * s), theme::Sk().playhead);
        ClearClip();
    }

    // Scrollbar for lanes.
    if (content > grid.h) {
        const ui::Rect bar{grid.Right() - std::round(8 * s), grid.y + 2 * s, std::round(6 * s), grid.h - 4 * s};
        const ui::WidgetId sid = ui::MakeWidgetId(kWScroll, 2);
        Interact(sid, bar.Inset(-std::round(3 * s)), [this, bar, content, grid](const ui::PointerEvent& e) {
            if (e.kind == ui::PointerEventKind::DragStart) dragStartValue_ = plScrollY_;
            if (e.kind == ui::PointerEventKind::Drag) plScrollY_ = ui::ScrollOffsetFromDrag(dragStartValue_, e.dy, bar, content, grid.h, bar.w * 2.0f);
        });
        ui::DrawScrollbar(p, bar, content, grid.h, plScrollY_, pointer_.StateOf(sid), Style());
    }

    if (doc.clips.empty() && grid.w > 260 * s && !plDrop_.active) {
        const char* hint = "Click to place the pattern, or drag one in from the Channel Rack or Browser";
        const float hw = small_->Measure(hint);
        small_->Draw(list_, {std::round(grid.x + (grid.w - hw) * 0.5f), std::round(grid.y + grid.h * 0.5f)}, hint, theme::Sk().textFaint);
    }
}

} // namespace rgsdaw::app

namespace rgsdaw::app {

namespace {

// Each kind of section has its own colour, so a song's shape reads at a glance.
std::uint8_t SectionColor(songfile::SectionKind kind) {
    switch (kind) {
    case songfile::SectionKind::Intro: return 5;
    case songfile::SectionKind::Verse: return 2;
    case songfile::SectionKind::PreChorus: return 3;
    case songfile::SectionKind::Chorus: return 0;
    case songfile::SectionKind::Bridge: return 4;
    case songfile::SectionKind::Breakdown: return 1;
    case songfile::SectionKind::Solo: return 6;
    case songfile::SectionKind::Interlude: return 7;
    case songfile::SectionKind::Outro: return 5;
    case songfile::SectionKind::Other: return 7;
    }
    return 7;
}

constexpr songfile::SectionKind kSectionKinds[] = {
    songfile::SectionKind::Intro,     songfile::SectionKind::Verse, songfile::SectionKind::PreChorus, songfile::SectionKind::Chorus,
    songfile::SectionKind::Bridge,    songfile::SectionKind::Breakdown, songfile::SectionKind::Solo, songfile::SectionKind::Interlude,
    songfile::SectionKind::Outro,     songfile::SectionKind::Other};

// "pre-chorus" -> "Pre-chorus".
std::string KindLabel(songfile::SectionKind kind) {
    std::string t(songfile::ToString(kind));
    if (!t.empty()) t[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(t[0])));
    return t;
}

} // namespace

// The section strip: drag in empty space to mark a section; drag one to move
// it, its edges to resize; double-click to rename; right-click for its kind,
// tags, looping it, or removing it.
void DawApp::DrawSectionStrip(ui::Painter& p, const ui::Rect& strip, const ui::Rect& head, float gridX, float ppb) {
    const float s = scale_;
    const model::Project& doc = undo_.Document();
    const float line = std::max(1.0f, std::round(s));
    auto beatToX = [&](double beat) { return gridX + static_cast<float>((beat - plScrollBeats_) * static_cast<double>(ppb)); };
    p.Fill(strip, Darken(theme::Sk().ruler, 0.06f));
    p.Fill({head.x, head.y, head.w + strip.w, line}, theme::Sk().borderSoft);
    small_->Draw(list_, {head.x + std::round(10 * s), CentredY(head, *small_)}, "Sections", theme::Sk().textDim);

    // Empty space: drag to mark a new section (bars, unless Alt).
    const ui::WidgetId stripId = ui::MakeWidgetId(kWPlaylistSectionStrip);
    Interact(stripId, strip, [this](const ui::PointerEvent& e) {
        const model::Project& d = undo_.Document();
        const std::uint32_t bp = std::max<std::uint32_t>(1, d.timeSignature.beatsPerBar);
        const Snap snap = (e.mods & model::kModAlt) ? Snap::None : Snap::Bar;
        switch (e.kind) {
        case ui::PointerEventKind::DragStart:
            plSectionNew_ = true;
            plSectionFrom_ = SnapBeat(PlBeatAtX(e.start.x), snap, bp, true);
            plSectionTo_ = plSectionFrom_;
            break;
        case ui::PointerEventKind::Drag:
            plSectionTo_ = SnapBeat(PlBeatAtX(e.position.x), snap, bp);
            DamageAll();
            break;
        case ui::PointerEventKind::DragEnd: {
            plSectionNew_ = false;
            const double a = std::max(0.0, std::min(plSectionFrom_, plSectionTo_)), b = std::max(plSectionFrom_, plSectionTo_);
            if (b - a < 0.25) break;
            model::SongSection sec;
            sec.name = "Section " + std::to_string(d.nextSectionId);
            sec.startBeat = a;
            sec.endBeat = b;
            std::uint32_t id = 0;
            undo_.Do(model::MakeAddSection(d, sec, &id));
            RenameSection(id);
            break;
        }
        default: break;
        }
    });
    if (pointer_.StateOf(stripId) == ui::ControlState::Hover && doc.sections.empty()) {
        DrawTooltip(p, strip, "Drag here to mark a section (verse, chorus...) for stem export");
    }

    SetClip(strip);
    const ui::Rect band{strip.x, strip.y + std::round(2 * s), strip.w, strip.h - std::round(4 * s)};
    for (const model::SongSection& sec : doc.sections) {
        const float x0 = std::round(beatToX(sec.startBeat)), x1 = std::round(beatToX(sec.endBeat));
        if (x1 < strip.x || x0 > strip.Right()) continue;
        const ui::Rect r{x0, band.y, std::max(2.0f, x1 - x0 - line), band.h};
        const std::uint32_t id = sec.id;
        const ui::WidgetId wid = ui::MakeWidgetId(kWPlaylistSection, id);
        Interact(wid, r, [this, id](const ui::PointerEvent& e) {
            const model::Project& d = undo_.Document();
            const model::SongSection* cur = d.FindSection(id);
            if (cur == nullptr) return;
            const std::uint32_t bp = std::max<std::uint32_t>(1, d.timeSignature.beatsPerBar);
            const Snap snap = (e.mods & model::kModAlt) ? Snap::None : Snap::Bar;
            switch (e.kind) {
            case ui::PointerEventKind::DoubleClick: RenameSection(id); break;
            case ui::PointerEventKind::RightClick: SectionMenu(id); break;
            case ui::PointerEventKind::DragStart:
                ++plGesture_;
                plSectionFrom_ = cur->startBeat;
                break;
            case ui::PointerEventKind::Drag: {
                const double delta = SnapBeat(PlBeatAtX(e.position.x) - PlBeatAtX(e.start.x), snap, bp);
                model::SongSection moved = *cur;
                const double len = cur->endBeat - cur->startBeat;
                moved.startBeat = std::max(0.0, plSectionFrom_ + delta);
                moved.endBeat = moved.startBeat + len;
                if (auto edit = model::MakeSetSection(d, moved, PlKey("section-move"))) undo_.Do(std::move(edit), true);
                break;
            }
            default: break;
            }
        });
        const ui::ControlState cs = pointer_.StateOf(wid);
        const ui::Color c = theme::PaletteColor(SectionColor(sec.kind));
        p.FillRound(r, 3 * s, cs == ui::ControlState::Normal ? Darken(c, 0.25f) : Darken(c, 0.12f));
        p.Fill({r.x, r.y, std::max(line, std::round(2 * s)), r.h}, c);
        const std::string label = sec.name + (sec.kind != songfile::SectionKind::Other && model::ToKebab(sec.name).rfind(std::string(songfile::ToString(sec.kind)), 0) != 0
                                                  ? "  " + KindLabel(sec.kind)
                                                  : std::string());
        // Plugin snapshots: a small badge at the right end, with the count.
        float labelRoom = r.w - 12 * s;
        std::size_t snapCount = 0;
        for (const model::SectionSnapshot& snap : sec.snapshots) snapCount += doc.SnapshotPlugin(snap) != nullptr ? 1u : 0u;
        if (snapCount > 0) {
            const std::string badge = "S" + std::to_string(snapCount);
            const float bw = small_->Measure(badge) + std::round(8 * s);
            const ui::Rect br{r.Right() - bw - std::round(3 * s), r.y + std::round(2 * s), bw, r.h - std::round(4 * s)};
            if (br.x > r.x + 24 * s) {
                p.FillRound(br, 3 * s, theme::WithAlpha(theme::Sk().panelBody, 200));
                small_->Draw(list_, {std::round(br.x + 4 * s), CentredY(br, *small_)}, badge, c);
                labelRoom = br.x - r.x - 10 * s;
            }
        }
        smallBold_->Draw(list_, {r.x + std::round(7 * s), CentredY(r, *smallBold_)}, FitText(*smallBold_, label, labelRoom), theme::Sk().textOnColor);
        if (cs == ui::ControlState::Hover) {
            std::string tip = sec.name + "  (" + KindLabel(sec.kind) + ")";
            for (const std::string& t : sec.tags) tip += "  #" + t;
            for (const model::SectionSnapshot& snap : sec.snapshots) {
                if (const model::PluginRef* pl = doc.SnapshotPlugin(snap)) tip += "\nSnapshot: " + pl->name;
            }
            DrawTooltip(p, r, tip + "\nDrag to move, double-click to rename, right-click for more");
        }
        // Edges: drag to resize.
        for (int end = 0; end < 2; ++end) {
            const float hx = end == 0 ? r.x : r.Right();
            const ui::Rect handle{hx - std::round(4 * s), r.y, std::round(8 * s), r.h};
            const ui::WidgetId hid = ui::MakeWidgetId(kWPlaylistSectionEdge, id, static_cast<std::uint32_t>(end));
            Interact(hid, handle, [this, id, end](const ui::PointerEvent& e) {
                if (e.kind == ui::PointerEventKind::DragStart) ++plGesture_;
                if (e.kind != ui::PointerEventKind::Drag) return;
                const model::Project& d = undo_.Document();
                const model::SongSection* cur = d.FindSection(id);
                if (cur == nullptr) return;
                const Snap snap = (e.mods & model::kModAlt) ? Snap::None : Snap::Bar;
                const double b = SnapBeat(PlBeatAtX(e.position.x), snap, std::max<std::uint32_t>(1, d.timeSignature.beatsPerBar));
                model::SongSection sized = *cur;
                if (end == 0) sized.startBeat = std::clamp(b, 0.0, cur->endBeat - 0.25);
                else sized.endBeat = std::max(b, cur->startBeat + 0.25);
                if (auto edit = model::MakeSetSection(d, sized, PlKey("section-edge"))) undo_.Do(std::move(edit), true);
            });
            if (pointer_.StateOf(hid) != ui::ControlState::Normal) {
                p.FillRound({hx - std::round(1.5f * s), r.y, std::round(3 * s), r.h}, s, theme::Sk().text);
            }
        }
    }
    // The section being marked.
    if (plSectionNew_) {
        const float x0 = std::round(beatToX(std::min(plSectionFrom_, plSectionTo_))), x1 = std::round(beatToX(std::max(plSectionFrom_, plSectionTo_)));
        p.FillRound({x0, band.y, std::max(2.0f, x1 - x0), band.h}, 3 * s, theme::Sk().accentSoft);
        p.StrokeRound({x0, band.y, std::max(2.0f, x1 - x0), band.h}, 3 * s, line, theme::Sk().accent);
    }
    ClearClip();
}

void DawApp::RenameSection(std::uint32_t id) {
    const model::SongSection* sec = undo_.Document().FindSection(id);
    if (sec == nullptr) return;
    picker_.OpenText("Name the section (verse, chorus, breakdown...)", sec->name, [this, id](const std::string& typed) {
        std::string name = typed;
        name.erase(0, name.find_first_not_of(' '));
        name.erase(name.find_last_not_of(' ') + 1);
        const model::Project& d = undo_.Document();
        const model::SongSection* cur = d.FindSection(id);
        if (cur == nullptr || name.empty()) return;
        model::SongSection renamed = *cur;
        renamed.name = name;
        // A name that says its kind sets the kind ("Chorus 2" is a chorus), unless one was chosen.
        if (cur->kind == songfile::SectionKind::Other) {
            const std::string kebab = model::ToKebab(name);
            for (const songfile::SectionKind k : kSectionKinds) {
                const std::string word(songfile::ToString(k));
                if (k != songfile::SectionKind::Other && kebab.rfind(word, 0) == 0) renamed.kind = k;
            }
        }
        undo_.Do(model::MakeSetSection(d, renamed));
        DamageAll();
    });
    SDL_StartTextInput(window_);
    DamageAll();
}

void DawApp::SectionMenu(std::uint32_t id) {
    const model::SongSection* sec = undo_.Document().FindSection(id);
    if (sec == nullptr) return;
    std::vector<PickerItem> items;
    items.push_back({"Rename", "double-click", [this, id] { RenameSection(id); }});
    items.push_back({"Plugin snapshots...", sec->snapshots.empty() ? "settings this section switches to"
                                                                  : std::to_string(sec->snapshots.size()) + " plugin(s)",
                     [this, id] { SnapshotMenu(id); }});
    items.push_back({"Loop this section", "song mode", [this, id] {
                         const model::Project& d = undo_.Document();
                         const model::SongSection* cur = d.FindSection(id);
                         if (cur == nullptr) return;
                         model::SongMarkers m = d.markers;
                         m.loop = true;
                         m.loopStartBeat = cur->startBeat;
                         m.loopEndBeat = cur->endBeat;
                         undo_.Do(model::MakeSetMarkers(d, m));
                         songMode_ = true;
                         songPositionBeat_ = cur->startBeat;
                         engine_.Seek(BeatFrame(songPositionBeat_));
                         SyncWithDocument();
                     }});
    std::string tags;
    for (const std::string& t : sec->tags) tags += (tags.empty() ? "" : " ") + t;
    items.push_back({"Tags...", tags.empty() ? "none" : tags, [this, id] {
                         const model::SongSection* cur = undo_.Document().FindSection(id);
                         if (cur == nullptr) return;
                         std::string now;
                         for (const std::string& t : cur->tags) now += (now.empty() ? "" : ", ") + t;
                         picker_.OpenText("Tags for the engine's rules (high-intensity, vocal...)", now, [this, id](const std::string& typed) {
                             const model::Project& d = undo_.Document();
                             const model::SongSection* c = d.FindSection(id);
                             if (c == nullptr) return;
                             model::SongSection tagged = *c;
                             tagged.tags.clear();
                             std::string word;
                             auto flush = [&] {
                                 const std::string k = model::ToKebab(word);
                                 if (!k.empty() && std::find(tagged.tags.begin(), tagged.tags.end(), k) == tagged.tags.end()) tagged.tags.push_back(k);
                                 word.clear();
                             };
                             for (const char ch : typed) {
                                 if (ch == ',') flush();
                                 else word += ch;
                             }
                             flush();
                             undo_.Do(model::MakeSetSection(d, tagged));
                             DamageAll();
                         });
                         SDL_StartTextInput(window_);
                     }});
    for (const songfile::SectionKind k : kSectionKinds) {
        items.push_back({"Kind: " + KindLabel(k), k == sec->kind ? "current" : "", [this, id, k] {
                             const model::Project& d = undo_.Document();
                             const model::SongSection* cur = d.FindSection(id);
                             if (cur == nullptr) return;
                             model::SongSection kinded = *cur;
                             kinded.kind = k;
                             undo_.Do(model::MakeSetSection(d, kinded));
                         }});
    }
    items.push_back({"Remove section " + sec->name, "", [this, id] { undo_.Do(model::MakeRemoveSection(undo_.Document(), id)); }});
    picker_.Open(sec->name, std::move(items));
    pickerRefresh_ = nullptr;
    SDL_StartTextInput(window_);
    DamageAll();
}

} // namespace rgsdaw::app
