#pragma once
// The RGS-DAW application: window, event loop and top-level views.
//
// The loop sleeps in SDL_WaitEvent while nothing changes, so an idle DAW uses
// close to zero CPU. A frame is drawn only when something marked damage.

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
    void HandleEvent(const SDL_Event& event);
    void UpdateScale();
    void DrawFrame();

    AppOptions options_;
    SDL_Window* window_ = nullptr;
    std::unique_ptr<ui::Renderer> renderer_;
    ui::TextSystem text_;
    std::unique_ptr<ui::Font> regular_;
    std::unique_ptr<ui::Font> bold_;
    ui::DisplayList list_;
    ui::DamageTracker damage_;

    int pixelWidth_ = 0;
    int pixelHeight_ = 0;
    float scale_ = 1.0f;
    bool running_ = true;
    std::uint64_t framesDrawn_ = 0;
};

} // namespace rgsdaw::app
