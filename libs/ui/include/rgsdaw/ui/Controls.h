#pragma once
// Mouse interaction and reusable controls.
//
//   HitMap    - the clickable regions of the last drawn frame, topmost last.
//   Pointer   - turns mouse moves, presses, releases and wheel steps into
//               hover/pressed state and events (click, double click, drag,
//               wheel) for the region under the mouse.
//   Value math - knob drag, fader position, scrollbar geometry, peak hold.
//   Draw*     - toggle button, knob, fader, meter and scrollbar, with hover
//               and pressed looks. Colours come from a ControlStyle that the
//               app fills from its skin; nothing here picks a colour.
//
// All coordinates are physical pixels. Callers pass sizes already multiplied
// by the UI scale, so hit areas follow the zoom with the drawing.

#include "rgsdaw/ui/Geometry.h"
#include "rgsdaw/ui/Painter.h"
#include "rgsdaw/ui/Text.h"

#include <cstdint>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

namespace rgsdaw::ui {

using WidgetId = std::uint64_t;
inline constexpr WidgetId kNoWidget = 0;

// Builds a widget id from a kind and up to two numbers (e.g. track id, step).
constexpr WidgetId MakeWidgetId(std::uint32_t kind, std::uint32_t a = 0, std::uint32_t b = 0) {
    return (WidgetId{kind} << 48) ^ (WidgetId{a} << 24) ^ WidgetId{b} ^ (WidgetId{1} << 63);
}

class HitMap {
public:
    void Clear() { regions_.clear(); }
    void Add(WidgetId id, const Rect& r) {
        if (id != kNoWidget && !r.Empty()) regions_.push_back({id, r});
    }
    // Topmost region containing p (the one added last), or kNoWidget.
    WidgetId At(Point p) const;
    std::optional<Rect> RectOf(WidgetId id) const;
    std::size_t Size() const noexcept { return regions_.size(); }

private:
    std::vector<std::pair<WidgetId, Rect>> regions_;
};

enum class ControlState : std::uint8_t { Normal, Hover, Pressed };

enum class PointerEventKind : std::uint8_t { Click, DoubleClick, DragStart, Drag, DragEnd, Wheel, RightClick };

struct PointerEvent {
    PointerEventKind kind = PointerEventKind::Click;
    WidgetId id = kNoWidget;
    Point position;        // where the mouse is now
    Point start;           // where the press began
    float dx = 0, dy = 0;  // movement since the press (Drag) or since the last drag event (step)
    float stepX = 0, stepY = 0;
    float wheel = 0;       // wheel steps, positive away from the user (Wheel)
    std::uint8_t mods = 0; // modifier bits as the app defines them
};

class Pointer {
public:
    // Pixels the mouse must move while pressed before a press becomes a drag.
    float dragThreshold = 3.0f;
    // Two clicks on the same widget within this time make a double click.
    std::uint64_t doubleClickMs = 400;

    // Each returns true if the hovered or pressed widget changed (redraw).
    bool Move(Point p, const HitMap& hits, std::vector<PointerEvent>& out, std::uint8_t mods = 0);
    bool Down(Point p, std::uint64_t timeMs, const HitMap& hits, std::vector<PointerEvent>& out, std::uint8_t mods = 0);
    bool Up(Point p, const HitMap& hits, std::vector<PointerEvent>& out, std::uint8_t mods = 0);
    void Wheel(Point p, float steps, const HitMap& hits, std::vector<PointerEvent>& out, std::uint8_t mods = 0);
    // A right-button press: goes straight to the widget under the mouse (FL
    // Studio deletes with it). Ignored while the left button is held.
    void RightClick(Point p, const HitMap& hits, std::vector<PointerEvent>& out, std::uint8_t mods = 0);
    // The mouse left the window.
    bool Leave();

    WidgetId Hovered() const noexcept { return hovered_; }
    Point Position() const noexcept { return position_; } // where the mouse last was
    WidgetId Pressed() const noexcept { return pressed_; }
    bool Dragging() const noexcept { return dragging_; }
    // Pressed only while the mouse is still over the pressed widget, or while
    // dragging it; hover only when nothing is pressed.
    ControlState StateOf(WidgetId id) const noexcept;

private:
    WidgetId hovered_ = kNoWidget;
    WidgetId pressed_ = kNoWidget;
    bool dragging_ = false;
    Point pressAt_;
    Point lastDrag_;
    Point position_;
    WidgetId lastClickId_ = kNoWidget;
    std::uint64_t lastClickMs_ = 0;
    bool pendingDouble_ = false;
};

// --- Value math (all values normalised 0..1) ------------------------------------

// Knob: dragging up raises the value. `pixelsPerRange` is the drag distance for
// the full range; `fine` (e.g. Shift held) moves ten times slower.
float KnobDragValue(float startValue, float dyPixels, float pixelsPerRange, bool fine = false);
// Fader: the value where the cap's centre would sit for a mouse at y.
float FaderValueAt(float y, const Rect& track, float capHeight);
float FaderCapCentreY(float value, const Rect& track, float capHeight);
// The cap size DrawFader uses: along the travel, for a fader drawn in r.
float FaderCapHeight(const Rect& r, bool vertical = true);

struct ScrollGeometry {
    Rect thumb;
    float maxOffset = 0; // content - view, at least 0
};
ScrollGeometry ScrollThumb(const Rect& track, float content, float view, float offset, float minThumb);
// New offset after dragging the thumb by dy pixels from startOffset.
float ScrollOffsetFromDrag(float startOffset, float dyPixels, const Rect& track, float content, float view,
                           float minThumb);
float ClampScroll(float offset, float content, float view);

// Meter level as a 0..1 position: -60 dB at 0, 0 dB at kMeterZeroAt, +6 dB at 1.
inline constexpr float kMeterZeroAt = 0.9f;
float MeterPosition(float linearLevel);

// Fader law for gain from -60 dB (bottom) to +6 dB (top), with 0 dB at the
// same height as 0 dB on a meter, so faders and meters line up.
float GainDbToFader(float gainDb);
float FaderToGainDb(float value);

// A peak value that holds for `holdSeconds`, then falls at `fallDbPerSecond`.
class PeakHold {
public:
    float holdSeconds = 1.5f;
    float fallDbPerSecond = 24.0f;
    void Update(float level, float dtSeconds);
    float Value() const noexcept { return value_; }
    void Reset() noexcept { value_ = 0.0f; held_ = 0.0f; }

private:
    float value_ = 0.0f;
    float held_ = 0.0f;
};

// --- Drawing ---------------------------------------------------------------------

// Colours for controls, filled by the app from its skin.
struct ControlStyle {
    Color well, wellHover, wellPressed;   // button and track backgrounds
    Color face, faceHover, facePressed;   // knob body, fader cap
    Color textOn, textDim, textOff;       // label on a lit button, label on an unlit one, disabled
    Color tick;                           // pointers, grip lines, centre marks
    Color meterLow, meterMid, meterHigh, meterPeak, meterBack;
    Color scrollThumb, scrollThumbHover, scrollThumbPressed;
    Color capShadow{0, 0, 0, 120};        // under fader caps
    float radius = 4.0f;                  // button corner radius, already scaled
    float lineWidth = 1.0f;               // already scaled
};

// A button that is lit (filled with `onColor`) when on.
void DrawToggle(Painter& p, Font& font, const Rect& r, std::string_view label, bool on, Color onColor,
                ControlState state, bool enabled, const ControlStyle& s);
// A round knob: 270 degree track, value arc in `color` (from the bottom-left,
// or from the top when bipolar), and a pointer.
void DrawKnob(Painter& p, Point centre, float radius, float value, bool bipolar, Color color, ControlState state,
              const ControlStyle& s);
// A fader along the long side of r; vertical faders rise from the bottom.
void DrawFader(Painter& p, const Rect& r, float value, Color color, ControlState state, const ControlStyle& s,
               bool vertical = true);
// A meter: green to yellow to red gradient up to `level`, a peak hold line.
// Levels are linear amplitude. Vertical meters fill from the bottom.
void DrawMeter(Painter& p, const Rect& r, float level, float peak, const ControlStyle& s, bool vertical = true);
// A vertical scrollbar; draws nothing when everything fits.
void DrawScrollbar(Painter& p, const Rect& track, float content, float view, float offset, ControlState state,
                   const ControlStyle& s);

} // namespace rgsdaw::ui
