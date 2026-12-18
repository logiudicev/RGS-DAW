// Integration tests for out-of-process plugin hosting: they start the real
// plughost with the test plugins and exchange audio through shared memory.

#include "rgsdaw/plugins/Protocol.h"
#include "rgsdaw/plugins/RemotePlugin.h"
#include "rgsdaw/plugins/Scanner.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <cstdio>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <csignal>
#endif
#if defined(__linux__) && RGSDAW_TEST_HAVE_X11
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#endif
#if defined(__APPLE__)
#include <CoreGraphics/CoreGraphics.h>
#endif
#include <filesystem>
#include <fstream>
#include <thread>
#include <vector>

#if !defined(_WIN32)
#include <unistd.h>
#endif

using namespace rgsdaw::plugins;
namespace fs = std::filesystem;
using namespace std::chrono_literals;

namespace {

// Whether a process is still there.
bool ProcessAlive(long pid) {
#if defined(_WIN32)
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, static_cast<DWORD>(pid));
    if (h == nullptr) return false;
    DWORD code = 0;
    const bool alive = GetExitCodeProcess(h, &code) && code == STILL_ACTIVE;
    CloseHandle(h);
    return alive;
#else
    return kill(static_cast<pid_t>(pid), 0) == 0;
#endif
}

// How a test plugin's deliberate crash is described.
#if defined(_WIN32)
constexpr const char* kCrashWords = "access violation";
#else
constexpr const char* kCrashWords = "SIGSEGV";
#endif

const fs::path kGoodDir = fs::path(RGSDAW_TEST_PLUGIN_DIR) / "good";
const fs::path kBadDir = fs::path(RGSDAW_TEST_PLUGIN_DIR) / "bad";
const std::string kPluginFile = (kGoodDir / "rgsdaw-test-plugins.clap").string();
constexpr const char* kGainId = "com.squashedbuggames.test.gain";
constexpr const char* kCrashId = "com.squashedbuggames.test.crash";
const std::string kVst3Bundle = (kGoodDir / "rgsdaw-test-vst3.vst3").string();
constexpr const char* kVst3GainId = "524753445653543347414E3100000001";
constexpr const char* kVst3CrashId = "52475344565354334352415300000002";
constexpr const char* kVst3SynthId = "524753445653543353594E5400000003";
constexpr const char* kSynthId = "com.squashedbuggames.test.synth";
constexpr const char* kMidiSynthId = "com.squashedbuggames.test.midisynth";

template <typename Pred>
bool WaitFor(Pred pred, std::chrono::milliseconds timeout) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (!pred()) {
        if (std::chrono::steady_clock::now() > deadline) return false;
        std::this_thread::sleep_for(2ms);
    }
    return true;
}

std::shared_ptr<RemotePlugin> LaunchRunning(const char* id, std::atomic<int>& changes,
                                            const std::string& file = kPluginFile, std::uint32_t maxFrames = 256) {
    LaunchInfo info{RGSDAW_PLUGHOST, file, id, 48000.0, maxFrames, {}};
    std::string error;
    auto plugin = RemotePlugin::Launch(info, [&] { ++changes; }, error);
    REQUIRE_MESSAGE(plugin != nullptr, error);
    REQUIRE(WaitFor([&] { return plugin->GetState() != RemotePlugin::State::Starting; }, 10s));
    REQUIRE_MESSAGE(plugin->GetState() == RemotePlugin::State::Running, plugin->Message());
    return plugin;
}

// Fills a block with a ramp that's different every block, so a wrong or
// repeated block shows up.
void FillBlock(std::vector<float>& l, std::vector<float>& r, int block) {
    for (std::size_t i = 0; i < l.size(); ++i) {
        l[i] = 0.001f * static_cast<float>(block) + 0.0001f * static_cast<float>(i);
        r[i] = -l[i];
    }
}

// Plays one note through an instrument plugin, block by block, and returns
// the output. The note is on from frame `on` to `off` (absolute frames).
std::vector<float> PlayNote(RemotePlugin& plugin, std::uint32_t blocks, std::uint32_t frames, std::uint64_t on,
                            std::uint64_t off, std::uint8_t key, float velocity) {
    std::vector<float> all, l(frames), r(frames);
    for (std::uint32_t b = 0; b < blocks; ++b) {
        const std::uint64_t start = std::uint64_t{b} * frames;
        std::vector<rgsdaw::audio::NoteEvent> ev;
        if (on >= start && on < start + frames) ev.push_back({static_cast<std::uint32_t>(on - start), rgsdaw::audio::NoteEventKind::On, key, velocity});
        if (off >= start && off < start + frames) ev.push_back({static_cast<std::uint32_t>(off - start), rgsdaw::audio::NoteEventKind::Off, key, 0.0f});
        plugin.Render(ev.data(), static_cast<std::uint32_t>(ev.size()), l.data(), r.data(), frames);
        all.insert(all.end(), l.begin(), l.end());
        if (!WaitFor([&] { return plugin.AllSentBlocksDone(); }, 1s)) break;
    }
    return all;
}

float Peak(const std::vector<float>& s, std::size_t from, std::size_t to) {
    float p = 0.0f;
    for (std::size_t i = from; i < std::min(to, s.size()); ++i) p = std::max(p, std::fabs(s[i]));
    return p;
}

// Upward zero crossings per second over [from, to).
double Hz(const std::vector<float>& s, std::size_t from, std::size_t to) {
    int crossings = 0;
    for (std::size_t i = from + 1; i < to; ++i) crossings += (s[i - 1] < 0.0f && s[i] >= 0.0f) ? 1 : 0;
    return crossings * 48000.0 / static_cast<double>(to - from);
}

// Checks the sound of PlayNote(on 1000, off 6000, A4 at velocity 0.8) with one block of latency.
void CheckNote(const std::vector<float>& out, std::uint32_t frames) {
    const std::size_t on = 1000 + frames, off = 6000 + frames; // one block late
    CHECK(Peak(out, 0, on) == 0.0f);
    CHECK(Peak(out, on + 100, off - 100) == doctest::Approx(0.2f).epsilon(0.02)); // 0.25 x 0.8
    CHECK(Hz(out, on + 100, off - 100) == doctest::Approx(440.0).epsilon(0.03));
    CHECK(Peak(out, off + 500, out.size()) == 0.0f);
}

} // namespace

TEST_SUITE("plugins/Scanner") {

TEST_CASE("finds plugin files under the search folders") {
    // The Linux test plugins (test-plugins/windows/ holds the bridge's, when it is built).
    const auto files = FindPluginFiles({fs::path(RGSDAW_TEST_PLUGIN_DIR) / "good", fs::path(RGSDAW_TEST_PLUGIN_DIR) / "bad"});
    CHECK(files.size() == 4);
    // A .vst3 bundle is listed once, as the bundle folder, not its insides.
    CHECK(std::count(files.begin(), files.end(), fs::path(kVst3Bundle)) == 1);
}

TEST_CASE("scans a VST3 bundle out of process") {
    const fs::path cache = fs::temp_directory_path() / "rgsdaw-test-vst3-cache.tsv";
    fs::remove(cache);
    const auto first = ScanPlugins(RGSDAW_PLUGHOST, {kVst3Bundle}, cache, 5000);
    REQUIRE(first.plugins.size() == 4);
    CHECK(first.failures.empty());
    CHECK(first.plugins[0].id == kVst3GainId);
    CHECK(first.plugins[0].name == "RGS Test Gain VST3");
    CHECK(first.plugins[0].vendor == "Squashed Bug Games");
    CHECK(first.plugins[0].version == "1.0.0");
    CHECK(first.plugins[0].features == "Fx");
    CHECK(std::string(FormatOf(first.plugins[0].path)) == "VST3");
    CHECK(std::string(FormatOf(kPluginFile)) == "CLAP");
    CHECK(std::string(FormatOf(kVst3Bundle + "/")) == "VST3");
    CHECK(first.plugins[1].id == kVst3CrashId);
    CHECK(first.plugins[2].id == kVst3SynthId);
    CHECK(IsInstrument(first.plugins[2]));
    CHECK(first.plugins[3].name == "RGS Test Drum Kit VST3");
    CHECK(IsInstrument(first.plugins[3]));
    CHECK_FALSE(IsInstrument(first.plugins[0]));
    const auto second = ScanPlugins(RGSDAW_PLUGHOST, {kVst3Bundle}, cache, 5000);
    CHECK(second.filesCached == 1); // the bundle's binary is what's stamped
    CHECK(second.plugins.size() == 4);
    fs::remove(cache);
}

TEST_CASE("a folder named .vst3 with no binary inside is reported") {
    const fs::path fake = fs::temp_directory_path() / "rgsdaw-empty.vst3";
    fs::create_directories(fake);
    const auto result = ScanPlugins(RGSDAW_PLUGHOST, {fake}, {}, 5000);
    CHECK(result.plugins.empty());
    CHECK(result.failures.size() == 1);
    fs::remove_all(fake);
}

TEST_CASE("scans a plugin file out of process and caches the result") {
    const fs::path cache = fs::temp_directory_path() / "rgsdaw-test-plugin-cache.tsv";
    fs::remove(cache);
    const auto first = ScanPlugins(RGSDAW_PLUGHOST, {kPluginFile}, cache, 5000);
    REQUIRE(first.plugins.size() == 6);
    CHECK(first.failures.empty());
    CHECK(first.filesScanned == 1);
    CHECK(first.plugins[5].name == "RGS Test Drum Kit");
    CHECK(IsInstrument(first.plugins[5]));
    CHECK(IsInstrument(first.plugins[2]));
    CHECK(IsInstrument(first.plugins[3]));
    CHECK_FALSE(IsInstrument(first.plugins[0]));
    CHECK(first.plugins[0].id == kGainId);
    CHECK(first.plugins[0].name == "RGS Test Gain");
    CHECK(first.plugins[0].vendor == "Squashed Bug Games");
    CHECK(first.plugins[0].features.find("audio-effect") != std::string::npos);

    const auto second = ScanPlugins(RGSDAW_PLUGHOST, {kPluginFile}, cache, 5000);
    CHECK(second.filesCached == 1);
    CHECK(second.filesScanned == 0);
    REQUIRE(second.plugins.size() == 6);
    CHECK(second.plugins[1].id == kCrashId);
    fs::remove(cache);
}

TEST_CASE("a plugin that crashes or hangs while loading is reported, not fatal") {
    const auto start = std::chrono::steady_clock::now();
    const auto result = ScanPlugins(RGSDAW_PLUGHOST,
                                    {kBadDir / "rgsdaw-test-crash-on-scan.clap", kBadDir / "rgsdaw-test-hang-on-scan.clap",
                                     kPluginFile},
                                    {}, 1000);
    const auto elapsed = std::chrono::steady_clock::now() - start;
    CHECK(result.plugins.size() == 6); // the good file still scans
    REQUIRE(result.failures.size() == 2);
    CHECK(result.failures[0].reason.find("crashed") != std::string::npos);
    CHECK(result.failures[1].reason.find("timed out") != std::string::npos);
    CHECK(elapsed < 5s); // the hang was cut off at the timeout
}

TEST_CASE("a file that isn't a plugin is reported") {
    const fs::path fake = fs::temp_directory_path() / "rgsdaw-not-a-plugin.clap";
    { std::ofstream(fake) << "nope"; }
    const auto result = ScanPlugins(RGSDAW_PLUGHOST, {fake}, {}, 5000);
    CHECK(result.plugins.empty());
    REQUIRE(result.failures.size() == 1);
    CHECK(result.failures[0].reason.find("cannot open plugin") != std::string::npos);
    fs::remove(fake);
}

} // TEST_SUITE

TEST_SUITE("plugins/Protocol") {

TEST_CASE("base64 round-trips any bytes and rejects bad text") {
    std::string bytes;
    for (int n = 0; n < 300; ++n) {
        std::string in;
        for (int i = 0; i < n; ++i) in += static_cast<char>((i * 37 + n * 11) & 0xFF);
        const std::string text = EncodeBase64(in);
        CHECK(text.size() == static_cast<std::size_t>((n + 2) / 3 * 4));
        REQUIRE(DecodeBase64(text, bytes));
        CHECK(bytes == in);
    }
    CHECK(EncodeBase64("Man") == "TWFu");
    CHECK(EncodeBase64("Ma") == "TWE=");
    CHECK(EncodeBase64("M") == "TQ==");
    CHECK(!DecodeBase64("abc", bytes));
    CHECK(!DecodeBase64("ab!d", bytes));
    CHECK(!DecodeBase64("a=bc", bytes));
}

TEST_CASE("a line megabytes long is read whole") {
    ipc::Connection conn;
    std::string error;
    REQUIRE_MESSAGE(ipc::MakeConnection(conn, error), error);
    ipc::Stream peer(conn.childRead, conn.childWrite); // the child's end, used here
    const std::string big(3 * 1024 * 1024, 'x');
    std::thread writer([&] {
        WriteLine(peer, big + "\tend");
        peer.CloseWrite();
    });
    LineReader reader(conn.ours);
    std::string line;
    const auto start = std::chrono::steady_clock::now();
    REQUIRE(reader.ReadLine(line, 5000));
    CHECK(std::chrono::steady_clock::now() - start < 2s);
    writer.join();
    CHECK(line.size() == big.size() + 4);
    CHECK(!reader.ReadLine(line, 1000)); // then the end of the stream
    CHECK(reader.Eof());
}

TEST_CASE("lines ended by a Windows text-mode writer (\\r\\n) read the same as \\n lines") {
    ipc::Connection conn;
    std::string error;
    REQUIRE_MESSAGE(ipc::MakeConnection(conn, error), error);
    ipc::Stream peer(conn.childRead, conn.childWrite);
    const std::string data = "plugin\tid\tName\r\ndone\r\nlast\n\r\n";
    REQUIRE(peer.Write(data.data(), data.size()));
    peer.CloseWrite();
    LineReader reader(conn.ours);
    std::string line;
    REQUIRE(reader.ReadLine(line, 2000));
    CHECK(line == "plugin\tid\tName");
    REQUIRE(reader.ReadLine(line, 2000));
    CHECK(line == "done");
    REQUIRE(reader.ReadLine(line, 2000));
    CHECK(line == "last");
    REQUIRE(reader.ReadLine(line, 2000));
    CHECK(line.empty()); // a bare "\r\n" is an empty line, not a stray '\r'
}

} // TEST_SUITE

TEST_SUITE("plugins/RemotePlugin") {

TEST_CASE("audio goes through the plugin process with exactly one block of latency") {
    std::atomic<int> changes{0};
    auto plugin = LaunchRunning(kGainId, changes);
    CHECK(plugin->PluginName() == "RGS Test Gain");
    CHECK(changes.load() >= 1);

    constexpr std::size_t kFrames = 256;
    std::vector<float> l(kFrames), r(kFrames), prevL(kFrames), prevR(kFrames);
    bool allMatch = true;
    for (int block = 0; block < 200; ++block) {
        FillBlock(l, r, block);
        const std::vector<float> dryL = l;
        const std::vector<float> dryR = r;
        plugin->Process(l.data(), r.data(), kFrames);
        if (block == 0) {
            CHECK(l == std::vector<float>(kFrames, 0.0f)); // nothing processed yet
        } else {
            for (std::size_t i = 0; i < kFrames; ++i) {
                allMatch = allMatch && std::fabs(l[i] - prevL[i] * 0.5f) < 1e-7f && std::fabs(r[i] - prevR[i] * 0.5f) < 1e-7f;
            }
        }
        prevL = dryL;
        prevR = dryR;
        // Like a real device, the next block comes once the host has had time
        // to finish (a block of 256 at 48 kHz lasts 5.3 ms). Waiting for it
        // here makes the check exact; timing under load is covered by the
        // late-block counter and the JACK tests.
        REQUIRE(WaitFor([&] { return plugin->AllSentBlocksDone(); }, 1s));
    }
    CHECK(allMatch);
    CHECK(plugin->LateBlocks() == 0);
}

TEST_CASE("a crashing plugin takes down only its own process; the slot goes silent") {
    std::atomic<int> changes{0};
    auto plugin = LaunchRunning(kCrashId, changes);
    const long pid = plugin->ProcessId();

    constexpr std::size_t kFrames = 128;
    std::vector<float> l(kFrames), r(kFrames);
    int blocks = 0;
    while (plugin->GetState() == RemotePlugin::State::Running && blocks < 2000) {
        FillBlock(l, r, blocks + 1);
        plugin->Process(l.data(), r.data(), kFrames);
        ++blocks;
        std::this_thread::sleep_for(1ms);
    }
    REQUIRE(WaitFor([&] { return plugin->GetState() == RemotePlugin::State::Crashed; }, 5s));
    CHECK(blocks >= 99);
    CHECK(plugin->Message().find(kCrashWords) != std::string::npos);
    CHECK(!ProcessAlive(pid)); // the host process is gone

    // After the crash the slot keeps being called by the audio thread and
    // outputs silence; nothing blocks or throws.
    for (int i = 0; i < 50; ++i) {
        FillBlock(l, r, 7);
        plugin->Process(l.data(), r.data(), kFrames);
    }
    CHECK(l == std::vector<float>(kFrames, 0.0f));
    CHECK(r == std::vector<float>(kFrames, 0.0f));
}

TEST_CASE("an unknown plugin id fails with a clear message") {
    LaunchInfo info{RGSDAW_PLUGHOST, kPluginFile, "com.example.nope", 48000.0, 256, {}};
    std::string error;
    auto plugin = RemotePlugin::Launch(info, nullptr, error);
    REQUIRE(plugin != nullptr);
    REQUIRE(WaitFor([&] { return plugin->GetState() != RemotePlugin::State::Starting; }, 10s));
    CHECK(plugin->GetState() == RemotePlugin::State::Failed);
    CHECK(plugin->Message().find("not found") != std::string::npos);
}

TEST_CASE("destroying a running plugin ends its host process") {
    std::atomic<int> changes{0};
    auto plugin = LaunchRunning(kGainId, changes);
    const long pid = plugin->ProcessId();
    CHECK(ProcessAlive(pid));
    plugin.reset();
    CHECK(!ProcessAlive(pid));
}

TEST_CASE("asking a plugin without a window for its editor reports it") {
    std::atomic<int> changes{0};
    auto plugin = LaunchRunning(kGainId, changes);
    const int before = changes.load();
    plugin->ShowEditor();
    REQUIRE(WaitFor([&] { return changes.load() > before; }, 5s));
    CHECK(plugin->Message().find("has no window") != std::string::npos);
    CHECK(plugin->GetState() == RemotePlugin::State::Running);
}

TEST_CASE("VST3: audio goes through with exactly one block of latency") {
    std::atomic<int> changes{0};
    auto plugin = LaunchRunning(kVst3GainId, changes, kVst3Bundle);
    CHECK(plugin->PluginName() == "RGS Test Gain VST3");
    constexpr std::size_t kFrames = 256;
    std::vector<float> l(kFrames), r(kFrames), prevL(kFrames), prevR(kFrames);
    bool allMatch = true;
    for (int block = 0; block < 200; ++block) {
        FillBlock(l, r, block);
        const std::vector<float> dryL = l;
        const std::vector<float> dryR = r;
        plugin->Process(l.data(), r.data(), kFrames);
        if (block == 0) {
            CHECK(l == std::vector<float>(kFrames, 0.0f));
        } else {
            for (std::size_t i = 0; i < kFrames; ++i) {
                allMatch = allMatch && std::fabs(l[i] - prevL[i] * 0.5f) < 1e-7f && std::fabs(r[i] - prevR[i] * 0.5f) < 1e-7f;
            }
        }
        prevL = dryL;
        prevR = dryR;
        REQUIRE(WaitFor([&] { return plugin->AllSentBlocksDone(); }, 1s));
    }
    CHECK(allMatch);
    CHECK(plugin->LateBlocks() == 0);
}

TEST_CASE("VST3: a crashing plugin takes down only its own process") {
    std::atomic<int> changes{0};
    auto plugin = LaunchRunning(kVst3CrashId, changes, kVst3Bundle, 128);
    const long pid = plugin->ProcessId();
    constexpr std::size_t kFrames = 128;
    std::vector<float> l(kFrames), r(kFrames);
    int blocks = 0;
    while (plugin->GetState() == RemotePlugin::State::Running && blocks < 2000) {
        FillBlock(l, r, blocks + 1);
        plugin->Process(l.data(), r.data(), kFrames);
        ++blocks;
        std::this_thread::sleep_for(1ms);
    }
    REQUIRE(WaitFor([&] { return plugin->GetState() == RemotePlugin::State::Crashed; }, 5s));
    CHECK(blocks >= 99);
    CHECK(plugin->Message().find(kCrashWords) != std::string::npos);
    CHECK(!ProcessAlive(pid));
    FillBlock(l, r, 7);
    plugin->Process(l.data(), r.data(), kFrames);
    CHECK(l == std::vector<float>(kFrames, 0.0f));
}

TEST_CASE("VST3: a bad or unknown class id fails with a clear message") {
    for (const char* id : {"not-hex", "00000000000000000000000000000000"}) {
        LaunchInfo info{RGSDAW_PLUGHOST, kVst3Bundle, id, 48000.0, 256, {}};
        std::string error;
        auto plugin = RemotePlugin::Launch(info, nullptr, error);
        REQUIRE(plugin != nullptr);
        REQUIRE(WaitFor([&] { return plugin->GetState() != RemotePlugin::State::Starting; }, 10s));
        CHECK(plugin->GetState() == RemotePlugin::State::Failed);
        const std::string& msg = plugin->Message();
        CHECK((msg.find("bad VST3 class id") != std::string::npos || msg.find("not found") != std::string::npos));
    }
}

TEST_CASE("VST3: asking a plugin without a window for its editor reports it") {
    std::atomic<int> changes{0};
    auto plugin = LaunchRunning(kVst3GainId, changes, kVst3Bundle);
    const int before = changes.load();
    plugin->ShowEditor();
    REQUIRE(WaitFor([&] { return changes.load() > before; }, 5s));
    CHECK(plugin->Message().find("has no window") != std::string::npos);
    CHECK(plugin->GetState() == RemotePlugin::State::Running);
}

#if defined(_WIN32)
// Native Windows: the host's editor window is a real top-level Win32 window.
// Opens it through the DAW's API, finds it on the desktop, closes it as a
// user would, reopens it, and checks shutdown takes it away.
namespace {
std::vector<HWND> VisibleWindowsTitled(const std::string& title) {
    struct Search {
        std::string title;
        std::vector<HWND> found;
    } search{title, {}};
    EnumWindows(
        [](HWND hwnd, LPARAM lp) -> BOOL {
            auto* s = reinterpret_cast<Search*>(lp);
            char text[256] = {};
            GetWindowTextA(hwnd, text, sizeof(text));
            if (IsWindowVisible(hwnd) && s->title == text) s->found.push_back(hwnd);
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&search));
    return search.found;
}

// With RGSDAW_SCREENSHOT_DIR set (CI does), saves what the window shows as a
// .bmp, so the editor on a real Windows desktop can be looked at.
void SaveWindowPicture(HWND hwnd, const std::string& title) {
    const char* dir = std::getenv("RGSDAW_SCREENSHOT_DIR");
    if (dir == nullptr || *dir == '\0') return;
    RECT r{};
    GetWindowRect(hwnd, &r);
    const int w = r.right - r.left, h = r.bottom - r.top;
    if (w <= 0 || h <= 0) return;
    HDC screen = GetDC(nullptr);
    HDC mem = CreateCompatibleDC(screen);
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof bi.bmiHeader;
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h; // top-down rows
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    void* bits = nullptr;
    HBITMAP bmp = CreateDIBSection(screen, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    HGDIOBJ old = SelectObject(mem, bmp);
    // What's on screen where the window is: what a person would see.
    BitBlt(mem, 0, 0, w, h, screen, r.left, r.top, SRCCOPY);
    GdiFlush();
    const auto bytes = static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4;
    BITMAPFILEHEADER fh{};
    fh.bfType = 0x4D42; // "BM"
    fh.bfOffBits = sizeof fh + sizeof bi.bmiHeader;
    fh.bfSize = static_cast<DWORD>(fh.bfOffBits + bytes);
    std::string name = title;
    std::replace(name.begin(), name.end(), ' ', '-');
    std::ofstream out(fs::path(dir) / (name + ".bmp"), std::ios::binary);
    out.write(reinterpret_cast<const char*>(&fh), sizeof fh);
    out.write(reinterpret_cast<const char*>(&bi.bmiHeader), sizeof bi.bmiHeader);
    out.write(static_cast<const char*>(bits), static_cast<std::streamsize>(bytes));
    SelectObject(mem, old);
    DeleteObject(bmp);
    DeleteDC(mem);
    ReleaseDC(nullptr, screen);
}

void CheckNativeWindowOpensAndCloses(const char* id, const std::string& file, const std::string& title) {
    std::atomic<int> changes{0};
    auto plugin = LaunchRunning(id, changes, file);
    int before = changes.load();
    plugin->ShowEditor();
    REQUIRE(WaitFor([&] { return changes.load() > before; }, 10s));
    CHECK(plugin->Message() == "window shown");
    std::vector<HWND> shown;
    REQUIRE(WaitFor([&] { return (shown = VisibleWindowsTitled(title)).size() == 1; }, 10s));
    RECT client{};
    GetClientRect(shown[0], &client);
    CHECK(client.right - client.left == 360); // the plugin's own size
    CHECK(client.bottom - client.top == 160);
    SetForegroundWindow(shown[0]);
    std::this_thread::sleep_for(500ms); // let it come forward and paint
    SaveWindowPicture(shown[0], title);

    before = changes.load();
    PostMessageA(shown[0], WM_CLOSE, 0, 0); // the title bar's close button
    REQUIRE(WaitFor([&] { return changes.load() > before; }, 10s));
    CHECK(plugin->Message() == "window closed");
    CHECK(WaitFor([&] { return VisibleWindowsTitled(title).empty(); }, 10s));
    CHECK(plugin->GetState() == RemotePlugin::State::Running); // audio carries on

    before = changes.load();
    plugin->ShowEditor();
    REQUIRE(WaitFor([&] { return changes.load() > before; }, 10s));
    CHECK(WaitFor([&] { return VisibleWindowsTitled(title).size() == 1; }, 10s));
    plugin.reset(); // shutting the host down takes its window with it
    CHECK(WaitFor([&] { return VisibleWindowsTitled(title).empty(); }, 10s));
}
} // namespace

TEST_CASE("Windows: a CLAP plugin's editor opens as a native window, closes, and opens again") {
    CheckNativeWindowOpensAndCloses(kSynthId, kPluginFile, "RGS Test Synth");
}

TEST_CASE("Windows: a VST3 plugin's editor opens as a native window, closes, and opens again") {
    CheckNativeWindowOpensAndCloses(kVst3SynthId, kVst3Bundle, "RGS Test Synth VST3");
}
#endif

#if defined(__APPLE__)
// macOS: the host's editor is a Cocoa window owned by the host process. Found
// through the window server's list by owner (window titles there need the
// screen-recording permission; owners and sizes don't).
namespace {
struct MacWindow {
    long number = 0;
    double width = 0, height = 0;
};

std::vector<MacWindow> OnScreenWindowsOf(long pid) {
    std::vector<MacWindow> out;
    CFArrayRef list = CGWindowListCopyWindowInfo(kCGWindowListOptionOnScreenOnly | kCGWindowListExcludeDesktopElements,
                                                 kCGNullWindowID);
    if (list == nullptr) return out;
    for (CFIndex i = 0; i < CFArrayGetCount(list); ++i) {
        auto info = static_cast<CFDictionaryRef>(CFArrayGetValueAtIndex(list, i));
        long owner = 0, number = 0, layer = -1;
        CFNumberGetValue(static_cast<CFNumberRef>(CFDictionaryGetValue(info, kCGWindowOwnerPID)), kCFNumberLongType, &owner);
        CFNumberGetValue(static_cast<CFNumberRef>(CFDictionaryGetValue(info, kCGWindowNumber)), kCFNumberLongType, &number);
        CFNumberGetValue(static_cast<CFNumberRef>(CFDictionaryGetValue(info, kCGWindowLayer)), kCFNumberLongType, &layer);
        if (owner != pid || layer != 0) continue; // layer 0: ordinary windows, not menus
        CGRect bounds{};
        CGRectMakeWithDictionaryRepresentation(static_cast<CFDictionaryRef>(CFDictionaryGetValue(info, kCGWindowBounds)), &bounds);
        out.push_back({number, bounds.size.width, bounds.size.height});
    }
    CFRelease(list);
    return out;
}

void CheckMacWindowOpens(const char* id, const std::string& file, const std::string& picture) {
    std::atomic<int> changes{0};
    auto plugin = LaunchRunning(id, changes, file);
    const long pid = plugin->ProcessId();
    const int before = changes.load();
    plugin->ShowEditor();
    REQUIRE(WaitFor([&] { return changes.load() > before; }, 10s));
    CHECK(plugin->Message() == "window shown");
    std::vector<MacWindow> shown;
    REQUIRE(WaitFor([&] { return (shown = OnScreenWindowsOf(pid)).size() == 1; }, 10s));
    CHECK(shown[0].width == 360); // the plugin's own width
    CHECK(shown[0].height >= 160); // its height, plus the title bar
    if (const char* dir = std::getenv("RGSDAW_SCREENSHOT_DIR"); dir != nullptr && *dir != '\0') {
        std::this_thread::sleep_for(500ms); // let it paint
        const std::string command = "screencapture -x -o -l" + std::to_string(shown[0].number) + " '" +
                                    (fs::path(dir) / (picture + ".png")).string() + "'";
        CHECK(std::system(command.c_str()) == 0);
    }
    CHECK(plugin->GetState() == RemotePlugin::State::Running);
    plugin.reset(); // shutting the host down takes its window with it
    CHECK(WaitFor([&] { return OnScreenWindowsOf(pid).empty(); }, 10s));
}
} // namespace

TEST_CASE("macOS: a CLAP plugin's editor opens as a Cocoa window of the host, and goes with it") {
    CheckMacWindowOpens(kSynthId, kPluginFile, "RGS-Test-Synth");
}

TEST_CASE("macOS: a VST3 plugin's editor opens as a Cocoa window of the host, and goes with it") {
    CheckMacWindowOpens(kVst3SynthId, kVst3Bundle, "RGS-Test-Synth-VST3");
}
#endif

#if defined(__linux__) && RGSDAW_TEST_HAVE_X11
// Linux: the host's editor is an X11 top-level window (SDL), with the
// plugin's own X11 child window in it. Found on the display by title, as a
// user would see it; closed with the window manager's close message.
namespace {
std::vector<Window> MappedTopLevels(Display* d, const std::string& title) {
    std::vector<Window> out;
    Window root = 0, parent = 0, *children = nullptr;
    unsigned int n = 0;
    if (XQueryTree(d, DefaultRootWindow(d), &root, &parent, &children, &n) == 0) return out;
    for (unsigned int i = 0; i < n; ++i) {
        XWindowAttributes a{};
        char* name = nullptr;
        XSync(d, False); // earlier requests' errors (a gone window) are handled before this one
        if (XGetWindowAttributes(d, children[i], &a) != 0 && a.map_state == IsViewable && XFetchName(d, children[i], &name) != 0 &&
            name != nullptr) {
            if (title == name) out.push_back(children[i]);
            XFree(name);
        }
    }
    if (children != nullptr) XFree(children);
    return out;
}

// The plugin's view: a mapped child window of the host's window.
Window PluginChild(Display* d, Window top, int& width, int& height) {
    Window root = 0, parent = 0, *children = nullptr;
    unsigned int n = 0;
    Window found = 0;
    if (XQueryTree(d, top, &root, &parent, &children, &n) == 0) return 0;
    for (unsigned int i = 0; i < n && found == 0; ++i) {
        XWindowAttributes a{};
        if (XGetWindowAttributes(d, children[i], &a) != 0 && a.map_state == IsViewable) {
            found = children[i];
            width = a.width;
            height = a.height;
        }
    }
    if (children != nullptr) XFree(children);
    return found;
}

void SendWindowClose(Display* d, Window w) {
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

// With RGSDAW_SCREENSHOT_DIR set, saves the plugin's view as a .ppm.
void SaveViewPicture(Display* d, Window w, int width, int height, const std::string& title) {
    const char* dir = std::getenv("RGSDAW_SCREENSHOT_DIR");
    if (dir == nullptr || *dir == '\0') return;
    XImage* img = XGetImage(d, w, 0, 0, static_cast<unsigned>(width), static_cast<unsigned>(height), AllPlanes, ZPixmap);
    if (img == nullptr) return;
    std::string name = title;
    std::replace(name.begin(), name.end(), ' ', '-');
    std::ofstream out(fs::path(dir) / (name + "-linux.ppm"), std::ios::binary);
    out << "P6\n" << width << " " << height << "\n255\n";
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            const unsigned long px = XGetPixel(img, x, y);
            const char rgb[3] = {static_cast<char>((px >> 16) & 0xFF), static_cast<char>((px >> 8) & 0xFF), static_cast<char>(px & 0xFF)};
            out.write(rgb, 3);
        }
    }
    XDestroyImage(img);
}

// Windows come and go while the tree is walked (a host closing one, the
// test's own close): asking about one that just went is an X error, which
// by default ends the process. Those errors mean "gone" here.
int IgnoreGoneWindows(Display*, XErrorEvent* e) {
    if (e->error_code == BadWindow || e->error_code == BadDrawable || e->error_code == BadMatch) return 0;
    std::fprintf(stderr, "X error %d (request %d)\n", e->error_code, e->request_code);
    return 0;
}

void CheckX11WindowOpensAndCloses(const char* id, const std::string& file, const std::string& title) {
    Display* d = XOpenDisplay(nullptr);
    if (d == nullptr) {
        MESSAGE("no X display: the editor window isn't checked");
        return;
    }
    const auto previous = XSetErrorHandler(IgnoreGoneWindows);
    struct Restore {
        XErrorHandler h;
        ~Restore() { XSetErrorHandler(h); }
    } restore{previous};
    std::atomic<int> changes{0};
    auto plugin = LaunchRunning(id, changes, file);
    int before = changes.load();
    plugin->ShowEditor();
    REQUIRE(WaitFor([&] { return changes.load() > before; }, 10s));
    CHECK(plugin->Message() == "window shown");
    std::vector<Window> shown;
    REQUIRE(WaitFor([&] { return (shown = MappedTopLevels(d, title)).size() == 1; }, 10s));
    int w = 0, h = 0;
    Window view = 0;
    REQUIRE(WaitFor([&] { return (view = PluginChild(d, shown[0], w, h)) != 0; }, 10s));
    CHECK(w == 360); // the plugin's own size
    CHECK(h == 160);
    XWindowAttributes top{};
    XGetWindowAttributes(d, shown[0], &top);
    CHECK(top.width == 360); // the host sized its window to the plugin
    CHECK(top.height == 160);
    // It painted: the corner is the view's teal.
    std::this_thread::sleep_for(300ms);
    bool teal = false;
    WaitFor([&] {
        XImage* img = XGetImage(d, view, 4, 4, 1, 1, AllPlanes, ZPixmap);
        if (img == nullptr) return false;
        teal = (XGetPixel(img, 0, 0) & 0xFFFFFF) == 0x187874;
        XDestroyImage(img);
        return teal;
    }, 5s);
    CHECK(teal);
    SaveViewPicture(d, view, w, h, title);

    before = changes.load();
    SendWindowClose(d, shown[0]); // the title bar's close button
    REQUIRE(WaitFor([&] { return changes.load() > before; }, 10s));
    CHECK(plugin->Message() == "window closed");
    CHECK(WaitFor([&] { return MappedTopLevels(d, title).empty(); }, 10s));
    CHECK(plugin->GetState() == RemotePlugin::State::Running); // audio carries on

    before = changes.load();
    plugin->ShowEditor();
    REQUIRE(WaitFor([&] { return changes.load() > before; }, 10s));
    CHECK(WaitFor([&] { return MappedTopLevels(d, title).size() == 1; }, 10s));
    plugin.reset(); // shutting the host down takes its window with it
    CHECK(WaitFor([&] { return MappedTopLevels(d, title).empty(); }, 10s));
    XCloseDisplay(d);
}
} // namespace

TEST_CASE("Linux: a CLAP plugin's editor opens as an X11 window, closes, and opens again") {
    CheckX11WindowOpensAndCloses(kSynthId, kPluginFile, "RGS Test Synth");
}

TEST_CASE("Linux: a VST3 plugin's editor opens as an X11 window, closes, and opens again") {
    CheckX11WindowOpensAndCloses(kVst3SynthId, kVst3Bundle, "RGS Test Synth VST3");
}
#endif

namespace {
constexpr const char* kKitId = "com.squashedbuggames.test.drumkit";
struct KitPieceInfo {
    const char* name;
    std::uint32_t channels;
    std::uint8_t key;
    double hz;
};
// As the test kit declares them (tests/plugins/TestPlugins.cpp).
constexpr KitPieceInfo kKit[] = {{"Kick", 1, 36, 60.0},  {"Snare", 1, 38, 200.0}, {"Tom 1", 1, 48, 120.0},
                                 {"Tom 2", 1, 45, 90.0}, {"Hats", 1, 42, 3000.0}, {"Ride", 2, 51, 1500.0},
                                 {"OH", 2, 49, 700.0},   {"Room", 2, 47, 450.0}};

constexpr const char* kVst3KitId = "52475344565354334B49543300000004";

std::shared_ptr<RemotePlugin> LaunchKit(std::atomic<int>& changes, bool extraOutputs, const std::string& file = kPluginFile,
                                        const char* id = kKitId) {
    LaunchInfo info{RGSDAW_PLUGHOST, file, id, 48000.0, 256, {}};
    info.extraOutputs = extraOutputs;
    std::string error;
    auto plugin = RemotePlugin::Launch(info, [&] { ++changes; }, error);
    REQUIRE_MESSAGE(plugin != nullptr, error);
    REQUIRE(WaitFor([&] { return plugin->GetState() != RemotePlugin::State::Starting; }, 10s));
    REQUIRE_MESSAGE(plugin->GetState() == RemotePlugin::State::Running, plugin->Message());
    return plugin;
}

// Hits every piece at frame `hit`, renders `blocks` blocks, and returns the
// main output's left channel and every extra output's channels.
struct KitRun {
    std::vector<float> mainL, mainR;
    std::vector<std::vector<float>> extra[2]; // [channel][output]
};
KitRun HitAll(RemotePlugin& plugin, std::uint32_t blocks, std::uint32_t frames, std::uint64_t hit) {
    KitRun run;
    const std::uint32_t outs = plugin.ExtraOutputCount();
    for (auto& ch : run.extra) ch.assign(outs, {});
    std::vector<float> l(frames), r(frames);
    for (std::uint32_t b = 0; b < blocks; ++b) {
        const std::uint64_t start = std::uint64_t{b} * frames;
        std::vector<rgsdaw::audio::NoteEvent> ev;
        if (hit >= start && hit < start + frames) {
            for (const KitPieceInfo& k : kKit) ev.push_back({static_cast<std::uint32_t>(hit - start), rgsdaw::audio::NoteEventKind::On, k.key, 1.0f});
        }
        plugin.Render(ev.data(), static_cast<std::uint32_t>(ev.size()), l.data(), r.data(), frames);
        run.mainL.insert(run.mainL.end(), l.begin(), l.end());
        run.mainR.insert(run.mainR.end(), r.begin(), r.end());
        for (std::uint32_t o = 0; o < outs; ++o) {
            for (std::uint32_t c = 0; c < 2; ++c) {
                const float* x = plugin.ExtraOutput(o, c);
                REQUIRE(x != nullptr);
                run.extra[c][o].insert(run.extra[c][o].end(), x, x + frames);
            }
        }
        if (!WaitFor([&] { return plugin.AllSentBlocksDone(); }, 1s)) break;
    }
    return run;
}
} // namespace

TEST_CASE("a multi-output instrument reports every output with its name, main first") {
    std::atomic<int> changes{0};
    auto plugin = LaunchKit(changes, true);
    const auto outputs = plugin->Outputs();
    REQUIRE(outputs.size() == 9);
    CHECK(outputs[0].name == "Main");
    CHECK(outputs[0].channels == 2);
    for (std::size_t i = 0; i < 8; ++i) {
        CAPTURE(i);
        CHECK(outputs[i + 1].name == kKit[i].name);
        CHECK(outputs[i + 1].channels == kKit[i].channels);
    }
    CHECK(plugin->ExtraOutputCount() == 8);
}

void CheckKitPieces(RemotePlugin& plugin_) {
    RemotePlugin* plugin = &plugin_;
    constexpr std::uint32_t kFrames = 256;
    constexpr std::uint64_t kHit = 1000;
    const KitRun run = HitAll(*plugin, 40, kFrames, kHit);
    const std::size_t at = kHit + kFrames; // one block late, like every sandboxed plugin
    CHECK(Peak(run.mainL, 0, run.mainL.size()) == 0.0f); // the kit's main output is silent
    for (std::uint32_t o = 0; o < 8; ++o) {
        CAPTURE(kKit[o].name);
        const auto& l = run.extra[0][o];
        const auto& r = run.extra[1][o];
        CHECK(Peak(l, 0, at) == 0.0f);                       // nothing before the hit (+ latency)
        CHECK(l[at] == 0.0f);                                // a sine starts at 0...
        CHECK(Peak(l, at, at + 64) > 0.0f);                  // ...and is sounding right after
        CHECK(Peak(l, at, at + 4800) == doctest::Approx(0.25f).epsilon(0.01));
        CHECK(Peak(l, at + 4800, l.size()) == 0.0f);         // exactly as long as the hit
        CHECK(std::fabs(Hz(l, at, at + 4800) - kKit[o].hz) <= 12.0); // zero crossings over 0.1 s: 10 Hz steps
        CHECK(l == r);                                       // a mono piece fills both channels
        // Every frame the plugin produced came through: same energy as the kit made.
        double energy = 0.0;
        for (float v : l) energy += static_cast<double>(v) * static_cast<double>(v);
        CHECK(energy == doctest::Approx(4800 * 0.25 * 0.25 / 2.0).epsilon(0.02));
    }
    CHECK(plugin->LateBlocks() == 0);
}

TEST_CASE("each kit piece arrives on its own output, all one block late together, nothing dropped") {
    std::atomic<int> changes{0};
    auto plugin = LaunchKit(changes, true);
    CheckKitPieces(*plugin);
}

TEST_CASE("VST3: every output bus is on, named, with its own layout; each piece on its own bus") {
    std::atomic<int> changes{0};
    auto plugin = LaunchKit(changes, true, kVst3Bundle, kVst3KitId);
    const auto outputs = plugin->Outputs();
    REQUIRE(outputs.size() == 9);
    CHECK(outputs[0].name == "Main");
    for (std::size_t i = 0; i < 8; ++i) {
        CAPTURE(i);
        CHECK(outputs[i + 1].name == kKit[i].name);
        CHECK(outputs[i + 1].channels == kKit[i].channels);
    }
    REQUIRE(plugin->ExtraOutputCount() == 8);
    CheckKitPieces(*plugin);
}

TEST_CASE("an effect slot leaves no room for extra outputs: the instrument still plays, its extras fall away") {
    std::atomic<int> changes{0};
    auto plugin = LaunchKit(changes, false);
    CHECK(plugin->Outputs().size() == 9); // still reported, e.g. for the Mixer to offer
    CHECK(plugin->ExtraOutputCount() == 0);
    CHECK(plugin->ExtraOutput(0, 0) == nullptr);
}

TEST_CASE("an instrument plays note events at their frames (CLAP note events)") {
    std::atomic<int> changes{0};
    auto plugin = LaunchRunning(kSynthId, changes);
    CheckNote(PlayNote(*plugin, 40, 256, 1000, 6000, 69, 0.8f), 256);
    CHECK(plugin->LateBlocks() == 0);
}

TEST_CASE("an instrument that only takes MIDI gets MIDI note messages") {
    std::atomic<int> changes{0};
    auto plugin = LaunchRunning(kMidiSynthId, changes);
    const auto out = PlayNote(*plugin, 40, 256, 1000, 6000, 69, 0.8f);
    // MIDI velocity is 1..127: 0.8 becomes 102/127.
    const std::size_t on = 1000 + 256, off = 6000 + 256;
    CHECK(Peak(out, 0, on) == 0.0f);
    CHECK(Peak(out, on + 100, off - 100) == doctest::Approx(0.25f * 102.0f / 127.0f).epsilon(0.02));
    CHECK(Hz(out, on + 100, off - 100) == doctest::Approx(440.0).epsilon(0.03));
    CHECK(Peak(out, off + 500, out.size()) == 0.0f);
}

TEST_CASE("VST3: an instrument plays note events at their frames") {
    std::atomic<int> changes{0};
    auto plugin = LaunchRunning(kVst3SynthId, changes, kVst3Bundle);
    CheckNote(PlayNote(*plugin, 40, 256, 1000, 6000, 69, 0.8f), 256);
}

TEST_CASE("events of a block the host was too late for are carried to the next block") {
    std::atomic<int> changes{0};
    auto plugin = LaunchRunning(kSynthId, changes);
    constexpr std::uint32_t kFrames = 256;
    std::vector<float> l(kFrames), r(kFrames);
    using rgsdaw::audio::NoteEvent;
    using rgsdaw::audio::NoteEventKind;
    // Two blocks back to back without waiting: the second may find the host
    // busy. Send a note on, then a note off in quick blocks, then wait.
    const NoteEvent on{10, NoteEventKind::On, 69, 1.0f};
    const NoteEvent off{20, NoteEventKind::Off, 69, 0.0f};
    plugin->Render(&on, 1, l.data(), r.data(), kFrames);
    for (int i = 0; i < 4; ++i) plugin->Render(i == 0 ? &off : nullptr, i == 0 ? 1u : 0u, l.data(), r.data(), kFrames);
    // Whatever was late, the off must arrive: after a few settled blocks the synth is silent.
    float last = 1.0f;
    for (int i = 0; i < 20; ++i) {
        REQUIRE(WaitFor([&] { return plugin->AllSentBlocksDone(); }, 1s));
        plugin->Render(nullptr, 0, l.data(), r.data(), kFrames);
        last = Peak(l, 0, kFrames);
    }
    CHECK(last == 0.0f);
}

// Runs one block of `value` (left channel) through an effect and returns the
// output of the block after it (one block of latency: LaunchRunning's 256).
float GainOf(RemotePlugin& plugin, float value = 0.2f) {
    constexpr std::size_t kFrames = 256;
    std::vector<float> l(kFrames, value), r(kFrames, value);
    plugin.Process(l.data(), r.data(), kFrames);
    REQUIRE(WaitFor([&] { return plugin.AllSentBlocksDone(); }, 1s));
    std::vector<float> l2(kFrames, 0.0f), r2(kFrames, 0.0f);
    plugin.Process(l2.data(), r2.data(), kFrames);
    REQUIRE(WaitFor([&] { return plugin.AllSentBlocksDone(); }, 1s));
    return l2[10] / value;
}

void CheckStateRoundTrip(const char* id, const std::string& file) {
    std::atomic<int> changes{0};
    auto plugin = LaunchRunning(id, changes, file);
    CHECK(GainOf(*plugin) == doctest::Approx(0.5f));
    std::string saved;
    std::string error;
    REQUIRE_MESSAGE(plugin->SaveState(saved, error), error);
    CHECK(!saved.empty());
    CHECK(!plugin->TakeChanged());

    // A "knob turn" inside the plugin: it reports the change, and its saved
    // settings follow.
    GainOf(*plugin, 1.0f);
    CHECK(WaitFor([&] { return plugin->TakeChanged(); }, 2s));
    CHECK(GainOf(*plugin) == doctest::Approx(0.25f));
    std::string turned;
    REQUIRE_MESSAGE(plugin->SaveState(turned, error), error);
    CHECK(turned != saved);

    // Restoring settings into the running plugin is not reported as a change.
    REQUIRE_MESSAGE(plugin->LoadState(saved, error), error);
    CHECK(GainOf(*plugin) == doctest::Approx(0.5f));
    std::this_thread::sleep_for(250ms); // past the host's change poll
    CHECK(!plugin->TakeChanged());

    // A fresh launch with the turned settings uses them from the first block.
    LaunchInfo info{RGSDAW_PLUGHOST, file, id, 48000.0, 256, {}};
    info.state = turned;
    auto again = RemotePlugin::Launch(info, nullptr, error);
    REQUIRE_MESSAGE(again != nullptr, error);
    REQUIRE(WaitFor([&] { return again->GetState() != RemotePlugin::State::Starting; }, 10s));
    REQUIRE_MESSAGE(again->GetState() == RemotePlugin::State::Running, again->Message());
    CHECK(GainOf(*again) == doctest::Approx(0.25f));
    std::this_thread::sleep_for(250ms);
    CHECK(!again->TakeChanged());
}

TEST_CASE("a plugin's latency and tail are reported; changes are noticed") {
    std::atomic<int> changes{0};
    auto plugin = LaunchRunning("com.squashedbuggames.test.latency", changes);
    CHECK(plugin->PluginLatency() == 100);
    CHECK(plugin->LatencyAt(256) == 356); // our block plus the plugin's
    CHECK(plugin->TailFrames() == 100);
    CHECK(!plugin->TakeLatencyChanged());
    GainOf(*plugin, 1.0f); // the test plugin's switch to 200
    CHECK(WaitFor([&] { return plugin->TakeLatencyChanged(); }, 2s));
    CHECK(plugin->PluginLatency() == 200);

    // A plugin that says nothing about its tail gets the 4 s guess.
    auto gain = LaunchRunning(kGainId, changes);
    CHECK(gain->PluginLatency() == 0);
    CHECK(gain->TailFrames() == 4 * 48000);
}

TEST_CASE("CLAP: plugin settings save, restore, and report changes") {
    CheckStateRoundTrip(kGainId, kPluginFile);
}

TEST_CASE("VST3: plugin settings save, restore, and report changes") {
    CheckStateRoundTrip(kVst3GainId, kVst3Bundle);
}

TEST_CASE("damaged saved settings fail the launch with a clear message") {
    LaunchInfo info{RGSDAW_PLUGHOST, kPluginFile, kGainId, 48000.0, 256, {}};
    info.state = "not a state";
    std::string error;
    auto plugin = RemotePlugin::Launch(info, nullptr, error);
    REQUIRE(plugin != nullptr);
    REQUIRE(WaitFor([&] { return plugin->GetState() != RemotePlugin::State::Starting; }, 10s));
    CHECK(plugin->GetState() == RemotePlugin::State::Failed);
    CHECK(plugin->Message().find("rejected its saved settings") != std::string::npos);
}

TEST_CASE("a plugin without saved settings saves an empty state") {
    std::atomic<int> changes{0};
    auto plugin = LaunchRunning(kCrashId, changes); // the crash plugin has no state extension
    std::string saved = "x";
    std::string error;
    REQUIRE_MESSAGE(plugin->SaveState(saved, error), error);
    CHECK(saved.empty());
}

TEST_CASE("asking a stopped plugin for its settings fails at once") {
    LaunchInfo info{RGSDAW_PLUGHOST, kPluginFile, "com.squashedbuggames.nope", 48000.0, 256, {}};
    std::string error;
    auto plugin = RemotePlugin::Launch(info, nullptr, error);
    REQUIRE(plugin != nullptr);
    REQUIRE(WaitFor([&] { return plugin->GetState() != RemotePlugin::State::Starting; }, 10s));
    std::string saved;
    CHECK(!plugin->SaveState(saved, error));
    CHECK(error == "plugin is not running");
}

TEST_CASE("blocks of different sizes (a loop point) keep exactly one block of latency, with no gap") {
    std::atomic<int> changes{0};
    auto plugin = LaunchRunning(kGainId, changes); // block: 256 frames
    CHECK(plugin->LatencyAt(0) == 256);
    // A ramp through, in calls of varying size that never exceed 256.
    const std::uint32_t sizes[] = {256, 100, 156, 256, 1, 255, 200, 56, 256, 256};
    std::vector<float> in, out;
    float v = 0.0f;
    for (int round = 0; round < 3; ++round) {
        for (const std::uint32_t n : sizes) {
            std::vector<float> l(n), r(n);
            for (std::uint32_t i = 0; i < n; ++i) {
                v += 0.0001f;
                l[i] = r[i] = v;
            }
            in.insert(in.end(), l.begin(), l.end());
            plugin->Process(l.data(), r.data(), n);
            out.insert(out.end(), l.begin(), l.end());
            REQUIRE(WaitFor([&] { return plugin->AllSentBlocksDone(); }, 1s));
        }
    }
    bool exact = true;
    for (std::size_t i = 0; i < out.size(); ++i) {
        const float want = i < 256 ? 0.0f : in[i - 256] * 0.5f;
        exact = exact && std::fabs(out[i] - want) < 1e-7f;
    }
    CHECK(exact);
    CHECK(plugin->LateBlocks() == 0);

    // A new block size starts over at the new latency.
    plugin->SetBlockFrames(512);
    CHECK(plugin->LatencyAt(0) == 512);
    std::vector<float> l(512, 0.2f), r(512, 0.2f);
    plugin->Process(l.data(), r.data(), 512);
    CHECK(l[0] == 0.0f);
    REQUIRE(WaitFor([&] { return plugin->AllSentBlocksDone(); }, 1s));
    std::vector<float> l2(512, 0.0f), r2(512, 0.0f);
    plugin->Process(l2.data(), r2.data(), 512);
    CHECK(l2[0] == doctest::Approx(0.1f));
}

TEST_CASE("offline, every block waits for the plugin: nothing is lost faster than real time") {
    std::atomic<int> changes{0};
    auto plugin = LaunchRunning(kGainId, changes);
    constexpr std::uint32_t kFrames = 256;
    std::vector<float> l(kFrames), r(kFrames);
    float worst = 0.0f;
    for (int block = 0; block < 400; ++block) { // as fast as the loop can go
        std::fill(l.begin(), l.end(), 0.2f);
        std::fill(r.begin(), r.end(), 0.2f);
        CHECK(plugin->WaitForHost(5000));
        plugin->Process(l.data(), r.data(), kFrames);
        if (block > 0) {
            for (float v : l) worst = std::max(worst, std::fabs(v - 0.1f));
        }
    }
    CHECK(worst < 1e-6f);
    CHECK(plugin->LateBlocks() == 0);
}

TEST_CASE("the host executable missing is a launch error") {
    LaunchInfo info{"/nonexistent/plughost", kPluginFile, kGainId, 48000.0, 256, {}};
    std::string error;
    CHECK(RemotePlugin::Launch(info, nullptr, error) == nullptr);
    CHECK(error.find("cannot start plugin host") != std::string::npos);
}

} // TEST_SUITE


#if defined(__linux__)
TEST_CASE("the DAW finds the Wine shipped next to it before the system's") {
    const fs::path root = fs::temp_directory_path() / "rgsdaw-bundled-wine-layout";
    fs::remove_all(root);
    fs::create_directories(root / "usr/bin");
    const fs::path wine = root / "usr/share/rgs-daw/wine/lib/wine/wine64";
    fs::create_directories(wine.parent_path());
    std::ofstream(wine) << "#!/bin/sh\n";
    const char* saved = std::getenv("RGSDAW_WINE");
    const std::string keep = saved != nullptr ? saved : "";
    unsetenv("RGSDAW_WINE");
    CHECK(fs::path(DefaultPluginHosts(root / "usr/bin").wine) == wine);
    setenv("RGSDAW_WINE", "/opt/other/wine64", 1); // the environment still wins
    CHECK(DefaultPluginHosts(root / "usr/bin").wine == "/opt/other/wine64");
    if (saved != nullptr) setenv("RGSDAW_WINE", keep.c_str(), 1);
    else unsetenv("RGSDAW_WINE");
    fs::remove_all(root);
}
#endif

TEST_SUITE("plugins/Automation") {

namespace {

// An effect's gain after `blocks` blocks of 0.2 in (the last block's output / input).
float GainAfterBlocks(RemotePlugin& plugin, int blocks) {
    constexpr std::size_t kFrames = 256;
    float gain = 0.0f;
    for (int b = 0; b < blocks; ++b) {
        std::vector<float> l(kFrames, 0.2f), r(kFrames, 0.2f);
        plugin.Process(l.data(), r.data(), kFrames);
        REQUIRE(WaitFor([&] { return plugin.AllSentBlocksDone(); }, 1s));
        gain = l[10] / 0.2f;
    }
    return gain;
}

void CheckEffectAutomation(const char* id, const std::string& file) {
    std::atomic<int> changes{0};
    auto plugin = LaunchRunning(id, changes, file);
    // Its one parameter: "Gain", id 7, normalized (gain 0..2: 0.5 is 0.25).
    const auto params = plugin->Params();
    REQUIRE(params.size() == 1);
    CHECK(params[0].id == "7");
    CHECK(params[0].name == "Gain");
    CHECK(params[0].defaultValue == doctest::Approx(0.25f));
    CHECK(params[0].value == doctest::Approx(0.25f));
    CHECK(params[0].steps == 0);
    CHECK(plugin->AutomatedParamIndex("7") == 0);
    CHECK(plugin->AutomatedParamIndex("0") == -1);
    CHECK(GainAfterBlocks(*plugin, 3) == doctest::Approx(0.5f));
    // Automation: 0.5 normalized is gain 1.0, from the block it's sent with
    // (that block comes back one block later).
    plugin->SetAutomatedParam(0, 0.4f);
    plugin->SetAutomatedParam(0, 0.5f); // the newest value for a parameter wins
    CHECK(GainAfterBlocks(*plugin, 2) == doctest::Approx(1.0f));
    plugin->SetAutomatedParam(0, 0.1f); // gain 0.2
    CHECK(GainAfterBlocks(*plugin, 2) == doctest::Approx(0.2f));
    plugin->SetAutomatedParam(5, 0.9f); // no such parameter: ignored
    CHECK(GainAfterBlocks(*plugin, 2) == doctest::Approx(0.2f));
    // Automation isn't a touch: nothing was moved in the plugin's window.
    std::this_thread::sleep_for(250ms);
    CHECK(plugin->LastTouched().seq == 0);
}

void CheckTouched(const char* id, const std::string& file) {
    std::atomic<int> changes{0};
    auto plugin = LaunchRunning(id, changes, file);
    CHECK(plugin->LastTouched().seq == 0);
    // The test plugin's "knob turn" (a block above 0.99): gain 0.25, reported as a parameter change.
    std::vector<float> l(256, 1.0f), r(256, 1.0f);
    plugin->Process(l.data(), r.data(), 256);
    REQUIRE(WaitFor([&] { return plugin->AllSentBlocksDone(); }, 1s));
    REQUIRE(WaitFor([&] { return plugin->LastTouched().seq > 0; }, 2s));
    const RemotePlugin::Touch t = plugin->LastTouched();
    CHECK(t.index == 0);
    CHECK(t.value == doctest::Approx(0.125f)); // gain 0.25 on 0..2
    CHECK(plugin->Params()[0].value == doctest::Approx(0.125f)); // the list follows
}

void CheckInstrumentAutomation(const char* id, const std::string& file) {
    std::atomic<int> changes{0};
    auto plugin = LaunchRunning(id, changes, file);
    const auto params = plugin->Params();
    REQUIRE(params.size() == 1);
    CHECK(params[0].id == "3");
    CHECK(params[0].name == "Level");
    // A held note at level 0.25 (velocity 1), then automated to 0.5: twice as loud.
    constexpr std::uint32_t kFrames = 256;
    std::vector<float> l(kFrames), r(kFrames);
    rgsdaw::audio::NoteEvent on{0, rgsdaw::audio::NoteEventKind::On, 69, 1.0f};
    float before = 0.0f, after = 0.0f;
    for (int b = 0; b < 40; ++b) {
        if (b == 20) plugin->SetAutomatedParam(0, 0.5f);
        plugin->Render(b == 0 ? &on : nullptr, b == 0 ? 1u : 0u, l.data(), r.data(), kFrames);
        REQUIRE(WaitFor([&] { return plugin->AllSentBlocksDone(); }, 1s));
        const float peak = Peak(l, 0, kFrames);
        if (b == 19) before = peak;
        if (b == 39) after = peak;
    }
    CHECK(before == doctest::Approx(0.25f).epsilon(0.02));
    CHECK(after == doctest::Approx(0.5f).epsilon(0.02));
}

} // namespace

TEST_CASE("CLAP: an effect's parameters are listed and automation moves them from the next block") {
    CheckEffectAutomation(kGainId, kPluginFile);
}

TEST_CASE("VST3: an effect's parameters are listed and automation moves them from the next block") {
    CheckEffectAutomation(kVst3GainId, kVst3Bundle);
}

TEST_CASE("CLAP: a knob moved in the plugin is reported as the last tweaked parameter") {
    CheckTouched(kGainId, kPluginFile);
}

TEST_CASE("VST3: a knob moved in the plugin is reported as the last tweaked parameter") {
    CheckTouched(kVst3GainId, kVst3Bundle);
}

TEST_CASE("CLAP: an instrument's parameter automates while a note holds") {
    CheckInstrumentAutomation(kSynthId, kPluginFile);
}

TEST_CASE("VST3: an instrument's parameter automates while a note holds") {
    CheckInstrumentAutomation(kVst3SynthId, kVst3Bundle);
}

TEST_CASE("automation sent while the host is late waits for the next block that goes out") {
    std::atomic<int> changes{0};
    auto plugin = LaunchRunning(kGainId, changes);
    constexpr std::size_t kFrames = 256;
    std::vector<float> l(kFrames, 0.2f), r(kFrames, 0.2f);
    // Two blocks without waiting: the second can't go (its slot is still busy).
    plugin->Process(l.data(), r.data(), kFrames);
    plugin->SetAutomatedParam(0, 0.5f);
    plugin->Process(l.data(), r.data(), kFrames);
    REQUIRE(WaitFor([&] { return plugin->AllSentBlocksDone(); }, 1s));
    CHECK(GainAfterBlocks(*plugin, 3) == doctest::Approx(1.0f)); // still arrived
}

} // TEST_SUITE
