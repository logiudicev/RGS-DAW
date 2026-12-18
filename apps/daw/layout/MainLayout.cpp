#include "MainLayout.h"

#include <algorithm>
#include <cmath>

namespace rgsdaw::app {

namespace {
float R(float v) { return std::round(v); }
}

const PanelRect* MainLayout::Find(PanelId id) const {
    for (const PanelRect& p : panels) {
        if (p.id == id) return &p;
    }
    return nullptr;
}

float ChannelRackHeightFor(std::size_t channels) {
    return kPanelHeaderHeight + 8.0f + static_cast<float>(std::max<std::size_t>(channels, 1)) * 34.0f + 8.0f;
}

MainLayout ComputeMainLayout(const LayoutInput& in) {
    const float s = std::max(0.1f, in.scale);
    const float w = in.width;
    const float h = in.height;
    MainLayout l;
    const float toolbarH = R(kToolbarHeight * s);
    const float statusH = R(kStatusBarHeight * s);
    l.toolbar = {0, 0, w, toolbarH};
    l.status = {0, h - statusH, w, statusH};
    const float bodyTop = toolbarH;
    const float bodyH = std::max(0.0f, l.status.y - bodyTop);

    // Browser: clamped between its minimum and 40% of the window.
    float x = 0;
    if (in.browser) {
        const float bw = std::clamp(R(in.browserWidth * s), R(kMinBrowserWidth * s), std::max(R(kMinBrowserWidth * s), R(w * 0.4f)));
        l.browser = {0, bodyTop, std::min(bw, w), bodyH};
        l.browserSplitter = {l.browser.Right(), bodyTop, R(kSplitterSize * s), bodyH};
        x = l.browserSplitter.Right();
    }
    l.workspace = {x, bodyTop, std::max(0.0f, w - x), bodyH};

    // Panels: fixed heights for all but the flexible one (the Playlist, or the
    // last open panel if the Playlist is closed), shrunk to their minimums if
    // the window is short.
    std::vector<PanelId> open;
    for (PanelId id : kPanelOrder) {
        if (in.panels[static_cast<std::size_t>(id)]) open.push_back(id);
    }
    if (!open.empty()) {
        const PanelId flex = in.panels[static_cast<std::size_t>(PanelId::Playlist)] ? PanelId::Playlist : open.back();
        const float header = R(kPanelHeaderHeight * s);
        const float split = R(kSplitterSize * s);
        const float splits = split * static_cast<float>(open.size() - 1);
        auto minBody = [&](PanelId id) { return R((id == PanelId::Playlist ? kMinPlaylistBody : kMinPanelBody) * s); };
        std::vector<float> heights(open.size(), 0.0f);
        float fixedTotal = 0;
        for (std::size_t i = 0; i < open.size(); ++i) {
            if (open[i] == flex) continue;
            float want = in.panelHeights[static_cast<std::size_t>(open[i])];
            if (open[i] == PanelId::ChannelRack && want <= 0) want = ChannelRackHeightFor(in.channels);
            heights[i] = std::max(R(want * s), header + minBody(open[i]));
            fixedTotal += heights[i];
        }
        const float flexMin = header + minBody(flex);
        const float room = l.workspace.h - splits;
        if (fixedTotal + flexMin > room && fixedTotal > 0) {
            // Shrink the fixed panels proportionally, never below their minimum.
            float shrinkable = 0;
            for (std::size_t i = 0; i < open.size(); ++i) {
                if (open[i] != flex) shrinkable += heights[i] - (header + minBody(open[i]));
            }
            const float over = fixedTotal + flexMin - room;
            const float k = shrinkable > 0 ? std::min(1.0f, over / shrinkable) : 0.0f;
            fixedTotal = 0;
            for (std::size_t i = 0; i < open.size(); ++i) {
                if (open[i] == flex) continue;
                const float mn = header + minBody(open[i]);
                heights[i] = R(heights[i] - (heights[i] - mn) * k);
                fixedTotal += heights[i];
            }
        }
        for (std::size_t i = 0; i < open.size(); ++i) {
            if (open[i] == flex) heights[i] = std::max(0.0f, room - fixedTotal);
        }
        // Too short even for the minimums: share the room in proportion to
        // each panel's minimum (contents scroll inside), with a hard floor.
        float minsTotal = 0;
        for (PanelId id : open) minsTotal += header + minBody(id);
        if (minsTotal > room) {
            const float floorH = header + R(kHardMinPanelBody * s);
            float used = 0;
            for (std::size_t i = 0; i < open.size(); ++i) {
                heights[i] = std::max(floorH, R((header + minBody(open[i])) * room / minsTotal));
                used += heights[i];
            }
            // Give any rounding difference to the flexible panel.
            for (std::size_t i = 0; i < open.size(); ++i) {
                if (open[i] == flex) heights[i] = std::max(floorH, heights[i] + (room - used));
            }
        }
        float y = l.workspace.y;
        for (std::size_t i = 0; i < open.size(); ++i) {
            PanelRect p;
            p.id = open[i];
            p.frame = {l.workspace.x, y, l.workspace.w, heights[i]};
            p.header = {p.frame.x, p.frame.y, p.frame.w, std::min(header, p.frame.h)};
            p.body = {p.frame.x, p.header.Bottom(), p.frame.w, std::max(0.0f, p.frame.h - p.header.h)};
            l.panels.push_back(p);
            y += heights[i];
            if (i + 1 < open.size()) {
                l.splitters.push_back({open[i], {l.workspace.x, y, l.workspace.w, split}});
                y += split;
            }
        }
    }

    // Toolbar, left to right; optional items drop out when it gets tight.
    ToolbarLayout& t = l.tools;
    const float pad = R(12 * s);
    const float itemH = R(36 * s);
    const float cy = R((toolbarH - itemH) * 0.5f);
    float tx = pad;
    t.logo = {tx, R((toolbarH - 26 * s) * 0.5f), R(26 * s), R(26 * s)};
    tx = t.logo.Right() + pad;
    t.mode = {tx, cy, R(104 * s), itemH};
    tx = t.mode.Right() + R(10 * s);
    const float buttons = 4 * R(34 * s) + R(8 * s); // stop, play, record, metronome
    const float clockW = R(118 * s);
    const float tempoW = R(84 * s);
    t.transport = {tx, cy, buttons + clockW + tempoW + R(16 * s), itemH};
    t.clock = {t.transport.x + buttons + R(4 * s), cy, clockW, itemH};
    t.tempo = {t.clock.Right() + R(8 * s), cy + R(4 * s), tempoW, itemH - R(8 * s)};
    tx = t.transport.Right() + R(10 * s);

    // Right side, from the right edge: meter, its label, CPU.
    float right = w - pad;
    const float meterW = R(150 * s);
    const float labelW = R(58 * s);
    const float cpuW = R(70 * s);
    const float loudW = R(96 * s);
    const float panelBtnW = R(30 * s);
    const float panelBtnGap = R(4 * s);
    const float panelsW = 5 * panelBtnW + 4 * panelBtnGap;
    const float patternMin = R(120 * s);
    const float patternWant = R(190 * s);
    auto fits = [&](float needRight) { return tx + patternMin + R(10 * s) + panelsW + R(10 * s) + needRight <= right; };
    const bool showMeter = fits(meterW);
    const bool showLabel = showMeter && fits(meterW + labelW);
    const bool showLoud = showLabel && fits(meterW + labelW + loudW);
    const bool showCpu = showLoud && fits(meterW + labelW + loudW + cpuW);
    if (showMeter) {
        t.meter = {right - meterW, R((toolbarH - 18 * s) * 0.5f), meterW, R(18 * s)};
        right = t.meter.x - R(8 * s);
    }
    if (showLabel) {
        t.meterLabel = {right - labelW, cy, labelW, itemH};
        right = t.meterLabel.x - R(10 * s);
    }
    if (showLoud) {
        t.loudness = {right - loudW, cy, loudW, itemH};
        right = t.loudness.x - R(10 * s);
    }
    if (showCpu) {
        t.cpu = {right - cpuW, cy, cpuW, itemH};
        right = t.cpu.x - R(10 * s);
    }
    // Panel buttons, then the pattern selector in what's left.
    const bool showPanelButtons = tx + patternMin + R(10 * s) + panelsW <= right;
    if (showPanelButtons) {
        float bx = right - panelsW;
        for (auto& b : t.panelButtons) {
            b = {bx, cy, panelBtnW, itemH};
            bx += panelBtnW + panelBtnGap;
        }
        right -= panelsW + R(10 * s);
    }
    const float patternW = std::min(patternWant, std::max(0.0f, right - tx));
    t.pattern = patternW >= R(60 * s) ? ui::Rect{tx, cy, patternW, itemH} : ui::Rect{};
    return l;
}

} // namespace rgsdaw::app
