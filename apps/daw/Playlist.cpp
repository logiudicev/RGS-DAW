// Playlist: a bar ruler, a grid, the playhead, and pattern and audio clips.
//
// Mouse (FL Studio style): click empty space to place the selected pattern,
// drag a clip to move it, drag its right edge to resize it, right-click to
// delete it, double-click to open its pattern. The wheel scrolls lanes;
// Shift+wheel scrolls time; Ctrl+wheel zooms around the mouse. Alt while
// dragging turns off snapping.

#include "DawApp.h"
#include "DrawUtil.h"
#include "Theme.h"
#include "WidgetIds.h"

#include "rgsdaw/model/Edits.h"
#include "rgsdaw/model/Timing.h"

#include <algorithm>
#include <cmath>

namespace rgsdaw::app {


void DawApp::DrawPlaylist(ui::Painter& p, const ui::Rect& body) {
    const float s = scale_;
    const model::Project& doc = undo_.Document();
    const float headerW = std::min(std::round(theme::Sk().playlistHeaderWidth * s), std::round(body.w * 0.3f));
    const float rulerH = std::round(theme::Sk().rulerHeight * s);
    const float laneH = std::round(theme::Sk().playlistLaneHeight * s);
    const ui::Rect ruler{body.x + headerW, body.y, body.w - headerW, rulerH};
    const ui::Rect grid{body.x + headerW, body.y + rulerH, body.w - headerW, body.h - rulerH};
    const ui::Rect heads{body.x, body.y + rulerH, headerW, body.h - rulerH};
    const float ppb = std::max(2.0f, plPixelsPerBeat_ * s);
    const double perBar = std::max<std::uint32_t>(1, doc.timeSignature.beatsPerBar);
    plScrollBeats_ = std::max(0.0, plScrollBeats_);

    std::uint32_t lastLane = 0;
    for (const model::Clip& c : doc.clips) lastLane = std::max(lastLane, c.lane);
    const std::uint32_t lanes = std::min<std::uint32_t>(model::kMaxPlaylistLanes,
                                                        std::max<std::uint32_t>(lastLane + 4, static_cast<std::uint32_t>(grid.h / laneH) + 1));
    const float content = static_cast<float>(lanes) * laneH;
    plScrollY_ = ui::ClampScroll(plScrollY_, content, grid.h);

    auto beatToX = [&](double beat) { return grid.x + static_cast<float>((beat - plScrollBeats_) * static_cast<double>(ppb)); };
    auto xToBeat = [&](float x) { return plScrollBeats_ + static_cast<double>((x - grid.x) / ppb); };
    auto laneTop = [&](std::uint32_t lane) { return std::round(grid.y - plScrollY_ + static_cast<float>(lane) * laneH); };

    // Wheel handling shared by the grid, clips and lane headers.
    auto wheel = [this, grid, ppb](const ui::PointerEvent& e) {
        if (e.mods & model::kModCtrl) {
            // Zoom around the mouse: keep the beat under it in place.
            const double beatAtMouse = plScrollBeats_ + static_cast<double>((e.position.x - grid.x) / ppb);
            plPixelsPerBeat_ = std::clamp(plPixelsPerBeat_ * (e.wheel > 0 ? 1.25f : 0.8f), 3.0f, 400.0f);
            const float newPpb = plPixelsPerBeat_ * scale_;
            plScrollBeats_ = std::max(0.0, beatAtMouse - static_cast<double>((e.position.x - grid.x) / newPpb));
        } else if (e.mods & model::kModShift) {
            plScrollBeats_ = std::max(0.0, plScrollBeats_ - static_cast<double>(e.wheel * 4.0f * 24.0f / plPixelsPerBeat_));
        } else {
            plScrollY_ -= e.wheel * std::round(theme::Sk().playlistLaneHeight * scale_);
        }
    };

    // Backgrounds.
    p.Fill(heads, theme::Sk().panelHeader);
    p.Fill(ruler, theme::Sk().ruler);
    p.Fill({body.x, body.y, headerW, rulerH}, theme::Sk().ruler);

    // Empty grid: click places the selected pattern.
    const ui::WidgetId gridId = ui::MakeWidgetId(kWPlaylistGrid);
    // Handlers run later, after this frame's locals are gone: capture values only.
    Interact(gridId, grid, [this, wheel, grid, ppb, laneH, perBar](const ui::PointerEvent& e) {
        auto beatAt = [this, grid, ppb](float x) { return plScrollBeats_ + static_cast<double>((x - grid.x) / ppb); };
        if (e.kind == ui::PointerEventKind::Wheel) wheel(e);
        if (e.kind != ui::PointerEventKind::Click) return;
        const model::Project& d = undo_.Document();
        const model::Pattern* pat = d.FindPattern(controller_.SelectedPattern());
        if (pat == nullptr) return;
        const double beat = std::max(0.0, std::floor(beatAt(e.position.x)));
        const float rel = e.position.y - grid.y + plScrollY_;
        const auto lane = static_cast<std::uint32_t>(std::max(0.0f, std::floor(rel / laneH)));
        model::Clip clip;
        clip.kind = model::ClipKind::Pattern;
        clip.patternId = pat->id;
        clip.lane = lane;
        // Snap the start to the bar when the pattern is whole bars long.
        const double len = d.PatternBeats(*pat);
        clip.startBeat = std::fmod(len, perBar) == 0.0 ? std::floor(beat / perBar) * perBar : beat;
        clip.lengthBeats = len;
        const std::uint32_t newId = d.nextClipId;
        undo_.Do(model::MakeAddClip(d, clip));
        selectedClip_ = newId;
    });

    // Lane rows and bar shading.
    SetClip(grid);
    const double firstBeat = std::floor(plScrollBeats_);
    const double lastBeat = xToBeat(grid.Right()) + 1.0;
    for (double bar = std::floor(firstBeat / perBar) * perBar; bar < lastBeat; bar += perBar) {
        if (static_cast<long long>(bar / perBar) % 2 == 1) {
            p.Fill({beatToX(bar), grid.y, static_cast<float>(perBar) * ppb, grid.h}, theme::Sk().barShade);
        }
    }
    // The skin's background picture goes over the bar shading, under the grid and clips.
    DrawPanelImage(p, "playlist", grid, 0.0f, "panels");
    for (std::uint32_t lane = 0; lane < lanes; ++lane) {
        const float top = laneTop(lane);
        if (top > grid.Bottom() || top + laneH < grid.y) continue;
        p.Fill({grid.x, top + laneH - std::max(1.0f, std::round(s)), grid.w, std::max(1.0f, std::round(s))}, theme::Sk().gap);
    }
    // Vertical lines: beats (faint, when they're far enough apart), bars.
    const float line = std::max(1.0f, std::round(s));
    if (ppb >= 10 * s) {
        for (double b = firstBeat; b < lastBeat; b += 1.0) {
            if (std::fmod(b, perBar) == 0.0) continue;
            p.Fill({std::round(beatToX(b)), grid.y, line, grid.h}, theme::Sk().gridBeat);
        }
    }
    for (double bar = std::floor(firstBeat / perBar) * perBar; bar < lastBeat; bar += perBar) {
        p.Fill({std::round(beatToX(bar)), grid.y, line, grid.h}, theme::Sk().gridBar);
    }
    ClearClip();

    // Ruler: bar numbers, spaced so they never crowd.
    SetClip(ruler);
    const float barPx = static_cast<float>(perBar) * ppb;
    int every = 1;
    while (barPx * static_cast<float>(every) < smallBold_->Measure("000") + 12 * s) every *= 2;
    for (double bar = std::floor(firstBeat / perBar) * perBar; bar < lastBeat; bar += perBar) {
        const auto n = static_cast<long long>(bar / perBar) + 1;
        const float x = std::round(beatToX(bar));
        if ((n - 1) % every != 0) {
            p.Fill({x, ruler.Bottom() - 4 * s, line, 4 * s}, theme::Sk().gridBeat);
            continue;
        }
        p.Fill({x, ruler.y + ruler.h * 0.45f, line, ruler.h * 0.55f}, theme::Sk().gridBar);
        smallBold_->Draw(list_, {x + std::round(7 * s), CentredY(ruler, *smallBold_) - std::round(2 * s)}, std::to_string(n), theme::Sk().textDim);
    }
    ClearClip();

    // Lane headers.
    SetClip(heads);
    for (std::uint32_t lane = 0; lane < lanes; ++lane) {
        const float top = laneTop(lane);
        if (top > heads.Bottom() || top + laneH < heads.y) continue;
        const ui::Rect h{heads.x, top, heads.w, laneH};
        const ui::WidgetId lid = ui::MakeWidgetId(kWPlaylistLane, lane);
        Interact(lid, h, [wheel](const ui::PointerEvent& e) {
            if (e.kind == ui::PointerEventKind::Wheel) wheel(e);
        });
        if (lane % 2 == 1) p.Fill(h, theme::Sk().rowAlt);
        p.Fill({h.x, h.Bottom() - line, h.w, line}, theme::Sk().gap);
        small_->Draw(list_, {h.x + std::round(10 * s), CentredY(h, *small_)}, "Track " + std::to_string(lane + 1), theme::Sk().textDim);
    }
    ClearClip();

    // Clips.
    SetClip(grid);
    const double rate = device_ ? device_->SampleRate() : 48000.0;
    for (const model::Clip& clip : doc.clips) {
        const float x0 = beatToX(clip.startBeat);
        const float x1 = beatToX(clip.startBeat + clip.lengthBeats);
        const float top = laneTop(clip.lane);
        if (x1 < grid.x || x0 > grid.Right() || top > grid.Bottom() || top + laneH < grid.y) continue;
        const ui::Rect r{std::round(x0) + line, top + std::round(2 * s), std::max(4 * s, std::round(x1 - x0) - line), laneH - std::round(4 * s)};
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
        } else {
            owner = doc.FindTrack(clip.trackId);
            if (owner) {
                name = owner->name + " take";
                color = theme::PaletteColor(owner->color);
            }
        }
        const bool selected = selectedClip_ == clip.id;
        const std::uint32_t cid = clip.id;
        const ui::WidgetId wid = ui::MakeWidgetId(kWPlaylistClip, cid);
        Interact(wid, r, [this, cid, wheel, ppb, laneH](const ui::PointerEvent& e) {
            const model::Project& d = undo_.Document();
            const model::Clip* c = d.FindClip(cid);
            if (c == nullptr) return;
            const double perBar2 = std::max<std::uint32_t>(1, d.timeSignature.beatsPerBar);
            switch (e.kind) {
            case ui::PointerEventKind::Click: selectedClip_ = cid; break;
            case ui::PointerEventKind::DoubleClick:
                if (c->kind == model::ClipKind::Pattern) {
                    controller_.SelectPattern(c->patternId);
                    layoutInput_.panels[static_cast<std::size_t>(PanelId::ChannelRack)] = true;
                } else {
                    controller_.Select(c->trackId);
                }
                break;
            case ui::PointerEventKind::RightClick:
                undo_.Do(model::MakeRemoveClip(d, cid));
                if (selectedClip_ == cid) selectedClip_.reset();
                break;
            case ui::PointerEventKind::DragStart:
                selectedClip_ = cid;
                dragClipBeat_ = c->startBeat;
                dragClipLane_ = c->lane;
                break;
            case ui::PointerEventKind::Drag: {
                double beat = dragClipBeat_ + static_cast<double>(e.dx / ppb);
                const bool snap = (e.mods & model::kModAlt) == 0;
                // Snap to the bar if the clip started on one, else to the beat.
                if (snap) beat = std::fmod(dragClipBeat_, perBar2) == 0.0 ? std::round(beat / perBar2) * perBar2 : std::round(beat);
                const long long lane = std::max(0LL, static_cast<long long>(dragClipLane_) + std::llround(e.dy / laneH));
                undo_.Do(model::MakeMoveClip(d, cid, static_cast<std::uint32_t>(std::min<long long>(lane, model::kMaxPlaylistLanes - 1)),
                                             std::max(0.0, beat)),
                         true);
                break;
            }
            case ui::PointerEventKind::Wheel: wheel(e); break;
            default: break;
            }
        });
        const ui::ControlState cs = pointer_.StateOf(wid);
        // Body: a dark version of the colour; a solid title strip with the name.
        const float titleH = std::min(r.h, std::round(15 * s));
        const ui::Color bodyC = ClipBodyColor(theme::Sk(), color, cs == ui::ControlState::Hover);
        p.FillRound(r, (theme::Sk().clipRadius * theme::Sk().radiusScale) * s, bodyC);
        p.FillRound({r.x, r.y, r.w, titleH + (theme::Sk().clipRadius * theme::Sk().radiusScale) * s}, (theme::Sk().clipRadius * theme::Sk().radiusScale) * s, color);
        p.Fill({r.x, r.y + titleH, r.w, (theme::Sk().clipRadius * theme::Sk().radiusScale) * s}, bodyC);
        if (r.w > 24 * s) {
            smallBold_->Draw(list_, {r.x + std::round(5 * s), std::round(r.y + (titleH - smallBold_->LineHeight()) * 0.5f)},
                             FitText(*smallBold_, name, r.w - 10 * s), theme::Sk().clipLabelText);
        }
        const ui::Rect inner{r.x + 2 * s, r.y + titleH + 2 * s, r.w - 4 * s, r.h - titleH - 4 * s};
        const ui::Color ink = theme::Sk().clipContent;
        if (pat != nullptr && inner.h > 4 * s) {
            // Pattern preview: each channel's steps (and notes) repeated across the clip.
            const double patBeats = std::max(0.25, doc.PatternBeats(*pat));
            const std::size_t rowsN = std::max<std::size_t>(1, pat->channels.size());
            const float rh = std::max(1.0f, std::floor(inner.h / static_cast<float>(rowsN)));
            for (std::size_t ci = 0; ci < pat->channels.size(); ++ci) {
                const model::PatternChannel& pc = pat->channels[ci];
                const model::Track* t = doc.FindTrack(pc.trackId);
                const ui::Color dotC = t ? theme::PaletteColor(t->color) : ink;
                const float ry = inner.y + static_cast<float>(ci) * rh;
                for (double rep = 0; rep < clip.lengthBeats; rep += patBeats) {
                    for (std::size_t si = 0; si < pc.steps.size(); ++si) {
                        if (!pc.steps[si]) continue;
                        const double b = rep + static_cast<double>(si) / model::kStepsPerBeat;
                        if (b >= clip.lengthBeats) break;
                        const float sx = beatToX(clip.startBeat + b);
                        p.Fill({std::round(sx), ry, std::max(1.0f, std::round(ppb / 4.0f - s)), std::max(1.0f, rh - line)},
                               theme::WithAlpha(dotC, 220));
                    }
                    // Notes by pitch, scaled to the channel's own range, so the melody reads.
                    int lo = 127;
                    int hi = 0;
                    for (const model::Note& n : pc.notes) {
                        lo = std::min(lo, n.key);
                        hi = std::max(hi, n.key);
                    }
                    const float span = static_cast<float>(std::max(hi - lo, 1));
                    const float noteH = std::max(1.0f, std::min(std::round(3 * s), rh / (span + 1.0f) * 1.5f));
                    for (const model::Note& n : pc.notes) {
                        const double b = rep + n.start / model::kStepsPerBeat;
                        if (b >= clip.lengthBeats) continue;
                        const float nx = beatToX(clip.startBeat + b);
                        const float nw = static_cast<float>(n.length / model::kStepsPerBeat) * ppb;
                        const float ny = ry + (rh - noteH) * (1.0f - static_cast<float>(n.key - lo) / span);
                        p.Fill({std::round(nx), std::round(ny), std::max(1.0f, nw - line), noteH}, ink);
                    }
                }
            }
        } else if (owner != nullptr && owner->take && inner.h > 4 * s) {
            // Waveform of the take, positioned in time at this tempo.
            const auto& peaks = WaveformFor(*owner->take);
            const auto takeClip = TakeClip(*owner->take);
            if (!peaks.empty() && takeClip) {
                const double takeBeats = model::FramesToBeats(takeClip->Frames(), doc.tempo, rate);
                const float mid = inner.y + inner.h * 0.5f;
                const float half = inner.h * 0.48f;
                const float x0c = std::max(inner.x, grid.x);
                const float x1c = std::min(inner.Right(), grid.Right());
                for (float px = x0c; px < x1c; px += std::max(1.0f, std::round(s))) {
                    const double b = xToBeat(px) - clip.startBeat;
                    if (b < 0 || b >= takeBeats) continue;
                    const double b2 = xToBeat(px + std::max(1.0f, std::round(s))) - clip.startBeat;
                    const auto i0 = static_cast<std::size_t>(b / takeBeats * static_cast<double>(peaks.size()));
                    const auto i1 = std::max(i0 + 1, static_cast<std::size_t>(b2 / takeBeats * static_cast<double>(peaks.size())));
                    float lo = 0.0f;
                    float hi = 0.0f;
                    for (std::size_t i = i0; i < i1 && i < peaks.size(); ++i) {
                        lo = std::min(lo, peaks[i].first);
                        hi = std::max(hi, peaks[i].second);
                    }
                    const float wTop = mid - std::min(1.0f, hi) * half;
                    const float bot = mid - std::max(-1.0f, lo) * half;
                    p.Fill({std::round(px), std::round(wTop), std::max(1.0f, std::round(s)), std::max(1.0f, std::round(bot - wTop))}, ink);
                }
            }
        }
        if (selected) p.StrokeRound(r, (theme::Sk().clipRadius * theme::Sk().radiusScale) * s, std::round(1.5f * s), theme::Sk().accent);

        // Right edge: drag to resize.
        const ui::Rect edge{r.Right() - std::round(6 * s), r.y, std::round(8 * s), r.h};
        const ui::WidgetId eid = ui::MakeWidgetId(kWPlaylistClipEdge, cid);
        Interact(eid, edge, [this, cid, ppb](const ui::PointerEvent& e) {
            const model::Project& d = undo_.Document();
            const model::Clip* c = d.FindClip(cid);
            if (c == nullptr) return;
            if (e.kind == ui::PointerEventKind::DragStart) {
                selectedClip_ = cid;
                dragClipBeat_ = c->lengthBeats;
            }
            if (e.kind == ui::PointerEventKind::Drag) {
                double len = dragClipBeat_ + static_cast<double>(e.dx / ppb);
                if ((e.mods & model::kModAlt) == 0) len = std::round(len);
                undo_.Do(model::MakeResizeClip(d, cid, std::max((e.mods & model::kModAlt) ? 0.25 : 1.0, len)), true);
            }
            if (e.kind == ui::PointerEventKind::RightClick) {
                undo_.Do(model::MakeRemoveClip(d, cid));
                if (selectedClip_ == cid) selectedClip_.reset();
            }
        });
        if (pointer_.StateOf(eid) != ui::ControlState::Normal) {
            p.Fill({r.Right() - std::round(3 * s), r.y + titleH, std::round(2 * s), r.h - titleH}, theme::Sk().text);
        }
    }
    ClearClip();

    // Playhead.
    const double head = PlayheadBeats();
    const float hx = std::round(beatToX(head));
    playheadX_ = hx;
    if (hx >= grid.x && hx <= grid.Right()) {
        SetClip({grid.x, body.y, grid.w, body.h});
        p.Fill({hx, ruler.y, std::max(1.0f, std::round(1.5f * s)), body.h}, theme::Sk().playhead);
        const float a = std::round(5 * s);
        p.Line({hx - a, ruler.y + 2 * s}, {hx + 1, ruler.y + a + 2 * s}, std::max(1.5f, 2 * s), theme::Sk().playhead);
        p.Line({hx + a + 1, ruler.y + 2 * s}, {hx + 1, ruler.y + a + 2 * s}, std::max(1.5f, 2 * s), theme::Sk().playhead);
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

    if (doc.clips.empty() && grid.w > 200 * s) {
        const char* hint = "Click to place the selected pattern  -  drag to move  -  right-click to delete";
        const float hw = small_->Measure(hint);
        small_->Draw(list_, {std::round(grid.x + (grid.w - hw) * 0.5f), std::round(grid.y + grid.h * 0.5f)}, hint, theme::Sk().textFaint);
    }
}

} // namespace rgsdaw::app
