// Integration tests for the Windows plugin bridge: the real plughost-win under
// the pinned Wine, loading Windows builds (MinGW) of the test plugins, with
// the same shared memory and protocol as Linux plugins.
//
// Built only when the bridge is (cmake/WineBridge.cmake). The Wine prefix is
// made once in the build folder and reused, because making one takes seconds.

#include "rgsdaw/plugins/PluginHosts.h"
#include "rgsdaw/plugins/RemotePlugin.h"
#include "rgsdaw/plugins/Scanner.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <csignal>
#include <filesystem>
#include <thread>
#include <vector>

#if RGSDAW_TEST_HAVE_X11
#include <X11/Xlib.h>
#endif

using namespace rgsdaw::plugins;
namespace fs = std::filesystem;
using namespace std::chrono_literals;

namespace {

const fs::path kWinDir = RGSDAW_WIN_TEST_PLUGIN_DIR;
const std::string kWinClap = (kWinDir / "rgsdaw-test-plugins-win.clap").string();
const std::string kWinVst3 = (kWinDir / "rgsdaw-test-vst3-win.vst3").string();
const std::string kLinuxClap = std::string(RGSDAW_TEST_PLUGIN_DIR) + "/good/rgsdaw-test-plugins.clap";

PluginHosts Hosts() {
    PluginHosts h;
    h.native = RGSDAW_PLUGHOST;
    h.bridge = RGSDAW_PLUGHOST_WIN;
    h.wine = DefaultPluginHosts(fs::path(RGSDAW_PLUGHOST).parent_path()).wine;
    h.winePrefix = RGSDAW_WINE_TEST_PREFIX;
    return h;
}

// Every test needs the prefix; the first call makes it (or reports why not).
bool PrefixReady() {
    static const std::string error = PrepareWinePrefix(Hosts(), 180000);
    if (!error.empty()) MESSAGE("Wine prefix: " << error);
    return error.empty();
}

template <class Pred>
bool WaitFor(Pred pred, std::chrono::milliseconds timeout) {
    const auto end = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < end) {
        if (pred()) return true;
        std::this_thread::sleep_for(2ms);
    }
    return pred();
}

std::shared_ptr<RemotePlugin> LaunchRunning(const std::string& file, const char* id, std::uint32_t maxFrames = 256) {
    LaunchInfo info{Hosts(), file, id, 48000.0, maxFrames, {}};
    std::string error;
    auto plugin = RemotePlugin::Launch(info, [] {}, error);
    REQUIRE_MESSAGE(plugin != nullptr, error);
    REQUIRE(WaitFor([&] { return plugin->GetState() != RemotePlugin::State::Starting; }, 20s));
    REQUIRE_MESSAGE(plugin->GetState() == RemotePlugin::State::Running, plugin->Message());
    return plugin;
}

float Peak(const std::vector<float>& s, std::size_t from, std::size_t to) {
    float p = 0.0f;
    for (std::size_t i = from; i < std::min(to, s.size()); ++i) p = std::max(p, std::fabs(s[i]));
    return p;
}

double Hz(const std::vector<float>& s, std::size_t from, std::size_t to) {
    int crossings = 0;
    for (std::size_t i = from + 1; i < to; ++i) crossings += (s[i - 1] < 0.0f && s[i] >= 0.0f) ? 1 : 0;
    return crossings * 48000.0 / static_cast<double>(to - from);
}

// One A4 at velocity 0.8 from frame 1000 to 6000, block by block.
std::vector<float> PlayNote(RemotePlugin& plugin, std::uint32_t frames = 256) {
    using rgsdaw::audio::NoteEvent;
    using rgsdaw::audio::NoteEventKind;
    std::vector<float> all, l(frames), r(frames);
    for (std::uint32_t b = 0; b < 40; ++b) {
        const std::uint64_t start = std::uint64_t{b} * frames;
        std::vector<NoteEvent> ev;
        if (1000 >= start && 1000 < start + frames) ev.push_back({static_cast<std::uint32_t>(1000 - start), NoteEventKind::On, 69, 0.8f});
        if (6000 >= start && 6000 < start + frames) ev.push_back({static_cast<std::uint32_t>(6000 - start), NoteEventKind::Off, 69, 0.0f});
        plugin.Render(ev.data(), static_cast<std::uint32_t>(ev.size()), l.data(), r.data(), frames);
        all.insert(all.end(), l.begin(), l.end());
        if (!WaitFor([&] { return plugin.AllSentBlocksDone(); }, 2s)) break;
    }
    return all;
}

void CheckNote(const std::vector<float>& out, float level, std::uint32_t frames = 256) {
    const std::size_t on = 1000 + frames, off = 6000 + frames; // one block late, as with Linux plugins
    CHECK(Peak(out, 0, on) == 0.0f);
    CHECK(Peak(out, on + 100, off - 100) == doctest::Approx(level).epsilon(0.02));
    CHECK(Hz(out, on + 100, off - 100) == doctest::Approx(440.0).epsilon(0.03));
    CHECK(Peak(out, off + 500, out.size()) == 0.0f);
}

// The gain plugin halves its input, one block late.
void CheckGain(RemotePlugin& plugin) {
    constexpr std::size_t kFrames = 256;
    std::vector<float> l(kFrames), r(kFrames), prevL(kFrames);
    bool allMatch = true;
    for (int block = 0; block < 50; ++block) {
        for (std::size_t i = 0; i < kFrames; ++i) l[i] = r[i] = 0.001f * static_cast<float>(block) + 0.0001f * static_cast<float>(i);
        const std::vector<float> dry = l;
        plugin.Process(l.data(), r.data(), kFrames);
        if (block > 0) {
            for (std::size_t i = 0; i < kFrames; ++i) allMatch = allMatch && std::fabs(l[i] - prevL[i] * 0.5f) < 1e-7f;
        }
        prevL = dry;
        REQUIRE(WaitFor([&] { return plugin.AllSentBlocksDone(); }, 2s));
    }
    CHECK(allMatch);
    CHECK(plugin.LateBlocks() == 0);
}

#if RGSDAW_TEST_HAVE_X11
// The plugin windows on the X display, as a user would see them: top-level,
// mapped, with this title. (Wine shows Win32 windows as X11 windows.)
std::vector<Window> VisibleWindows(Display* d, const std::string& title) {
    std::vector<Window> out;
    Window root = 0, parent = 0, *children = nullptr;
    unsigned int n = 0;
    if (XQueryTree(d, DefaultRootWindow(d), &root, &parent, &children, &n) == 0) return out;
    for (unsigned int i = 0; i < n; ++i) {
        XWindowAttributes a{};
        char* name = nullptr;
        if (XGetWindowAttributes(d, children[i], &a) != 0 && a.map_state == IsViewable &&
            XFetchName(d, children[i], &name) != 0 && name != nullptr) {
            if (title == name) out.push_back(children[i]);
            XFree(name);
        }
    }
    if (children != nullptr) XFree(children);
    return out;
}

// What a window manager sends when the window's close button is clicked.
void SendClose(Display* d, Window w) {
    XEvent e{};
    e.xclient.type = ClientMessage;
    e.xclient.window = w;
    e.xclient.message_type = XInternAtom(d, "WM_PROTOCOLS", False);
    e.xclient.format = 32;
    e.xclient.data.l[0] = static_cast<long>(XInternAtom(d, "WM_DELETE_WINDOW", False));
    e.xclient.data.l[1] = CurrentTime;
    XSendEvent(d, w, False, NoEventMask, &e);
    XFlush(d);
}

// Opens the plugin's window through the DAW's API, finds it on screen,
// closes it as a user would, and checks the DAW hears about each step.
void CheckWindowOpensAndCloses(const std::string& file, const char* id, const std::string& title) {
    Display* d = XOpenDisplay(nullptr);
    if (d == nullptr) {
        MESSAGE("no X display: the window itself isn't checked");
        return;
    }
    std::atomic<int> changes{0};
    LaunchInfo info{Hosts(), file, id, 48000.0, 256, {}};
    std::string error;
    auto plugin = RemotePlugin::Launch(info, [&] { ++changes; }, error);
    REQUIRE_MESSAGE(plugin != nullptr, error);
    REQUIRE(WaitFor([&] { return plugin->GetState() == RemotePlugin::State::Running; }, 20s));

    int before = changes.load();
    plugin->ShowEditor();
    REQUIRE(WaitFor([&] { return changes.load() > before; }, 10s));
    CHECK(plugin->Message() == "window shown");
    std::vector<Window> shown;
    CHECK(WaitFor([&] { return !(shown = VisibleWindows(d, title)).empty(); }, 10s));
    REQUIRE(shown.size() == 1);
    XWindowAttributes a{};
    XGetWindowAttributes(d, shown[0], &a);
    CHECK(a.width == 360); // the plugin's own size
    CHECK(a.height == 160);

    before = changes.load();
    SendClose(d, shown[0]);
    REQUIRE(WaitFor([&] { return changes.load() > before; }, 10s));
    CHECK(plugin->Message() == "window closed");
    CHECK(WaitFor([&] { return VisibleWindows(d, title).empty(); }, 10s));
    CHECK(plugin->GetState() == RemotePlugin::State::Running); // audio carries on

    // And it opens again.
    before = changes.load();
    plugin->ShowEditor();
    REQUIRE(WaitFor([&] { return changes.load() > before; }, 10s));
    CHECK(WaitFor([&] { return VisibleWindows(d, title).size() == 1; }, 10s));
    plugin.reset(); // shutting the host down takes its window with it
    CHECK(WaitFor([&] { return VisibleWindows(d, title).empty(); }, 10s));
    XCloseDisplay(d);
}
#endif

} // namespace

TEST_SUITE("plugins/WindowsBridge") {

TEST_CASE("Windows plugins are told apart from Linux ones, and run through Wine") {
    CHECK(IsWindowsPlugin(kWinClap));
    CHECK(IsWindowsPlugin(kWinVst3));
    CHECK_FALSE(IsWindowsPlugin(kLinuxClap));
    CHECK_FALSE(IsWindowsPlugin(std::string(RGSDAW_TEST_PLUGIN_DIR) + "/good/rgsdaw-test-vst3.vst3"));
    CHECK(std::string(FormatOf(kWinClap)) == "CLAP Win");
    CHECK(std::string(FormatOf(kWinVst3)) == "VST3 Win");

    const HostCommand win = HostCommandFor(Hosts(), kWinClap, {"--scan", kWinClap});
    REQUIRE(win.error.empty());
    REQUIRE(win.argv.size() == 4);
    CHECK(win.argv[0] == Hosts().wine);
    CHECK(win.argv[1] == RGSDAW_PLUGHOST_WIN);
    CHECK(std::find(win.env.begin(), win.env.end(), "WINEPREFIX=" + std::string(RGSDAW_WINE_TEST_PREFIX)) != win.env.end());
    const HostCommand linux = HostCommandFor(Hosts(), kLinuxClap, {"--scan", kLinuxClap});
    CHECK(linux.argv.front() == RGSDAW_PLUGHOST);
    CHECK(linux.env.empty());
    // Without the bridge a Windows plugin is refused with a reason, not started.
    const HostCommand none = HostCommandFor(PluginHosts(RGSDAW_PLUGHOST), kWinClap, {"--scan", kWinClap});
    CHECK(none.argv.empty());
    CHECK(none.error.find("Windows bridge") != std::string::npos);
}

TEST_CASE("Windows CLAP and VST3 plugins scan through the bridge, next to Linux ones") {
    REQUIRE(PrefixReady());
    const auto result = ScanPlugins(Hosts(), {kLinuxClap, kWinClap, kWinVst3}, {}, 20000);
    CHECK(result.failures.empty());
    for (const auto& f : result.failures) MESSAGE(f.path << ": " << f.reason);
    REQUIRE(result.plugins.size() == 16); // 6 Linux CLAP + 6 Windows CLAP + 4 Windows VST3
    int windowsInstruments = 0;
    for (const auto& p : result.plugins) {
        if (IsWindowsPlugin(p.path) && IsInstrument(p)) ++windowsInstruments;
    }
    CHECK(windowsInstruments == 5); // synth, MIDI synth, drum kit, VST3 synth, VST3 drum kit
    CHECK(result.plugins[6].path == kWinClap);
    CHECK(result.plugins[6].id == "com.squashedbuggames.test.gain");
    CHECK(result.plugins[12].name == "RGS Test Gain VST3");
    CHECK(result.plugins[14].id == "524753445653543353594E5400000003"); // same class id as the Linux build
}

TEST_CASE("audio goes through a Windows CLAP effect with one block of latency") {
    REQUIRE(PrefixReady());
    auto plugin = LaunchRunning(kWinClap, "com.squashedbuggames.test.gain");
    CHECK(plugin->PluginName() == "RGS Test Gain");
    CheckGain(*plugin);
}

// Gain of the effect: one block of `value` in, the next block's output out.
float WinGainOf(RemotePlugin& plugin, float value) {
    std::vector<float> l(256, value), r(256, value);
    plugin.Process(l.data(), r.data(), 256);
    REQUIRE(WaitFor([&] { return plugin.AllSentBlocksDone(); }, 2s));
    std::vector<float> l2(256, 0.0f), r2(256, 0.0f);
    plugin.Process(l2.data(), r2.data(), 256);
    REQUIRE(WaitFor([&] { return plugin.AllSentBlocksDone(); }, 2s));
    return l2[10] / value;
}

TEST_CASE("Windows plugins save and restore their settings (CLAP, VST3)") {
    REQUIRE(PrefixReady());
    for (const auto& [file, id] : {std::pair<std::string, const char*>{kWinClap, "com.squashedbuggames.test.gain"},
                                   std::pair<std::string, const char*>{kWinVst3, "524753445653543347414E3100000001"}}) {
        CAPTURE(id);
        auto plugin = LaunchRunning(file, id);
        std::string saved;
        std::string error;
        REQUIRE_MESSAGE(plugin->SaveState(saved, error), error);
        WinGainOf(*plugin, 1.0f); // the test plugins' "knob turn"
        CHECK(WaitFor([&] { return plugin->TakeChanged(); }, 3s));
        CHECK(WinGainOf(*plugin, 0.2f) == doctest::Approx(0.25f));
        REQUIRE_MESSAGE(plugin->LoadState(saved, error), error);
        CHECK(WinGainOf(*plugin, 0.2f) == doctest::Approx(0.5f));
    }
}

TEST_CASE("audio goes through a Windows VST3 effect") {
    REQUIRE(PrefixReady());
    auto plugin = LaunchRunning(kWinVst3, "524753445653543347414E3100000001");
    CheckGain(*plugin);
}

TEST_CASE("Windows instruments play note events at their frames (CLAP, MIDI-only CLAP, VST3)") {
    REQUIRE(PrefixReady());
    {
        auto plugin = LaunchRunning(kWinClap, "com.squashedbuggames.test.synth");
        CheckNote(PlayNote(*plugin), 0.2f);
    }
    {
        auto plugin = LaunchRunning(kWinClap, "com.squashedbuggames.test.midisynth");
        CheckNote(PlayNote(*plugin), 0.25f * 102.0f / 127.0f);
    }
    {
        auto plugin = LaunchRunning(kWinVst3, "524753445653543353594E5400000003");
        CheckNote(PlayNote(*plugin), 0.2f);
    }
}

TEST_CASE("a Windows multi-output instrument's outputs all come through the bridge, aligned") {
    REQUIRE(PrefixReady());
    LaunchInfo info{Hosts(), kWinClap, "com.squashedbuggames.test.drumkit", 48000.0, 256, {}};
    info.extraOutputs = true;
    std::string error;
    auto plugin = RemotePlugin::Launch(info, [] {}, error);
    REQUIRE_MESSAGE(plugin != nullptr, error);
    REQUIRE(WaitFor([&] { return plugin->GetState() != RemotePlugin::State::Starting; }, 20s));
    REQUIRE_MESSAGE(plugin->GetState() == RemotePlugin::State::Running, plugin->Message());
    const auto outputs = plugin->Outputs();
    REQUIRE(outputs.size() == 9);
    CHECK(outputs[1].name == "Kick");
    CHECK(outputs[7].name == "OH");
    CHECK(outputs[7].channels == 2);
    REQUIRE(plugin->ExtraOutputCount() == 8);
    // Kick (key 36, output 0) and OH (key 49, output 6) hit at frame 1000.
    constexpr std::uint32_t kFrames = 256;
    std::vector<float> l(kFrames), r(kFrames), kick, oh, other;
    for (std::uint32_t b = 0; b < 40; ++b) {
        std::vector<rgsdaw::audio::NoteEvent> ev;
        if (b == 1000 / kFrames) {
            ev.push_back({1000 % kFrames, rgsdaw::audio::NoteEventKind::On, 36, 1.0f});
            ev.push_back({1000 % kFrames, rgsdaw::audio::NoteEventKind::On, 49, 1.0f});
        }
        plugin->Render(ev.data(), static_cast<std::uint32_t>(ev.size()), l.data(), r.data(), kFrames);
        kick.insert(kick.end(), plugin->ExtraOutput(0, 0), plugin->ExtraOutput(0, 0) + kFrames);
        oh.insert(oh.end(), plugin->ExtraOutput(6, 1), plugin->ExtraOutput(6, 1) + kFrames);
        other.insert(other.end(), plugin->ExtraOutput(1, 0), plugin->ExtraOutput(1, 0) + kFrames);
        if (!WaitFor([&] { return plugin->AllSentBlocksDone(); }, 2s)) break;
    }
    const std::size_t at = 1000 + kFrames; // one block late, both outputs together
    CHECK(Peak(kick, 0, at) == 0.0f);
    CHECK(Peak(kick, at, at + 4800) == doctest::Approx(0.25f).epsilon(0.01));
    CHECK(Peak(oh, 0, at) == 0.0f);
    CHECK(Peak(oh, at, at + 4800) == doctest::Approx(0.25f).epsilon(0.01));
    CHECK(Peak(other, 0, other.size()) == 0.0f); // the snare wasn't hit
}

TEST_CASE("a crashing Windows plugin is reported like a Linux one, with no Wine crash dialog") {
    REQUIRE(PrefixReady());
    auto plugin = LaunchRunning(kWinClap, "com.squashedbuggames.test.crash", 128);
    const auto pid = static_cast<pid_t>(plugin->ProcessId());
    std::vector<float> l(128), r(128);
    int blocks = 0;
    while (plugin->GetState() == RemotePlugin::State::Running && blocks < 2000) {
        plugin->Process(l.data(), r.data(), 128);
        ++blocks;
        std::this_thread::sleep_for(1ms);
    }
    REQUIRE(WaitFor([&] { return plugin->GetState() == RemotePlugin::State::Crashed; }, 10s));
    CHECK(blocks >= 99);
    CHECK(plugin->Message().find("SIGSEGV") != std::string::npos);
    CHECK(kill(pid, 0) != 0);
}

#if RGSDAW_TEST_HAVE_X11
TEST_CASE("a Windows plugin's window opens, closes like any window, and opens again (CLAP)") {
    REQUIRE(PrefixReady());
    CheckWindowOpensAndCloses(kWinClap, "com.squashedbuggames.test.synth", "RGS Test Synth");
}

TEST_CASE("a Windows plugin's window opens, closes like any window, and opens again (VST3)") {
    REQUIRE(PrefixReady());
    CheckWindowOpensAndCloses(kWinVst3, "524753445653543353594E5400000003", "RGS Test Synth VST3");
}
#endif

TEST_CASE("a Wine that isn't the pinned version is refused") {
    PluginHosts h = Hosts();
    h.wine = "/bin/false"; // stands in for a Wine that won't run or isn't ours
    CHECK_FALSE(PrepareWinePrefix(h, 5000).empty());
}

} // TEST_SUITE
