#pragma once
// The app's view of the active skin (skin/Skin.h). All drawing reads its
// colours, sizes, radii and fonts from theme::Sk(); nothing else picks a
// colour. Switching skins (SetActive) applies on the next frame.

#include "Skin.h"

#include <cstdint>

namespace rgsdaw::app::theme {

// The active skin.
const Skin& Sk();
void SetActive(const Skin& skin);

inline ui::Color WithAlpha(ui::Color c, std::uint8_t a) { return {c.r, c.g, c.b, a}; }
// Channel and pattern colours are saved as an index into the skin's palette.
inline ui::Color PaletteColor(std::uint8_t index) { return Sk().channelColors[index % Sk().channelColors.size()]; }

// Sizes that are not part of the skin.
inline constexpr float kDefaultPixelsPerBeat = 24.0f;

} // namespace rgsdaw::app::theme
