#pragma once
// The RGS-DAW application: window, event loop and top-level views.
//
// The loop sleeps in SDL_WaitEvent while nothing changes, so an idle DAW uses
// close to zero CPU. A frame is drawn only when something marked damage, and
// only the damaged area is redrawn. While audio plays, only the meter area is
// redrawn, about 30 times a second.

#include "rgsdaw/audio/AudioDevice.h"
#include "rgsdaw/audio/Engine.h"
#include "rgsdaw/ui/Geometry.h"
#include "rgsdaw/ui/Renderer.h"
#include "rgsdaw/ui/Text.h"

#include <cstdint>
#include <memory>
#include <string>

struct SDL_Window;
union SDL_Event;

namespace rgsdaw::app {

struct AppOptions {
    bool exitAfterFirstFrame = false; // startup benchmark
    bool printStats = false;          // frame counts on exit (tests)
    bool noAudio = false;             // don't connect to an audio server
};

// The M1 project: one track playing a test tone.
struct TrackState {
    std::uint32_t id = 1;
    std::string name = "Track 1";
    float toneHz = 220.0f;
    float gainDb = -6.0f;
    bool muted = false;
};

class DawApp {
public:
    explicit DawApp(AppOptions options);
    ~DawApp();
    DawApp(const DawApp&) = delete;
    DawApp& operator=(const DawApp&) = delete;

    // Returns the process exit code.
    int Run();

private:
    bool Init(std::string& error);
    void StartAudio();
    void HandleEvent(const SDL_Event& event);
    void HandleKey(const SDL_Event& event);
    void UpdateScale();
    void PushGraph();
    void UpdateMeter(double nowSeconds);
    void DamageAll();
    void DrawFrame();

    // Layout, in pixels, recomputed from the window size and scale.
    struct Layout {
        ui::Rect header, track, meter, status;
    };
    Layout ComputeLayout() const;

    AppOptions options_;
    SDL_Window* window_ = nullptr;
    std::unique_ptr<ui::Renderer> renderer_;
    ui::TextSystem text_;
    std::unique_ptr<ui::Font> regular_;
    std::unique_ptr<ui::Font> bold_;
    ui::DisplayList list_;
    ui::DamageTracker damage_;

    audio::Engine engine_;
    std::unique_ptr<audio::AudioDevice> device_;
    std::string audioStatus_ = "Audio off";
    bool audioRunning_ = false;

    TrackState track_;
    float meterLeft_ = 0.0f;  // displayed level, linear, with fall-off
    float meterRight_ = 0.0f;
    double lastMeterTime_ = 0.0;

    int pixelWidth_ = 0;
    int pixelHeight_ = 0;
    float scale_ = 1.0f;
    bool running_ = true;
    std::uint64_t framesDrawn_ = 0;
};

} // namespace rgsdaw::app
