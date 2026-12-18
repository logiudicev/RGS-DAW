#pragma once
// The Mixer fader's travel: -60 dB at the bottom, 0 dB at 90%, +6 dB at the
// top. Automation clips store fader positions, so a volume clip sounds just
// as dragging the fader would. (ui::FaderToGainDb draws the same law; a unit
// test holds the two together.)

#include <algorithm>

namespace rgsdaw::model {

inline constexpr float kFaderZeroDbAt = 0.9f;

inline float FaderPositionToDb(float position) {
    const float v = std::clamp(position, 0.0f, 1.0f);
    return v <= kFaderZeroDbAt ? v / kFaderZeroDbAt * 60.0f - 60.0f : (v - kFaderZeroDbAt) / (1.0f - kFaderZeroDbAt) * 6.0f;
}

inline float DbToFaderPosition(float gainDb) {
    const float db = std::clamp(gainDb, -60.0f, 6.0f);
    return db <= 0.0f ? (db + 60.0f) / 60.0f * kFaderZeroDbAt : kFaderZeroDbAt + db / 6.0f * (1.0f - kFaderZeroDbAt);
}

// Pan knob: 0 = hard left, 0.5 = centre, 1 = hard right.
inline float PanPositionToPan(float position) { return std::clamp(position, 0.0f, 1.0f) * 2.0f - 1.0f; }
inline float PanToPanPosition(float pan) { return (std::clamp(pan, -1.0f, 1.0f) + 1.0f) * 0.5f; }

} // namespace rgsdaw::model
