#pragma once
// The test synths' editor: a painted child view showing the plugin's name, so
// a host's editor path can be seen and tested. Win32 child window on Windows
// (native and the Wine bridge), NSView on macOS (TestPluginWindow_mac.mm),
// X11 child window on Linux (TestPluginWindow_x11.cpp).

#define RGSDAW_TEST_HAS_EDITOR 1

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace rgsdaw_test {

inline constexpr int kViewWidth = 360;
inline constexpr int kViewHeight = 160;

#if defined(_WIN32)
inline constexpr const char* kPlatformLabel = "Windows";
#elif defined(__APPLE__)
inline constexpr const char* kPlatformLabel = "macOS";
#else
inline constexpr const char* kPlatformLabel = "Linux";
#endif

// The editor view API (inline below on Windows):
//   void* CreateTestView(void* parent, const char* text)  a child of parent
//         (an HWND, an NSView*, or an X11 window id) showing text; nullptr on failure
//   void DestroyTestView(void* view);  void ShowTestView(void* view, bool show)
#if !defined(_WIN32)
void* CreateTestView(void* parent, const char* text);
void DestroyTestView(void* view);
void ShowTestView(void* view, bool show);
#endif

#if defined(_WIN32)
inline LRESULT CALLBACK TestViewProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_PAINT) {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps);
        RECT r;
        GetClientRect(hwnd, &r);
        HBRUSH bg = CreateSolidBrush(RGB(24, 120, 116));
        FillRect(dc, &r, bg);
        DeleteObject(bg);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, RGB(255, 255, 255));
        char text[256] = {};
        GetWindowTextA(hwnd, text, sizeof(text));
        DrawTextA(dc, text, -1, &r, DT_CENTER | DT_VCENTER | DT_WORDBREAK);
        EndPaint(hwnd, &ps);
        return 0;
    }
    return DefWindowProcA(hwnd, msg, wp, lp);
}

inline void* CreateTestView(void* parent, const char* text) {
    static const bool registered = [] {
        WNDCLASSA wc{};
        wc.lpfnWndProc = TestViewProc;
        wc.hInstance = GetModuleHandleA(nullptr);
        wc.hCursor = LoadCursorA(nullptr, reinterpret_cast<LPCSTR>(IDC_ARROW));
        wc.lpszClassName = "RgsDawTestPluginView";
        return RegisterClassA(&wc) != 0;
    }();
    if (!registered) return nullptr;
    return CreateWindowExA(0, "RgsDawTestPluginView", text, WS_CHILD | WS_VISIBLE, 0, 0, kViewWidth, kViewHeight,
                           static_cast<HWND>(parent), nullptr, GetModuleHandleA(nullptr), nullptr);
}

inline void DestroyTestView(void* view) {
    if (view != nullptr) DestroyWindow(static_cast<HWND>(view));
}

inline void ShowTestView(void* view, bool show) { ShowWindow(static_cast<HWND>(view), show ? SW_SHOW : SW_HIDE); }
#endif

} // namespace rgsdaw_test
