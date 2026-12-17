#include "rgsdaw/ui/Controls.h"

#include <algorithm>
#include <cmath>

namespace rgsdaw::ui {

namespace {

constexpr float kPi = 3.14159265358979f;
constexpr float kKnobStart = 0.75f * kPi;  // 7:30 position (clockwise from 3 o'clock)
constexpr float kKnobSweep = 1.5f * kPi;   // 270 degrees

Color Mix(Color a, Color b, float t) {
    auto m = [t](std::uint8_t x, std::uint8_t y) {
        return static_cast<std::uint8_t>(std::lround(static_cast<float>(x) + (static_cast<float>(y) - static_cast<float>(x)) * t));
    };
    return {m(a.r, b.r), m(a.g, b.g), m(a.b, b.b), m(a.a, b.a)};
}
Color Lighter(Color c, float t) { return Mix(c, {255, 255, 255, c.a}, t); }
Color Darker(Color c, float t) { return Mix(c, {0, 0, 0, c.a}, t); }

float Distance(Point a, Point b) { return std::hypot(a.x - b.x, a.y - b.y); }

} // namespace

// --- HitMap ------------------------------------------------------------------------

WidgetId HitMap::At(Point p) const {
    for (auto it = regions_.rbegin(); it != regions_.rend(); ++it) {
        if (it->second.Contains(p)) return it->first;
    }
    return kNoWidget;
}

std::optional<Rect> HitMap::RectOf(WidgetId id) const {
    for (auto it = regions_.rbegin(); it != regions_.rend(); ++it) {
        if (it->first == id) return it->second;
    }
    return std::nullopt;
}

// --- Pointer -----------------------------------------------------------------------

bool Pointer::Move(Point p, const HitMap& hits, std::vector<PointerEvent>& out, std::uint8_t mods) {
    position_ = p;
    const WidgetId before = hovered_;
    const bool wasDragging = dragging_;
    hovered_ = hits.At(p);
    if (pressed_ != kNoWidget) {
        if (!dragging_ && Distance(p, pressAt_) >= dragThreshold) {
            dragging_ = true;
            pendingDouble_ = false; // a drag is not a click
            out.push_back({PointerEventKind::DragStart, pressed_, p, pressAt_, 0, 0, 0, 0, 0, mods});
        }
        if (dragging_) {
            out.push_back({PointerEventKind::Drag, pressed_, p, pressAt_, p.x - pressAt_.x, p.y - pressAt_.y,
                           p.x - lastDrag_.x, p.y - lastDrag_.y, 0, mods});
            lastDrag_ = p;
        }
    }
    return before != hovered_ || wasDragging != dragging_;
}

bool Pointer::Down(Point p, std::uint64_t timeMs, const HitMap& hits, std::vector<PointerEvent>& out,
                   std::uint8_t mods) {
    position_ = p;
    (void)out;
    (void)mods;
    hovered_ = hits.At(p);
    pressed_ = hovered_;
    dragging_ = false;
    pressAt_ = p;
    lastDrag_ = p;
    pendingDouble_ = pressed_ != kNoWidget && pressed_ == lastClickId_ && timeMs - lastClickMs_ <= doubleClickMs;
    if (!pendingDouble_) {
        lastClickId_ = pressed_;
        lastClickMs_ = timeMs;
    }
    return pressed_ != kNoWidget;
}

bool Pointer::Up(Point p, const HitMap& hits, std::vector<PointerEvent>& out, std::uint8_t mods) {
    position_ = p;
    if (pressed_ == kNoWidget) return false;
    const WidgetId id = pressed_;
    hovered_ = hits.At(p);
    if (dragging_) {
        out.push_back({PointerEventKind::DragEnd, id, p, pressAt_, p.x - pressAt_.x, p.y - pressAt_.y, 0, 0, 0, mods});
        lastClickId_ = kNoWidget;
    } else if (hovered_ == id) {
        out.push_back({PointerEventKind::Click, id, p, pressAt_, 0, 0, 0, 0, 0, mods});
        if (pendingDouble_) {
            out.push_back({PointerEventKind::DoubleClick, id, p, pressAt_, 0, 0, 0, 0, 0, mods});
            lastClickId_ = kNoWidget; // a third click starts over
        }
    } else {
        lastClickId_ = kNoWidget; // released elsewhere: cancelled
    }
    pressed_ = kNoWidget;
    dragging_ = false;
    pendingDouble_ = false;
    return true;
}

void Pointer::Wheel(Point p, float steps, const HitMap& hits, std::vector<PointerEvent>& out, std::uint8_t mods) {
    position_ = p;
    const WidgetId id = hits.At(p);
    if (id != kNoWidget && steps != 0.0f) out.push_back({PointerEventKind::Wheel, id, p, p, 0, 0, 0, 0, steps, mods});
}

void Pointer::RightClick(Point p, const HitMap& hits, std::vector<PointerEvent>& out, std::uint8_t mods) {
    position_ = p;
    if (pressed_ != kNoWidget) return;
    const WidgetId id = hits.At(p);
    if (id != kNoWidget) out.push_back({PointerEventKind::RightClick, id, p, p, 0, 0, 0, 0, 0, mods});
}

bool Pointer::Leave() {
    const bool changed = hovered_ != kNoWidget;
    hovered_ = kNoWidget; // a press in progress continues (the window keeps the mouse)
    return changed;
}

ControlState Pointer::StateOf(WidgetId id) const noexcept {
    if (id == kNoWidget) return ControlState::Normal;
    if (pressed_ != kNoWidget) {
        if (pressed_ == id && (dragging_ || hovered_ == id)) return ControlState::Pressed;
        return ControlState::Normal;
    }
    return hovered_ == id ? ControlState::Hover : ControlState::Normal;
}

// --- Value math ----------------------------------------------------------------------

float KnobDragValue(float startValue, float dyPixels, float pixelsPerRange, bool fine) {
    const float range = std::max(1.0f, pixelsPerRange) * (fine ? 10.0f : 1.0f);
    return std::clamp(startValue - dyPixels / range, 0.0f, 1.0f);
}

float FaderCapHeight(const Rect& r, bool vertical) {
    const float across = vertical ? r.w : r.h;
    const float along = vertical ? r.h : r.w;
    return std::round(std::clamp(across * 0.62f, 6.0f, along * 0.4f));
}

float FaderValueAt(float y, const Rect& track, float capHeight) {
    const float travel = track.h - capHeight;
    if (travel <= 0.0f) return 0.0f;
    return std::clamp(1.0f - (y - track.y - capHeight * 0.5f) / travel, 0.0f, 1.0f);
}

float FaderCapCentreY(float value, const Rect& track, float capHeight) {
    const float travel = std::max(0.0f, track.h - capHeight);
    return track.y + capHeight * 0.5f + (1.0f - std::clamp(value, 0.0f, 1.0f)) * travel;
}

float ClampScroll(float offset, float content, float view) {
    return std::clamp(offset, 0.0f, std::max(0.0f, content - view));
}

ScrollGeometry ScrollThumb(const Rect& track, float content, float view, float offset, float minThumb) {
    ScrollGeometry g;
    g.maxOffset = std::max(0.0f, content - view);
    if (g.maxOffset <= 0.0f || track.h <= 0.0f) return g;
    const float thumbH = std::min(track.h, std::max(minThumb, track.h * view / content));
    const float travel = track.h - thumbH;
    const float y = track.y + travel * std::clamp(offset, 0.0f, g.maxOffset) / g.maxOffset;
    g.thumb = {track.x, y, track.w, thumbH};
    return g;
}

float ScrollOffsetFromDrag(float startOffset, float dyPixels, const Rect& track, float content, float view,
                           float minThumb) {
    const ScrollGeometry g = ScrollThumb(track, content, view, startOffset, minThumb);
    const float travel = track.h - g.thumb.h;
    if (g.maxOffset <= 0.0f || travel <= 0.0f) return 0.0f;
    return std::clamp(startOffset + dyPixels * g.maxOffset / travel, 0.0f, g.maxOffset);
}

float MeterPosition(float linearLevel) {
    if (!(linearLevel > 0.0f)) return 0.0f;
    const float db = 20.0f * std::log10(linearLevel);
    const float pos = db <= 0.0f ? (db + 60.0f) / 60.0f * kMeterZeroAt : kMeterZeroAt + db / 6.0f * (1.0f - kMeterZeroAt);
    return std::clamp(pos, 0.0f, 1.0f);
}

float GainDbToFader(float gainDb) {
    const float db = std::clamp(gainDb, -60.0f, 6.0f);
    return db <= 0.0f ? (db + 60.0f) / 60.0f * kMeterZeroAt : kMeterZeroAt + db / 6.0f * (1.0f - kMeterZeroAt);
}

float FaderToGainDb(float value) {
    const float v = std::clamp(value, 0.0f, 1.0f);
    return v <= kMeterZeroAt ? v / kMeterZeroAt * 60.0f - 60.0f : (v - kMeterZeroAt) / (1.0f - kMeterZeroAt) * 6.0f;
}

void PeakHold::Update(float level, float dtSeconds) {
    if (level >= value_) {
        value_ = level;
        held_ = 0.0f;
        return;
    }
    held_ += dtSeconds;
    if (held_ > holdSeconds) {
        value_ = std::max(level, value_ * std::pow(10.0f, -fallDbPerSecond * dtSeconds / 20.0f));
        if (value_ < 1e-4f) value_ = 0.0f;
    }
}

// --- Drawing -----------------------------------------------------------------------

void DrawToggle(Painter& p, Font& font, const Rect& r, std::string_view label, bool on, Color onColor,
                ControlState state, bool enabled, const ControlStyle& s) {
    Color back;
    if (on) {
        back = state == ControlState::Pressed ? Darker(onColor, 0.18f)
                                              : (state == ControlState::Hover ? Lighter(onColor, 0.12f) : onColor);
    } else if (!enabled) {
        back = s.well;
    } else {
        back = state == ControlState::Pressed ? s.wellPressed : (state == ControlState::Hover ? s.wellHover : s.well);
    }
    p.FillRound(r, s.radius, back);
    if (on) {
        // A soft inner glow on the lower half reads as "lit".
        p.FillRoundGradientV(r, s.radius, Lighter(onColor, 0.18f), {onColor.r, onColor.g, onColor.b, 0});
    }
    const float w = font.Measure(label);
    const float x = std::round(r.x + (r.w - w) * 0.5f);
    const float y = std::round(r.y + (r.h - font.LineHeight()) * 0.5f + (state == ControlState::Pressed ? 1.0f : 0.0f));
    font.Draw(p.List(), {x, y}, label, on ? s.textOn : (enabled ? s.textDim : s.textOff));
}

void DrawKnob(Painter& p, Point centre, float radius, float value, bool bipolar, Color color, ControlState state,
              const ControlStyle& s) {
    const float v = std::clamp(value, 0.0f, 1.0f);
    const float ring = std::max(2.0f, std::round(radius * 0.2f));
    p.Arc(centre, radius, ring, kKnobStart, kKnobSweep, state == ControlState::Normal ? s.well : s.wellHover);
    const float valueAngle = kKnobStart + v * kKnobSweep;
    if (bipolar) {
        const float mid = kKnobStart + 0.5f * kKnobSweep;
        const float a = std::min(mid, valueAngle);
        const float b = std::max(mid, valueAngle);
        if (b - a > 0.01f) p.Arc(centre, radius, ring, a, b - a, color);
    } else if (v > 0.001f) {
        p.Arc(centre, radius, ring, kKnobStart, v * kKnobSweep, color);
    }
    const float body = radius - ring - std::max(1.0f, std::round(radius * 0.08f));
    const Color face = state == ControlState::Pressed ? s.facePressed : (state == ControlState::Hover ? s.faceHover : s.face);
    p.Circle(centre, body, face);
    const float c = std::cos(valueAngle);
    const float sn = std::sin(valueAngle);
    p.Line({centre.x + c * body * 0.25f, centre.y + sn * body * 0.25f}, {centre.x + c * body * 0.85f, centre.y + sn * body * 0.85f},
           std::max(1.5f, radius * 0.14f), s.tick);
}

void DrawFader(Painter& p, const Rect& r, float value, Color color, ControlState state, const ControlStyle& s,
               bool vertical) {
    const float v = std::clamp(value, 0.0f, 1.0f);
    const float cap = FaderCapHeight(r, vertical);
    const Color face = state == ControlState::Pressed ? s.facePressed : (state == ControlState::Hover ? s.faceHover : s.face);
    if (vertical) {
        const float slotW = std::max(3.0f, std::round(r.w * 0.16f));
        const Rect slot{std::round(r.x + (r.w - slotW) * 0.5f), r.y, slotW, r.h};
        p.FillRound(slot, slotW * 0.5f, s.well);
        const float cy = FaderCapCentreY(v, r, cap);
        p.FillRound({slot.x, cy, slot.w, slot.Bottom() - cy}, slotW * 0.5f, color);
        const Rect capRect{r.x, std::round(cy - cap * 0.5f), r.w, cap};
        p.Shadow(capRect, s.radius, std::max(2.0f, cap * 0.25f), s.capShadow, std::max(1.0f, cap * 0.08f));
        p.FillRoundGradientV(capRect, s.radius, Lighter(face, 0.08f), Darker(face, 0.12f));
        p.Fill({capRect.x + std::round(capRect.w * 0.2f), std::round(cy - s.lineWidth * 0.5f), std::round(capRect.w * 0.6f),
                s.lineWidth},
               s.tick);
    } else {
        const float slotH = std::max(3.0f, std::round(r.h * 0.16f));
        const Rect slot{r.x, std::round(r.y + (r.h - slotH) * 0.5f), r.w, slotH};
        p.FillRound(slot, slotH * 0.5f, s.well);
        const float travel = std::max(0.0f, r.w - cap);
        const float cx = r.x + cap * 0.5f + v * travel;
        p.FillRound({slot.x, slot.y, cx - slot.x, slot.h}, slotH * 0.5f, color);
        const Rect capRect{std::round(cx - cap * 0.5f), r.y, cap, r.h};
        p.Shadow(capRect, s.radius, std::max(2.0f, cap * 0.25f), s.capShadow, std::max(1.0f, cap * 0.08f));
        p.FillRoundGradientV(capRect, s.radius, Lighter(face, 0.08f), Darker(face, 0.12f));
        p.Fill({std::round(cx - s.lineWidth * 0.5f), capRect.y + std::round(capRect.h * 0.2f), s.lineWidth,
                std::round(capRect.h * 0.6f)},
               s.tick);
    }
}

namespace {
// Colour stops along the meter: green to -18 dB, to yellow at -6 dB, to red at 0 dB.
Color MeterColourAt(float pos, const ControlStyle& s) {
    const float p18 = MeterPosition(std::pow(10.0f, -18.0f / 20.0f));
    const float p6 = MeterPosition(std::pow(10.0f, -6.0f / 20.0f));
    if (pos <= p18) return s.meterLow;
    if (pos <= p6) return Mix(s.meterLow, s.meterMid, (pos - p18) / (p6 - p18));
    if (pos <= kMeterZeroAt) return Mix(s.meterMid, s.meterHigh, (pos - p6) / (kMeterZeroAt - p6));
    return s.meterHigh;
}
} // namespace

void DrawMeter(Painter& p, const Rect& r, float level, float peak, const ControlStyle& s, bool vertical) {
    p.FillRound(r, std::min(s.radius, std::min(r.w, r.h) * 0.5f), s.meterBack);
    const float filled = MeterPosition(level);
    const float p18 = MeterPosition(std::pow(10.0f, -18.0f / 20.0f));
    const float p6 = MeterPosition(std::pow(10.0f, -6.0f / 20.0f));
    const float stops[] = {0.0f, p18, p6, kMeterZeroAt, 1.0f};
    const float len = vertical ? r.h : r.w;
    for (int i = 0; i < 4; ++i) {
        const float a = stops[i];
        const float b = std::min(stops[i + 1], filled);
        if (b <= a) break;
        const Color ca = MeterColourAt(a, s);
        const Color cb = MeterColourAt(b, s);
        if (vertical) {
            const float y0 = r.Bottom() - b * len;
            const float y1 = r.Bottom() - a * len;
            p.FillGradientV({r.x, y0, r.w, y1 - y0}, cb, ca);
        } else {
            const float x0 = r.x + a * len;
            const float x1 = r.x + b * len;
            p.FillGradientH({x0, r.y, x1 - x0, r.h}, ca, cb);
        }
    }
    const float pk = MeterPosition(peak);
    if (pk > 0.0f) {
        const float t = std::max(1.0f, std::round(s.lineWidth * 2.0f));
        const Color c = pk >= kMeterZeroAt ? s.meterHigh : s.meterPeak;
        if (vertical) {
            p.Fill({r.x, std::round(r.Bottom() - pk * len), r.w, t}, c);
        } else {
            p.Fill({std::round(r.x + pk * len - t), r.y, t, r.h}, c);
        }
    }
}

void DrawScrollbar(Painter& p, const Rect& track, float content, float view, float offset, ControlState state,
                   const ControlStyle& s) {
    const ScrollGeometry g = ScrollThumb(track, content, view, offset, track.w * 2.0f);
    if (g.thumb.Empty()) return;
    p.FillRound(track, track.w * 0.5f, s.well);
    const Color c = state == ControlState::Pressed ? s.scrollThumbPressed
                                                   : (state == ControlState::Hover ? s.scrollThumbHover : s.scrollThumb);
    p.FillRound(g.thumb, track.w * 0.5f, c);
}

} // namespace rgsdaw::ui
