// The test synths' editor on Linux: an X11 child window of the host's
// editor window, painted teal with the plugin's name, like the Win32 and
// Cocoa views. It runs on a thread of its own with its own connection to the
// X server, so it never shares the host's (SDL's) Display between threads.
// The host's window and ours are both server-side, so a child of another
// connection's window is fine.

#include "TestPluginWindow.h"

#include <X11/Xlib.h>
#include <X11/Xutil.h>

#include <poll.h>
#include <unistd.h>

#include <cstdint>
#include <cstring>
#include <future>
#include <memory>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace rgsdaw_test {

namespace {

struct X11View {
    std::thread thread;
    int wake[2] = {-1, -1}; // commands to the thread: 's' show, 'h' hide, 'q' quit
};

void Paint(Display* dpy, Window win, GC gc, XFontStruct* font, const std::vector<std::string>& lines) {
    XWindowAttributes attrs{};
    XGetWindowAttributes(dpy, win, &attrs);
    XSetForeground(dpy, gc, 0x187874); // RGB(24, 120, 116), as the other views
    XFillRectangle(dpy, win, gc, 0, 0, static_cast<unsigned>(attrs.width), static_cast<unsigned>(attrs.height));
    XSetForeground(dpy, gc, 0xFFFFFF);
    if (font == nullptr) return;
    const int lineH = font->ascent + font->descent + 4;
    int y = (attrs.height - lineH * static_cast<int>(lines.size())) / 2 + font->ascent;
    for (const std::string& line : lines) {
        const int w = XTextWidth(font, line.c_str(), static_cast<int>(line.size()));
        XDrawString(dpy, win, gc, (attrs.width - w) / 2, y, line.c_str(), static_cast<int>(line.size()));
        y += lineH;
    }
}

void Run(Window parent, std::string text, int commands, std::promise<bool> ready) {
    Display* dpy = XOpenDisplay(nullptr);
    if (dpy == nullptr) {
        ready.set_value(false);
        return;
    }
    const int screen = DefaultScreen(dpy);
    const Window win = XCreateSimpleWindow(dpy, parent, 0, 0, kViewWidth, kViewHeight, 0, 0, 0x187874);
    XSelectInput(dpy, win, ExposureMask | StructureNotifyMask);
    XStoreName(dpy, win, "RGS test plugin view");
    GC gc = XCreateGC(dpy, win, 0, nullptr);
    XFontStruct* font = XLoadQueryFont(dpy, "fixed");
    if (font != nullptr) XSetFont(dpy, gc, font->fid);
    (void)screen;
    std::vector<std::string> lines;
    std::istringstream in(text);
    for (std::string line; std::getline(in, line);) lines.push_back(line);
    XMapWindow(dpy, win);
    XFlush(dpy);
    ready.set_value(true);

    bool quit = false;
    while (!quit) {
        while (XPending(dpy) > 0) {
            XEvent ev;
            XNextEvent(dpy, &ev);
            if (ev.type == Expose && ev.xexpose.count == 0) Paint(dpy, win, gc, font, lines);
            if (ev.type == DestroyNotify && ev.xdestroywindow.window == win) quit = true; // the host's window went first
        }
        XFlush(dpy);
        if (quit) break;
        pollfd fds[2] = {{ConnectionNumber(dpy), POLLIN, 0}, {commands, POLLIN, 0}};
        if (poll(fds, 2, 250) < 0) continue;
        if ((fds[1].revents & POLLIN) != 0) {
            char c = 0;
            if (read(commands, &c, 1) == 1) {
                if (c == 's') XMapWindow(dpy, win);
                if (c == 'h') XUnmapWindow(dpy, win);
                if (c == 'q') quit = true;
            }
        }
    }
    if (font != nullptr) XFreeFont(dpy, font);
    XFreeGC(dpy, gc);
    XDestroyWindow(dpy, win); // harmless if the server already destroyed it with its parent
    XSync(dpy, False);
    XCloseDisplay(dpy);
}

} // namespace

void* CreateTestView(void* parent, const char* text) {
    auto view = std::make_unique<X11View>();
    if (pipe(view->wake) != 0) return nullptr;
    std::promise<bool> ready;
    std::future<bool> started = ready.get_future();
    const auto parentWindow = static_cast<Window>(reinterpret_cast<std::uintptr_t>(parent));
    view->thread = std::thread(Run, parentWindow, std::string(text), view->wake[0], std::move(ready));
    if (!started.get()) {
        view->thread.join();
        close(view->wake[0]);
        close(view->wake[1]);
        return nullptr;
    }
    return view.release();
}

void DestroyTestView(void* handle) {
    if (handle == nullptr) return;
    auto* view = static_cast<X11View*>(handle);
    const char q = 'q';
    if (write(view->wake[1], &q, 1) != 1) {
        // The thread checks its window anyway; joining still ends it.
    }
    view->thread.join();
    close(view->wake[0]);
    close(view->wake[1]);
    delete view;
}

void ShowTestView(void* handle, bool show) {
    if (handle == nullptr) return;
    auto* view = static_cast<X11View*>(handle);
    const char c = show ? 's' : 'h';
    if (write(view->wake[1], &c, 1) != 1) {
        // Nothing to do: the view just keeps its current state.
    }
}

} // namespace rgsdaw_test
