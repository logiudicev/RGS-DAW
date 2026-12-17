// Mixer: the master strip, then one insert strip per channel. Each strip has
// its insert slot, pan knob, mute / arm / monitor buttons, a fader with a dB
// scale and a stereo meter with peak hold, and its route.

#include "DawApp.h"
#include "DrawUtil.h"
#include "Theme.h"
#include "WidgetIds.h"

#include "rgsdaw/model/Edits.h"

#include <algorithm>
#include <cmath>

namespace rgsdaw::app {

void DawApp::DrawMixer(ui::Painter& p, const ui::Rect& body) {
    const float s = scale_;
    const model::Project& doc = undo_.Document();
    const ui::ControlStyle st = Style();
    const float line = std::max(1.0f, std::round(s));
    const float stripW = std::round(theme::Sk().mixerStripWidth * s);
    const float gap = std::round(3 * s);
    const float pad = std::round(6 * s);
    const std::size_t strips = doc.tracks.size() + 1;
    const float content = pad * 2 + static_cast<float>(strips) * (stripW + gap) - gap;
    mixerScroll_ = ui::ClampScroll(mixerScroll_, content, body.w);
    auto wheel = [this](const ui::PointerEvent& e) {
        if (e.kind == ui::PointerEventKind::Wheel) mixerScroll_ -= e.wheel * theme::Sk().mixerStripWidth * scale_;
    };
    Interact(ui::MakeWidgetId(kWMixerBack), body, wheel);
    p.Fill(body, theme::Sk().gap);
    DrawPanelImage(p, "mixer", body, 0.0f, "panels");

    std::vector<std::pair<float, float>> usedLabels; // label spans already drawn on the current strip
    auto LabelCollides = [&](float top) {
        const float bottom = top + small_->LineHeight();
        for (const auto& [a, b] : usedLabels) {
            if (top < b && a < bottom) return true;
        }
        return false;
    };
    auto drawFaderAndMeter = [&](const ui::Rect& area, float gainDb, float levelL, float levelR, float peak, ui::Color color,
                                 ui::WidgetId fid, std::function<void(const ui::PointerEvent&)> handler, const std::string& tip) {
        // dB scale on the left, fader in the middle, meter on the right.
        usedLabels.clear();
        const float faderW = std::round(22 * s);
        const float meterW = std::round(12 * s);
        const float scaleW = area.w - faderW - meterW - std::round(10 * s);
        const ui::Rect fader{std::round(area.x + scaleW + 4 * s), area.y, faderW, area.h};
        const ui::Rect meter{fader.Right() + std::round(6 * s), area.y, meterW, area.h};
        const float cap = ui::FaderCapHeight(fader);
        // Scale marks at fixed dB values, level with the meter. Labels that
        // would touch the one above are left out (0 dB always shows).
        for (float db : {0.0f, 6.0f, -6.0f, -12.0f, -24.0f, -48.0f}) {
            const float y = std::round(ui::FaderCapCentreY(ui::GainDbToFader(db), fader, cap));
            p.Fill({fader.x - std::round(4 * s), y, std::round(3 * s), line}, theme::Sk().textFaint);
            const float labelTop = y - std::round(small_->LineHeight() * 0.5f);
            if (scaleW > smallBold_->Measure("-48") + 2 * s && !LabelCollides(labelTop)) {
                usedLabels.push_back({labelTop, labelTop + small_->LineHeight()});
                const std::string label = db > 0 ? "+" + std::to_string(static_cast<int>(db)) : std::to_string(static_cast<int>(db));
                const float lw = small_->Measure(label);
                small_->Draw(list_, {fader.x - std::round(6 * s) - lw, y - std::round(small_->LineHeight() * 0.5f)}, label,
                             db == 0.0f ? theme::Sk().textDim : theme::Sk().textFaint);
            }
        }
        Interact(fid, fader.Inset(-std::round(3 * s)), std::move(handler));
        const ui::ControlState cs = pointer_.StateOf(fid);
        ui::DrawFader(p, fader, ui::GainDbToFader(gainDb), color, cs, st, true);
        const float bw = std::floor((meter.w - line) * 0.5f);
        ui::DrawMeter(p, {meter.x, meter.y, bw, meter.h}, levelL, peak, st);
        ui::DrawMeter(p, {meter.x + bw + line, meter.y, bw, meter.h}, levelR, peak, st);
        if (cs != ui::ControlState::Normal) DrawTooltip(p, fader, tip);
    };

    auto faderHandler = [this](std::function<float()> get, std::function<void(float)> set, std::function<void()> reset,
                               std::function<void(int)> nudge, ui::Rect faderRect) {
        return [this, get, set, reset, nudge, faderRect](const ui::PointerEvent& e) {
            switch (e.kind) {
            case ui::PointerEventKind::DragStart: dragStartValue_ = ui::GainDbToFader(get()); break;
            case ui::PointerEventKind::Drag: {
                const float travel = std::max(1.0f, faderRect.h - ui::FaderCapHeight(faderRect));
                const float fine = (e.mods & model::kModShift) ? 0.1f : 1.0f;
                const float v = std::clamp(dragStartValue_ - e.dy / travel * fine, 0.0f, 1.0f);
                set(std::round(ui::FaderToGainDb(v) * 10.0f) / 10.0f);
                break;
            }
            case ui::PointerEventKind::DoubleClick: reset(); break;
            case ui::PointerEventKind::Wheel: nudge(e.wheel > 0 ? 1 : -1); break;
            default: break;
            }
        };
    };

    float x = std::round(body.x + pad - mixerScroll_);
    // Master strip.
    {
        const ui::Rect strip{x, body.y + pad, stripW, body.h - 2 * pad};
        x += stripW + gap;
        p.FillRound(strip, (theme::Sk().panelRadius * theme::Sk().radiusScale) * s, theme::Sk().panelHeader);
        const ui::Rect name{strip.x, strip.y, strip.w, std::round(26 * s)};
        p.FillRound({strip.x + 6 * s, strip.y + 5 * s, strip.w - 12 * s, std::round(3 * s)}, s, theme::Sk().text);
        const float nw = smallBold_->Measure("MASTER");
        smallBold_->Draw(list_, {std::round(strip.x + (strip.w - nw) * 0.5f), name.y + std::round(10 * s)}, "MASTER", theme::Sk().text);
        const float bottomH = std::round(36 * s);
        const ui::Rect area{strip.x + 6 * s, name.Bottom() + std::round(10 * s), strip.w - 12 * s,
                            strip.h - name.h - bottomH - std::round(14 * s)};
        const ui::Rect faderRect{area.x, area.y, area.w, area.h};
        drawFaderAndMeter(area, doc.masterGainDb, meterLeft_, meterRight_, std::max(masterPeakL_.Value(), masterPeakR_.Value()),
                          theme::Sk().text, ui::MakeWidgetId(kWMixerFader, 0),
                          faderHandler([this] { return undo_.Document().masterGainDb; }, [this](float db) { controller_.SetMasterGain(db); },
                                       [this] { RunControl("mixer.master_reset"); },
                                       [this](int d) { controller_.SetMasterGain(undo_.Document().masterGainDb + static_cast<float>(d)); },
                                       faderRect),
                          "Master " + GainText(doc.masterGainDb) + "  -  double-click for 0 dB");
        const std::string db = GainText(doc.masterGainDb);
        const float dw = small_->Measure(db);
        small_->Draw(list_, {std::round(strip.x + (strip.w - dw) * 0.5f), strip.Bottom() - bottomH + std::round(4 * s)}, db, theme::Sk().textDim);
        const char* out = "Output";
        const float ow = small_->Measure(out);
        small_->Draw(list_, {std::round(strip.x + (strip.w - ow) * 0.5f), strip.Bottom() - std::round(18 * s)}, out, theme::Sk().textFaint);
    }

    // Channel strips.
    for (std::size_t idx = 0; idx < doc.tracks.size(); ++idx) {
        const model::Track& track = doc.tracks[idx];
        const ui::Rect strip{x, body.y + pad, stripW, body.h - 2 * pad};
        x += stripW + gap;
        if (strip.Right() < body.x || strip.x > body.Right()) continue;
        const std::uint32_t id = track.id;
        const bool selected = controller_.SelectedTrack() == id;
        const ui::Color color = theme::PaletteColor(track.color);
        const bool isInput = track.source == model::TrackSource::Input;
        const ui::WidgetId sid = ui::MakeWidgetId(kWMixerStrip, id);
        Interact(sid, strip, [this, id, wheel](const ui::PointerEvent& e) {
            if (e.kind == ui::PointerEventKind::Click) controller_.Select(id);
            wheel(e);
        });
        const ui::ControlState stripState = pointer_.StateOf(sid);
        ui::Color stripColor = theme::Sk().panelBody;
        if (selected) stripColor = theme::Sk().rowSelected;
        else if (stripState == ui::ControlState::Pressed) stripColor = MixColor(theme::Sk().rowHover, theme::Sk().rowSelected, 0.6f);
        else if (stripState == ui::ControlState::Hover) stripColor = MixColor(theme::Sk().panelBody, theme::Sk().rowHover, 0.7f);
        p.FillRound(strip, (theme::Sk().panelRadius * theme::Sk().radiusScale) * s, stripColor);
        if (selected) p.FillRound({strip.x, strip.y + 6 * s, std::round(2 * s), strip.h - 12 * s}, s, theme::Sk().accent);

        // Colour bar and name.
        float y = strip.y + std::round(5 * s);
        p.FillRound({strip.x + 6 * s, y, strip.w - 12 * s, std::round(3 * s)}, s, track.muted ? theme::WithAlpha(color, 90) : color);
        y += std::round(7 * s);
        const std::string name = FitText(*smallBold_, track.name, strip.w - 10 * s);
        const float nw = smallBold_->Measure(name);
        smallBold_->Draw(list_, {std::round(strip.x + (strip.w - nw) * 0.5f), y}, name, track.muted ? theme::Sk().textDim : theme::Sk().text);
        y += smallBold_->LineHeight() + std::round(6 * s);

        // What fits, by priority: the fader and readout always; then the
        // buttons, the insert slot and the pan knob while there is room for a
        // usable fader (pan and the plugin are also on the Channel Rack row).
        const float bottomReserve = std::round(36 * s) + std::round(4 * s);
        const float faderMin = std::round(70 * s);
        const float buttonsH = std::round(22 * s) + std::round(10 * s);
        const float slotH = std::round(24 * s) + std::round(8 * s);
        const float panH = 2 * std::round(13 * s) + std::round(8 * s);
        float room = strip.Bottom() - y - bottomReserve - faderMin;
        const bool showButtons = room >= buttonsH;
        if (showButtons) room -= buttonsH;
        const bool showSlot = room >= slotH;
        if (showSlot) room -= slotH;
        const bool showPan = room >= panH;

        // Insert slot: the channel's plugin.
        if (showSlot) {
            const ui::Rect slot{strip.x + 5 * s, y, strip.w - 10 * s, std::round(24 * s)};
            y = slot.Bottom() + std::round(8 * s);
            std::string_view control = "channel.plugin_slot";
            ui::Color dot = theme::Sk().textFaint;
            std::string label = "Empty";
#if RGSDAW_HAVE_PLUGINS
            if (track.plugin) {
                label = track.plugin->name;
                if (auto it = pluginSlots_.find(id); it != pluginSlots_.end()) {
                    using State = plugins::RemotePlugin::State;
                    switch (it->second.remote->GetState()) {
                    case State::Starting: dot = theme::Sk().warning; break;
                    case State::Running: dot = theme::Sk().good; control = "channel.plugin_window"; break;
                    case State::Crashed: dot = theme::Sk().danger; control = "channel.plugin_reload"; label += " (crashed)"; break;
                    case State::Failed: dot = theme::Sk().danger; label += " (failed)"; break;
                    }
                }
            }
#endif
            const ui::WidgetId wid = ui::MakeWidgetId(kWMixerSlot, id);
            Interact(wid, slot, [this, id, control](const ui::PointerEvent& e) {
                if (e.kind == ui::PointerEventKind::Click) RunControl(control, id);
                if (e.kind == ui::PointerEventKind::RightClick) RunControl("channel.plugin_remove", id);
            });
            const ui::ControlState cs = pointer_.StateOf(wid);
            p.FillRound(slot, 4 * s, cs == ui::ControlState::Pressed ? st.wellPressed : (cs == ui::ControlState::Hover ? st.wellHover : st.well));
            p.Circle({slot.x + 8 * s, slot.y + slot.h * 0.5f}, 3 * s, dot);
            small_->Draw(list_, {slot.x + 15 * s, CentredY(slot, *small_)}, FitText(*small_, label, slot.w - 19 * s),
                         track.plugin ? theme::Sk().text : theme::Sk().textFaint);
            if (cs == ui::ControlState::Hover) {
                DrawTooltip(p, slot, track.plugin ? "Click: open the window  -  right-click: remove" : "Click to add a plugin (P)");
            }
        }

        // Pan knob, unless the strip is too short to keep a usable fader
        // (pan is also on the channel's Channel Rack row).
        if (showPan) {
            const float r = std::round(13 * s);
            DrawLabelledKnob(p, ui::MakeWidgetId(kWMixerPan, id), {strip.x + strip.w * 0.5f, y + r}, r, (track.pan + 1.0f) * 0.5f, true,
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
                                 default: break;
                                 }
                             });
            y += 2 * r + std::round(8 * s);
        }

        // Mute, arm (red), monitor.
        if (showButtons) {
            const float bw = std::floor((strip.w - 10 * s - 2 * 3 * s) / 3.0f);
            const float bh = std::round(22 * s);
            float bx = strip.x + 5 * s;
            auto button = [&](std::uint32_t kind, const char* label, bool on, ui::Color onColor, bool enabled, std::string_view control,
                              const char* tip) {
                const ui::Rect b{bx, y, bw, bh};
                bx += bw + 3 * s;
                const ui::WidgetId wid = ui::MakeWidgetId(kind, id);
                if (enabled) {
                    Interact(wid, b, [this, id, control](const ui::PointerEvent& e) {
                        if (e.kind == ui::PointerEventKind::Click) RunControl(control, id);
                    });
                }
                ui::ControlStyle bs = st;
                bs.radius = 4 * s;
                const ui::ControlState cs = enabled ? pointer_.StateOf(wid) : ui::ControlState::Normal;
                ui::DrawToggle(p, *smallBold_, b, label, on, onColor, cs, enabled, bs);
                if (cs == ui::ControlState::Hover) DrawTooltip(p, b, tip);
            };
            button(kWMixerMute, "M", track.muted, theme::Sk().warning, true, "channel.mute_button", "Mute (M)");
            button(kWMixerArm, "R", track.armed, theme::Sk().danger, isInput, "channel.arm_button",
                   isInput ? "Arm for recording (A)" : "Set an input to arm (S)");
            button(kWMixerMonitor, "I", track.monitoring, theme::Sk().good, isInput, "channel.monitor_button",
                   isInput ? "Input monitoring (I)" : "Set an input to monitor (S)");
            y += bh + std::round(10 * s);
        }

        // Fader and meter fill the rest, above the readout and route.
        const float bottomH = std::round(36 * s);
        const ui::Rect area{strip.x + 6 * s, y, strip.w - 12 * s, strip.Bottom() - bottomH - y - std::round(4 * s)};
        if (area.h > 24 * s) {
            float l = idx * 2 + 1 < trackLevels_.size() ? trackLevels_[idx * 2] : 0.0f;
            float r = idx * 2 + 1 < trackLevels_.size() ? trackLevels_[idx * 2 + 1] : 0.0f;
            if (isInput && (track.armed || track.monitoring)) {
                // Armed or monitored: show the input level too, so levels can be set before recording.
                const std::uint32_t first = track.stereo ? 0 : track.inputChannel;
                l = std::max(l, inputMeters_[first]);
                r = std::max(r, inputMeters_[track.stereo ? 1 : first]);
            }
            const float peak = idx < trackPeaks_.size() ? trackPeaks_[idx].Value() : 0.0f;
            drawFaderAndMeter(area, track.gainDb, l, r, peak, color, ui::MakeWidgetId(kWMixerFader, id),
                              faderHandler([this, id] {
                                  const model::Track* t = undo_.Document().FindTrack(id);
                                  return t ? t->gainDb : 0.0f;
                              },
                                           [this, id](float db) { controller_.SetGain(id, db); },
                                           [this, id] { RunControl("channel.volume_reset", id); },
                                           [this, id](int d) { RunControl(d > 0 ? "channel.volume_wheel_up" : "channel.volume_wheel_down", id); },
                                           area),
                              track.name + " " + GainText(track.gainDb) + "  -  double-click for 0 dB");
        }
        const std::string db = GainText(track.gainDb);
        const float dw = small_->Measure(db);
        small_->Draw(list_, {std::round(strip.x + (strip.w - dw) * 0.5f), strip.Bottom() - bottomH + std::round(4 * s)}, db, theme::Sk().textDim);
        const char* route = "> Master";
        const float rw = small_->Measure(route);
        small_->Draw(list_, {std::round(strip.x + (strip.w - rw) * 0.5f), strip.Bottom() - std::round(18 * s)}, route, theme::Sk().textFaint);
    }

    if (content > body.w) {
        // Horizontal scrollbar along the bottom.
        const float track = body.w - 4 * s;
        const float thumbW = std::max(track * body.w / content, 30 * s);
        const float maxOff = content - body.w;
        const ui::Rect bar{body.x + 2 * s + (track - thumbW) * (mixerScroll_ / maxOff), body.Bottom() - std::round(5 * s), thumbW,
                           std::round(4 * s)};
        const ui::WidgetId sid = ui::MakeWidgetId(kWScroll, 4);
        Interact(sid, bar.Inset(-std::round(3 * s)), [this, track, thumbW, maxOff](const ui::PointerEvent& e) {
            if (e.kind == ui::PointerEventKind::DragStart) dragStartValue_ = mixerScroll_;
            if (e.kind == ui::PointerEventKind::Drag) mixerScroll_ = std::clamp(dragStartValue_ + e.dx * maxOff / std::max(1.0f, track - thumbW), 0.0f, maxOff);
        });
        const ui::ControlState cs = pointer_.StateOf(sid);
        p.FillRound(bar, 2 * s, cs == ui::ControlState::Pressed ? st.scrollThumbPressed : (cs == ui::ControlState::Hover ? st.scrollThumbHover : st.scrollThumb));
    }
}

} // namespace rgsdaw::app
