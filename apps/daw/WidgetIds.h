#pragma once
// Widget kinds for ui::MakeWidgetId, and small value labels, shared by the
// app's panels.

#include "rgsdaw/model/Project.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>

namespace rgsdaw::app {

enum WidgetKind : std::uint32_t {
    kWPlay = 1, kWStop, kWRecord, kWClock, kWTempo, kWMode, kWPatternName, kWPatternPrev, kWPatternNext, kWPatternNew,
    kWPanelButton, kWMasterMeter, kWLoudness,
    kWBrowserSection, kWBrowserItem, kWBrowserBack, kWBrowserSplitter,
    kWPanelClose, kWPanelSplitter, kWPanelBody,
    kWRackRow, kWRackLed, kWRackPan, kWRackVolume, kWRackName, kWRackStep, kWRackAdd,
    kWPlaylistGrid, kWPlaylistClip, kWPlaylistClipEdge, kWPlaylistRuler, kWPlaylistLane,
    kWPianoGrid, kWPianoKeys, kWPianoKeyButton, kWPianoFold, kWPianoSnap, kWPianoFit,
    kWMixerStrip, kWMixerFader, kWMixerPan, kWMixerMute, kWMixerArm, kWMixerMonitor, kWMixerSlot, kWMixerBack,
    kWScroll, kWPickerRow, kWPickerBox, kWScrim, kWPalette,
    kWSkinWindow, kWSkinTitle, kWSkinButton, kWSkinListRow, kWSkinTab, kWSkinRow, kWSkinSV, kWSkinHue, kWSkinAlpha,
    kWSkinSlider, kWSkinScroll, kWSkinSwatch, kWPianoNote,
    kWPlaylistTool, kWPlaylistMarker, kWPlaylistSectionStrip, kWPlaylistSection, kWPlaylistSectionEdge, kWPlaylistLaneColor, kWPlaylistLaneMute, kWPlaylistLaneSolo, kWPlaylistLaneEdge,
    kWBrowserDrag,
    kWMixerRoute, kWMixerSend, kWMixerAddSend, kWMixerBusStrip, kWMixerBusFader, kWMixerBusPan, kWMixerBusMute, kWMixerBusName,
    kWMixerBusRoute, kWMixerAddBus,
    kWExportWindow, kWExportButton, kWInsertPanel, kWInsertRow, kWInsertBypass, kWFxWindow, kWFxTitle, kWFxButton, kWFxKnob, kWFxHandle,
    kWMetronome, kWPianoQuantize, kWRackSwing,
};

inline std::string PanText(float pan) {
    const int pct = static_cast<int>(std::lround(std::fabs(pan) * 100.0f));
    return pct == 0 ? std::string("C") : (pan < 0 ? "L" : "R") + std::to_string(pct);
}

inline std::string GainText(float db) {
    if (db <= model::kMinGainDb + 0.05f) return "-inf dB";
    char t[32];
    std::snprintf(t, sizeof(t), "%+.1f dB", static_cast<double>(db));
    return t;
}

} // namespace rgsdaw::app
