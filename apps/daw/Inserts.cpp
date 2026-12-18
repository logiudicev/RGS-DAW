// Mixer insert chains in the app: our built-in effects (one live instance per
// slot, so parameter changes never reset a tail or an envelope), plugin
// slots, the insert panel beside the Mixer strips (FL Studio's "inserts"
// column for the selected channel, bus or Master), and the effect editor
// window with knobs, the EQ curve and the compressor's transfer curve.

#include "DawApp.h"
#include "DrawUtil.h"
#include "ParamFormat.h"
#include "Theme.h"
#include "WidgetIds.h"

#include "rgsdaw/dsp/Biquad.h"
#include "rgsdaw/dsp/Compressor.h"
#include "rgsdaw/dsp/Delay.h"
#include "rgsdaw/dsp/Dynamics.h"
#include "rgsdaw/dsp/Reverb.h"
#include "rgsdaw/dsp/Eq.h"
#include "rgsdaw/model/Edits.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <set>
#include <utility>

namespace rgsdaw::app {

namespace {

constexpr std::uint32_t kEffectMaxFrames = 2048; // = RenderGraph::maxBlockFrames

const model::InsertSlot* FindSlot(const model::Project& doc, model::InsertOwner owner, std::uint32_t slotId) {
    const std::vector<model::InsertSlot>* chain = doc.InsertsOf(owner);
    if (chain == nullptr) return nullptr;
    for (const model::InsertSlot& s : *chain) {
        if (s.id == slotId) return &s;
    }
    return nullptr;
}

const char* EffectName(std::string_view typeId) {
    for (const dsp::EffectType& t : dsp::EffectTypes()) {
        if (typeId == t.id) return t.name;
    }
    return nullptr;
}

const char* const kBandNames[dsp::Eq::kBands] = {"Low cut", "Low shelf", "Low mid", "Mid", "High mid", "High shelf", "High cut"};
bool BandIsCut(int band) { return band == dsp::Eq::LowCut || band == dsp::Eq::HighCut; }

// The EQ display's axes: 20 Hz..20 kHz in log, +-18 dB.
constexpr float kEqMinHz = 20.0f, kEqMaxHz = 20000.0f, kEqRangeDb = 18.0f;
float EqX(const ui::Rect& r, float hz) { return r.x + r.w * std::log(hz / kEqMinHz) / std::log(kEqMaxHz / kEqMinHz); }
float EqHz(const ui::Rect& r, float x) {
    return std::clamp(kEqMinHz * std::pow(kEqMaxHz / kEqMinHz, (x - r.x) / r.w), kEqMinHz, kEqMaxHz);
}
float EqY(const ui::Rect& r, float db) { return r.y + r.h * 0.5f - (db / kEqRangeDb) * r.h * 0.5f; }
float EqDb(const ui::Rect& r, float y) { return std::clamp((r.y + r.h * 0.5f - y) / (r.h * 0.5f) * kEqRangeDb, -kEqRangeDb, kEqRangeDb); }

} // namespace

// --- Effects in the audio graph ------------------------------------------------

// Creates, updates and drops effect instances so they match the document.
// Parameters and bypass go to the live instance; its state is kept.
void DawApp::SyncEffects() {
    const double rate = device_ ? device_->SampleRate() : 48000.0;
    if (rate != effectsRate_) {
        effects_.clear(); // made again at the new rate (the old ones end with the old graph)
        effectsRate_ = rate;
    }
    std::set<std::uint32_t> seen;
    for (const auto& [chainOwner, chain] : undo_.Document().AllInsertChains()) {
        for (const model::InsertSlot& slot : *chain) {
            if (slot.IsPlugin()) continue;
            std::shared_ptr<dsp::Effect>& fx = effects_[slot.id];
            if (!fx || slot.effect != fx->TypeId()) {
                std::unique_ptr<dsp::Effect> made = dsp::CreateEffect(slot.effect);
                if (!made) {
                    effects_.erase(slot.id);
                    continue;
                }
                // Parameters first, so Prepare's reset starts from them.
                const auto params = made->Params();
                for (std::size_t i = 0; i < params.size(); ++i) made->SetParam(i, slot.Param(params[i].id, params[i].def));
                made->SetTempo(undo_.Document().tempo);
                made->Prepare(rate, kEffectMaxFrames);
                fx = std::move(made);
            }
            const auto params = fx->Params();
            for (std::size_t i = 0; i < params.size(); ++i) fx->SetParam(i, slot.Param(params[i].id, params[i].def));
            fx->SetBypass(slot.bypass);
            fx->SetTempo(undo_.Document().tempo);
            seen.insert(slot.id);
        }
    }
    for (auto it = effects_.begin(); it != effects_.end();) {
        it = seen.contains(it->first) ? std::next(it) : effects_.erase(it);
    }
}

std::shared_ptr<dsp::Effect> DawApp::EffectFor(std::uint32_t slotId) const {
    const auto it = effects_.find(slotId);
    return it == effects_.end() ? nullptr : it->second;
}

std::vector<PickerItem> DawApp::BuiltInEffectItems(model::InsertOwner owner) {
    std::vector<PickerItem> items;
    for (const dsp::EffectType& t : dsp::EffectTypes()) {
        const std::string typeId = t.id;
        items.push_back({t.name, "Built-in", [this, owner, typeId] {
                             model::InsertSlot slot;
                             slot.effect = typeId;
                             controller_.SelectOwner(owner);
                             controller_.AddInsert(slot);
                             // As in FL Studio, a new effect opens its window.
                             if (auto id = controller_.SelectedInsert()) {
                                 SyncWithDocument();
                                 OpenInsertEditor(owner, *id);
                             }
                         }});
    }
    return items;
}

// --- Controller services ---------------------------------------------------------

void DawApp::OpenInsertEditor(model::InsertOwner owner, std::uint32_t slotId) {
    const model::InsertSlot* slot = FindSlot(undo_.Document(), owner, slotId);
    if (slot == nullptr) return;
    if (slot->IsPlugin()) {
        OpenPluginSlotEditor(InsertKey(slotId));
        return;
    }
    if (!(effectEditor_.open && !effectEditor_.sampler && effectEditor_.slotId == slotId)) {
        effectEditor_.dragParam.clear();
        effectEditor_.dragBand = -1;
        effectEditor_.spectrum.Clear(); // another effect: start the analyser over
        effectEditor_.spectrumTicks = 0;
    }
    effectEditor_.open = true;
    effectEditor_.sampler = false;
    effectEditor_.owner = owner;
    effectEditor_.slotId = slotId;
    DamageAll();
}

void DawApp::ReloadInsert(model::InsertOwner, std::uint32_t slotId) { ReloadPluginSlot(InsertKey(slotId)); }

bool DawApp::InsertNeedsReload(model::InsertOwner, std::uint32_t slotId) const {
    const SlotState st = PluginSlotState(InsertKey(slotId));
    return st == SlotState::Crashed || st == SlotState::Failed;
}

std::string DawApp::InsertLabel(const model::InsertSlot& slot) const {
    if (slot.plugin) return slot.plugin->name;
    const char* name = EffectName(slot.effect);
    return name != nullptr ? std::string(name) : slot.effect + " (unknown)";
}

void DawApp::SetEffectParam(const std::string& paramId, float value, bool merge) {
    const model::Project& doc = undo_.Document();
    const model::InsertSlot* slot = FindSlot(doc, effectEditor_.owner, effectEditor_.slotId);
    auto fx = EffectFor(effectEditor_.slotId);
    if (slot == nullptr || !fx) return;
    const int idx = fx->FindParam(paramId);
    if (idx < 0) return;
    const dsp::ParamInfo& info = fx->Params()[static_cast<std::size_t>(idx)];
    value = std::clamp(value, info.min, info.max);
    if (slot->Param(paramId, info.def) == value) return;
    const std::string label = InsertLabel(*slot) + " " + info.name;
    // One undo step per gesture: the key names the slot, not the parameter,
    // so an EQ handle moving frequency and gain together is one step.
    const std::string key = merge ? "fx:" + std::to_string(effectEditor_.slotId) + ":" + effectEditor_.dragParam : std::string();
    undo_.Do(model::MakeSetInsertParam(doc, effectEditor_.owner, effectEditor_.slotId, paramId, value, label, key), merge);
    fx->SetParam(static_cast<std::size_t>(idx), value); // heard at once, before the document syncs
    DamageAll();
}

bool DawApp::UpdateEffectMeters() {
    if (!effectEditor_.open) return false;
    if (effectEditor_.sampler) {
        // The sampler window's playhead moves while voices play.
        auto sampler = SamplerFor(effectEditor_.trackId);
        const bool playing = sampler && sampler->ActiveVoices() > 0;
        const float ph = sampler ? sampler->Playhead() : -1.0f;
        if (playing || ph != effectEditor_.meter1) DamageAll();
        effectEditor_.meter1 = ph;
        return playing;
    }
    auto fx = EffectFor(effectEditor_.slotId);
    if (auto* eq = dynamic_cast<dsp::Eq*>(fx.get())) {
        // The analyser: redraw while there is something to show (audio
        // coming through, or the levels still falling).
        const std::uint64_t now = SDL_GetTicksNS();
        const double dt = effectEditor_.spectrumTicks == 0 ? 0.0 : static_cast<double>(now - effectEditor_.spectrumTicks) * 1e-9;
        effectEditor_.spectrumTicks = now;
        const bool visible = effectEditor_.spectrum.Update(eq->Tap(), effectsRate_, std::min(dt, 0.25));
        if (visible) DamageAll();
        return visible;
    }
    if (!fx || !fx->HasMeters()) return false;
    // Nothing went through it since last time: show it idle, stop redrawing.
    const std::uint32_t blocks = fx->BlocksProcessed();
    const bool flowing = blocks != effectEditor_.meterBlocks;
    effectEditor_.meterBlocks = blocks;
    float a = flowing ? fx->TakeMeter(0) : 0.0f, b = flowing ? fx->TakeMeter(1) : -180.0f;
    // Instant to show a hit, falling back over ~0.5 s (frames come at ~30 Hz).
    if (flowing) {
        a = std::min(a, std::min(0.0f, effectEditor_.meter0 + 1.5f));
        b = std::max(b, effectEditor_.meter1 - 3.0f);
    }
    const bool changed = std::fabs(a - effectEditor_.meter0) > 0.05f || std::fabs(b - effectEditor_.meter1) > 0.25f;
    effectEditor_.meter0 = a;
    effectEditor_.meter1 = b;
    if (changed) DamageAll();
    return flowing;
}

// --- The insert panel ----------------------------------------------------------

// The selected channel's, bus's or Master's chain: ten slots, top to bottom
// in the order they process. Click an empty slot to add, click a full one to
// open it, right-click for bypass / move / remove; the dot is its state.
void DawApp::DrawInsertList(ui::Painter& p, const ui::Rect& area, model::InsertOwner owner) {
    const float s = scale_;
    const model::Project& doc = undo_.Document();
    const std::vector<model::InsertSlot>* chain = doc.InsertsOf(owner);
    p.FillRound(area, (theme::Sk().panelRadius * theme::Sk().radiusScale) * s, theme::Sk().panelHeader);
    Interact(ui::MakeWidgetId(kWInsertPanel), area, [](const ui::PointerEvent&) {});
    if (chain == nullptr) return;
    const float pad = std::round(8 * s);
    const ui::Rect head{area.x + pad, area.y + std::round(6 * s), area.w - 2 * pad, std::round(22 * s)};
    smallBold_->Draw(list_, {head.x, CentredY(head, *smallBold_)}, FitText(*smallBold_, doc.OwnerName(owner), head.w * 0.62f), theme::Sk().text);
    const std::string count = std::to_string(chain->size()) + "/" + std::to_string(model::kMaxInserts);
    small_->Draw(list_, {head.Right() - small_->Measure(count), CentredY(head, *small_)}, count, theme::Sk().textFaint);

    const ui::ControlStyle st = Style();
    // Ten rows always fit: they shrink (to a point) when the Mixer is short.
    float y = head.Bottom() + std::round(6 * s);
    const float rowGap = std::round(3 * s);
    const float fit = (area.Bottom() - pad - y) / static_cast<float>(model::kMaxInserts) - rowGap;
    const float rowH = std::round(std::clamp(fit, small_->LineHeight() + 2 * s, 24 * s));
    const std::optional<std::uint32_t> selected = controller_.SelectedOwner() == owner ? controller_.SelectedInsert() : std::nullopt;
    for (std::size_t i = 0; i < model::kMaxInserts && y + rowH <= area.Bottom() - pad; ++i, y += rowH + rowGap) {
        const ui::Rect row{area.x + pad, y, area.w - 2 * pad, rowH};
        const ui::WidgetId wid = ui::MakeWidgetId(kWInsertRow, static_cast<std::uint32_t>(i));
        const ui::ControlState cs = pointer_.StateOf(wid);
        const float numW = std::round(18 * s);
        const std::string num = std::to_string(i + 1);
        if (i >= chain->size()) {
            // Empty: the first one adds, the rest just show the room left.
            const bool addHere = i == chain->size();
            if (addHere) {
                Interact(wid, row, [this, owner](const ui::PointerEvent& e) {
                    if (e.kind == ui::PointerEventKind::Click) {
                        controller_.SelectOwner(owner);
                        controller_.SelectInsert(std::nullopt);
                        ChooseInsert(owner);
                    }
                });
            }
            p.FillRound(row, 4 * s, addHere && cs == ui::ControlState::Hover ? st.wellHover : Darken(st.well, 0.04f));
            small_->Draw(list_, {row.x + std::round(6 * s), CentredY(row, *small_)}, num, theme::Sk().textFaint);
            if (addHere) {
                small_->Draw(list_, {row.x + numW + std::round(8 * s), CentredY(row, *small_)}, "+ Add effect",
                             cs == ui::ControlState::Hover ? theme::Sk().text : theme::Sk().textDim);
                if (cs == ui::ControlState::Hover) DrawTooltip(p, row, "Add an effect or plugin (P)");
            }
            continue;
        }
        const model::InsertSlot& slot = (*chain)[i];
        const std::uint32_t slotId = slot.id;
        const bool isSel = selected && *selected == slotId;
        Interact(wid, row, [this, owner, slotId, i](const ui::PointerEvent& e) {
            switch (e.kind) {
            case ui::PointerEventKind::Click:
                controller_.SelectOwner(owner);
                controller_.SelectInsert(slotId);
                OpenInsertEditor(owner, slotId);
                break;
            case ui::PointerEventKind::RightClick: InsertMenu(owner, slotId); break;
            case ui::PointerEventKind::Wheel: {
                // Wheel over a slot moves it up or down the chain.
                const std::vector<model::InsertSlot>* c = undo_.Document().InsertsOf(owner);
                if (c == nullptr) break;
                const int to = static_cast<int>(i) + (e.wheel > 0 ? -1 : 1);
                if (to >= 0 && to < static_cast<int>(c->size())) {
                    undo_.Do(model::MakeMoveInsert(undo_.Document(), owner, slotId, static_cast<std::size_t>(to), InsertLabel((*c)[i])));
                }
                break;
            }
            default: break;
            }
        });
        ui::Color bg = cs == ui::ControlState::Pressed ? st.wellPressed : (cs == ui::ControlState::Hover ? st.wellHover : st.well);
        p.FillRound(row, 4 * s, bg);
        if (isSel) p.StrokeRound(row, 4 * s, std::max(1.0f, std::round(s)), theme::Sk().accent);
        small_->Draw(list_, {row.x + std::round(6 * s), CentredY(row, *small_)}, num, theme::Sk().textFaint);

        // State dot: green = running, amber = starting, red = crashed; our
        // effects are always running.
        ui::Color dot = theme::Sk().good;
        std::string label = InsertLabel(slot);
        if (slot.IsPlugin()) {
            switch (PluginSlotState(InsertKey(slotId))) {
            case SlotState::None:
            case SlotState::Starting: dot = theme::Sk().warning; break;
            case SlotState::Running: break;
            case SlotState::Crashed: dot = theme::Sk().danger; label += " (crashed)"; break;
            case SlotState::Failed: dot = theme::Sk().danger; label += " (failed)"; break;
            }
        }
        if (slot.bypass) dot = theme::Sk().textFaint;
        if (owner.kind == model::InsertOwner::Kind::Track) {
            const model::Track* ft = undo_.Document().FindTrack(owner.id);
            if (ft != nullptr && ft->frozen) {
                dot = theme::Sk().textFaint; // off: the channel plays its frozen audio
                label += " (frozen)";
            }
        }

        // Bypass switch at the right (FL's green LED).
        const float ledW = std::round(16 * s);
        const ui::Rect led{row.Right() - ledW - std::round(4 * s), row.y + std::round((rowH - ledW) * 0.5f), ledW, ledW};
        const ui::WidgetId lid = ui::MakeWidgetId(kWInsertBypass, slotId);
        Interact(lid, led, [this, owner, slotId](const ui::PointerEvent& e) {
            if (e.kind != ui::PointerEventKind::Click) return;
            if (const model::InsertSlot* sl = FindSlot(undo_.Document(), owner, slotId)) {
                undo_.Do(model::MakeSetInsertBypass(undo_.Document(), owner, slotId, !sl->bypass, InsertLabel(*sl)));
            }
        });
        const ui::ControlState lcs = pointer_.StateOf(lid);
        p.FillRound(led, 3 * s, lcs == ui::ControlState::Hover ? st.wellHover : Darken(st.well, 0.08f));
        p.Circle({led.x + led.w * 0.5f, led.y + led.h * 0.5f}, std::round(4 * s), slot.bypass ? Darken(theme::Sk().textFaint, 0.3f) : dot);
        if (lcs == ui::ControlState::Hover) DrawTooltip(p, led, slot.bypass ? "Bypassed - click to enable (Shift+B)" : "Click to bypass (Shift+B)");

        const float tx = row.x + numW + std::round(8 * s);
        small_->Draw(list_, {tx, CentredY(row, *small_)}, FitText(*small_, label, led.x - tx - std::round(4 * s)),
                     slot.bypass ? theme::Sk().textFaint : theme::Sk().text);
        if (cs == ui::ControlState::Hover) DrawTooltip(p, row, "Click: open  -  right-click: bypass, move, remove  -  wheel: move");
    }
}

void DawApp::InsertMenu(model::InsertOwner owner, std::uint32_t slotId) {
    const model::Project& doc = undo_.Document();
    const std::vector<model::InsertSlot>* chain = doc.InsertsOf(owner);
    const model::InsertSlot* slot = FindSlot(doc, owner, slotId);
    if (chain == nullptr || slot == nullptr) return;
    std::size_t index = 0;
    while ((*chain)[index].id != slotId) ++index;
    const std::string label = InsertLabel(*slot);
    controller_.SelectOwner(owner);
    controller_.SelectInsert(slotId);
    std::vector<PickerItem> items;
    items.push_back({"Open", "E", [this, owner, slotId] { OpenInsertEditor(owner, slotId); }});
    items.push_back({slot->bypass ? "Enable" : "Bypass", "Shift+B", [this, owner, slotId, label] {
                         if (const model::InsertSlot* sl = FindSlot(undo_.Document(), owner, slotId)) {
                             undo_.Do(model::MakeSetInsertBypass(undo_.Document(), owner, slotId, !sl->bypass, label));
                         }
                     }});
    if (index > 0) {
        items.push_back({"Move up", "or wheel", [this, owner, slotId, index, label] {
                             undo_.Do(model::MakeMoveInsert(undo_.Document(), owner, slotId, index - 1, label));
                         }});
    }
    if (index + 1 < chain->size()) {
        items.push_back({"Move down", "or wheel", [this, owner, slotId, index, label] {
                             undo_.Do(model::MakeMoveInsert(undo_.Document(), owner, slotId, index + 1, label));
                         }});
    }
    if (slot->IsPlugin() && InsertNeedsReload(owner, slotId)) {
        items.push_back({"Reload", "R", [this, owner, slotId] { ReloadInsert(owner, slotId); }});
    }
    // Automation: one of its parameters onto a new Playlist track.
    if (slot->IsPlugin()) {
        items.push_back({"Automate a parameter...", "or move a knob in its window, then Ctrl+K \"last tweaked\"",
                         [this, slotId] { PluginParamMenu(InsertKey(slotId)); }});
    } else if (auto fx = EffectFor(slotId)) {
        items.push_back({"Automate a parameter...", "or right-click one of its knobs", [this, slotId] {
                             auto effect = EffectFor(slotId);
                             if (!effect) return;
                             std::vector<PickerItem> params;
                             for (const dsp::ParamInfo& info : effect->Params()) {
                                 const model::Automation a{model::AutomationTarget::EffectParam, slotId, info.id, {}};
                                 params.push_back({info.name, "now " + AutomationValueText(a, ControlPosition(a)),
                                                   [this, a] { CreateAutomationClip(a); }});
                             }
                             picker_.Open("Automate " + std::string(effect->Name()), std::move(params));
                             SDL_StartTextInput(window_);
                             DamageAll();
                         }});
    }
    items.push_back({"Remove " + label, "Shift+P", [this, owner, slotId, label] {
                         if (effectEditor_.open && !effectEditor_.sampler && effectEditor_.slotId == slotId) CloseEffectEditor();
                         undo_.Do(model::MakeRemoveInsert(undo_.Document(), owner, slotId, label));
                     }});
    picker_.Open(label + " on " + doc.OwnerName(owner), std::move(items));
    pickerRefresh_ = nullptr;
    SDL_StartTextInput(window_);
    DamageAll();
}

// --- The effect editor -----------------------------------------------------------

void DawApp::DrawParamKnob(ui::Painter& p, const dsp::ParamInfo& info, ui::WidgetId wid, ui::Point c, float r, ui::Color color,
                           const char* name, const ParamGetter& get, const ParamSetter& set) {
    const float s = scale_;
    const std::string paramId = info.id;
    float v = get(paramId, info.def);
    // An automated effect knob follows its clip while the song plays.
    if (!effectEditor_.sampler) {
        if (auto pos = AutomatedPosition(model::AutomationTarget::EffectParam, effectEditor_.slotId, paramId)) v = FromNorm(info, *pos);
    }
    const std::string label = name != nullptr ? std::string(name) : std::string(info.name);
    // Toggles and two-way choices are a button that steps through; longer
    // choices (the delay's 13 divisions) are a stepped knob.
    const bool button = info.unit == dsp::ParamUnit::Toggle || (info.unit == dsp::ParamUnit::Choice && info.max - info.min < 2.5f);
    if (button) {
        const ui::Rect btn{c.x - r * 1.9f, c.y - std::round(11 * s), r * 3.8f, std::round(22 * s)};
        Interact(wid, btn, [paramId, v, info, set](const ui::PointerEvent& e) {
            if (e.kind == ui::PointerEventKind::Click || e.kind == ui::PointerEventKind::DoubleClick) {
                set(paramId, v + 1.0f > info.max ? info.min : v + 1.0f, false);
            }
        });
        const ui::ControlState cs = pointer_.StateOf(wid);
        const bool on = info.unit == dsp::ParamUnit::Toggle && v >= 0.5f;
        ui::Color bg = cs == ui::ControlState::Hover ? theme::Sk().faceHover : theme::Sk().face;
        if (on) bg = cs == ui::ControlState::Hover ? Brighten(Darken(color, 0.35f), 0.1f) : Darken(color, 0.35f);
        p.FillRound(btn, 5 * s, bg);
        const std::string t = ParamText(info, v);
        smallBold_->Draw(list_, {std::round(btn.x + (btn.w - smallBold_->Measure(t)) * 0.5f), CentredY(btn, *smallBold_)}, t, theme::Sk().text);
        const float nw = small_->Measure(label);
        small_->Draw(list_, {std::round(c.x - nw * 0.5f), btn.y - small_->LineHeight() - std::round(2 * s)}, label, theme::Sk().textDim);
        return;
    }
    const bool bipolar = info.min < 0.0f && info.max > 0.0f && (info.unit == dsp::ParamUnit::Db || info.unit == dsp::ParamUnit::Semitones);
    const std::string tip = label + "  " + ParamText(info, v) + "  -  drag (Shift: fine), double-click: default";
    DrawLabelledKnob(p, wid, c, r, ToNorm(info, v), bipolar, color, tip, [this, paramId, info, get, set](const ui::PointerEvent& e) {
        if (e.kind == ui::PointerEventKind::RightClick && !effectEditor_.sampler) {
            AutomationMenu(model::AutomationTarget::EffectParam, effectEditor_.slotId, paramId);
            return;
        }
        switch (e.kind) {
        case ui::PointerEventKind::DragStart:
            undo_.BreakMerge();
            effectEditor_.dragParam = paramId;
            effectEditor_.dragFrom = ToNorm(info, get(paramId, info.def));
            break;
        case ui::PointerEventKind::Drag: {
            const float n = ui::KnobDragValue(effectEditor_.dragFrom, e.dy, std::round(180 * scale_), (e.mods & model::kModShift) != 0);
            set(paramId, SnapParam(info, FromNorm(info, n)), true);
            break;
        }
        case ui::PointerEventKind::DragEnd: effectEditor_.dragParam.clear(); break;
        case ui::PointerEventKind::DoubleClick: set(paramId, info.def, false); break;
        case ui::PointerEventKind::Wheel: {
            effectEditor_.dragParam = paramId;
            // Stepped values (notes, choices) move one step a notch.
            const float cur = get(paramId, info.def);
            const bool stepped = info.unit == dsp::ParamUnit::Note || info.unit == dsp::ParamUnit::Choice;
            const float next = stepped ? cur + (e.wheel > 0 ? 1.0f : -1.0f) : FromNorm(info, ToNorm(info, cur) + (e.wheel > 0 ? 0.02f : -0.02f));
            set(paramId, SnapParam(info, next), true);
            break;
        }
        default: break;
        }
    });
    const float nw = small_->Measure(label);
    small_->Draw(list_, {std::round(c.x - nw * 0.5f), c.y - r - small_->LineHeight() - std::round(3 * s)}, label, theme::Sk().textDim);
    const std::string vt = ParamText(info, v);
    const float vw = small_->Measure(vt);
    small_->Draw(list_, {std::round(c.x - vw * 0.5f), c.y + r + std::round(4 * s)}, vt, theme::Sk().text);
}


void DawApp::DrawEffectEditor(ui::Painter& p) {
    EffectEditorState& ed = effectEditor_;
    if (ed.sampler) {
        DrawSamplerEditor(p);
        return;
    }
    const model::Project& doc = undo_.Document();
    const model::InsertSlot* slot = FindSlot(doc, ed.owner, ed.slotId);
    std::shared_ptr<dsp::Effect> fx = EffectFor(ed.slotId);
    if (slot == nullptr || !fx) {
        CloseEffectEditor(); // its slot was removed (or undone away)
        return;
    }
    const float s = scale_;
    const float W = static_cast<float>(pixelWidth_), H = static_cast<float>(pixelHeight_);
    const float line = std::max(1.0f, std::round(s));
    const bool isEq = slot->effect == "eq";
    const bool isComp = slot->effect == "compressor";
    const float bw = std::min(W - 16 * s, std::round((isEq ? 780.0f : 600.0f) * s));
    const float bh = std::min(H - 16 * s, std::round((isEq ? 500.0f : 330.0f) * s));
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

    // Title: drag to move; owner and effect; bypass; close.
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
    tx += bold_->Draw(list_, {tx, CentredY(title, *bold_)}, InsertLabel(*slot), theme::Sk().text) + std::round(10 * s);
    small_->Draw(list_, {tx, CentredY(title, *small_)}, doc.OwnerName(ed.owner), theme::Sk().textDim);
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
        const ui::Rect byp{closeR.x - std::round(88 * s), title.y + std::round((titleH - 24 * s) * 0.5f), std::round(80 * s), std::round(24 * s)};
        const ui::WidgetId bid = ui::MakeWidgetId(kWFxButton, 2);
        const model::InsertOwner owner = ed.owner;
        const std::uint32_t slotId = ed.slotId;
        Interact(bid, byp, [this, owner, slotId](const ui::PointerEvent& e) {
            if (e.kind != ui::PointerEventKind::Click) return;
            if (const model::InsertSlot* sl = FindSlot(undo_.Document(), owner, slotId)) {
                undo_.Do(model::MakeSetInsertBypass(undo_.Document(), owner, slotId, !sl->bypass, InsertLabel(*sl)));
            }
        });
        const ui::ControlState bcs = pointer_.StateOf(bid);
        const ui::Color on = slot->bypass ? theme::Sk().warning : theme::Sk().face;
        p.FillRound(byp, 5 * s, bcs == ui::ControlState::Hover ? Brighten(on, 0.08f) : on);
        const char* bt = slot->bypass ? "Bypassed" : "Bypass";
        smallBold_->Draw(list_, {std::round(byp.x + (byp.w - smallBold_->Measure(bt)) * 0.5f), CentredY(byp, *smallBold_)}, bt,
                         slot->bypass ? theme::Sk().textOnColor : theme::Sk().textDim);
    }
    p.Fill({box.x, title.Bottom(), box.w, line}, theme::Sk().borderSoft);

    const auto params = fx->Params();
    auto value = [&](std::size_t idx) { return slot->Param(params[idx].id, params[idx].def); };

    // A knob for any of the effect's parameters.
    const model::InsertOwner editOwner = ed.owner;
    const std::uint32_t editSlot = ed.slotId;
    const ParamGetter get = [this, editOwner, editSlot](const std::string& id, float fallback) {
        const model::InsertSlot* sl = FindSlot(undo_.Document(), editOwner, editSlot);
        return sl != nullptr ? sl->Param(id, fallback) : fallback;
    };
    const ParamSetter set = [this](const std::string& id, float v, bool merge) { SetEffectParam(id, v, merge); };
    auto knob = [&](std::size_t idx, ui::Point c, float r, ui::Color color, const char* name) {
        DrawParamKnob(p, params[idx], ui::MakeWidgetId(kWFxKnob, ed.slotId, static_cast<std::uint32_t>(idx)), c, r, color, name, get, set);
    };

    const float pad = std::round(14 * s);
    const ui::Rect body{box.x + pad, title.Bottom() + pad, box.w - 2 * pad, box.h - titleH - 2 * pad};

    if (isEq) {
        auto* eq = dynamic_cast<dsp::Eq*>(fx.get());
        const ui::Rect graph{body.x, body.y, body.w, std::round(body.h * 0.46f)};
        p.FillRound(graph, 6 * s, Darken(theme::Sk().well, 0.10f));
        // Grid: decades and 0 / +-6 / +-12 dB.
        for (float hz : {50.0f, 100.0f, 200.0f, 500.0f, 1000.0f, 2000.0f, 5000.0f, 10000.0f}) {
            const float gx = std::round(EqX(graph, hz));
            p.Fill({gx, graph.y, line, graph.h}, theme::Sk().borderSoft);
            const std::string t = hz >= 1000.0f ? std::to_string(static_cast<int>(hz / 1000.0f)) + "k" : std::to_string(static_cast<int>(hz));
            small_->Draw(list_, {gx + std::round(3 * s), graph.Bottom() - small_->LineHeight() - std::round(2 * s)}, t, theme::Sk().textFaint);
        }
        for (float db : {-12.0f, -6.0f, 0.0f, 6.0f, 12.0f}) {
            const float gy = std::round(EqY(graph, db));
            p.Fill({graph.x, gy, graph.w, line}, db == 0.0f ? theme::Sk().border : theme::Sk().borderSoft);
            if (db != 0.0f) {
                const std::string t = (db > 0 ? "+" : "") + std::to_string(static_cast<int>(db));
                small_->Draw(list_, {graph.x + std::round(4 * s), gy - small_->LineHeight() - std::round(1 * s)}, t, theme::Sk().textFaint);
            }
        }
        // The analyser behind the curves: what comes out of the EQ, -84..0 dBFS
        // over the graph's height, as thin columns.
        {
            const ui::Color fill = theme::WithAlpha(theme::Sk().accent, 70);
            const ui::Color fade = theme::WithAlpha(theme::Sk().accent, 8);
            const ui::Color top = theme::WithAlpha(theme::Sk().accent, 150);
            const float colW = std::max(1.0f, std::round(2 * s));
            for (float gx = graph.x; gx < graph.Right(); gx += colW) {
                const float db = ed.spectrum.LevelDb(static_cast<double>(EqHz(graph, gx + colW * 0.5f)));
                if (db <= -84.0f) continue;
                const float frac = std::clamp((db + 84.0f) / 84.0f, 0.0f, 1.0f);
                const float h = std::round(graph.h * frac);
                p.FillGradientV({gx, graph.Bottom() - h, colW, h}, fill, fade);
                p.Fill({gx, graph.Bottom() - h, colW, std::max(1.0f, std::round(s))}, top);
            }
        }
        // The active band's own shape, faint; then the whole curve.
        int focusBand = ed.dragBand;
        for (int b = 0; b < dsp::Eq::kBands && focusBand < 0; ++b) {
            if (pointer_.StateOf(ui::MakeWidgetId(kWFxHandle, ed.slotId, static_cast<std::uint32_t>(b))) != ui::ControlState::Normal) focusBand = b;
        }
        const double fs = effectsRate_;
        const int steps = static_cast<int>(graph.w / std::max(1.0f, 2 * s));
        auto curve = [&](auto dbAt, ui::Color c, float width) {
            ui::Point prev{};
            for (int i = 0; i <= steps; ++i) {
                const float gx = graph.x + graph.w * static_cast<float>(i) / static_cast<float>(steps);
                const float gy = std::clamp(EqY(graph, static_cast<float>(dbAt(static_cast<double>(EqHz(graph, gx))))), graph.y, graph.Bottom());
                const ui::Point pt{gx, gy};
                if (i > 0) p.Line(prev, pt, width, c);
                prev = pt;
            }
        };
        if (focusBand >= 0 && value(dsp::Eq::On(focusBand)) >= 0.5f) {
            const int b = focusBand;
            const dsp::BiquadCoefs bc = dsp::DesignBiquad(dsp::Eq::TypeOf(b), fs, static_cast<double>(value(dsp::Eq::Freq(b))), static_cast<double>(value(dsp::Eq::Gain(b))), static_cast<double>(value(dsp::Eq::Q(b))));
            const int stages = (b == dsp::Eq::LowCut && value(dsp::Eq::kLowCutSlope) >= 0.5f) || (b == dsp::Eq::HighCut && value(dsp::Eq::kHighCutSlope) >= 0.5f) ? 2 : 1;
            ui::Color bc2 = theme::PaletteColor(static_cast<std::uint8_t>(b));
            bc2 = theme::WithAlpha(bc2, 140);
            curve([&](double hz) { return stages * dsp::MagnitudeDb(bc, fs, hz); }, bc2, std::max(1.0f, 1.4f * s));
        }
        if (eq != nullptr) curve([&](double hz) { return eq->ResponseDb(hz); }, slot->bypass ? theme::Sk().textFaint : theme::Sk().accent, std::max(1.5f, 2.2f * s));

        // Band handles: drag to move (cut bands: frequency only), wheel for Q,
        // double-click to turn the band on or off, right-click to reset it.
        for (int b = 0; b < dsp::Eq::kBands; ++b) {
            const bool on = value(dsp::Eq::On(b)) >= 0.5f;
            const float hz = value(dsp::Eq::Freq(b));
            const float db = BandIsCut(b) ? 0.0f : value(dsp::Eq::Gain(b));
            const ui::Point c{std::round(EqX(graph, hz)), std::round(EqY(graph, db))};
            const float hr = std::round(7 * s);
            const ui::WidgetId hid = ui::MakeWidgetId(kWFxHandle, ed.slotId, static_cast<std::uint32_t>(b));
            const ui::Rect hit{c.x - hr - 3 * s, c.y - hr - 3 * s, 2 * hr + 6 * s, 2 * hr + 6 * s};
            Interact(hid, hit, [this, b, graph, params](const ui::PointerEvent& e) {
                const model::InsertSlot* sl = FindSlot(undo_.Document(), effectEditor_.owner, effectEditor_.slotId);
                if (sl == nullptr) return;
                auto cur = [&](std::size_t i) { return sl->Param(params[i].id, params[i].def); };
                switch (e.kind) {
                case ui::PointerEventKind::DragStart:
                    undo_.BreakMerge();
                    effectEditor_.dragBand = b;
                    effectEditor_.dragParam = "band" + std::to_string(b);
                    effectEditor_.dragFreq = cur(dsp::Eq::Freq(b));
                    effectEditor_.dragGain = cur(dsp::Eq::Gain(b));
                    if (cur(dsp::Eq::On(b)) < 0.5f) SetEffectParam(params[dsp::Eq::On(b)].id, 1.0f, true); // dragging turns it on
                    break;
                case ui::PointerEventKind::Drag: {
                    const float fine = (e.mods & model::kModShift) ? 0.2f : 1.0f;
                    const float x0 = EqX(graph, effectEditor_.dragFreq), y0 = EqY(graph, effectEditor_.dragGain);
                    const dsp::ParamInfo& fi = params[dsp::Eq::Freq(b)];
                    SetEffectParam(fi.id, SnapParam(fi, std::clamp(EqHz(graph, x0 + e.dx * fine), fi.min, fi.max)), true);
                    if (!BandIsCut(b)) {
                        const dsp::ParamInfo& gi = params[dsp::Eq::Gain(b)];
                        float g = EqDb(graph, y0 + e.dy * fine);
                        if (std::fabs(g) < 0.3f) g = 0.0f; // a little catch at 0 dB
                        SetEffectParam(gi.id, SnapParam(gi, std::clamp(g, gi.min, gi.max)), true);
                    }
                    break;
                }
                case ui::PointerEventKind::DragEnd:
                    effectEditor_.dragBand = -1;
                    effectEditor_.dragParam.clear();
                    DamageAll();
                    break;
                case ui::PointerEventKind::Wheel: {
                    const dsp::ParamInfo& qi = params[dsp::Eq::Q(b)];
                    effectEditor_.dragParam = "q" + std::to_string(b);
                    SetEffectParam(qi.id, SnapParam(qi, std::clamp(cur(dsp::Eq::Q(b)) * (e.wheel > 0 ? 1.12f : 1.0f / 1.12f), qi.min, qi.max)), true);
                    break;
                }
                case ui::PointerEventKind::DoubleClick:
                    SetEffectParam(params[dsp::Eq::On(b)].id, cur(dsp::Eq::On(b)) >= 0.5f ? 0.0f : 1.0f, false);
                    break;
                case ui::PointerEventKind::RightClick:
                    undo_.BreakMerge();
                    effectEditor_.dragParam = "reset" + std::to_string(b);
                    for (std::size_t i : {dsp::Eq::Freq(b), dsp::Eq::Gain(b), dsp::Eq::Q(b)}) SetEffectParam(params[i].id, params[i].def, true);
                    break;
                default: break;
                }
            });
            const ui::ControlState hcs = pointer_.StateOf(hid);
            const ui::Color col = theme::PaletteColor(static_cast<std::uint8_t>(b));
            const bool focus = hcs != ui::ControlState::Normal || ed.dragBand == b;
            if (on) {
                p.Circle(c, hr + (focus ? 2 * s : 0.0f), col);
                p.Circle(c, hr - 2 * s, Darken(col, 0.35f));
            } else {
                p.Circle(c, hr, Darken(theme::Sk().textFaint, 0.2f));
                p.Circle(c, hr - 1.5f * s, Darken(theme::Sk().well, 0.10f));
            }
            const std::string n = std::to_string(b + 1);
            small_->Draw(list_, {std::round(c.x - small_->Measure(n) * 0.5f), std::round(c.y - small_->LineHeight() * 0.5f)}, n,
                         on ? theme::Sk().textOnColor : theme::Sk().textFaint);
            if (focus) {
                std::string tip = std::string(kBandNames[b]) + "  " + HzText(hz);
                if (!BandIsCut(b)) tip += "  " + ParamText(params[dsp::Eq::Gain(b)], value(dsp::Eq::Gain(b)));
                char q[24];
                std::snprintf(q, sizeof q, "  Q %.2f", static_cast<double>(value(dsp::Eq::Q(b))));
                tip += q;
                if (!on) tip += "  (off - drag or double-click to turn on)";
                else tip += "  -  wheel: Q, double-click: off, right-click: reset";
                DrawTooltip(p, hit, tip);
            }
        }

        // Knobs: one column per band (on/off, frequency, gain or slope, Q),
        // then the output.
        const float knobsTop = graph.Bottom() + std::round(10 * s);
        const float outW = std::round(84 * s);
        const float colW = (body.w - outW) / static_cast<float>(dsp::Eq::kBands);
        // Three rows of knobs fill what's left under the band headers.
        const float hdrH = std::round(22 * s);
        const float rowH = std::floor((body.Bottom() - knobsTop - hdrH) / 3.0f);
        const float r = std::round(std::clamp(std::min(15.0f * s, colW * 0.2f), 6.0f * s, (rowH - small_->LineHeight() * 2 - 9 * s) * 0.5f));
        for (int b = 0; b < dsp::Eq::kBands; ++b) {
            const float cx = std::round(body.x + colW * (static_cast<float>(b) + 0.5f));
            const ui::Color col = theme::PaletteColor(static_cast<std::uint8_t>(b));
            const bool on = value(dsp::Eq::On(b)) >= 0.5f;
            // Band header: colour, name, on/off.
            const ui::Rect hdr{std::round(cx - colW * 0.5f + 3 * s), knobsTop, std::round(colW - 6 * s), hdrH};
            const ui::WidgetId oid = ui::MakeWidgetId(kWFxKnob, ed.slotId, 1000u + static_cast<std::uint32_t>(b));
            const std::string onId = params[dsp::Eq::On(b)].id;
            Interact(oid, hdr, [this, onId, on](const ui::PointerEvent& e) {
                if (e.kind == ui::PointerEventKind::Click || e.kind == ui::PointerEventKind::DoubleClick) SetEffectParam(onId, on ? 0.0f : 1.0f, false);
            });
            const ui::ControlState ocs = pointer_.StateOf(oid);
            p.FillRound(hdr, 5 * s, on ? Darken(col, ocs == ui::ControlState::Hover ? 0.25f : 0.4f) : (ocs == ui::ControlState::Hover ? theme::Sk().wellHover : theme::Sk().well));
            p.Circle({hdr.x + std::round(9 * s), hdr.y + hdr.h * 0.5f}, std::round(3.5f * s), on ? col : theme::Sk().textFaint);
            small_->Draw(list_, {hdr.x + std::round(17 * s), CentredY(hdr, *small_)}, FitText(*small_, kBandNames[b], hdr.w - 20 * s),
                         on ? theme::Sk().text : theme::Sk().textFaint);
            if (ocs == ui::ControlState::Hover) DrawTooltip(p, hdr, on ? "Click to turn the band off" : "Click to turn the band on");
            const ui::Color kc = on ? col : theme::Sk().textFaint;
            float ky = hdr.Bottom() + small_->LineHeight() + std::round(5 * s) + r;
            knob(dsp::Eq::Freq(b), {cx, ky}, r, kc, "Freq");
            ky += rowH;
            if (BandIsCut(b)) knob(b == dsp::Eq::LowCut ? dsp::Eq::kLowCutSlope : dsp::Eq::kHighCutSlope, {cx, ky}, r, kc, "Slope");
            else knob(dsp::Eq::Gain(b), {cx, ky}, r, kc, "Gain");
            ky += rowH;
            knob(dsp::Eq::Q(b), {cx, ky}, r, kc, BandIsCut(b) ? "Res" : "Q");
        }
        const float ox = std::round(body.Right() - outW * 0.5f);
        p.Fill({std::round(body.Right() - outW), knobsTop, line, body.Bottom() - knobsTop}, theme::Sk().borderSoft);
        knob(dsp::Eq::kOutput, {ox, knobsTop + hdrH + small_->LineHeight() + std::round(5 * s) + r + rowH}, r, theme::Sk().text, "Output");
    } else if (isComp) {
        using C = dsp::Compressor;
        // Left: the transfer curve (input -> output, -60..0 dB) with the live level.
        const float gsz = std::min(body.h, std::round(body.w * 0.42f));
        const ui::Rect graph{body.x, body.y, gsz, gsz};
        p.FillRound(graph, 6 * s, Darken(theme::Sk().well, 0.10f));
        constexpr float lo = -60.0f;
        auto gx = [&](float db) { return graph.x + graph.w * (db - lo) / -lo; };
        auto gy = [&](float db) { return graph.Bottom() - graph.h * (db - lo) / -lo; };
        for (float db : {-48.0f, -36.0f, -24.0f, -12.0f}) {
            p.Fill({std::round(gx(db)), graph.y, line, graph.h}, theme::Sk().borderSoft);
            p.Fill({graph.x, std::round(gy(db)), graph.w, line}, theme::Sk().borderSoft);
        }
        p.Line({graph.x, graph.Bottom()}, {graph.Right(), graph.y}, line, theme::Sk().border); // 1:1
        const float th = value(C::kThreshold), ratio = value(C::kRatio), knee = value(C::kKnee);
        const float makeup = value(C::kMakeup);
        ui::Point prev{};
        const int steps = static_cast<int>(graph.w / std::max(1.0f, 2 * s));
        for (int i = 0; i <= steps; ++i) {
            const float in = lo + -lo * static_cast<float>(i) / static_cast<float>(steps);
            const float out = C::CurveDb(in, th, ratio, knee) + makeup;
            const ui::Point pt{gx(in), std::clamp(gy(out), graph.y, graph.Bottom())};
            if (i > 0) p.Line(prev, pt, std::max(1.5f, 2.2f * s), slot->bypass ? theme::Sk().textFaint : theme::Sk().accent);
            prev = pt;
        }
        // Threshold marker and the input level right now.
        p.Fill({std::round(gx(th)), graph.y, line, graph.h}, Darken(theme::Sk().warning, 0.2f));
        const float inDb = ed.meter1;
        if (inDb > lo) {
            const float shown = std::min(inDb, 0.0f);
            p.Circle({gx(shown), std::clamp(gy(C::CurveDb(shown, th, ratio, knee) + makeup), graph.y, graph.Bottom())}, std::round(5 * s), theme::Sk().text);
        }
        small_->Draw(list_, {graph.x + std::round(6 * s), graph.y + std::round(4 * s)}, "out", theme::Sk().textFaint);
        small_->Draw(list_, {graph.Right() - small_->Measure("in") - std::round(6 * s), graph.Bottom() - small_->LineHeight() - std::round(3 * s)}, "in",
                     theme::Sk().textFaint);

        // Gain reduction meter: grows down from the top, 0..-24 dB.
        const ui::Rect grm{graph.Right() + std::round(12 * s), graph.y + small_->LineHeight() + std::round(4 * s), std::round(14 * s),
                           graph.h - small_->LineHeight() - std::round(4 * s)};
        p.FillRound(grm, 3 * s, Darken(theme::Sk().well, 0.10f));
        const float gr = std::clamp(-ed.meter0, 0.0f, 24.0f);
        if (gr > 0.05f) p.FillRound({grm.x, grm.y, grm.w, grm.h * gr / 24.0f}, 3 * s, theme::Sk().warning);
        for (float db : {6.0f, 12.0f, 18.0f}) p.Fill({grm.x, std::round(grm.y + grm.h * db / 24.0f), grm.w, line}, theme::Sk().borderSoft);
        small_->Draw(list_, {std::round(grm.x + (grm.w - small_->Measure("GR")) * 0.5f), graph.y}, "GR", theme::Sk().textDim);
        char grText[16];
        std::snprintf(grText, sizeof grText, "%.1f", gr < 0.05f ? 0.0 : static_cast<double>(-gr));
        small_->Draw(list_, {std::round(grm.x + (grm.w - small_->Measure(grText)) * 0.5f), grm.Bottom() + std::round(3 * s)}, grText, theme::Sk().text);

        // Right: two rows of knobs.
        const ui::Rect knobs{grm.Right() + std::round(20 * s), body.y, body.Right() - grm.Right() - std::round(20 * s), body.h};
        const float colW = knobs.w / 4.0f;
        const float r = std::round(std::min(19.0f * s, colW * 0.24f));
        const float row1 = knobs.y + small_->LineHeight() + std::round(8 * s) + r;
        const float row2 = row1 + 2 * r + small_->LineHeight() * 2 + std::round(30 * s);
        const ui::Color kc = theme::Sk().accent;
        const std::size_t top[] = {C::kThreshold, C::kRatio, C::kKnee, C::kDetector};
        const std::size_t bottom[] = {C::kAttack, C::kRelease, C::kMakeup, C::kMix};
        for (int i = 0; i < 4; ++i) {
            const float cx = std::round(knobs.x + colW * (static_cast<float>(i) + 0.5f));
            knob(top[i], {cx, row1}, r, kc, nullptr);
            knob(bottom[i], {cx, row2}, r, kc, nullptr);
        }
    } else {
        // Delay, reverb, gate, limiter (and any other): a picture or meters
        // on the left, rows of knobs on the right.
        const ui::Rect pic{body.x, body.y, std::round(body.w * 0.40f), body.h};
        const ui::Rect knobs{pic.Right() + std::round(22 * s), body.y, body.Right() - pic.Right() - std::round(22 * s), body.h};
        std::vector<std::vector<std::size_t>> rows;
        auto idx = [&](const char* id) { return static_cast<std::size_t>(std::max(0, fx->FindParam(id))); };
        const std::string& type = slot->effect;
        if (type == "delay") {
            const bool sync = value(idx("sync")) >= 0.5f;
            rows = {{idx("sync"), sync ? idx("division") : idx("time"), idx("feedback"), idx("pingpong")}, {idx("lowcut"), idx("highcut"), idx("mix")}};
        } else if (type == "reverb") {
            rows = {{idx("predelay"), idx("decay"), idx("damping"), idx("diffusion")}, {idx("lowcut"), idx("width"), idx("mix")}};
        } else if (type == "gate") {
            rows = {{idx("threshold"), idx("range")}, {idx("attack"), idx("hold"), idx("release")}};
        } else if (type == "limiter") {
            rows = {{idx("input"), idx("ceiling")}, {idx("release")}};
        } else {
            std::vector<std::size_t> row;
            for (std::size_t i = 0; i < params.size(); ++i) {
                row.push_back(i);
                if (row.size() == 4) rows.push_back(std::exchange(row, {}));
            }
            if (!row.empty()) rows.push_back(row);
        }
        const float colW = knobs.w / 4.0f;
        const float r = std::round(std::min(19.0f * s, colW * 0.24f));
        const float rowStep = 2 * r + small_->LineHeight() * 2 + std::round(30 * s);
        for (std::size_t ri = 0; ri < rows.size(); ++ri) {
            const float cy = knobs.y + small_->LineHeight() + std::round(8 * s) + r + static_cast<float>(ri) * rowStep;
            for (std::size_t ci = 0; ci < rows[ri].size(); ++ci) {
                knob(rows[ri][ci], {std::round(knobs.x + colW * (static_cast<float>(ci) + 0.5f)), cy}, r, theme::Sk().accent, nullptr);
            }
        }

        p.FillRound(pic, 6 * s, Darken(theme::Sk().well, 0.10f));
        const ui::Color curveC = slot->bypass ? theme::Sk().textFaint : theme::Sk().accent;
        auto label = [&](const std::string& t, float lx, float ly, ui::Color c) { small_->Draw(list_, {std::round(lx), std::round(ly)}, t, c); };
        if (type == "delay") {
            // The echoes over the next two seconds (or eight repeats): one bar
            // each, its height the level; ping-pong alternates up (L) and down (R).
            auto* delay = dynamic_cast<dsp::Delay*>(fx.get());
            const double sec = delay != nullptr ? delay->DelaySeconds() : 0.375;
            const double fb = static_cast<double>(value(idx("feedback"))) / 100.0;
            const bool pingPong = value(idx("pingpong")) >= 0.5f;
            const double span = std::max(sec * 8.5, 0.5);
            const float midY = pingPong ? pic.y + pic.h * 0.5f : pic.Bottom() - std::round(18 * s);
            const float full = pingPong ? pic.h * 0.5f - std::round(14 * s) : pic.h - std::round(34 * s);
            p.Fill({pic.x + 6 * s, std::round(midY), pic.w - 12 * s, line}, theme::Sk().borderSoft);
            const float barW = std::max(2.0f * s, std::round(4 * s));
            double level = 1.0;
            // The dry hit at 0, then each echo.
            p.FillRound({pic.x + 8 * s, std::round(midY - full), barW, full}, s, theme::Sk().textDim);
            for (int k = 1; k <= 16 && level > 0.001; ++k) {
                const float tapX = pic.x + 8 * s + static_cast<float>(static_cast<double>(k) * sec / span) * (pic.w - 16 * s);
                if (tapX > pic.Right() - 8 * s) break;
                const float h = std::max(line, static_cast<float>(level) * full);
                const bool down = pingPong && (k % 2 == 0);
                p.FillRound({std::round(tapX), std::round(down ? midY : midY - h), barW, std::round(h)}, s, curveC);
                level *= fb;
                if (fb <= 0.0) break;
            }
            char t[48];
            std::snprintf(t, sizeof t, "%.0f ms", sec * 1000.0);
            label(t, pic.Right() - small_->Measure(t) - (pingPong ? 26 : 8) * s, pic.y + 6 * s, theme::Sk().textDim);
            if (pingPong) {
                label("L", pic.Right() - 16 * s, pic.y + 6 * s, theme::Sk().textFaint);
                label("R", pic.Right() - 16 * s, pic.Bottom() - small_->LineHeight() - 6 * s, theme::Sk().textFaint);
            }
        } else if (type == "reverb") {
            // The tail's level over time in dB: silent through the pre-delay,
            // then falling 60 dB over the decay time.
            const double pre = static_cast<double>(value(idx("predelay"))) / 1000.0;
            const double decay = static_cast<double>(value(idx("decay"))) / 1000.0;
            const double span = std::max(1.0, (pre + decay) * 1.15);
            const ui::Rect g = pic.Inset(std::round(10 * s));
            auto gxAt = [&](double t) { return g.x + static_cast<float>(t / span) * g.w; };
            auto gyAt = [&](double db) { return g.y + static_cast<float>(-db / 66.0) * g.h; };
            for (double db : {-20.0, -40.0, -60.0}) p.Fill({g.x, std::round(gyAt(db)), g.w, line}, theme::Sk().borderSoft);
            const float preX = gxAt(pre);
            p.Line({g.x, g.Bottom()}, {preX, g.Bottom()}, std::max(1.5f, 2.0f * s), curveC);
            p.Line({preX, g.Bottom()}, {preX, gyAt(0.0)}, std::max(1.5f, 2.0f * s), curveC);
            p.Line({preX, gyAt(0.0)}, {gxAt(pre + decay), gyAt(-60.0)}, std::max(1.5f, 2.0f * s), curveC);
            char t[48];
            std::snprintf(t, sizeof t, decay >= 1.0 ? "%.1f s to -60 dB" : "%.0f ms to -60 dB", decay >= 1.0 ? decay : decay * 1000.0);
            label(t, g.Right() - small_->Measure(t), g.y, theme::Sk().textDim);
            label("-60 dB", g.Right() - small_->Measure("-60 dB"), gyAt(-60.0) - small_->LineHeight() - 2 * s, theme::Sk().textFaint);
        } else if (fx->HasMeters()) {
            // Gate: its gain and the input against the threshold (0..-48 dB).
            // Limiter: gain reduction (0..-24 dB). Bars grow down from 0 dB.
            const bool gate = type == "gate";
            const float scaleDb = gate ? 48.0f : 24.0f;
            const float barW = std::round(22 * s);
            const ui::Rect bars{pic.x + std::round(16 * s), pic.y + small_->LineHeight() + std::round(10 * s), pic.w - std::round(32 * s),
                                pic.h - small_->LineHeight() * 2 - std::round(22 * s)};
            auto bar = [&](float x, const char* name, float dbDown, ui::Color c, const std::string& text) {
                const ui::Rect b{std::round(x), bars.y, barW, bars.h};
                p.FillRound(b, 3 * s, Darken(theme::Sk().well, 0.18f));
                const float f = std::clamp(dbDown / scaleDb, 0.0f, 1.0f);
                if (f > 0.002f) p.FillRound({b.x, b.y, b.w, b.h * f}, 3 * s, c);
                label(name, b.x + (b.w - small_->Measure(name)) * 0.5f, pic.y + 6 * s, theme::Sk().textDim);
                label(text, b.x + (b.w - small_->Measure(text)) * 0.5f, b.Bottom() + 4 * s, theme::Sk().text);
            };
            for (float q : {0.25f, 0.5f, 0.75f}) {
                const float db = q * scaleDb;
                const float ly = std::round(bars.y + bars.h * q);
                p.Fill({bars.x, ly, bars.w, line}, theme::Sk().borderSoft);
                label("-" + std::to_string(static_cast<int>(db)), bars.Right() - small_->Measure("-36"), ly - small_->LineHeight() - s, theme::Sk().textFaint);
            }
            char t[24];
            std::snprintf(t, sizeof t, "%.1f", ed.meter0 > -0.05f ? 0.0 : static_cast<double>(ed.meter0));
            bar(bars.x, gate ? "Gain" : "GR", -ed.meter0, theme::Sk().warning, t);
            if (gate) {
                // Input level as a bar from the bottom of the scale up, with the threshold marked.
                const ui::Rect b{std::round(bars.x + barW + 18 * s), bars.y, barW, bars.h};
                p.FillRound(b, 3 * s, Darken(theme::Sk().well, 0.18f));
                const float in = std::clamp(ed.meter1, -48.0f, 0.0f);
                const float top = b.y + b.h * (-in / 48.0f);
                if (ed.meter1 > -48.0f) p.FillRound({b.x, top, b.w, b.Bottom() - top}, 3 * s, theme::Sk().good);
                const float th = std::clamp(value(idx("threshold")), -48.0f, 0.0f);
                p.Fill({b.x - 3 * s, std::round(b.y + b.h * (-th / 48.0f)), b.w + 6 * s, std::max(line, 2 * s)}, theme::Sk().text);
                label("In", b.x + (b.w - small_->Measure("In")) * 0.5f, pic.y + 6 * s, theme::Sk().textDim);
                char it[24];
                std::snprintf(it, sizeof it, "%.0f", static_cast<double>(std::max(ed.meter1, -99.0f)));
                label(ed.meter1 > -99.0f ? it : "-", b.x + (b.w - small_->Measure(it)) * 0.5f, b.Bottom() + 4 * s, theme::Sk().text);
            }
        }
    }
}

} // namespace rgsdaw::app
