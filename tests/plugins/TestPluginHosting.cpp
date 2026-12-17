// Integration tests for out-of-process plugin hosting: they start the real
// plughost with the test plugins and exchange audio through shared memory.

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

using namespace rgsdaw::plugins;
namespace fs = std::filesystem;
using namespace std::chrono_literals;

namespace {

const fs::path kGoodDir = fs::path(RGSDAW_TEST_PLUGIN_DIR) / "good";
const fs::path kBadDir = fs::path(RGSDAW_TEST_PLUGIN_DIR) / "bad";
const std::string kPluginFile = (kGoodDir / "rgsdaw-test-plugins.clap").string();
constexpr const char* kGainId = "com.squashedbuggames.test.gain";
constexpr const char* kCrashId = "com.squashedbuggames.test.crash";
const std::string kVst3Bundle = (kGoodDir / "rgsdaw-test-vst3.vst3").string();
constexpr const char* kVst3GainId = "524753445653543347414E3100000001";
constexpr const char* kVst3CrashId = "52475344565354334352415300000002";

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
    LaunchInfo info{RGSDAW_PLUGHOST, file, id, 48000.0, maxFrames};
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

} // namespace

TEST_SUITE("plugins/Scanner") {

TEST_CASE("finds plugin files under the search folders") {
    const auto files = FindPluginFiles({RGSDAW_TEST_PLUGIN_DIR});
    CHECK(files.size() == 4);
    // A .vst3 bundle is listed once, as the bundle folder, not its insides.
    CHECK(std::count(files.begin(), files.end(), fs::path(kVst3Bundle)) == 1);
}

TEST_CASE("scans a VST3 bundle out of process") {
    const fs::path cache = fs::temp_directory_path() / "rgsdaw-test-vst3-cache.tsv";
    fs::remove(cache);
    const auto first = ScanPlugins(RGSDAW_PLUGHOST, {kVst3Bundle}, cache, 5000);
    REQUIRE(first.plugins.size() == 2);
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
    const auto second = ScanPlugins(RGSDAW_PLUGHOST, {kVst3Bundle}, cache, 5000);
    CHECK(second.filesCached == 1); // the bundle's binary is what's stamped
    CHECK(second.plugins.size() == 2);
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
    REQUIRE(first.plugins.size() == 2);
    CHECK(first.failures.empty());
    CHECK(first.filesScanned == 1);
    CHECK(first.plugins[0].id == kGainId);
    CHECK(first.plugins[0].name == "RGS Test Gain");
    CHECK(first.plugins[0].vendor == "Squashed Bug Games");
    CHECK(first.plugins[0].features.find("audio-effect") != std::string::npos);

    const auto second = ScanPlugins(RGSDAW_PLUGHOST, {kPluginFile}, cache, 5000);
    CHECK(second.filesCached == 1);
    CHECK(second.filesScanned == 0);
    REQUIRE(second.plugins.size() == 2);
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
    CHECK(result.plugins.size() == 2); // the good file still scans
    REQUIRE(result.failures.size() == 2);
    CHECK(result.failures[0].reason.find("crashed") != std::string::npos);
    CHECK(result.failures[1].reason.find("timed out") != std::string::npos);
    CHECK(elapsed < 5s); // the hang was cut off at the timeout
}

TEST_CASE("a file that isn't a plugin is reported") {
    const fs::path fake = fs::temp_directory_path() / "rgsdaw-not-a-plugin.clap";
    { std::FILE* f = std::fopen(fake.c_str(), "w"); std::fputs("nope", f); std::fclose(f); }
    const auto result = ScanPlugins(RGSDAW_PLUGHOST, {fake}, {}, 5000);
    CHECK(result.plugins.empty());
    REQUIRE(result.failures.size() == 1);
    CHECK(result.failures[0].reason.find("cannot open plugin") != std::string::npos);
    fs::remove(fake);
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
    const int pid = plugin->ProcessId();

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
    CHECK(plugin->Message().find("SIGSEGV") != std::string::npos);
    CHECK(kill(pid, 0) != 0); // the host process is gone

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
    LaunchInfo info{RGSDAW_PLUGHOST, kPluginFile, "com.example.nope", 48000.0, 256};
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
    const int pid = plugin->ProcessId();
    CHECK(kill(pid, 0) == 0);
    plugin.reset();
    CHECK(kill(pid, 0) != 0);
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
    const int pid = plugin->ProcessId();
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
    CHECK(plugin->Message().find("SIGSEGV") != std::string::npos);
    CHECK(kill(pid, 0) != 0);
    FillBlock(l, r, 7);
    plugin->Process(l.data(), r.data(), kFrames);
    CHECK(l == std::vector<float>(kFrames, 0.0f));
}

TEST_CASE("VST3: a bad or unknown class id fails with a clear message") {
    for (const char* id : {"not-hex", "00000000000000000000000000000000"}) {
        LaunchInfo info{RGSDAW_PLUGHOST, kVst3Bundle, id, 48000.0, 256};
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

TEST_CASE("the host executable missing is a launch error") {
    LaunchInfo info{"/nonexistent/plughost", kPluginFile, kGainId, 48000.0, 256};
    std::string error;
    CHECK(RemotePlugin::Launch(info, nullptr, error) == nullptr);
    CHECK(error.find("cannot start plugin host") != std::string::npos);
}

} // TEST_SUITE
