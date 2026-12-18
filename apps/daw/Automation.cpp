// Automation clips from the UI: right-click a fader, pan or effect knob and
// "Create automation clip" (FL Studio's way), what a clip is called, and
// where a control sits on the curve while the song plays.

#include "DawApp.h"
#include "ParamFormat.h"
#include "DrawUtil.h"
#include "Theme.h"
#include "WidgetIds.h"

#include "rgsdaw/model/Edits.h"
#include "rgsdaw/model/FaderLaw.h"
#include "rgsdaw/model/Timing.h"

#include <algorithm>
#include <cctype>

#include <SDL3/SDL.h>

namespace rgsdaw::app {

namespace {

const model::InsertSlot* SlotById(const model::Project& doc, std::uint32_t slotId) {
    for (const auto& [owner, chain] : doc.AllInsertChains()) {
        for (const model::InsertSlot& s : *chain) {
            if (s.id == slotId) return &s;
        }
    }
    return nullptr;
}

} // namespace

const dsp::ParamInfo* DawApp::AutomatedParamInfo(const model::Automation& a) const {
    if (a.target != model::AutomationTarget::EffectParam) return nullptr;
    auto fx = EffectFor(a.id);
    if (!fx) return nullptr;
    for (const dsp::ParamInfo& p : fx->Params()) {
        if (a.param == p.id) return &p;
    }
    return nullptr;
}

ui::Color DawApp::AutomationColor(const model::Automation& a) const {
    const model::Project& doc = undo_.Document();
    switch (a.target) {
    case model::AutomationTarget::ChannelVolume:
    case model::AutomationTarget::ChannelPan:
        if (const model::Track* t = doc.FindTrack(a.id)) return theme::PaletteColor(t->color);
        break;
    case model::AutomationTarget::BusVolume:
    case model::AutomationTarget::BusPan:
        if (const model::MixerBus* b = doc.FindBus(a.id)) return theme::PaletteColor(b->color);
        break;
    case model::AutomationTarget::MasterVolume: return theme::Sk().textDim;
    case model::AutomationTarget::EffectParam:
        // The colour of whose chain the effect is on.
        for (const auto& [owner, chain] : doc.AllInsertChains()) {
            for (const model::InsertSlot& s : *chain) {
                if (s.id != a.id) continue;
                if (owner.kind == model::InsertOwner::Kind::Track) {
                    if (const model::Track* t = doc.FindTrack(owner.id)) return theme::PaletteColor(t->color);
                } else if (owner.kind == model::InsertOwner::Kind::Bus) {
                    if (const model::MixerBus* b = doc.FindBus(owner.id)) return theme::PaletteColor(b->color);
                }
                return theme::Sk().textDim;
            }
        }
        break;
    }
    return theme::Sk().face;
}

std::string DawApp::AutomationValueText(const model::Automation& a, float position) const {
    switch (a.target) {
    case model::AutomationTarget::ChannelVolume:
    case model::AutomationTarget::BusVolume:
    case model::AutomationTarget::MasterVolume: return GainText(model::FaderPositionToDb(position));
    case model::AutomationTarget::ChannelPan:
    case model::AutomationTarget::BusPan: return PanText(model::PanPositionToPan(position));
    case model::AutomationTarget::EffectParam:
        if (const dsp::ParamInfo* info = AutomatedParamInfo(a)) return ParamText(*info, FromNorm(*info, position));
        break;
    }
    return std::to_string(static_cast<int>(std::lround(position * 100.0f))) + "%";
}

std::string DawApp::AutomationName(const model::Automation& a) const {
    const model::Project& doc = undo_.Document();
    switch (a.target) {
    case model::AutomationTarget::ChannelVolume:
    case model::AutomationTarget::ChannelPan: {
        const model::Track* t = doc.FindTrack(a.id);
        return (t ? t->name : std::string("Channel")) + (a.target == model::AutomationTarget::ChannelPan ? " pan" : " volume");
    }
    case model::AutomationTarget::BusVolume:
    case model::AutomationTarget::BusPan:
        return doc.BusName(a.id) + (a.target == model::AutomationTarget::BusPan ? " pan" : " volume");
    case model::AutomationTarget::MasterVolume: return "Master volume";
    case model::AutomationTarget::EffectParam: {
        const model::InsertSlot* slot = SlotById(doc, a.id);
        std::string param = a.param;
        if (const dsp::ParamInfo* info = AutomatedParamInfo(a)) param = info->name;
        return (slot ? InsertLabel(*slot) : std::string("Effect")) + " " + param;
    }
    }
    return "Automation";
}

float DawApp::ControlPosition(const model::Automation& a) const {
    const model::Project& doc = undo_.Document();
    switch (a.target) {
    case model::AutomationTarget::ChannelVolume:
        if (const model::Track* t = doc.FindTrack(a.id)) return model::DbToFaderPosition(t->gainDb);
        break;
    case model::AutomationTarget::ChannelPan:
        if (const model::Track* t = doc.FindTrack(a.id)) return model::PanToPanPosition(t->pan);
        break;
    case model::AutomationTarget::BusVolume:
        if (const model::MixerBus* b = doc.FindBus(a.id)) return model::DbToFaderPosition(b->gainDb);
        break;
    case model::AutomationTarget::BusPan:
        if (const model::MixerBus* b = doc.FindBus(a.id)) return model::PanToPanPosition(b->pan);
        break;
    case model::AutomationTarget::MasterVolume: return model::DbToFaderPosition(doc.masterGainDb);
    case model::AutomationTarget::EffectParam: {
        const model::InsertSlot* slot = SlotById(doc, a.id);
        const dsp::ParamInfo* info = AutomatedParamInfo(a);
        if (slot && info) return ToNorm(*info, slot->Param(a.param, info->def));
        break;
    }
    }
    return 0.5f;
}

std::optional<float> DawApp::AutomatedPosition(model::AutomationTarget target, std::uint32_t id, std::string_view param) const {
    // Song mode only, at the playhead: the clip covering it, else the last
    // one before it (its value holds), else none (the control's own value).
    if (!songMode_) return std::nullopt;
    const model::Project& doc = undo_.Document();
    const double beat = PlayheadBeats();
    const model::Clip* best = nullptr;
    double bestStart = -1.0;
    bool covering = false;
    for (const model::Clip& c : doc.clips) {
        if (c.kind != model::ClipKind::Automation || !c.automation || !doc.ClipAudible(c)) continue;
        const model::Automation& a = *c.automation;
        if (a.target != target || (target != model::AutomationTarget::MasterVolume && a.id != id) || a.param != param) continue;
        if (c.startBeat > beat) continue;
        const bool covers = beat < c.startBeat + c.lengthBeats;
        // A covering clip beats one that has ended; among equals, the later start.
        if ((covers && !covering) || (covers == covering && c.startBeat >= bestStart)) {
            best = &c;
            bestStart = c.startBeat;
            covering = covers;
        }
    }
    if (best == nullptr) return std::nullopt;
    const double into = std::min(beat - best->startBeat, best->lengthBeats) + best->offsetBeats;
    return model::AutomationValueAt(*best->automation, into);
}

float DawApp::ShownGainDb(model::AutomationTarget target, std::uint32_t id, float gainDb) const {
    const auto pos = AutomatedPosition(target, id);
    return pos ? model::FaderPositionToDb(*pos) : gainDb;
}

float DawApp::ShownPan(model::AutomationTarget target, std::uint32_t id, float pan) const {
    const auto pos = AutomatedPosition(target, id);
    return pos ? model::PanPositionToPan(*pos) : pan;
}

void DawApp::AutomationMenu(model::AutomationTarget target, std::uint32_t id, std::string param) {
    const model::Automation a{target, target == model::AutomationTarget::MasterVolume ? 0u : id, std::move(param), {}};
    const model::Project& doc = undo_.Document();
    const std::string name = AutomationName(a);
    std::vector<std::uint32_t> existing;
    for (const model::Clip& c : doc.clips) {
        if (c.kind == model::ClipKind::Automation && c.automation && c.automation->target == a.target && c.automation->id == a.id &&
            c.automation->param == a.param) {
            existing.push_back(c.id);
        }
    }
    const auto [start, length] = model::AutomationClipSpan(doc);
    const auto fromBar = model::ToBarsBeatsTicks(start, doc.timeSignature).bar;
    const auto toBar = model::ToBarsBeatsTicks(start + length, doc.timeSignature).bar;
    const std::string spanText = "bars " + std::to_string(fromBar) + " to " + std::to_string(toBar);
    std::vector<PickerItem> items;
    items.push_back({"Create automation clip", "on a new Playlist track, " + spanText, [this, a] { CreateAutomationClip(a); }});
    if (!existing.empty()) {
        items.push_back({"Select its automation clips", std::to_string(existing.size()) + (existing.size() == 1 ? " clip" : " clips"),
                         [this, existing] {
                             PlSelectOnly(existing.front());
                             for (std::size_t i = 1; i < existing.size(); ++i) PlToggleSelected(existing[i]);
                             layoutInput_.panels[static_cast<std::size_t>(PanelId::Playlist)] = true;
                             DamageAll();
                         }});
    }
    picker_.Open(name, std::move(items));
    SDL_StartTextInput(window_);
    DamageAll();
}

void DawApp::CreateAutomationClip(const model::Automation& a) {
    const model::Project& doc = undo_.Document();
    const auto [start, length] = model::AutomationClipSpan(doc);
    const std::uint32_t clipId = doc.nextClipId;
    auto edit = model::MakeAddAutomationClip(doc, a.target, a.id, a.param, ControlPosition(a), start, length);
    if (!edit) {
        pluginNote_ = "Can't automate that: the Playlist is full or it's gone";
        DamageAll();
        return;
    }
    undo_.Do(std::move(edit));
    SyncWithDocument();
    PlSelectOnly(clipId);
    layoutInput_.panels[static_cast<std::size_t>(PanelId::Playlist)] = true;
    if (const model::Clip* c = undo_.Document().FindClip(clipId)) {
        plRevealLane_ = c->lane;
        pluginNote_ = AutomationName(a) + " automation on track " + std::to_string(c->lane + 1) +
                      ": drag its points, double-click to add one, right-click one to delete it";
    }
    DamageAll();
}

} // namespace rgsdaw::app
