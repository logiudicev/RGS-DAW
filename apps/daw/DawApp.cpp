#include "DawApp.h"

#include "Theme.h"

#include "rgsdaw/core/Version.h"

#include <SDL3/SDL.h>

#include <cmath>
#include <cstdio>
#include <filesystem>

namespace rgsdaw::app {

namespace {

std::filesystem::path AssetsDir() {
    const char* base = SDL_GetBasePath(); // folder of the executable, owned by SDL
    return std::filesystem::path(base != nullptr ? base : "") / "assets";
}

} // namespace

DawApp::DawApp(AppOptions options) : options_(options) {}

DawApp::~DawApp() {
    regular_.reset();
    bold_.reset();
    renderer_.reset();
    if (window_ != nullptr) {
        SDL_DestroyWindow(window_);
    }
    SDL_Quit();
}

bool DawApp::Init(std::string& error) {
    SDL_SetAppMetadata("RGS-DAW", "0.0.1", "com.squashedbuggames.rgsdaw");
    if (!SDL_Init(SDL_INIT_VIDEO)) {
        error = std::string("SDL_Init failed: ") + SDL_GetError();
        return false;
    }
    window_ = SDL_CreateWindow(std::string(core::VersionString()).c_str(), 1280, 720,
                               SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY | SDL_WINDOW_HIDDEN);
    if (window_ == nullptr) {
        error = std::string("cannot create window: ") + SDL_GetError();
        return false;
    }
    renderer_ = ui::Renderer::CreateForWindow(window_, error);
    if (!renderer_) {
        return false;
    }
    const auto fonts = AssetsDir() / "fonts";
    regular_ = text_.LoadFont(fonts / "Inter-Regular.ttf", error);
    bold_ = text_.LoadFont(fonts / "Inter-SemiBold.ttf", error);
    if (!regular_ || !bold_) {
        return false;
    }
    UpdateScale();
    SDL_ShowWindow(window_);
    return true;
}

void DawApp::UpdateScale() {
    SDL_GetWindowSizeInPixels(window_, &pixelWidth_, &pixelHeight_);
    const float scale = SDL_GetWindowDisplayScale(window_);
    scale_ = scale > 0.0f ? scale : 1.0f;
    damage_.AddAll(static_cast<float>(pixelWidth_), static_cast<float>(pixelHeight_));
}

void DawApp::HandleEvent(const SDL_Event& event) {
    switch (event.type) {
    case SDL_EVENT_QUIT:
    case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
        running_ = false;
        break;
    case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
    case SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED:
        UpdateScale();
        break;
    case SDL_EVENT_WINDOW_EXPOSED:
        damage_.AddAll(static_cast<float>(pixelWidth_), static_cast<float>(pixelHeight_));
        break;
    default:
        break;
    }
}

void DawApp::DrawFrame() {
    const float s = scale_;
    const float w = static_cast<float>(pixelWidth_);
    const float h = static_cast<float>(pixelHeight_);
    const ui::Point white = text_.Atlas().WhiteUv();
    regular_->SetPixelSize(theme::kFontSize * s);
    bold_->SetPixelSize(theme::kTitleFontSize * s);

    list_.Clear();
    list_.AddRect({0, 0, w, h}, theme::kBackground, white);

    // Header bar: app name and project name.
    const float headerH = std::round(theme::kHeaderHeight * s);
    list_.AddRect({0, 0, w, headerH}, theme::kPanel, white);
    list_.AddRect({0, headerH - s, w, s}, theme::kBorder, white);
    const float pad = std::round(theme::kPadding * s);
    const float titleY = std::round((headerH - bold_->LineHeight()) * 0.5f);
    const float nameW = bold_->Draw(list_, {pad, titleY}, "RGS-DAW", theme::kAccent);
    regular_->Draw(list_, {pad + nameW + pad, std::round((headerH - regular_->LineHeight()) * 0.5f)},
                   "Untitled project", theme::kText);

    // Empty-project message in the middle.
    const char* empty = "Empty project";
    const float emptyW = regular_->Measure(empty);
    regular_->Draw(list_, {std::round((w - emptyW) * 0.5f), std::round(h * 0.45f)}, empty, theme::kTextDim);

    // Status bar.
    const float statusH = std::round(theme::kStatusHeight * s);
    list_.AddRect({0, h - statusH, w, statusH}, theme::kPanel, white);
    list_.AddRect({0, h - statusH, w, s}, theme::kBorder, white);
    char status[160];
    std::snprintf(status, sizeof(status), "%s   |   GPU: %s   |   scale %.0f%%",
                  std::string(core::VersionString()).c_str(), renderer_->DriverName().c_str(), static_cast<double>(s * 100.0f));
    regular_->Draw(list_, {pad, h - statusH + std::round((statusH - regular_->LineHeight()) * 0.5f)}, status,
                   theme::kTextDim);

    if (renderer_->Render(list_, text_.Atlas(), damage_.Bounds(), pixelWidth_, pixelHeight_)) {
        ++framesDrawn_;
    }
    damage_.Clear();
}

int DawApp::Run() {
    std::string error;
    if (!Init(error)) {
        std::fprintf(stderr, "RGS-DAW: %s\n", error.c_str());
        return 1;
    }

    while (running_) {
        if (damage_.Empty()) {
            SDL_Event event;
            if (!SDL_WaitEvent(&event)) { // sleeps until something happens
                break;
            }
            HandleEvent(event);
        }
        SDL_Event event;
        while (SDL_PollEvent(&event)) {
            HandleEvent(event);
        }
        if (!running_) {
            break;
        }
        if (!damage_.Empty()) {
            DrawFrame();
            if (options_.exitAfterFirstFrame && framesDrawn_ > 0) {
                std::printf("FIRST_FRAME\n");
                std::fflush(stdout);
                running_ = false;
            }
        }
    }

    if (options_.printStats) {
        std::printf("frames drawn: %llu\n", static_cast<unsigned long long>(framesDrawn_));
    }
    return 0;
}

} // namespace rgsdaw::app
