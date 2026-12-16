#pragma once
// Colours and sizes for the UI, in one place. Sizes are logical units;
// multiply by the display scale for pixels.

#include "rgsdaw/ui/Geometry.h"

namespace rgsdaw::app::theme {

inline constexpr ui::Color kBackground{24, 25, 28, 255};
inline constexpr ui::Color kPanel{34, 36, 40, 255};
inline constexpr ui::Color kPanelRaised{44, 47, 53, 255};
inline constexpr ui::Color kBorder{58, 62, 70, 255};
inline constexpr ui::Color kText{226, 228, 232, 255};
inline constexpr ui::Color kTextDim{140, 145, 155, 255};
inline constexpr ui::Color kAccent{232, 92, 52, 255};   // Squashed Bug orange-red
inline constexpr ui::Color kGood{96, 196, 120, 255};
inline constexpr ui::Color kWarning{236, 184, 72, 255};
inline constexpr ui::Color kDanger{226, 72, 72, 255};
inline constexpr ui::Color kMeterLow{96, 196, 120, 255};
inline constexpr ui::Color kMeterHigh{236, 184, 72, 255};
inline constexpr ui::Color kMeterClip{226, 72, 72, 255};
inline constexpr ui::Color kSelection{232, 92, 52, 60};

inline constexpr float kHeaderHeight = 40.0f;
inline constexpr float kStatusHeight = 26.0f;
inline constexpr float kTrackHeight = 56.0f;
inline constexpr float kPadding = 12.0f;
inline constexpr float kFontSize = 14.0f;
inline constexpr float kTitleFontSize = 15.0f;
inline constexpr float kSmallFontSize = 12.0f;

} // namespace rgsdaw::app::theme
