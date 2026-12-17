#pragma once
// Colours and sizes for the UI, in one place. Sizes are logical units;
// multiply by the display scale for pixels.
//
// Look: a deep, slightly cool dark theme. Surfaces step up in brightness
// (background < surface < card); controls sit in darker "wells". Corners are
// rounded; the Squashed Bug orange is the one accent colour.

#include "rgsdaw/ui/Geometry.h"

#include <array>
#include <cstdint>

namespace rgsdaw::app::theme {

// Surfaces.
inline constexpr ui::Color kBackground{15, 16, 19, 255};
inline constexpr ui::Color kSurface{21, 22, 26, 255};      // header, status bar
inline constexpr ui::Color kCard{29, 31, 36, 255};         // track rows, popups
inline constexpr ui::Color kCardSelected{35, 37, 44, 255};
inline constexpr ui::Color kWell{12, 13, 16, 255};         // meters, fields, off buttons
inline constexpr ui::Color kBorder{44, 47, 55, 255};
inline constexpr ui::Color kBorderSoft{36, 38, 45, 255};
inline constexpr ui::Color kHighlight{255, 255, 255, 10};  // 1 px top sheen on cards

// Text.
inline constexpr ui::Color kText{236, 237, 241, 255};
inline constexpr ui::Color kTextDim{152, 157, 168, 255};
inline constexpr ui::Color kTextFaint{98, 103, 114, 255};
inline constexpr ui::Color kTextOnColor{14, 15, 18, 255};

// Accent and states.
inline constexpr ui::Color kAccent{255, 107, 61, 255};     // Squashed Bug orange
inline constexpr ui::Color kAccentSoft{255, 107, 61, 46};
inline constexpr ui::Color kGood{74, 222, 128, 255};
inline constexpr ui::Color kWarning{250, 204, 21, 255};
inline constexpr ui::Color kDanger{248, 81, 73, 255};
inline constexpr ui::Color kDangerSoft{248, 81, 73, 40};
inline constexpr ui::Color kMeterLow{74, 222, 128, 255};
inline constexpr ui::Color kMeterHigh{250, 204, 21, 255};
inline constexpr ui::Color kMeterClip{248, 81, 73, 255};
inline constexpr ui::Color kSelection{255, 107, 61, 52};
inline constexpr ui::Color kScrim{6, 7, 9, 170};          // behind popups
inline constexpr ui::Color kShadow{0, 0, 0, 150};

// Track colours, picked by track id.
inline constexpr std::array<ui::Color, 8> kTrackColors{{
    {255, 107, 61, 255},  // orange
    {96, 165, 250, 255},  // blue
    {74, 222, 128, 255},  // green
    {192, 132, 252, 255}, // violet
    {250, 204, 21, 255},  // yellow
    {45, 212, 191, 255},  // teal
    {244, 114, 182, 255}, // pink
    {251, 146, 60, 255},  // amber
}};
inline ui::Color TrackColor(std::uint32_t id) { return kTrackColors[(id == 0 ? 0 : id - 1) % kTrackColors.size()]; }
inline ui::Color WithAlpha(ui::Color c, std::uint8_t a) { return {c.r, c.g, c.b, a}; }

// Sizes.
inline constexpr float kHeaderHeight = 56.0f;
inline constexpr float kStatusHeight = 30.0f;
inline constexpr float kTrackHeight = 64.0f;
inline constexpr float kTrackGap = 8.0f;
inline constexpr float kPadding = 14.0f;
inline constexpr float kCardRadius = 10.0f;
inline constexpr float kControlRadius = 6.0f;
inline constexpr float kFontSize = 14.0f;
inline constexpr float kTitleFontSize = 15.0f;
inline constexpr float kSmallFontSize = 11.5f;
inline constexpr float kTimeFontSize = 19.0f;

} // namespace rgsdaw::app::theme
