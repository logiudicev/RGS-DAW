#pragma once
#include <filesystem>
// Small drawing helpers shared by the app's panels.

#include "rgsdaw/ui/Geometry.h"
#include "rgsdaw/ui/Text.h"

#include <cmath>
#include <string>

namespace rgsdaw::app {

// The app's bundled assets (fonts, skins), next to the executable.
std::filesystem::path AssetsDir();

// Shortens text with "..." so it fits in `width` pixels (whole UTF-8 characters).
std::string FitText(ui::Font& font, const std::string& text, float width);

// The y that vertically centres a line of `f` in `r`.
inline float CentredY(const ui::Rect& r, const ui::Font& f) { return std::round(r.y + (r.h - f.LineHeight()) * 0.5f); }

} // namespace rgsdaw::app
