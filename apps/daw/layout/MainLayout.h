#pragma once
// Where everything in the main window goes, for a window size, UI scale and
// set of open panels. Pure geometry, so it is unit tested at many sizes.
//
//   toolbar (top)
//   browser | workspace: Channel Rack / Piano Roll / Playlist / Mixer, stacked,
//           |            each resizable by the splitter below it
//   status bar (bottom)
//
// Sizes passed in are logical (unscaled) and are clamped to what fits. When a
// window is too short for every open panel's minimum, the panels share the
// height in proportion to their minimums and their contents scroll.

#include "rgsdaw/ui/Geometry.h"

#include <array>
#include <cstdint>
#include <optional>
#include <vector>

namespace rgsdaw::app {

enum class PanelId : std::uint8_t { ChannelRack, PianoRoll, Playlist, Mixer };
inline constexpr std::array<PanelId, 4> kPanelOrder{PanelId::ChannelRack, PanelId::PianoRoll, PanelId::Playlist,
                                                    PanelId::Mixer};

struct LayoutInput {
    float width = 1280, height = 720, scale = 1.0f; // physical pixels; scale = display x zoom
    bool browser = true;
    std::array<bool, 4> panels{true, false, true, false}; // by PanelId
    float browserWidth = 240;                            // logical
    std::array<float, 4> panelHeights{0, 300, 0, 340}; // logical; 0 for the rack = fit its channels; the Playlist takes what's left
    std::size_t channels = 4;                            // rows the Channel Rack wants
};

struct PanelRect {
    PanelId id;
    ui::Rect frame;  // whole panel
    ui::Rect header; // title bar
    ui::Rect body;   // contents
};

struct ToolbarLayout {
    ui::Rect logo, mode, transport, clock, tempo, pattern;
    std::array<ui::Rect, 5> panelButtons{}; // browser, rack, piano, playlist, mixer (empty when hidden)
    ui::Rect cpu, loudness, meterLabel, meter; // empty when they don't fit
};

struct MainLayout {
    ui::Rect toolbar, status, browser, browserSplitter, workspace;
    ToolbarLayout tools;
    std::vector<PanelRect> panels;          // visible panels, top to bottom
    std::vector<std::pair<PanelId, ui::Rect>> splitters; // below each panel except the last
    const PanelRect* Find(PanelId id) const;
};

// Minimum sizes, logical.
inline constexpr float kMinPanelBody = 72.0f;
inline constexpr float kMinPlaylistBody = 120.0f;
inline constexpr float kHardMinPanelBody = 24.0f; // when even the minimums don't fit
inline constexpr float kMinBrowserWidth = 170.0f;
inline constexpr float kPanelHeaderHeight = 28.0f;
inline constexpr float kSplitterSize = 6.0f;
inline constexpr float kToolbarHeight = 52.0f;
inline constexpr float kStatusBarHeight = 28.0f;

// Height the Channel Rack needs to show `channels` rows (logical).
float ChannelRackHeightFor(std::size_t channels);

MainLayout ComputeMainLayout(const LayoutInput& in);

} // namespace rgsdaw::app
