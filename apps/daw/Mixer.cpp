// Mixer: the master strip, one strip per channel, then the buses. A channel
// strip has its insert slot, sends, pan knob, mute / arm / monitor buttons, a
// fader with a dB scale, a stereo meter with peak hold, and its route (click
// to send the channel to Master or a bus). Bus strips sum what is routed and
// sent to them and have their own fader, pan, mute and route.

#include "DawApp.h"
#include "DrawUtil.h"
#include "Theme.h"
#include "WidgetIds.h"

#include "rgsdaw/model/Edits.h"
#include "rgsdaw/model/Sections.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cmath>

namespace rgsdaw::app {

void DawApp::ChooseRoute(std::uint32_t trackId, std::uint32_t busId) {
    const model::Project& doc = undo_.Document();
    std::vector<PickerItem> items;
    const std::uint32_t current = trackId != 0 ? (doc.FindTrack(trackId) ? doc.FindTrack(trackId)->outputBus : 0)
                                               : (doc.FindBus(busId) ? doc.FindBus(busId)->outputBus : 0);
    auto add = [&](std::uint32_t target) {
        // A bus can't feed itself or anything that already feeds it.
        if (busId != 0 && target != model::kMasterBus && doc.BusReaches(target, busId)) return;
        items.push_back({doc.BusName(target), target == current ? "current" : "", [this, trackId, busId, target] {
                             if (trackId != 0) undo_.Do(model::MakeSetTrackOutput(undo_.Document(), trackId, target));
                             else undo_.Do(model::MakeSetBusOutput(undo_.Document(), busId, target));
                             SyncWithDocument();
                         }});
    };
    add(model::kMasterBus);
    for (const model::MixerBus& b : doc.buses) add(b.id);
    // A multi-output instrument: its outputs can each get an insert.
    if (trackId != 0) {
        if (const model::Track* t = doc.FindTrack(trackId); t != nullptr && t->instrument && InstrumentOutputNames(trackId).size() > 1) {
            items.insert(items.begin(), {"Route outputs to inserts", "an insert per output", [this, trackId] { RouteOutputsToInserts(trackId); }});
        }
    }
    items.push_back({"New bus", "", [this, trackId, busId] {
                         const std::uint32_t id = undo_.Document().nextBusId;
                         undo_.Do(model::MakeAddBus(undo_.Document()));
                         if (trackId != 0) undo_.Do(model::MakeSetTrackOutput(undo_.Document(), trackId, id));
                         else undo_.Do(model::MakeSetBusOutput(undo_.Document(), busId, id));
                         SyncWithDocument();
                     }});
    const std::string who = trackId != 0 ? (doc.FindTrack(trackId) ? doc.FindTrack(trackId)->name : "") : doc.BusName(busId);
    picker_.Open("Route " + who + " to", std::move(items));
    SDL_StartTextInput(window_);
    DamageAll();
}

std::vector<std::string> DawApp::InstrumentOutputNames(std::uint32_t trackId) const {
    std::vector<std::string> names;
#if RGSDAW_HAVE_PLUGINS
    if (auto it = pluginSlots_.find(InstrumentKey(trackId)); it != pluginSlots_.end()) {
        for (const plugins::PluginOutput& o : it->second.remote->Outputs()) names.push_back(o.name);
    }
#else
    (void)trackId;
#endif
    return names;
}

void DawApp::RouteOutputsToInserts(std::uint32_t trackId) {
    const model::Track* t = undo_.Document().FindTrack(trackId);
    if (t == nullptr || !t->instrument) return;
    std::vector<std::string> names = InstrumentOutputNames(trackId);
    if (names.size() <= 1) {
        pluginNote_ = names.empty() ? t->instrument->name + " isn't running yet: try again when it's loaded"
                                    : t->instrument->name + " has only its main output";
        DamageAll();
        return;
    }
    names.erase(names.begin()); // the main output stays the channel's own
    if (auto edit = model::MakeRouteOutputsToInserts(undo_.Document(), trackId, names)) {
        undo_.Do(std::move(edit));
        pluginNote_ = "Routed " + t->name + "'s outputs to their own inserts";
    } else {
        pluginNote_ = "Every output of " + t->name + " already has an insert";
    }
    SyncWithDocument();
    DamageAll();
}

void DawApp::ChannelMenu(std::uint32_t trackId) {
    const model::Project& doc = undo_.Document();
    const model::Track* t = doc.FindTrack(trackId);
    if (t == nullptr) return;
    std::vector<PickerItem> items;
    items.push_back({"Route " + t->name + " to...", "> " + doc.BusName(t->outputBus), [this, trackId] { ChooseRoute(trackId, 0); }});
    if (t->instrument) {
        const std::vector<std::string> names = InstrumentOutputNames(trackId);
        if (names.size() > 1) {
            items.push_back({"Route outputs to inserts", std::to_string(names.size() - 1) + " outputs, an insert each",
                             [this, trackId] { RouteOutputsToInserts(trackId); }});
            for (std::uint32_t o = 0; o + 1 < names.size() && o < model::kMaxInstrumentOutputs; ++o) {
                const auto& routes = t->outputRoutes;
                const auto it = std::find_if(routes.begin(), routes.end(), [&](const model::OutputRoute& r) { return r.output == o; });
                const std::string where = it == routes.end() ? "main output" : doc.BusName(it->bus);
                const std::string name = names[o + 1];
                items.push_back({"Output: " + name, "> " + where, [this, trackId, o, name] {
                                     // Where this output goes: the main output, Master or a bus.
                                     const model::Project& d = undo_.Document();
                                     std::vector<PickerItem> targets;
                                     targets.push_back({"Main output", "with the channel", [this, trackId, o, name] {
                                                            undo_.Do(model::MakeSetOutputRoute(undo_.Document(), trackId, o, name, std::nullopt));
                                                            SyncWithDocument();
                                                        }});
                                     auto add = [&](std::uint32_t target) {
                                         targets.push_back({d.BusName(target), "", [this, trackId, o, name, target] {
                                                                undo_.Do(model::MakeSetOutputRoute(undo_.Document(), trackId, o, name, target));
                                                                SyncWithDocument();
                                                            }});
                                     };
                                     add(model::kMasterBus);
                                     for (const model::MixerBus& b : d.buses) add(b.id);
                                     picker_.Open("Route " + name + " to", std::move(targets));
                                     SDL_StartTextInput(window_);
                                     DamageAll();
                                 }});
            }
        } else {
            items.push_back({"Route outputs to inserts", names.empty() ? "the plugin isn't running" : "the plugin has only its main output",
                             nullptr});
        }
    }
    // Swing mix (FL Studio's): how much of the Channel Rack's swing its steps take.
    for (const int pct : {0, 25, 50, 75, 100}) {
        const float v = static_cast<float>(pct) / 100.0f;
        items.push_back({"Swing mix " + std::to_string(pct) + "%", t->swingMix == v ? "current" : (pct == 100 ? "follows the Channel Rack's swing" : ""),
                         [this, trackId, v] {
                             if (auto edit = model::MakeSetSwingMix(undo_.Document(), trackId, v)) {
                                 undo_.Do(std::move(edit));
                                 SyncWithDocument();
                             }
                         }});
    }
    // Automation of its plugin instrument's parameters.
    if (t->instrument && !t->frozen) {
        items.push_back({"Automate an instrument parameter...", "or move a knob in its window, then Ctrl+K \"last tweaked\"",
                         [this, trackId] { PluginParamMenu(InstrumentKey(trackId)); }});
    }
    // Freeze: render to audio, plugins off (and back on).
    if (t->frozen) {
        items.push_back({"Unfreeze", "its instrument and effects play again", [this, trackId] { UnfreezeTrack(trackId); }});
    } else {
        const bool hasPlugins = t->instrument.has_value() || std::any_of(t->inserts.begin(), t->inserts.end(), [](const model::InsertSlot& s) { return s.IsPlugin(); });
        items.push_back({"Freeze (render to audio)", hasPlugins ? "plays the audio, plugins off; unfreeze to edit" : "plays the audio; unfreeze to edit",
                         [this, trackId] { FreezeTrack(trackId); }});
    }
    // Guitar helpers: print the DI through its amp, or set up a double.
    const bool hasAudio = std::any_of(doc.clips.begin(), doc.clips.end(), [&](const model::Clip& c) {
        return c.kind == model::ClipKind::Audio && c.trackId == trackId && !c.muted;
    });
    items.push_back({"Print through effects (reamp)",
                     hasAudio ? (t->inserts.empty() ? "no effects: prints it as it is" : "a new channel plays the print; the DI is muted")
                              : "record or place audio on it first",
                     hasAudio ? std::function<void()>([this, trackId] { StartPrint(trackId); }) : nullptr});
    if (t->source == model::TrackSource::Input) {
        items.push_back({"Add a double (record another pass)", "same input and effects, panned opposite, armed",
                         [this, trackId] { AddDouble(trackId); }});
    }
    picker_.Open(t->name, std::move(items));
    SDL_StartTextInput(window_);
    DamageAll();
}

void DawApp::AddStemBuses() {
    if (auto edit = model::MakeAddStemBuses(undo_.Document())) {
        undo_.Do(std::move(edit));
        pluginNote_ = "Stem buses added: route each channel into one (its Mixer output) to export it";
    } else {
        pluginNote_ = "The song already has every stem bus";
    }
    SyncWithDocument();
    DamageAll();
}

void DawApp::BusMenu(std::uint32_t busId) {
    const model::MixerBus* b = undo_.Document().FindBus(busId);
    if (b == nullptr) return;
    std::vector<PickerItem> items;
    items.push_back({"Rename", "double-click the name", [this, busId] {
                         picker_.OpenText("Bus name", undo_.Document().BusName(busId), [this, busId](const std::string& typed) {
                             undo_.Do(model::MakeRenameBus(undo_.Document(), busId, typed));
                             DamageAll();
                         });
                         SDL_StartTextInput(window_);
                     }});
    // Stem export: which fixed stem this bus exports as.
    for (const songfile::StemBus stem : model::kStemBuses) {
        const model::MixerBus* holder = undo_.Document().StemBusFor(stem);
        const std::string detail = b->stem == stem ? "current" : (holder != nullptr ? "now " + holder->name : "");
        items.push_back({"Stem: " + model::StemBusName(stem), detail, [this, busId, stem] {
                             undo_.Do(model::MakeSetBusStem(undo_.Document(), busId, stem));
                         }});
    }
    if (b->stem) {
        items.push_back({"Not a stem", "an ordinary bus", [this, busId] { undo_.Do(model::MakeSetBusStem(undo_.Document(), busId, std::nullopt)); }});
    }
    const char* names[] = {"Orange", "Blue", "Green", "Purple", "Yellow", "Teal", "Pink", "Amber"};
    for (std::uint8_t i = 0; i < 8; ++i) {
        items.push_back({std::string("Colour: ") + names[i], i == b->color ? "current" : "",
                         [this, busId, i] { undo_.Do(model::MakeSetBusColor(undo_.Document(), busId, i)); }});
    }
    items.push_back({"Remove " + b->name, "what fed it goes where it went", [this, busId] {
                         undo_.Do(model::MakeRemoveBus(undo_.Document(), busId));
                         SyncWithDocument();
                     }});
    picker_.Open(b->name, std::move(items));
    SDL_StartTextInput(window_);
    DamageAll();
}

void DawApp::SendMenu(std::uint32_t trackId, std::uint32_t busId) {
    const model::Project& doc = undo_.Document();
    const model::Track* t = doc.FindTrack(trackId);
    if (t == nullptr) return;
    std::vector<PickerItem> items;
    if (busId == 0) {
        // Add a send: the buses this channel doesn't send to yet.
        for (const model::MixerBus& b : doc.buses) {
            if (std::any_of(t->sends.begin(), t->sends.end(), [&](const model::Send& x) { return x.busId == b.id; })) continue;
            const std::uint32_t id = b.id;
            items.push_back({"Send to " + b.name, "", [this, trackId, id] {
                                 undo_.Do(model::MakeAddSend(undo_.Document(), trackId, id, -6.0f));
                                 SyncWithDocument();
                             }});
        }
        items.push_back({"Send to a new bus", "", [this, trackId] {
                             const std::uint32_t id = undo_.Document().nextBusId;
                             undo_.Do(model::MakeAddBus(undo_.Document()));
                             undo_.Do(model::MakeAddSend(undo_.Document(), trackId, id, -6.0f));
                             SyncWithDocument();
                         }});
        picker_.Open("Add a send from " + t->name, std::move(items));
    } else {
        bool pre = false;
        for (const model::Send& x : t->sends) if (x.busId == busId) pre = x.preFader;
        items.push_back({pre ? "Post-fader (after the fader and mute)" : "Pre-fader (before the fader and mute)", pre ? "now pre" : "now post",
                         [this, trackId, busId, pre] {
                             undo_.Do(model::MakeSetSendPreFader(undo_.Document(), trackId, busId, !pre));
                             SyncWithDocument();
                         }});
        items.push_back({"Remove the send", "", [this, trackId, busId] {
                             undo_.Do(model::MakeRemoveSend(undo_.Document(), trackId, busId));
                             SyncWithDocument();
                         }});
        picker_.Open(t->name + " send to " + doc.BusName(busId), std::move(items));
    }
    SDL_StartTextInput(window_);
    DamageAll();
}

void DawApp::DrawMixer(ui::Painter& p, const ui::Rect& full) {
    const float s = scale_;
    // The strips, then the insert panel at the right (FL Studio's layout):
    // the chain of whichever strip is selected.
    const float panelW = full.w >= std::round(560 * s) ? std::round(230 * s) : 0.0f;
    const ui::Rect body{full.x, full.y, full.w - panelW, full.h};
    const model::InsertOwner owner = controller_.SelectedOwner();
    const model::Project& doc = undo_.Document();
    const ui::ControlStyle st = Style();
    const float line = std::max(1.0f, std::round(s));
    const float stripW = std::round(theme::Sk().mixerStripWidth * s);
    const float gap = std::round(3 * s);
    const float pad = std::round(6 * s);
    const float addW = std::round(34 * s);
    const std::size_t strips = doc.tracks.size() + doc.buses.size() + 1;
    const float content = pad * 2 + static_cast<float>(strips) * (stripW + gap) + addW;
    mixerScroll_ = ui::ClampScroll(mixerScroll_, content, body.w);
    auto wheel = [this](const ui::PointerEvent& e) {
        if (e.kind == ui::PointerEventKind::Wheel) mixerScroll_ -= e.wheel * theme::Sk().mixerStripWidth * scale_;
    };
    Interact(ui::MakeWidgetId(kWMixerBack), body, wheel);
    p.Fill(full, theme::Sk().gap);
    DrawPanelImage(p, "mixer", full, 0.0f, "panels");

    std::vector<std::pair<float, float>> usedLabels; // label spans already drawn on the current strip
    auto LabelCollides = [&](float top) {
        const float bottom = top + small_->LineHeight();
        for (const auto& [a, b] : usedLabels) {
            if (top < b && a < bottom) return true;
        }
        return false;
    };
    auto drawFaderAndMeter = [&](const ui::Rect& area, float gainDb, float levelL, float levelR, float peak, ui::Color color,
                                 ui::WidgetId fid, std::function<void(const ui::PointerEvent&)> handler, const std::string& tip,
                                 model::InsertOwner stripOwner) {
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
        // Touching a fader selects its strip too, as anywhere else on it.
        Interact(fid, fader.Inset(-std::round(3 * s)), [this, stripOwner, handler](const ui::PointerEvent& e) {
            if ((e.kind == ui::PointerEventKind::DragStart || e.kind == ui::PointerEventKind::Click) && !(controller_.SelectedOwner() == stripOwner)) {
                controller_.SelectOwner(stripOwner);
            }
            handler(e);
        });
        const ui::ControlState cs = pointer_.StateOf(fid);
        ui::DrawFader(p, fader, ui::GainDbToFader(gainDb), color, cs, st, true);
        const float bw = std::floor((meter.w - line) * 0.5f);
        ui::DrawMeter(p, {meter.x, meter.y, bw, meter.h}, levelL, peak, st);
        ui::DrawMeter(p, {meter.x + bw + line, meter.y, bw, meter.h}, levelR, peak, st);
        if (cs != ui::ControlState::Normal) DrawTooltip(p, fader, tip);
    };

    // Right-click: the automation menu for what the fader moves.
    auto faderHandler = [this](std::function<float()> get, std::function<void(float)> set, std::function<void()> reset,
                               std::function<void(int)> nudge, ui::Rect faderRect, std::function<void()> menu) {
        return [this, get, set, reset, nudge, faderRect, menu](const ui::PointerEvent& e) {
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
            case ui::PointerEventKind::RightClick: menu(); break;
            default: break;
            }
        };
    };

    float x = std::round(body.x + pad - mixerScroll_);
    // Master strip.
    {
        const ui::Rect strip{x, body.y + pad, stripW, body.h - 2 * pad};
        x += stripW + gap;
        const ui::WidgetId mid = ui::MakeWidgetId(kWMixerStrip, 0);
        Interact(mid, strip, [this, wheel](const ui::PointerEvent& e) {
            if (e.kind == ui::PointerEventKind::Click) controller_.SelectOwner(model::InsertOwner::Master());
            wheel(e);
        });
        const bool masterSel = owner.kind == model::InsertOwner::Kind::Master;
        p.FillRound(strip, (theme::Sk().panelRadius * theme::Sk().radiusScale) * s,
                    masterSel ? MixColor(theme::Sk().panelHeader, theme::Sk().rowSelected, 0.7f) : theme::Sk().panelHeader);
        if (masterSel) p.FillRound({strip.x, strip.y + 6 * s, std::round(2 * s), strip.h - 12 * s}, s, theme::Sk().accent);
        const ui::Rect name{strip.x, strip.y, strip.w, std::round(26 * s)};
        p.FillRound({strip.x + 6 * s, strip.y + 5 * s, strip.w - 12 * s, std::round(3 * s)}, s, theme::Sk().text);
        const float nw = smallBold_->Measure("MASTER");
        smallBold_->Draw(list_, {std::round(strip.x + (strip.w - nw) * 0.5f), name.y + std::round(10 * s)}, "MASTER", theme::Sk().text);
        const float bottomH = std::round(36 * s);
        const ui::Rect area{strip.x + 6 * s, name.Bottom() + std::round(10 * s), strip.w - 12 * s,
                            strip.h - name.h - bottomH - std::round(14 * s)};
        const ui::Rect faderRect{area.x, area.y, area.w, area.h};
        const float masterShown = ShownGainDb(model::AutomationTarget::MasterVolume, 0, doc.masterGainDb);
        drawFaderAndMeter(area, masterShown, meterLeft_, meterRight_, std::max(masterPeakL_.Value(), masterPeakR_.Value()),
                          theme::Sk().text, ui::MakeWidgetId(kWMixerFader, 0),
                          faderHandler([this] { return undo_.Document().masterGainDb; }, [this](float db) { controller_.SetMasterGain(db); },
                                       [this] { RunControl("mixer.master_reset"); },
                                       [this](int d) { controller_.SetMasterGain(undo_.Document().masterGainDb + static_cast<float>(d)); },
                                       faderRect, [this] { AutomationMenu(model::AutomationTarget::MasterVolume, 0); }),
                          "Master " + GainText(masterShown) + (AutomatedPosition(model::AutomationTarget::MasterVolume, 0) ? "  -  automated (right-click for its clips)" : "  -  double-click for 0 dB"), model::InsertOwner::Master());
        const std::string db = GainText(masterShown);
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
        const bool selected = owner == model::InsertOwner::ForTrack(id);
        const ui::Color color = theme::PaletteColor(track.color);
        const bool isInput = track.source == model::TrackSource::Input;
        const ui::WidgetId sid = ui::MakeWidgetId(kWMixerStrip, id);
        Interact(sid, strip, [this, id, wheel](const ui::PointerEvent& e) {
            if (e.kind == ui::PointerEventKind::Click) controller_.Select(id);
            if (e.kind == ui::PointerEventKind::RightClick) {
                controller_.Select(id);
                ChannelMenu(id);
            }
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
        y += smallBold_->LineHeight() + std::round(2 * s);
        // A multi-output instrument: how many outputs go to their own inserts.
        if (!track.outputRoutes.empty()) {
            const std::string outs = std::to_string(track.outputRoutes.size()) + " outs";
            const ui::Rect tag{strip.x + 4 * s, y, strip.w - 8 * s, small_->LineHeight()};
            small_->Draw(list_, {std::round(strip.x + (strip.w - small_->Measure(outs)) * 0.5f), y}, outs, theme::Sk().textFaint);
            if (tag.Contains(pointer_.Position())) {
                std::string tip;
                for (const model::OutputRoute& r : track.outputRoutes) {
                    if (!tip.empty()) tip += "\n";
                    tip += (r.name.empty() ? "Output " + std::to_string(r.output + 2) : r.name) + " > " + doc.BusName(r.bus);
                }
                DrawTooltip(p, tag, tip + "\nRight-click the strip to change");
            }
            y += small_->LineHeight();
        }
        y += std::round(4 * s);

        // What fits, by priority: the fader and readout always; then the
        // buttons, the insert slot and the pan knob while there is room for a
        // usable fader (pan and the plugin are also on the Channel Rack row).
        const float bottomReserve = std::round(36 * s) + std::round(4 * s);
        const float faderMin = std::round(70 * s);
        const float buttonsH = std::round(22 * s) + std::round(10 * s);
        const float slotH = std::round(24 * s) + std::round(8 * s);
        const float panH = 2 * std::round(13 * s) + std::round(8 * s);
        const float sendKnobR = std::round(9 * s);
        const float sendsH = 2 * sendKnobR + small_->LineHeight() + std::round(8 * s);
        float room = strip.Bottom() - y - bottomReserve - faderMin;
        const bool showButtons = room >= buttonsH;
        if (showButtons) room -= buttonsH;
        const bool showSlot = room >= slotH;
        if (showSlot) room -= slotH;
        const bool showSends = room >= sendsH && (!doc.buses.empty() || !track.sends.empty());
        if (showSends) room -= sendsH;
        const bool showPan = room >= panH;

        // Inserts summary: how many effects and the first one; click to
        // show the chain in the insert panel.
        if (showSlot) {
            const ui::Rect slot{strip.x + 5 * s, y, strip.w - 10 * s, std::round(24 * s)};
            y = slot.Bottom() + std::round(8 * s);
            ui::Color dot = theme::Sk().textFaint;
            std::string label = "No FX";
            if (!track.inserts.empty()) {
                label = InsertLabel(track.inserts.front());
                if (track.inserts.size() > 1) label += " +" + std::to_string(track.inserts.size() - 1);
                dot = theme::Sk().good;
                for (const model::InsertSlot& ins : track.inserts) {
                    if (ins.IsPlugin() && InsertNeedsReload(model::InsertOwner::ForTrack(id), ins.id)) dot = theme::Sk().danger;
                }
            }
            if (track.frozen) {
                label = "Frozen";
                dot = theme::Sk().accent;
            }
            const ui::WidgetId wid = ui::MakeWidgetId(kWMixerSlot, id);
            Interact(wid, slot, [this, id](const ui::PointerEvent& e) {
                if (e.kind == ui::PointerEventKind::Click) controller_.SelectOwner(model::InsertOwner::ForTrack(id));
                if (e.kind == ui::PointerEventKind::DoubleClick) ChooseInsert(model::InsertOwner::ForTrack(id));
            });
            const ui::ControlState cs = pointer_.StateOf(wid);
            p.FillRound(slot, 4 * s, cs == ui::ControlState::Pressed ? st.wellPressed : (cs == ui::ControlState::Hover ? st.wellHover : st.well));
            p.Circle({slot.x + 8 * s, slot.y + slot.h * 0.5f}, 3 * s, dot);
            small_->Draw(list_, {slot.x + 15 * s, CentredY(slot, *small_)}, FitText(*small_, label, slot.w - 19 * s),
                         track.inserts.empty() && !track.frozen ? theme::Sk().textFaint : theme::Sk().text);
            if (cs == ui::ControlState::Hover) {
                DrawTooltip(p, slot, track.frozen ? "Frozen: its effects and pan are in its audio and its plugins are off  -  right-click the strip to unfreeze"
                                                  : "Effects on this channel  -  double-click to add one");
            }
        }

        // Sends: a small knob per bus this channel sends to (drag: level,
        // double-click: 0 dB, right-click: pre/post or remove), and "+".
        if (showSends) {
            // Each cell is as wide as its knob or its label ("send", "pre", a 3-letter bus name).
            const float cell = std::max(2 * sendKnobR + std::round(6 * s), std::max(small_->Measure("send"), small_->Measure("WWW")) + std::round(8 * s));
            const std::size_t fit = static_cast<std::size_t>(std::max(1.0f, (strip.w - 10 * s - cell) / cell));
            float kx = strip.x + 5 * s + cell * 0.5f;
            const float ky = y + sendKnobR;
            for (std::size_t si = 0; si < track.sends.size() && si < fit; ++si) {
                const model::Send& send = track.sends[si];
                const model::MixerBus* bus = doc.FindBus(send.busId);
                const ui::Color bc = bus ? theme::PaletteColor(bus->color) : theme::Sk().face;
                const std::uint32_t busId = send.busId;
                const std::string tip = "Send to " + doc.BusName(busId) + " " + GainText(send.levelDb) + (send.preFader ? " (pre-fader)" : "") +
                                        "  -  right-click for pre/post or remove";
                DrawLabelledKnob(p, ui::MakeWidgetId(kWMixerSend, id, busId), {kx, ky}, sendKnobR, ui::GainDbToFader(send.levelDb), false,
                                 send.preFader ? theme::Sk().textDim : bc, tip, [this, id, busId](const ui::PointerEvent& e) {
                                     const model::Track* t = undo_.Document().FindTrack(id);
                                     if (t == nullptr) return;
                                     float level = 0.0f;
                                     for (const model::Send& sv : t->sends) if (sv.busId == busId) level = sv.levelDb;
                                     switch (e.kind) {
                                     case ui::PointerEventKind::DragStart: dragStartValue_ = ui::GainDbToFader(level); break;
                                     case ui::PointerEventKind::Drag: {
                                         const float v = ui::KnobDragValue(dragStartValue_, e.dy, std::round(200 * scale_), (e.mods & model::kModShift) != 0);
                                         undo_.Do(model::MakeSetSendLevel(undo_.Document(), id, busId, std::round(ui::FaderToGainDb(v) * 10.0f) / 10.0f), true);
                                         SyncWithDocument();
                                         break;
                                     }
                                     case ui::PointerEventKind::DoubleClick:
                                         undo_.Do(model::MakeSetSendLevel(undo_.Document(), id, busId, 0.0f));
                                         SyncWithDocument();
                                         break;
                                     case ui::PointerEventKind::Wheel:
                                         undo_.Do(model::MakeSetSendLevel(undo_.Document(), id, busId, level + (e.wheel > 0 ? 1.0f : -1.0f)), true);
                                         SyncWithDocument();
                                         break;
                                     case ui::PointerEventKind::RightClick: SendMenu(id, busId); break;
                                     default: break;
                                     }
                                 });
                std::string label = bus ? bus->name.substr(0, 3) : "?";
                if (send.preFader) label = "pre";
                const float lw = small_->Measure(label);
                small_->Draw(list_, {std::round(kx - lw * 0.5f), ky + sendKnobR + std::round(2 * s)}, label, send.preFader ? theme::Sk().warning : theme::Sk().textDim);
                kx += cell;
            }
            if (track.sends.size() > fit) {
                const std::string more = "+" + std::to_string(track.sends.size() - fit);
                small_->Draw(list_, {std::round(kx - small_->Measure(more) * 0.5f), CentredY({kx - cell * 0.5f, y, cell, 2 * sendKnobR}, *small_)}, more,
                             theme::Sk().textFaint);
            } else if (track.sends.size() < model::kMaxSendsPerTrack) {
                // "+": add a send.
                const ui::Rect plus{std::round(kx - sendKnobR), std::round(ky - sendKnobR), 2 * sendKnobR, 2 * sendKnobR};
                const ui::WidgetId aid = ui::MakeWidgetId(kWMixerAddSend, id);
                Interact(aid, plus, [this, id](const ui::PointerEvent& e) {
                    if (e.kind == ui::PointerEventKind::Click) SendMenu(id, 0);
                });
                const ui::ControlState as = pointer_.StateOf(aid);
                p.FillRound(plus, sendKnobR, as == ui::ControlState::Pressed ? st.wellPressed : (as == ui::ControlState::Hover ? st.wellHover : st.well));
                const float a = std::round(4 * s);
                const ui::Color pc = as == ui::ControlState::Normal ? theme::Sk().textDim : theme::Sk().text;
                p.Line({kx - a, ky}, {kx + a, ky}, std::max(1.5f, 1.5f * s), pc);
                p.Line({kx, ky - a}, {kx, ky + a}, std::max(1.5f, 1.5f * s), pc);
                const char* sendLabel = "send";
                small_->Draw(list_, {std::round(kx - small_->Measure(sendLabel) * 0.5f), ky + sendKnobR + std::round(2 * s)}, sendLabel, theme::Sk().textFaint);
                if (as == ui::ControlState::Hover) DrawTooltip(p, plus, "Add a send to a bus");
            }
            y += sendsH;
        }

        // Pan knob, unless the strip is too short to keep a usable fader
        // (pan is also on the channel's Channel Rack row).
        if (showPan) {
            const float r = std::round(13 * s);
            DrawLabelledKnob(p, ui::MakeWidgetId(kWMixerPan, id), {strip.x + strip.w * 0.5f, y + r}, r, (ShownPan(model::AutomationTarget::ChannelPan, id, track.pan) + 1.0f) * 0.5f, true,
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
            drawFaderAndMeter(area, ShownGainDb(model::AutomationTarget::ChannelVolume, id, track.gainDb), l, r, peak, color, ui::MakeWidgetId(kWMixerFader, id),
                              faderHandler([this, id] {
                                  const model::Track* t = undo_.Document().FindTrack(id);
                                  return t ? t->gainDb : 0.0f;
                              },
                                           [this, id](float db) { controller_.SetGain(id, db); },
                                           [this, id] { RunControl("channel.volume_reset", id); },
                                           [this, id](int d) { RunControl(d > 0 ? "channel.volume_wheel_up" : "channel.volume_wheel_down", id); },
                                           area, [this, id] { AutomationMenu(model::AutomationTarget::ChannelVolume, id); }),
                              track.name + " " + GainText(ShownGainDb(model::AutomationTarget::ChannelVolume, id, track.gainDb)) + (AutomatedPosition(model::AutomationTarget::ChannelVolume, id) ? "  -  automated (right-click for its clips)" : "  -  double-click for 0 dB"), model::InsertOwner::ForTrack(id));
        }
        const std::string db = GainText(ShownGainDb(model::AutomationTarget::ChannelVolume, id, track.gainDb));
        const float dw = small_->Measure(db);
        small_->Draw(list_, {std::round(strip.x + (strip.w - dw) * 0.5f), strip.Bottom() - bottomH + std::round(4 * s)}, db, theme::Sk().textDim);
        // Route: click to send the channel to Master or a bus.
        {
            const ui::Rect rr{strip.x + 4 * s, strip.Bottom() - std::round(22 * s), strip.w - 8 * s, std::round(18 * s)};
            const ui::WidgetId rid = ui::MakeWidgetId(kWMixerRoute, id);
            Interact(rid, rr, [this, id](const ui::PointerEvent& e) {
                if (e.kind == ui::PointerEventKind::Click) ChooseRoute(id, 0);
            });
            const ui::ControlState rs = pointer_.StateOf(rid);
            if (rs != ui::ControlState::Normal) p.FillRound(rr, 4 * s, rs == ui::ControlState::Pressed ? st.wellPressed : st.wellHover);
            const std::string route = FitText(*small_, "> " + doc.BusName(track.outputBus), rr.w - 4 * s);
            small_->Draw(list_, {std::round(rr.x + (rr.w - small_->Measure(route)) * 0.5f), CentredY(rr, *small_)}, route,
                         track.outputBus == model::kMasterBus ? theme::Sk().textFaint : theme::Sk().text);
            if (rs == ui::ControlState::Hover) DrawTooltip(p, rr, "Where this channel goes: click to route it to Master or a bus");
        }
    }

    // Bus strips.
    for (std::size_t bi = 0; bi < doc.buses.size(); ++bi) {
        const model::MixerBus& bus = doc.buses[bi];
        const ui::Rect strip{x, body.y + pad, stripW, body.h - 2 * pad};
        x += stripW + gap;
        if (strip.Right() < body.x || strip.x > body.Right()) continue;
        const std::uint32_t bid = bus.id;
        const ui::Color color = theme::PaletteColor(bus.color);
        const ui::WidgetId sid = ui::MakeWidgetId(kWMixerBusStrip, bid);
        Interact(sid, strip, [this, bid, wheel](const ui::PointerEvent& e) {
            if (e.kind == ui::PointerEventKind::Click) controller_.SelectOwner(model::InsertOwner::ForBus(bid));
            if (e.kind == ui::PointerEventKind::RightClick) BusMenu(bid);
            wheel(e);
        });
        // Bus strips use the header shade, so they read as a separate group.
        const ui::ControlState bs = pointer_.StateOf(sid);
        const bool busSel = owner == model::InsertOwner::ForBus(bid);
        ui::Color busBg = bs == ui::ControlState::Normal ? theme::Sk().panelHeader : MixColor(theme::Sk().panelHeader, theme::Sk().rowHover, 0.6f);
        if (busSel) busBg = MixColor(theme::Sk().panelHeader, theme::Sk().rowSelected, 0.7f);
        p.FillRound(strip, (theme::Sk().panelRadius * theme::Sk().radiusScale) * s, busBg);
        if (busSel) p.FillRound({strip.x, strip.y + 6 * s, std::round(2 * s), strip.h - 12 * s}, s, theme::Sk().accent);
        float y = strip.y + std::round(5 * s);
        p.FillRound({strip.x + 6 * s, y, strip.w - 12 * s, std::round(3 * s)}, s, bus.muted ? theme::WithAlpha(color, 90) : color);
        y += std::round(7 * s);
        // Name: double-click to rename; right-click the strip for colour or remove.
        const ui::Rect nameR{strip.x + 3 * s, y - 2 * s, strip.w - 6 * s, smallBold_->LineHeight() + 4 * s};
        const ui::WidgetId nid = ui::MakeWidgetId(kWMixerBusName, bid);
        Interact(nid, nameR, [this, bid](const ui::PointerEvent& e) {
            if (e.kind == ui::PointerEventKind::Click) controller_.SelectOwner(model::InsertOwner::ForBus(bid)); // like anywhere on the strip
            if (e.kind == ui::PointerEventKind::DoubleClick) {
                picker_.OpenText("Bus name", undo_.Document().BusName(bid), [this, bid](const std::string& typed) {
                    undo_.Do(model::MakeRenameBus(undo_.Document(), bid, typed));
                    DamageAll();
                });
                SDL_StartTextInput(window_);
                DamageAll();
            }
            if (e.kind == ui::PointerEventKind::RightClick) BusMenu(bid);
        });
        if (pointer_.StateOf(nid) != ui::ControlState::Normal) p.FillRound(nameR, 3 * s, st.wellHover);
        const std::string name = FitText(*smallBold_, bus.name, strip.w - 10 * s);
        smallBold_->Draw(list_, {std::round(strip.x + (strip.w - smallBold_->Measure(name)) * 0.5f), y}, name,
                         bus.muted ? theme::Sk().textDim : theme::Sk().text);
        if (pointer_.StateOf(nid) == ui::ControlState::Hover) DrawTooltip(p, nameR, "Double-click to rename - right-click for its stem, colour or remove");
        y += smallBold_->LineHeight() + std::round(6 * s);
        // A stem bus says which stem it exports as.
        const std::string kind = bus.stem ? "STEM " + std::string(songfile::ToString(*bus.stem)) : std::string("BUS");
        small_->Draw(list_, {std::round(strip.x + (strip.w - small_->Measure(kind)) * 0.5f), y}, FitText(*small_, kind, strip.w - 6 * s),
                     bus.stem ? theme::Sk().accent : theme::Sk().textFaint);
        y += small_->LineHeight() + std::round(6 * s);

        const float bottomH = std::round(36 * s);
        const float r = std::round(13 * s);
        const bool showPan = strip.Bottom() - y - bottomH - std::round(70 * s) >= 2 * r + std::round(8 * s) + std::round(32 * s);
        if (showPan) {
            DrawLabelledKnob(p, ui::MakeWidgetId(kWMixerBusPan, bid), {strip.x + strip.w * 0.5f, y + r}, r, (ShownPan(model::AutomationTarget::BusPan, bid, bus.pan) + 1.0f) * 0.5f, true, color,
                             "Pan " + PanText(bus.pan), [this, bid](const ui::PointerEvent& e) {
                                 const model::MixerBus* b = undo_.Document().FindBus(bid);
                                 if (b == nullptr) return;
                                 switch (e.kind) {
                                 case ui::PointerEventKind::DragStart: dragStartValue_ = (b->pan + 1.0f) * 0.5f; break;
                                 case ui::PointerEventKind::Drag: {
                                     float pan = ui::KnobDragValue(dragStartValue_, e.dy, std::round(160 * scale_), (e.mods & model::kModShift) != 0) * 2.0f - 1.0f;
                                     if (std::fabs(pan) < 0.02f) pan = 0.0f;
                                     undo_.Do(model::MakeSetBusPan(undo_.Document(), bid, std::round(pan * 100.0f) / 100.0f), true);
                                     SyncWithDocument();
                                     break;
                                 }
                                 case ui::PointerEventKind::DoubleClick:
                                     undo_.Do(model::MakeSetBusPan(undo_.Document(), bid, 0.0f));
                                     SyncWithDocument();
                                     break;
                                 case ui::PointerEventKind::RightClick: AutomationMenu(model::AutomationTarget::BusPan, bid); break;
                                 default: break;
                                 }
                             });
            y += 2 * r + std::round(8 * s);
            // Mute.
            const ui::Rect mb{strip.x + 5 * s, y, strip.w - 10 * s, std::round(22 * s)};
            const ui::WidgetId mid = ui::MakeWidgetId(kWMixerBusMute, bid);
            Interact(mid, mb, [this, bid](const ui::PointerEvent& e) {
                if (e.kind != ui::PointerEventKind::Click) return;
                const model::MixerBus* b = undo_.Document().FindBus(bid);
                if (b == nullptr) return;
                undo_.Do(model::MakeSetBusMute(undo_.Document(), bid, !b->muted));
                SyncWithDocument();
            });
            ui::ControlStyle mbs = st;
            mbs.radius = 4 * s;
            ui::DrawToggle(p, *smallBold_, mb, "M", bus.muted, theme::Sk().warning, pointer_.StateOf(mid), true, mbs);
            y += mb.h + std::round(10 * s);
        }
        const ui::Rect area{strip.x + 6 * s, y, strip.w - 12 * s, strip.Bottom() - bottomH - y - std::round(4 * s)};
        const std::size_t slot = doc.tracks.size() + bi;
        if (area.h > 24 * s) {
            const float l = slot * 2 + 1 < trackLevels_.size() ? trackLevels_[slot * 2] : 0.0f;
            const float rr = slot * 2 + 1 < trackLevels_.size() ? trackLevels_[slot * 2 + 1] : 0.0f;
            const float peak = slot < trackPeaks_.size() ? trackPeaks_[slot].Value() : 0.0f;
            drawFaderAndMeter(area, ShownGainDb(model::AutomationTarget::BusVolume, bid, bus.gainDb), l, rr, peak, color, ui::MakeWidgetId(kWMixerBusFader, bid),
                              faderHandler([this, bid] {
                                  const model::MixerBus* b = undo_.Document().FindBus(bid);
                                  return b ? b->gainDb : 0.0f;
                              },
                                           [this, bid](float db) {
                                               undo_.Do(model::MakeSetBusGain(undo_.Document(), bid, db), true);
                                               SyncWithDocument();
                                           },
                                           [this, bid] {
                                               undo_.Do(model::MakeSetBusGain(undo_.Document(), bid, 0.0f));
                                               SyncWithDocument();
                                           },
                                           [this, bid](int d) {
                                               const model::MixerBus* b = undo_.Document().FindBus(bid);
                                               if (b == nullptr) return;
                                               undo_.Do(model::MakeSetBusGain(undo_.Document(), bid, b->gainDb + static_cast<float>(d)), true);
                                               SyncWithDocument();
                                           },
                                           area, [this, bid] { AutomationMenu(model::AutomationTarget::BusVolume, bid); }),
                              bus.name + " " + GainText(ShownGainDb(model::AutomationTarget::BusVolume, bid, bus.gainDb)) + (AutomatedPosition(model::AutomationTarget::BusVolume, bid) ? "  -  automated (right-click for its clips)" : "  -  double-click for 0 dB"), model::InsertOwner::ForBus(bid));
        }
        const std::string db = GainText(ShownGainDb(model::AutomationTarget::BusVolume, bid, bus.gainDb));
        small_->Draw(list_, {std::round(strip.x + (strip.w - small_->Measure(db)) * 0.5f), strip.Bottom() - bottomH + std::round(4 * s)}, db, theme::Sk().textDim);
        const ui::Rect rr{strip.x + 4 * s, strip.Bottom() - std::round(22 * s), strip.w - 8 * s, std::round(18 * s)};
        const ui::WidgetId rid = ui::MakeWidgetId(kWMixerBusRoute, bid);
        Interact(rid, rr, [this, bid](const ui::PointerEvent& e) {
            if (e.kind == ui::PointerEventKind::Click) ChooseRoute(0, bid);
        });
        const ui::ControlState rs = pointer_.StateOf(rid);
        if (rs != ui::ControlState::Normal) p.FillRound(rr, 4 * s, rs == ui::ControlState::Pressed ? st.wellPressed : st.wellHover);
        const std::string route = FitText(*small_, "> " + doc.BusName(bus.outputBus), rr.w - 4 * s);
        small_->Draw(list_, {std::round(rr.x + (rr.w - small_->Measure(route)) * 0.5f), CentredY(rr, *small_)}, route,
                     bus.outputBus == model::kMasterBus ? theme::Sk().textFaint : theme::Sk().text);
        if (rs == ui::ControlState::Hover) DrawTooltip(p, rr, "Where this bus goes: Master or another bus");
    }

    // Add a bus.
    {
        const ui::Rect add{x, body.y + pad, addW, body.h - 2 * pad};
        const ui::WidgetId aid = ui::MakeWidgetId(kWMixerAddBus);
        Interact(aid, add, [this, wheel](const ui::PointerEvent& e) {
            if (e.kind == ui::PointerEventKind::Click) {
                undo_.Do(model::MakeAddBus(undo_.Document()));
                SyncWithDocument();
            }
            if (e.kind == ui::PointerEventKind::RightClick) {
                std::vector<PickerItem> items;
                items.push_back({"Add a bus", "click", [this] {
                                     undo_.Do(model::MakeAddBus(undo_.Document()));
                                     SyncWithDocument();
                                 }});
                items.push_back({"Add the stem buses", "Drums, Guitars, Bass, Leads, Vocals", [this] { AddStemBuses(); }});
                picker_.Open("Mixer", std::move(items));
                pickerRefresh_ = nullptr;
                SDL_StartTextInput(window_);
                DamageAll();
            }
            wheel(e);
        });
        const ui::ControlState as = pointer_.StateOf(aid);
        p.FillRound(add, (theme::Sk().panelRadius * theme::Sk().radiusScale) * s,
                    as == ui::ControlState::Pressed ? st.wellPressed : (as == ui::ControlState::Hover ? theme::Sk().rowHover : theme::Sk().rowAlt));
        const float cx = add.x + add.w * 0.5f, cy = add.y + std::round(22 * s), a = std::round(6 * s);
        const ui::Color pc = as == ui::ControlState::Normal ? theme::Sk().textDim : theme::Sk().text;
        p.Line({cx - a, cy}, {cx + a, cy}, std::max(1.5f, 2 * s), pc);
        p.Line({cx, cy - a}, {cx, cy + a}, std::max(1.5f, 2 * s), pc);
        if (as == ui::ControlState::Hover) DrawTooltip(p, add, "Add a bus - right-click to add the stem buses");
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

    if (panelW > 0.0f) {
        p.Fill({body.Right(), full.y, panelW, full.h}, theme::Sk().gap); // strips scrolled under it
        DrawInsertList(p, {body.Right() + gap, full.y + pad, panelW - gap - pad, full.h - 2 * pad}, owner);
    }
}

} // namespace rgsdaw::app
