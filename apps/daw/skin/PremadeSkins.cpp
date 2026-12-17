// The skins that ship with RGS-DAW. Each one is designed to pass the
// contrast check (Skin::CheckContrast), not just recoloured.

#include "Skin.h"

#include <cstdlib>

namespace rgsdaw::app {

namespace {

ui::Color H(const char* hex) {
    const auto c = ParseHexColor(hex);
    if (!c) std::abort(); // a typo in a premade skin is a programming error
    return *c;
}

ui::Color A(ui::Color c, std::uint8_t alpha) { return {c.r, c.g, c.b, alpha}; }

void SetAccent(Skin& s, ui::Color accent) {
    s.accent = accent;
    s.accentSoft = A(accent, 46);
    s.selection = A(accent, 52);
}

Skin Midnight() {
    Skin s;
    s.name = "Midnight";
    s.gap = H("#040405");
    s.toolbar = H("#0B0C0E");
    s.browser = H("#08090B");
    s.panelHeader = H("#181A20");
    s.panelBody = H("#0C0D10");
    s.rowAlt = H("#16181F");
    s.rowHover = H("#191B22");
    s.rowSelected = H("#1F2331");
    s.cardHover = H("#191B22");
    s.well = H("#050506");
    s.wellHover = H("#11131A");
    s.wellPressed = H("#000000");
    s.face = H("#3A3F4C");
    s.faceHover = H("#4C5363");
    s.facePressed = H("#2E3340");
    s.tick = H("#FFFFFF");
    s.text = H("#FFFFFF");
    s.textDim = H("#D3D7DF");
    s.textFaint = H("#A5ACBA");
    s.textOffControl = H("#5B606C");
    SetAccent(s, H("#FF7A45"));
    s.playhead = H("#7CFFB0");
    s.gridBar = H("#626A80");
    s.gridBeat = H("#343947");
    s.gridStep = H("#1C1F26");
    s.barShade = H("#101116");
    s.ruler = H("#15171C");
    s.stepOff = H("#30353F");
    s.stepOffAlt = H("#372E2E");
    s.stepOffHover = H("#414755");
    s.ledOff = H("#2A2E38");
    s.keyWhite = H("#E8EAF0");
    s.keyBlack = H("#1A1C22");
    s.keyRootLabel = H("#3E424C");
    s.rowBlackKey = H("#08090B");
    s.rowInScale = H("#21242D");
    s.rowOutOfScale = H("#040405");
    s.rowRoot = H("#36211A");
    s.meterBack = H("#000000");
    s.scrollThumb = H("#3A3F4C");
    s.scrollThumbHover = H("#535A6B");
    s.scrollThumbPressed = H("#6B7387");
    s.tooltip = H("#2A2E38");
    s.splitterHover = H("#4B5162");
    s.border = H("#3A3F4C");
    s.borderSoft = H("#1F222A");
    return s;
}

Skin Daylight() {
    Skin s;
    s.name = "Daylight";
    s.gap = H("#C4C9D3");
    s.toolbar = H("#F4F5F8");
    s.browser = H("#ECEEF2");
    s.panelHeader = H("#E2E5EB");
    s.panelBody = H("#F9FAFB");
    s.rowAlt = H("#EEF0F4");
    s.rowHover = H("#E5E8EE");
    s.rowSelected = H("#DAE2F0");
    s.cardHover = H("#E5E8EE");
    s.well = H("#E0E3E9");
    s.wellHover = H("#D5D9E1");
    s.wellPressed = H("#C6CBD5");
    s.face = H("#CFD4DD");
    s.faceHover = H("#C1C7D2");
    s.facePressed = H("#B3BAC7");
    s.tick = H("#1E2128");
    s.text = H("#14161B");
    s.textDim = H("#444955");
    s.textFaint = H("#666C7B");
    s.textOnColor = H("#101114");
    s.textOffControl = H("#9AA0AD");
    SetAccent(s, H("#E8552A"));
    s.good = H("#22A85A");
    s.warning = H("#E9B208");
    s.danger = H("#EF4444");
    s.meterLow = H("#22A85A");
    s.meterHigh = H("#E9B208");
    s.meterClip = H("#EF4444");
    s.playhead = H("#0E9F6E");
    s.gridBar = H("#A7AEBC");
    s.gridBeat = H("#CED3DC");
    s.gridStep = H("#E1E4EA");
    s.barShade = H("#F0F2F5");
    s.ruler = H("#E6E9EE");
    s.stepOff = H("#D4D9E1");
    s.stepOffAlt = H("#E3D4D1");
    s.stepOffHover = H("#C2C8D3");
    s.ledOff = H("#C2C7D0");
    s.keyWhite = H("#FFFFFF");
    s.keyBlack = H("#2B2E36");
    s.keyRootLabel = H("#5A6070");
    s.rowBlackKey = H("#EDEFF3");
    s.rowInScale = H("#FFFFFF");
    s.rowOutOfScale = H("#D6DAE2");
    s.rowRoot = H("#FFF0EA");
    s.clipLabelText = H("#101114");
    s.meterBack = H("#D3D7DF");
    s.meterPeakLine = H("#1E2128");
    s.scrollThumb = H("#B8BECA");
    s.scrollThumbHover = H("#A2A9B7");
    s.scrollThumbPressed = H("#8C94A4");
    s.tooltip = H("#FFFFFF");
    s.splitterHover = H("#A7AEBC");
    s.border = H("#C4C9D3");
    s.borderSoft = H("#D7DBE2");
    s.scrim = H("#1A1D2466");
    s.shadow = H("#0000004D");
    s.images["browser"] = {"texture:dots", 0.05f, H("#5A6070"), 0.0f, 1.0f};
    s.clipContent = H("#1B1D24B0");   // dark waveforms and notes on pastel clips
    s.stepShine = H("#FFFFFF8C");
    return s;
}

Skin Synthwave() {
    Skin s;
    s.name = "Synthwave";
    s.gap = H("#07040F");
    s.toolbar = H("#150D28");
    s.browser = H("#100A20");
    s.panelHeader = H("#1D1338");
    s.panelBody = H("#140C29");
    s.rowAlt = H("#1B1235");
    s.rowHover = H("#231743");
    s.rowSelected = H("#2D1E54");
    s.cardHover = H("#231743");
    s.well = H("#0A0618");
    s.wellHover = H("#1A1030");
    s.wellPressed = H("#05030C");
    s.face = H("#3E2D68");
    s.faceHover = H("#4F3B82");
    s.facePressed = H("#34255C");
    s.tick = H("#F7EDFF");
    s.text = H("#F8F0FF");
    s.textDim = H("#D0BEF0");
    s.textFaint = H("#9F8ACB");
    s.textOnColor = H("#12081F");
    s.textOffControl = H("#5A4A80");
    SetAccent(s, H("#FF3EA5"));
    s.good = H("#2EF2C4");
    s.warning = H("#FFD23F");
    s.danger = H("#FF5A78");
    s.meterLow = H("#2EF2C4");
    s.meterHigh = H("#FFD23F");
    s.meterClip = H("#FF5A78");
    s.playhead = H("#2EF2C4");
    s.gridBar = H("#4C3678");
    s.gridBeat = H("#2D1F4E");
    s.gridStep = H("#21173B");
    s.barShade = H("#180F2F");
    s.ruler = H("#1F1539");
    s.stepOff = H("#2F2251");
    s.stepOffAlt = H("#3C2049");
    s.stepOffHover = H("#48346F");
    s.ledOff = H("#34265B");
    s.keyWhite = H("#EADFFF");
    s.keyBlack = H("#1D1338");
    s.keyRootLabel = H("#5B3E8F");
    s.rowBlackKey = H("#0F0921");
    s.rowInScale = H("#2A1B4D");
    s.rowOutOfScale = H("#0B0619");
    s.rowRoot = H("#3E1654");
    s.clipLabelText = H("#12081F");
    s.meterBack = H("#07040F");
    s.meterPeakLine = H("#F7EDFF");
    s.scrollThumb = H("#4C3678");
    s.scrollThumbHover = H("#5F4691");
    s.scrollThumbPressed = H("#7355AB");
    s.tooltip = H("#34255C");
    s.splitterHover = H("#4C3678");
    s.border = H("#2D1F4E");
    s.borderSoft = H("#21173B");
    s.channelColors = {H("#FF3EA5"), H("#4CC9F0"), H("#2EF2C4"), H("#B388FF"),
                       H("#FFD23F"), H("#00E5FF"), H("#FF7AB6"), H("#FF9E3D")};
    s.images["toolbar"] = {"texture:gradient", 0.22f, H("#FF3EA5"), 0.0f, 1.0f};
    s.images["playlist"] = {"texture:dots", 0.07f, H("#B388FF"), 0.0f, 1.0f};
    return s;
}

Skin Analog() {
    Skin s;
    s.name = "Analog";
    s.gap = H("#0E0B09");
    s.toolbar = H("#1F1A16");
    s.browser = H("#1A1612");
    s.panelHeader = H("#27211C");
    s.panelBody = H("#1C1814");
    s.rowAlt = H("#231D18");
    s.rowHover = H("#2B241E");
    s.rowSelected = H("#362D25");
    s.cardHover = H("#2B241E");
    s.well = H("#110E0B");
    s.wellHover = H("#1F1A16");
    s.wellPressed = H("#0A0807");
    s.face = H("#4B4036");
    s.faceHover = H("#5B4E42");
    s.facePressed = H("#40362D");
    s.tick = H("#F7ECDE");
    s.text = H("#F5EBDC");
    s.textDim = H("#CEC0AC");
    s.textFaint = H("#A0927F");
    s.textOnColor = H("#17110C");
    s.textOffControl = H("#665A4D");
    SetAccent(s, H("#F2A541"));
    s.good = H("#9CCB5A");
    s.warning = H("#F6D365");
    s.danger = H("#EA6250");
    s.meterLow = H("#A3D16C");
    s.meterHigh = H("#F6D365");
    s.meterClip = H("#EA6250");
    s.playhead = H("#F2A541");
    s.gridBar = H("#5B4E42");
    s.gridBeat = H("#372E26");
    s.gridStep = H("#2B241E");
    s.barShade = H("#201B16");
    s.ruler = H("#251F1A");
    s.stepOff = H("#3B322A");
    s.stepOffAlt = H("#48372C");
    s.stepOffHover = H("#574A3E");
    s.ledOff = H("#3B322A");
    s.keyWhite = H("#F0E5D3");
    s.keyBlack = H("#251F1A");
    s.keyRootLabel = H("#6B5B4A");
    s.rowBlackKey = H("#17130F");
    s.rowInScale = H("#2C251D");
    s.rowOutOfScale = H("#120F0C");
    s.rowRoot = H("#34271B");
    s.clipLabelText = H("#17110C");
    s.meterBack = H("#0E0B09");
    s.meterPeakLine = H("#F7ECDE");
    s.scrollThumb = H("#5B4E42");
    s.scrollThumbHover = H("#6C5D4F");
    s.scrollThumbPressed = H("#7E6D5D");
    s.tooltip = H("#40362D");
    s.splitterHover = H("#5B4E42");
    s.border = H("#372E26");
    s.borderSoft = H("#2B241E");
    s.channelColors = {H("#F2A541"), H("#7EB4E6"), H("#9CCB5A"), H("#C99BDB"),
                       H("#F6D365"), H("#5FC9B8"), H("#E893A2"), H("#EE8A4E")};
    s.images["panels"] = {"texture:grain", 0.10f, H("#F5EBDC"), 0.0f, 1.0f};
    s.images["toolbar"] = {"texture:brushed", 0.12f, H("#F5EBDC"), 0.0f, 1.0f};
    return s;
}

} // namespace

const Skin& DefaultSkin() {
    static const Skin skin{};
    return skin;
}

const std::vector<Skin>& PremadeSkins() {
    static const std::vector<Skin> skins{DefaultSkin(), Midnight(), Daylight(), Synthwave(), Analog()};
    return skins;
}

bool IsPremade(const std::string& name) {
    for (const Skin& s : PremadeSkins()) {
        if (s.name == name) return true;
    }
    return false;
}

} // namespace rgsdaw::app
