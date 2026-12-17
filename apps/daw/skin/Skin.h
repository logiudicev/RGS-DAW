#pragma once
// Skins: every colour, size, corner radius, font and font size the app
// draws with, plus optional background images per panel. All drawing reads
// the active skin (Theme.h). A skin is a JSON file; missing or bad values
// fall back to the default skin one by one, and the problems are reported.
//
// The fields are listed once below (X-macros); the struct, the defaults,
// loading, saving and the skin editor are all generated from that list.

#include "rgsdaw/ui/Geometry.h"

#include <array>
#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace rgsdaw::app {

// X(name, r, g, b, a, description) - the default skin's values.
#define RGSDAW_SKIN_COLORS(X) \
    X(stepShine, 255, 255, 255, 70, "Shine on lit steps") \
    X(clipContent, 255, 255, 255, 150, "Waveforms and previews on clips") \
    X(card, 29, 31, 36, 255, "Card") \
    X(cardHover, 32, 34, 40, 255, "Card hover") \
    X(well, 12, 13, 16, 255, "Wells (fields, off buttons)") \
    X(border, 44, 47, 55, 255, "Border") \
    X(borderSoft, 36, 38, 45, 255, "Border soft") \
    X(toolbar, 24, 25, 30, 255, "Toolbar and status bar") \
    X(browser, 19, 20, 24, 255, "Browser") \
    X(panelHeader, 30, 32, 38, 255, "Panel title bars") \
    X(panelBody, 22, 23, 28, 255, "Panel background") \
    X(gap, 11, 12, 14, 255, "Gaps and splitters") \
    X(splitterHover, 58, 62, 72, 255, "Splitter hover") \
    X(rowAlt, 26, 27, 33, 255, "Row alt") \
    X(rowSelected, 36, 39, 47, 255, "Row selected") \
    X(rowHover, 30, 32, 38, 255, "Row hover") \
    X(gridBar, 58, 62, 72, 255, "Grid bar") \
    X(gridBeat, 38, 41, 48, 255, "Grid beat") \
    X(gridStep, 30, 32, 38, 255, "Grid step") \
    X(barShade, 25, 26, 31, 255, "Bar shade") \
    X(ruler, 28, 30, 35, 255, "Ruler") \
    X(playhead, 120, 230, 160, 255, "Playhead") \
    X(stepOff, 44, 47, 55, 255, "Step off") \
    X(stepOffAlt, 56, 50, 50, 255, "Step off alt") \
    X(stepOffHover, 66, 70, 80, 255, "Step off hover") \
    X(ledOff, 40, 43, 50, 255, "Led off") \
    X(keyWhite, 214, 217, 224, 255, "Key white") \
    X(keyBlack, 36, 38, 44, 255, "Key black") \
    X(keyRootLabel, 60, 62, 70, 255, "Key root label") \
    X(rowBlackKey, 19, 20, 24, 255, "Row black key") \
    X(rowInScale, 36, 38, 46, 255, "Piano Roll row in the key") \
    X(rowOutOfScale, 14, 14, 17, 255, "Piano Roll row outside the key") \
    X(rowRoot, 48, 34, 30, 255, "Row root") \
    X(clipLabelText, 14, 15, 18, 255, "Clip and note labels") \
    X(wellHover, 24, 26, 31, 255, "Well hover") \
    X(wellPressed, 8, 9, 11, 255, "Well pressed") \
    X(face, 62, 66, 76, 255, "Knob and fader caps") \
    X(faceHover, 76, 81, 93, 255, "Face hover") \
    X(facePressed, 52, 55, 64, 255, "Face pressed") \
    X(tick, 236, 238, 242, 255, "Knob pointers and grips") \
    X(textOffControl, 84, 88, 98, 255, "Disabled button label") \
    X(meterBack, 10, 11, 13, 255, "Meter back") \
    X(meterPeakLine, 236, 238, 242, 255, "Meter peak line") \
    X(scrollThumb, 58, 62, 72, 255, "Scroll thumb") \
    X(scrollThumbHover, 78, 83, 96, 255, "Scroll thumb hover") \
    X(scrollThumbPressed, 98, 104, 120, 255, "Scroll thumb pressed") \
    X(tooltip, 48, 51, 60, 255, "Tooltip") \
    X(text, 238, 239, 243, 255, "Primary text") \
    X(textDim, 178, 183, 194, 255, "Secondary text") \
    X(textFaint, 138, 144, 156, 255, "Captions and hints") \
    X(textOnColor, 14, 15, 18, 255, "Text on lit buttons") \
    X(accent, 255, 107, 61, 255, "Accent (record, selection, focus)") \
    X(accentSoft, 255, 107, 61, 46, "Accent, soft") \
    X(good, 74, 222, 128, 255, "Good / play") \
    X(warning, 250, 204, 21, 255, "Warning / mute") \
    X(danger, 248, 81, 73, 255, "Danger / record") \
    X(meterLow, 74, 222, 128, 255, "Meter low") \
    X(meterHigh, 250, 204, 21, 255, "Meter high") \
    X(meterClip, 248, 81, 73, 255, "Meter clip") \
    X(selection, 255, 107, 61, 52, "Selected list row") \
    X(scrim, 6, 7, 9, 170, "Behind popups") \
    X(shadow, 0, 0, 0, 150, "Popup shadow") \
    /* end */

// X(name, default, min, max, description) - sizes in logical pixels.
#define RGSDAW_SKIN_SIZES(X) \
    X(padding, 14.0f, 6.0f, 32.0f, "Space around panel content") \
    X(controlRadius, 6.0f, 0.0f, 16.0f, "Corner radius of buttons and fields") \
    X(fontSize, 14.0f, 9.0f, 24.0f, "Body text") \
    X(titleFontSize, 15.0f, 9.0f, 28.0f, "Titles") \
    X(smallFontSize, 11.5f, 8.0f, 20.0f, "Labels and captions") \
    X(timeFontSize, 19.0f, 12.0f, 32.0f, "Transport clock") \
    X(panelRadius, 6.0f, 0.0f, 16.0f, "Corner radius of rows and strips") \
    X(clipRadius, 4.0f, 0.0f, 12.0f, "Corner radius of playlist clips") \
    X(rackRowHeight, 30.0f, 22.0f, 48.0f, "Channel Rack row height") \
    X(rackRowGap, 4.0f, 0.0f, 12.0f, "Gap between Channel Rack rows") \
    X(playlistLaneHeight, 44.0f, 24.0f, 96.0f, "Playlist lane height") \
    X(playlistHeaderWidth, 110.0f, 70.0f, 220.0f, "Playlist lane name width") \
    X(rulerHeight, 22.0f, 16.0f, 40.0f, "Time ruler height") \
    X(pianoKeyWidth, 56.0f, 36.0f, 120.0f, "Piano Roll keyboard width") \
    X(pianoRowHeight, 14.0f, 8.0f, 28.0f, "Piano Roll note row height") \
    X(velocityLaneHeight, 56.0f, 32.0f, 140.0f, "Velocity lane height") \
    X(mixerStripWidth, 84.0f, 64.0f, 140.0f, "Mixer strip width") \
    X(browserRowHeight, 26.0f, 20.0f, 40.0f, "Browser row height") \
    /* end */

// A background picture for a panel. `source` is an image file (PNG or JPG,
// relative to the skin's folder) or a built-in texture: "texture:grain",
// "texture:noise", "texture:brushed", "texture:dots" or "texture:gradient".
struct PanelImage {
    std::string source;
    float opacity = 0.15f;    // 0..1, over the panel colour
    ui::Color tint{255, 255, 255, 255};
    float blur = 0.0f;        // pixels, applied once when loaded
    float scale = 1.0f;       // tiling scale for textures, cover-fit for photos
    bool operator==(const PanelImage&) const = default;
};

// Panels that can have a background image.
inline constexpr std::array<const char*, 6> kSkinImageSlots{"toolbar", "browser", "panels", "playlist", "mixer", "statusBar"};

struct Skin {
    std::string name = "Default";
    std::string author = "Squashed Bug Games";
#define RGSDAW_SKIN_COLOR_MEMBER(name, r, g, b, a, desc) ui::Color name{r, g, b, a};
    RGSDAW_SKIN_COLORS(RGSDAW_SKIN_COLOR_MEMBER)
#undef RGSDAW_SKIN_COLOR_MEMBER
#define RGSDAW_SKIN_SIZE_MEMBER(name, value, lo, hi, desc) float name = value;
    RGSDAW_SKIN_SIZES(RGSDAW_SKIN_SIZE_MEMBER)
#undef RGSDAW_SKIN_SIZE_MEMBER
    std::array<ui::Color, 8> channelColors{{
        {255, 107, 61, 255}, {96, 165, 250, 255}, {74, 222, 128, 255}, {192, 132, 252, 255},
        {250, 204, 21, 255}, {45, 212, 191, 255}, {244, 114, 182, 255}, {251, 146, 60, 255}}};
    float radiusScale = 1.0f; // multiplies every corner radius
    std::string fontRegular = "Inter-Regular.ttf";
    std::string fontBold = "Inter-SemiBold.ttf";
    std::map<std::string, PanelImage> images; // by kSkinImageSlots name
    bool operator==(const Skin&) const = default;
};

// Reflection, for loading, saving and the editor.
struct SkinColorField {
    const char* name;
    const char* description;
    ui::Color Skin::*member;
};
struct SkinSizeField {
    const char* name;
    const char* description;
    float Skin::*member;
    float defaultValue, min, max;
};
// radiusScale multiplies every corner radius.
inline constexpr float kMinRadiusScale = 0.0f, kMaxRadiusScale = 3.0f;
const std::vector<SkinColorField>& SkinColorFields();
const std::vector<SkinSizeField>& SkinSizeFields();

// "#RRGGBB" or "#RRGGBBAA".
std::string ColorToHex(ui::Color c);
std::optional<ui::Color> ParseHexColor(const std::string& text);

struct SkinLoad {
    Skin skin;
    std::vector<std::string> problems; // empty when every value was good
};

// Parses skin JSON on top of the default skin. Never throws.
SkinLoad ParseSkin(const std::string& json);
SkinLoad LoadSkinFile(const std::filesystem::path& file);
std::string WriteSkin(const Skin& skin);
bool SaveSkinFile(const std::filesystem::path& file, const Skin& skin, std::string& error);

// --- Contrast ---------------------------------------------------------------------

// WCAG 2 contrast ratio between two opaque colours (1..21).
double ContrastRatio(ui::Color a, ui::Color b);

struct ContrastIssue {
    std::string foreground, background; // field names
    double ratio = 0, minimum = 0;
};
// Every text/background pair the app draws, checked against its minimum
// (4.5 for text and secondary text, 3.0 for captions and large labels).
std::vector<ContrastIssue> CheckContrast(const Skin& skin);

// --- Premade skins and the skin folder ---------------------------------------------

const Skin& DefaultSkin();
// The skins that ship with the app (Default first).
const std::vector<Skin>& PremadeSkins();
bool IsPremade(const std::string& name);

// $XDG_CONFIG_HOME/rgs-daw/skins (or ~/.config/rgs-daw/skins).
std::filesystem::path DefaultSkinFolder();
// "My Skin" -> "my-skin.json"
std::string SkinFileName(const std::string& name);

// Mixes b into a by t (0 = a, 1 = b), alpha from a.
ui::Color MixColor(ui::Color a, ui::Color b, float t);
// Towards white (Brighten) or black (Darken) by t, alpha kept: hover and pressed shades.
ui::Color Brighten(ui::Color c, float t);
ui::Color Darken(ui::Color c, float t);
// Paints `fg` (with its alpha) over the opaque `bg`.
ui::Color BlendOver(ui::Color fg, ui::Color bg);
// The body of a playlist clip in `channel`'s colour: the colour mixed into the
// panel background, so clips are deep on dark skins and pastel on light ones.
ui::Color ClipBodyColor(const Skin& skin, ui::Color channel, bool hover);

// The skins the user can choose: the premade ones, then the user's own
// (every *.json in the skin folder). A user skin with the same name as a
// premade one is listed under its file name instead.
class SkinLibrary {
public:
    struct Entry {
        Skin skin;
        std::filesystem::path file;          // empty for premade skins
        std::vector<std::string> problems;   // from loading the file
        bool premade = false;
    };
    void Refresh(const std::filesystem::path& folder);
    const std::vector<Entry>& All() const noexcept { return entries_; }
    const Entry* Find(const std::string& name) const;
    // Saves `skin` as a user skin (new or replacing one with that name).
    bool SaveUser(const std::filesystem::path& folder, const Skin& skin, std::string& error);
    bool RemoveUser(const std::string& name, std::string& error);
    bool RenameUser(const std::filesystem::path& folder, const std::string& from, const std::string& to, std::string& error);

private:
    std::vector<Entry> entries_;
};

} // namespace rgsdaw::app
