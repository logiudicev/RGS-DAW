#pragma once
// The test synths' editor on Windows: a painted Win32 child window showing
// the plugin's name, so the bridge's editor path can be seen and tested.
// (The Linux test plugins have no editor.)

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <cstring>

namespace rgsdaw_test {

inline constexpr int kViewWidth = 360;
inline constexpr int kViewHeight = 160;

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

// A child of `parent` showing `text`.
inline HWND CreateTestView(HWND parent, const char* text) {
    static const bool registered = [] {
        WNDCLASSA wc{};
        wc.lpfnWndProc = TestViewProc;
        wc.hInstance = GetModuleHandleA(nullptr);
        wc.hCursor = LoadCursorA(nullptr, reinterpret_cast<LPCSTR>(IDC_ARROW));
        wc.lpszClassName = "RgsDawTestPluginView";
        return RegisterClassA(&wc) != 0;
    }();
    if (!registered) return nullptr;
    return CreateWindowExA(0, "RgsDawTestPluginView", text, WS_CHILD | WS_VISIBLE, 0, 0, kViewWidth, kViewHeight, parent,
                           nullptr, GetModuleHandleA(nullptr), nullptr);
}

} // namespace rgsdaw_test
#endif
