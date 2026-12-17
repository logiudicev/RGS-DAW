// Main window layout at many window sizes, scales and panel sets: nothing
// overlaps, nothing is cut off, every panel keeps a usable size.

#include "MainLayout.h"

#include <doctest/doctest.h>

#include <cmath>
#include <string>

using namespace rgsdaw::app;
using rgsdaw::ui::Rect;

namespace {

bool Inside(const Rect& inner, const Rect& outer) {
    return inner.x >= outer.x - 0.01f && inner.y >= outer.y - 0.01f && inner.Right() <= outer.Right() + 0.01f &&
           inner.Bottom() <= outer.Bottom() + 0.01f;
}

bool Overlap(const Rect& a, const Rect& b) {
    if (a.Empty() || b.Empty()) return false;
    return a.x < b.Right() - 0.01f && b.x < a.Right() - 0.01f && a.y < b.Bottom() - 0.01f && b.y < a.Bottom() - 0.01f;
}

void CheckLayout(const LayoutInput& in, const std::string& what) {
    CAPTURE(what);
    const MainLayout l = ComputeMainLayout(in);
    const Rect window{0, 0, in.width, in.height};
    const float s = in.scale;
    // The big regions tile the window without overlapping.
    CHECK(Inside(l.toolbar, window));
    CHECK(Inside(l.status, window));
    CHECK(Inside(l.workspace, window));
    CHECK_FALSE(Overlap(l.toolbar, l.workspace));
    CHECK_FALSE(Overlap(l.status, l.workspace));
    if (in.browser) {
        CHECK(Inside(l.browser, window));
        CHECK_FALSE(Overlap(l.browser, l.workspace));
        CHECK(l.browser.w >= kMinBrowserWidth * s - 1);
    }
    // Panels: inside the workspace, in order, not overlapping, usable size:
    // their full minimum whenever the minimums fit, else at least the floor.
    float minsTotal = 0;
    for (const PanelRect& p : l.panels) {
        minsTotal += (kPanelHeaderHeight + (p.id == PanelId::Playlist ? kMinPlaylistBody : kMinPanelBody)) * s;
    }
    const bool minsFit = minsTotal + kSplitterSize * s * static_cast<float>(l.splitters.size()) <= l.workspace.h + 1;
    for (std::size_t i = 0; i < l.panels.size(); ++i) {
        const PanelRect& p = l.panels[i];
        CHECK(Inside(p.frame, l.workspace));
        CHECK(p.header.h == doctest::Approx(std::round(kPanelHeaderHeight * s))); // headers are never cut
        const float minBody = (p.id == PanelId::Playlist ? kMinPlaylistBody : kMinPanelBody) * s;
        CHECK(p.body.h >= (minsFit ? minBody : kHardMinPanelBody * s) - 1);
        for (std::size_t j = i + 1; j < l.panels.size(); ++j) CHECK_FALSE(Overlap(p.frame, l.panels[j].frame));
    }
    CHECK(l.splitters.size() == (l.panels.empty() ? 0 : l.panels.size() - 1));
    for (const auto& [id, r] : l.splitters) {
        (void)id;
        CHECK(Inside(r, l.workspace));
        for (const PanelRect& p : l.panels) CHECK_FALSE(Overlap(r, p.frame));
    }
    // The panels plus splitters fill the workspace exactly (no gaps at the bottom).
    if (!l.panels.empty()) CHECK(l.panels.back().frame.Bottom() == doctest::Approx(l.workspace.Bottom()).epsilon(0.001));
    // Toolbar items: inside the toolbar, none overlapping.
    const ToolbarLayout& t = l.tools;
    std::vector<Rect> items{t.logo, t.mode, t.transport, t.pattern, t.cpu, t.meterLabel, t.meter};
    for (const Rect& b : t.panelButtons) items.push_back(b);
    for (std::size_t i = 0; i < items.size(); ++i) {
        if (items[i].Empty()) continue;
        CHECK(Inside(items[i], l.toolbar));
        for (std::size_t j = i + 1; j < items.size(); ++j) CHECK_FALSE(Overlap(items[i], items[j]));
    }
    CHECK(Inside(t.clock, t.transport));
    CHECK(Inside(t.tempo, t.transport));
    CHECK_FALSE(Overlap(t.clock, t.tempo));
}

} // namespace

TEST_SUITE("daw/MainLayout") {

TEST_CASE("1280x720 and 3840x2160 at 100% and 200%, with every panel set") {
    struct Size {
        float w, h;
    };
    for (Size size : {Size{1280, 720}, Size{3840, 2160}, Size{1366, 768}, Size{2560, 1440}}) {
        for (float scale : {1.0f, 1.5f, 2.0f}) {
            // A 1280x720 window at 200% is 640x360 logical: allowed, but tight.
            for (int mask = 0; mask < 32; ++mask) {
                LayoutInput in;
                in.width = size.w;
                in.height = size.h;
                in.scale = scale;
                in.browser = (mask & 1) != 0;
                for (std::size_t p = 0; p < 4; ++p) in.panels[p] = (mask >> (p + 1) & 1) != 0;
                in.channels = 6;
                CheckLayout(in, std::to_string(static_cast<int>(size.w)) + "x" + std::to_string(static_cast<int>(size.h)) +
                                    " @" + std::to_string(static_cast<int>(scale * 100)) + "% mask " + std::to_string(mask));
            }
        }
    }
}

TEST_CASE("the playlist takes the room the other panels leave") {
    LayoutInput in;
    in.panels = {true, false, true, true};
    in.panelHeights = {200, 300, 0, 180};
    const MainLayout l = ComputeMainLayout(in);
    REQUIRE(l.panels.size() == 3);
    CHECK(l.panels[0].id == PanelId::ChannelRack);
    CHECK(l.panels[0].frame.h == 200.0f);
    CHECK(l.panels[2].id == PanelId::Mixer);
    CHECK(l.panels[2].frame.h == 180.0f);
    CHECK(l.panels[1].frame.h == doctest::Approx(l.workspace.h - 380 - 2 * kSplitterSize));
}

TEST_CASE("without the playlist, the last open panel flexes") {
    LayoutInput in;
    in.panels = {true, true, false, false};
    const MainLayout l = ComputeMainLayout(in);
    REQUIRE(l.panels.size() == 2);
    CHECK(l.panels[1].frame.Bottom() == doctest::Approx(l.workspace.Bottom()));
}

TEST_CASE("a short window shrinks fixed panels toward their minimum, keeping the playlist usable") {
    LayoutInput in;
    in.height = 600;
    in.panels = {true, true, true, true};
    in.panelHeights = {400, 400, 0, 400};
    const MainLayout l = ComputeMainLayout(in);
    const PanelRect* playlist = l.Find(PanelId::Playlist);
    REQUIRE(playlist != nullptr);
    CHECK(playlist->body.h >= kMinPlaylistBody - 1);
}

TEST_CASE("browser width is clamped") {
    LayoutInput in;
    in.browserWidth = 5000;
    CHECK(ComputeMainLayout(in).browser.w == doctest::Approx(1280 * 0.4f).epsilon(0.01));
    in.browserWidth = 10;
    CHECK(ComputeMainLayout(in).browser.w == kMinBrowserWidth);
}

TEST_CASE("toolbar extras drop out on narrow windows, wide windows show all") {
    LayoutInput wide;
    wide.width = 2560;
    const auto lw = ComputeMainLayout(wide);
    CHECK_FALSE(lw.tools.meter.Empty());
    CHECK_FALSE(lw.tools.cpu.Empty());
    CHECK_FALSE(lw.tools.panelButtons[0].Empty());
    LayoutInput narrow;
    narrow.width = 1280;
    narrow.scale = 2.0f;
    const auto ln = ComputeMainLayout(narrow);
    CHECK(ln.tools.cpu.Empty()); // first to go
}

TEST_CASE("the Channel Rack height follows the channel count") {
    CHECK(ChannelRackHeightFor(8) > ChannelRackHeightFor(4));
    LayoutInput in;
    in.height = 2000;
    in.panelHeights[0] = 0; // 0 = fit the channels
    in.channels = 8;
    const auto l = ComputeMainLayout(in);
    CHECK(l.Find(PanelId::ChannelRack)->frame.h == doctest::Approx(ChannelRackHeightFor(8)));
}

} // TEST_SUITE
