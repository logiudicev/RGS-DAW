// Channel Rack: one row per channel with a mute LED, pan and volume knobs,
// the name button and the selected pattern's step sequencer.

#include "DawApp.h"
#include "DrawUtil.h"
#include "Theme.h"
#include "WidgetIds.h"

#include <algorithm>
#include <cmath>

namespace rgsdaw::app {

void DawApp::DrawChannelRack(ui::Painter& p, const ui::Rect& body) {
    const float s = scale_;
    const model::Project& doc = undo_.Document();
    const model::Pattern* pat = doc.FindPattern(controller_.SelectedPattern());
    if (pat == nullptr) return;
    const ui::ControlStyle st = Style();
    const float rowH = std::round(theme::Sk().rackRowHeight * s);
    const float gap = std::round(theme::Sk().rackRowGap * s);
    const float pad = std::round(8 * s);
    const float step = rowH + gap;
    const std::size_t rows = doc.tracks.size() + 1; // + the add-channel row
    const float content = pad * 2 + static_cast<float>(rows) * step - gap;
    rackScroll_ = ui::ClampScroll(rackScroll_, content, body.h);
    Interact(ui::MakeWidgetId(kWPanelBody, 1), body, [this](const ui::PointerEvent& e) {
        if (e.kind == ui::PointerEventKind::Wheel) rackScroll_ -= e.wheel * std::round(2 * (theme::Sk().rackRowHeight + theme::Sk().rackRowGap) * scale_);
    });

    // Column geometry.
    const float led = std::round(12 * s);
    const float knobR = std::round(10 * s);
    const float knobW = 2 * knobR + std::round(8 * s);
    const float nameMin = std::round(90 * s);
    const float nameMax = std::round(160 * s);
    const std::uint32_t steps = pat->lengthSteps;
    const float stepGap = std::round(3 * s);
    const float groupGap = std::round(8 * s);
    const float groups = static_cast<float>((steps + 3) / 4);
    const float fixedLeft = pad + std::round(6 * s) + led + std::round(8 * s) + 2 * knobW + std::round(6 * s);
    const float stepsRoom = body.w - fixedLeft - nameMin - std::round(14 * s) - pad;
    const float stepW = std::clamp(std::floor((stepsRoom - stepGap * static_cast<float>(steps) - groupGap * groups) /
                                              static_cast<float>(steps)),
                                   std::round(10 * s), std::round(30 * s));
    const float stepsW = stepW * static_cast<float>(steps) + stepGap * static_cast<float>(steps) + groupGap * (groups - 1);
    const float nameW = std::clamp(body.w - fixedLeft - stepsW - std::round(14 * s) - pad, nameMin, nameMax);

    float y = std::round(body.y + pad - rackScroll_);
    for (const model::Track& track : doc.tracks) {
        const ui::Rect row{body.x + pad, y, body.w - 2 * pad, rowH};
        y += step;
        if (row.Bottom() < body.y || row.y > body.Bottom()) continue;
        const std::uint32_t id = track.id;
        const bool selected = controller_.SelectedTrack() == id;
        const ui::Color color = theme::PaletteColor(track.color);

        // The row: click selects. Selected = lighter, with a 2 px accent bar.
        const ui::WidgetId rowId = ui::MakeWidgetId(kWRackRow, id);
        Interact(rowId, row, [this, id](const ui::PointerEvent& e) {
            if (e.kind == ui::PointerEventKind::Click) controller_.Select(id);
            if (e.kind == ui::PointerEventKind::Wheel) rackScroll_ -= e.wheel * std::round(2 * (theme::Sk().rackRowHeight + theme::Sk().rackRowGap) * scale_);
        });
        const ui::ControlState rowState = pointer_.StateOf(rowId);
        ui::Color rowColor = theme::Sk().rowAlt;
        if (selected) rowColor = theme::Sk().rowSelected;
        else if (rowState == ui::ControlState::Pressed) rowColor = MixColor(theme::Sk().rowHover, theme::Sk().rowSelected, 0.6f);
        else if (rowState == ui::ControlState::Hover) rowColor = theme::Sk().rowHover;
        p.FillRound(row, (theme::Sk().panelRadius * theme::Sk().radiusScale) * s, rowColor);
        if (selected) p.FillRound({row.x, row.y + 3 * s, std::round(2 * s), row.h - 6 * s}, s, theme::Sk().accent);
        float x = row.x + std::round(6 * s);
        const float cy = row.y + row.h * 0.5f;

        // Mute LED: green when the channel plays (FL Studio's convention).
        {
            const ui::Rect box{x, std::round(cy - led * 0.5f), led, led};
            const ui::WidgetId lid = ui::MakeWidgetId(kWRackLed, id);
            Interact(lid, box.Inset(-std::round(4 * s)), [this, id](const ui::PointerEvent& e) {
                if (e.kind == ui::PointerEventKind::Click) RunControl("channel.mute_button", id);
            });
            const ui::ControlState cs = pointer_.StateOf(lid);
            const bool on = !track.muted;
            const ui::Point c{box.x + box.w * 0.5f, box.y + box.h * 0.5f};
            if (on) p.Circle(c, led * 0.5f + 2 * s, theme::WithAlpha(theme::Sk().good, cs == ui::ControlState::Hover ? 90 : 55)); // glow
            p.Circle(c, led * 0.5f, on ? (cs == ui::ControlState::Pressed ? theme::Sk().textDim : theme::Sk().good)
                                       : (cs == ui::ControlState::Normal ? theme::Sk().ledOff : theme::Sk().faceHover));
            if (cs == ui::ControlState::Hover) DrawTooltip(p, box, track.muted ? "Unmute (M)" : "Mute (M)");
            x = box.Right() + std::round(8 * s);
        }
        // Pan and volume knobs.
        DrawLabelledKnob(p, ui::MakeWidgetId(kWRackPan, id), {x + knobW * 0.5f, cy}, knobR, (ShownPan(model::AutomationTarget::ChannelPan, id, track.pan) + 1.0f) * 0.5f, true,
                         color, "Pan " + PanText(track.pan), [this, id](const ui::PointerEvent& e) {
                             const model::Track* t = undo_.Document().FindTrack(id);
                             if (t == nullptr) return;
                             switch (e.kind) {
                             case ui::PointerEventKind::DragStart: dragStartValue_ = (t->pan + 1.0f) * 0.5f; break;
                             case ui::PointerEventKind::Drag: {
                                 float pan = ui::KnobDragValue(dragStartValue_, e.dy, std::round(160 * scale_), (e.mods & model::kModShift) != 0) * 2.0f - 1.0f;
                                 if (std::fabs(pan) < 0.02f) pan = 0.0f;
                                 controller_.SetPan(id, std::round(pan * 100.0f) / 100.0f);
                                 break;
                             }
                             case ui::PointerEventKind::DoubleClick: RunControl("channel.pan_reset", id); break;
                             case ui::PointerEventKind::Wheel: RunControl(e.wheel > 0 ? "channel.pan_wheel_right" : "channel.pan_wheel_left", id); break;
                             case ui::PointerEventKind::RightClick: AutomationMenu(model::AutomationTarget::ChannelPan, id); break;
                             default: break;
                             }
                         });
        x += knobW;
        DrawLabelledKnob(p, ui::MakeWidgetId(kWRackVolume, id), {x + knobW * 0.5f, cy}, knobR, ui::GainDbToFader(ShownGainDb(model::AutomationTarget::ChannelVolume, id, track.gainDb)),
                         false, color, "Volume " + GainText(track.gainDb), [this, id](const ui::PointerEvent& e) {
                             const model::Track* t = undo_.Document().FindTrack(id);
                             if (t == nullptr) return;
                             switch (e.kind) {
                             case ui::PointerEventKind::DragStart: dragStartValue_ = ui::GainDbToFader(t->gainDb); break;
                             case ui::PointerEventKind::Drag: {
                                 const float v = ui::KnobDragValue(dragStartValue_, e.dy, std::round(200 * scale_), (e.mods & model::kModShift) != 0);
                                 controller_.SetGain(id, std::round(ui::FaderToGainDb(v) * 10.0f) / 10.0f);
                                 break;
                             }
                             case ui::PointerEventKind::DoubleClick: RunControl("channel.volume_reset", id); break;
                             case ui::PointerEventKind::Wheel: RunControl(e.wheel > 0 ? "channel.volume_wheel_up" : "channel.volume_wheel_down", id); break;
                             case ui::PointerEventKind::RightClick: AutomationMenu(model::AutomationTarget::ChannelVolume, id); break;
                             default: break;
                             }
                         });
        x += knobW + std::round(6 * s);

        // Name button: click selects; double-click opens the channel's instrument
        // window (or the instrument chooser, or reloads a crashed instrument).
        {
            const ui::Rect nb{x, row.y + std::round(3 * s), nameW, row.h - std::round(6 * s)};
            const ui::WidgetId nid = ui::MakeWidgetId(kWRackName, id);
            const SlotState inst = track.instrument ? PluginSlotState(InstrumentKey(id)) : SlotState::None;
            std::string_view control = "channel.instrument_slot";
            std::string tip = track.SourceLabel() + "  -  double-click to choose an instrument (G)";
            ui::Color dot = theme::Sk().textFaint;
            if (track.instrument) {
                switch (inst) {
                case SlotState::Running:
                    control = "channel.instrument_window";
                    dot = theme::Sk().good;
                    tip = track.instrument->name + "  -  double-click for its window (Shift+E)";
                    break;
                case SlotState::Starting:
                    control = "channel.instrument_window";
                    dot = theme::Sk().warning;
                    tip = track.instrument->name + " is starting";
                    break;
                case SlotState::Crashed:
                case SlotState::Failed:
                    control = "channel.instrument_reload";
                    dot = theme::Sk().danger;
                    tip = track.instrument->name + (inst == SlotState::Crashed ? " crashed" : " failed to load") +
                          "  -  double-click to reload (Shift+R)";
                    break;
                case SlotState::None:
                    tip = track.instrument->name + "  -  plugins aren't available in this build";
                    break;
                }
            } else if (track.sampler) {
                const auto sampler = SamplerFor(id);
                const bool missing = sampler && sampler->Sample() == nullptr;
                control = missing ? "channel.instrument_reload" : "channel.instrument_window";
                dot = missing ? theme::Sk().danger : theme::Sk().good;
                tip = missing ? track.sampler->sample + " is missing  -  double-click to look again (Shift+R)"
                              : track.SourceLabel() + "  -  double-click for the sampler (Shift+E)";
            }
            Interact(nid, nb, [this, id, control](const ui::PointerEvent& e) {
                if (e.kind == ui::PointerEventKind::Click) controller_.Select(id);
                if (e.kind == ui::PointerEventKind::DoubleClick) RunControl(control, id);
                if (e.kind == ui::PointerEventKind::RightClick) {
                    controller_.Select(id);
                    ChannelMenu(id); // routing, outputs, print, double: the same menu as the Mixer strip
                }
            });
            const ui::ControlState cs = pointer_.StateOf(nid);
            p.FillRound(nb, 5 * s, cs == ui::ControlState::Pressed ? theme::Sk().facePressed
                                                                    : (cs == ui::ControlState::Hover ? theme::Sk().faceHover : theme::Sk().face));
            p.FillRound({nb.x, nb.y, std::round(4 * s), nb.h}, 2 * s, track.muted ? theme::WithAlpha(color, 90) : color);
            float textRight = nb.Right() - std::round(6 * s);
            if (track.HasInstrument()) {
                // Instrument status: a small dot at the right end of the button.
                const float r = std::round(3 * s);
                p.FillRound({textRight - 2 * r, nb.y + nb.h * 0.5f - r, 2 * r, 2 * r}, r, dot);
                textRight -= 2 * r + std::round(6 * s);
            }
            if (track.frozen) {
                // A "FROZEN" tag at the right end: its plugins are off.
                const std::string tag = "FROZEN";
                const float tw = small_->Measure(tag) + std::round(8 * s);
                const ui::Rect tr{textRight - tw, nb.y + std::round(4 * s), tw, nb.h - std::round(8 * s)};
                if (tr.x > nb.x + 40 * s) {
                    p.FillRound(tr, 3 * s, theme::WithAlpha(theme::Sk().accent, 60));
                    small_->Draw(list_, {std::round(tr.x + 4 * s), CentredY(tr, *small_)}, tag, theme::Sk().text);
                    textRight = tr.x - std::round(6 * s);
                }
            }
            regular_->Draw(list_, {nb.x + std::round(11 * s), CentredY(nb, *regular_)},
                           FitText(*regular_, track.name, textRight - nb.x - 11 * s),
                           track.muted ? theme::Sk().textDim : theme::Sk().text);
            if (cs == ui::ControlState::Hover) DrawTooltip(p, nb, track.frozen ? track.name + " is frozen: it plays its audio, plugins off  -  right-click to unfreeze" : tip);
            x = nb.Right() + std::round(14 * s);
        }

        // Steps: click toggles, drag paints (one undo step per drag).
        for (std::uint32_t i = 0; i < steps; ++i) {
            const ui::Rect sb{x, row.y + std::round(4 * s), stepW, row.h - std::round(8 * s)};
            x += stepW + stepGap + ((i % 4 == 3) ? groupGap : 0.0f);
            if (sb.x > body.Right()) continue;
            const ui::WidgetId sid = ui::MakeWidgetId(kWRackStep, id, i);
            stepTargets_[sid] = {id, i};
            Interact(sid, sb, [this, id, i](const ui::PointerEvent& e) {
                const model::Pattern* pp = undo_.Document().FindPattern(controller_.SelectedPattern());
                if (pp == nullptr) return;
                switch (e.kind) {
                case ui::PointerEventKind::Click: controller_.SetStep(id, i, !pp->StepOn(id, i)); break;
                case ui::PointerEventKind::DragStart:
                    paintValue_ = !pp->StepOn(id, i);
                    ++paintSession_;
                    controller_.SetStep(id, i, paintValue_, std::to_string(paintSession_));
                    break;
                case ui::PointerEventKind::Drag: {
                    const auto it = stepTargets_.find(hits_.At(e.position));
                    if (it != stepTargets_.end()) {
                        controller_.SetStep(it->second.first, it->second.second, paintValue_, std::to_string(paintSession_));
                    }
                    break;
                }
                case ui::PointerEventKind::RightClick: controller_.SetStep(id, i, false); break;
                default: break;
                }
            });
            const bool on = pat->StepOn(id, i);
            const ui::ControlState cs = pointer_.StateOf(sid);
            const bool hot = cs != ui::ControlState::Normal || (pointer_.Dragging() && hits_.At({sb.x + 1, sb.y + 1}) == pointer_.Hovered() && pointer_.Hovered() == sid);
            if (on) {
                const ui::Color c = track.muted ? theme::WithAlpha(color, 120) : color;
                p.FillRoundGradientV(sb, 3 * s, cs == ui::ControlState::Hover ? ui::Color{std::uint8_t(std::min(255, c.r + 25)), std::uint8_t(std::min(255, c.g + 25)), std::uint8_t(std::min(255, c.b + 25)), c.a} : c,
                                     {std::uint8_t(c.r * 3 / 4), std::uint8_t(c.g * 3 / 4), std::uint8_t(c.b * 3 / 4), c.a});
                p.Fill({sb.x + 2 * s, sb.y + std::round(2 * s), sb.w - 4 * s, std::max(1.0f, std::round(s))}, theme::Sk().stepShine); // shine
            } else {
                const ui::Color off = ((i / 4) % 2 == 1) ? theme::Sk().stepOffAlt : theme::Sk().stepOff;
                p.FillRound(sb, 3 * s, hot ? theme::Sk().stepOffHover : off);
            }
        }
    }

    // Add-channel row.
    {
        const ui::Rect row{body.x + pad, y, std::round(180 * s), rowH};
        if (row.y <= body.Bottom()) {
            const ui::WidgetId aid = ui::MakeWidgetId(kWRackAdd);
            Interact(aid, row, [this](const ui::PointerEvent& e) {
                if (e.kind == ui::PointerEventKind::Click) RunControl("rack.add_channel");
            });
            const ui::ControlState cs = pointer_.StateOf(aid);
            p.FillRound(row, (theme::Sk().panelRadius * theme::Sk().radiusScale) * s, cs == ui::ControlState::Pressed ? theme::Sk().wellPressed
                                                                                       : (cs == ui::ControlState::Hover ? theme::Sk().rowHover : theme::Sk().panelBody));
            const float cx = row.x + std::round(14 * s);
            const float cy = row.y + row.h * 0.5f;
            const float a = 5 * s;
            const ui::Color c = cs == ui::ControlState::Normal ? theme::Sk().textDim : theme::Sk().text;
            p.Line({cx - a, cy}, {cx + a, cy}, std::max(1.5f, 1.6f * s), c);
            p.Line({cx, cy - a}, {cx, cy + a}, std::max(1.5f, 1.6f * s), c);
            regular_->Draw(list_, {cx + std::round(14 * s), CentredY(row, *regular_)}, "Add channel", c);
            if (cs == ui::ControlState::Hover) DrawTooltip(p, row, "Add a channel with the built-in voice (Ctrl+T)");
        }
        const ui::Rect irow{row.Right() + std::round(8 * s), y, std::round(200 * s), rowH};
        if (irow.y <= body.Bottom() && CanChoosePlugin()) {
            const ui::WidgetId iid = ui::MakeWidgetId(kWRackAdd, 1);
            Interact(iid, irow, [this](const ui::PointerEvent& e) {
                if (e.kind == ui::PointerEventKind::Click) RunControl("rack.add_instrument");
            });
            const ui::ControlState cs = pointer_.StateOf(iid);
            p.FillRound(irow, (theme::Sk().panelRadius * theme::Sk().radiusScale) * s, cs == ui::ControlState::Pressed ? theme::Sk().wellPressed
                                                                                        : (cs == ui::ControlState::Hover ? theme::Sk().rowHover : theme::Sk().panelBody));
            const float cx = irow.x + std::round(14 * s);
            const float cy = irow.y + irow.h * 0.5f;
            const float a = 5 * s;
            const ui::Color c = cs == ui::ControlState::Normal ? theme::Sk().textDim : theme::Sk().text;
            p.Line({cx - a, cy}, {cx + a, cy}, std::max(1.5f, 1.6f * s), c);
            p.Line({cx, cy - a}, {cx, cy + a}, std::max(1.5f, 1.6f * s), c);
            regular_->Draw(list_, {cx + std::round(14 * s), CentredY(irow, *regular_)}, "Add instrument", c);
            if (cs == ui::ControlState::Hover) DrawTooltip(p, irow, "Add a channel playing a plugin instrument (Ctrl+Shift+T)");
        }
    }

    if (content > body.h) {
        const ui::Rect bar{body.Right() - std::round(8 * s), body.y + 2 * s, std::round(6 * s), body.h - 4 * s};
        const ui::WidgetId sid = ui::MakeWidgetId(kWScroll, 1);
        Interact(sid, bar.Inset(-std::round(3 * s)), [this, bar, content, body](const ui::PointerEvent& e) {
            if (e.kind == ui::PointerEventKind::DragStart) dragStartValue_ = rackScroll_;
            if (e.kind == ui::PointerEventKind::Drag) rackScroll_ = ui::ScrollOffsetFromDrag(dragStartValue_, e.dy, bar, content, body.h, bar.w * 2.0f);
        });
        ui::DrawScrollbar(p, bar, content, body.h, rackScroll_, pointer_.StateOf(sid), st);
    }
}

} // namespace rgsdaw::app
