// plughost: runs plugins outside the DAW process (ADR 0003).
//
//   plughost --scan <file.clap | bundle.vst3>   list the plugins in a file, then "done"
//   plughost --host <shm fd> <socket fd>
//       Load one plugin (sent over the socket), process audio through the
//       shared memory block, show its window on request. Exits when the
//       socket closes. If the plugin crashes, only this process dies.
//
// Built twice: natively for Linux plugins, and with winegcc as the Windows
// bridge (plughost-win) for Windows plugins under our pinned Wine. Both are
// the same POSIX code (futexes, memfd, sockets); Platform.h holds what
// differs. The plugin formats live in ClapInstance.cpp and Vst3Instance.cpp
// behind PluginInstance.

#include "HostLoop.h"
#include "PluginInstance.h"
#include "Platform.h"

#include "rgsdaw/plugins/Ipc.h"
#include "rgsdaw/plugins/Protocol.h"
#include "rgsdaw/plugins/SharedAudio.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#if defined(_WIN32) && !defined(__WINE__)
#include <fcntl.h>
#include <io.h>
#endif

#if !RGSDAW_PLUGHOST_WIN32
#include <poll.h>
#endif

using namespace rgsdaw::plugins;
namespace ipc = rgsdaw::plugins::ipc;

namespace {

bool IsVst3(const std::string& path) {
    std::string p = path;
    while (!p.empty() && p.back() == '/') p.pop_back();
    return p.size() > 5 && p.compare(p.size() - 5, 5, ".vst3") == 0;
}

int Scan(const std::string& path) {
    if (IsVst3(path)) {
        plughost::ScanVst3(path);
    } else {
        plughost::ScanClap(path);
    }
    std::printf("done\n");
    std::fflush(stdout);
    return 0;
}

class Host {
public:
    Host(SharedAudio* shared, ipc::Stream control, std::unique_ptr<ipc::Signal> request, std::unique_ptr<ipc::Signal> done)
        : shared_(shared), control_(std::move(control)), reader_(control_), request_(std::move(request)), done_(std::move(done)) {}

    int Run() {
        std::string line;
        if (!reader_.ReadLine(line, 30000)) return 1;
        const auto f = SplitFields(line);
        if (f.size() < 5 || f[0] != "load") {
            Reply({"error", "expected a load command"});
            return 1;
        }
        plugin_ = IsVst3(f[1]) ? plughost::CreateVst3Instance(loop_) : plughost::CreateClapInstance(loop_);
        std::string error;
        if (!plugin_->Load(f[1], f[2], std::atof(f[3].c_str()), static_cast<std::uint32_t>(std::atoi(f[4].c_str())),
                           error)) {
            Reply({"error", error});
            return 1;
        }
        if (f.size() >= 6 && !f[5].empty()) {
            // Saved settings: restored before "ok" so no block plays without them.
            std::string bytes;
            if (!DecodeBase64(f[5], bytes)) {
                Reply({"error", "saved plugin settings are damaged"});
                return 1;
            }
            if (!plugin_->LoadState(bytes, error)) {
                Reply({"error", error});
                return 1;
            }
        }
        plugin_->TakeChanged(); // loading is not a change
        plugin_->SetOnEditorClosed([this] { Reply({"editor", "closed"}); });
        latency_ = plugin_->LatencyFrames();
        tail_ = plugin_->TailFrames();
        // Its outputs, main first: "outputs <name> <channels> <name> <channels> ...".
        std::vector<std::string> outputs{"outputs"};
        const auto pluginOutputs = plugin_->Outputs();
        for (const auto& o : pluginOutputs) {
            outputs.push_back(o.name);
            outputs.push_back(std::to_string(o.channels));
        }
        pluginExtraOutputs_ = pluginOutputs.empty() ? 0u : static_cast<std::uint32_t>(pluginOutputs.size() - 1);
        Reply(outputs);
        // Its automatable parameters, in the order ParamEvent::index uses:
        // "param <index> <id> <name> <default> <value> <steps>" (values 0..1).
        const auto params = plugin_->Params();
        paramCount_ = static_cast<std::uint32_t>(params.size());
        for (std::size_t i = 0; i < params.size(); ++i) {
            const auto& p = params[i];
            Reply({"param", std::to_string(i), p.id, p.name, Number(p.defaultValue), Number(p.value), std::to_string(p.steps)});
        }
        Reply({"ok", plugin_->Name(), std::to_string(latency_), std::to_string(tail_)});

        audioThread_.Start([this] { AudioLoop(); });
#if RGSDAW_PLUGHOST_WIN32
        // Windows pipes can't be waited on with the window messages: a thread
        // reads the commands and hands them to the main loop.
        controlThread_ = std::thread([this] {
            std::string command;
            while (reader_.ReadLine(command, -1)) loop_.Post([this, command] { HandleCommand(command); });
            loop_.Post([this] { loop_.Quit(); }); // the DAW went away
        });
#else
        loop_.AddFd(static_cast<int>(control_.ReadHandle()), POLLIN, [this](short revents) { OnControl(revents); });
#endif
        // Settings changes are noticed on any thread; tell the DAW from here.
        loop_.AddTimer(100, [this] {
            if (plugin_->TakeChanged()) Reply({"changed"});
            plugin_->Idle();
            // The parameter last moved in the plugin's window ("last tweaked").
            std::uint32_t index = 0;
            float value = 0.0f;
            if (plugin_->TakeTouched(index, value) && index < paramCount_) {
                Reply({"touched", std::to_string(index), Number(static_cast<double>(value))});
            }
            const std::uint32_t latency = plugin_->LatencyFrames();
            const std::uint32_t tail = plugin_->TailFrames();
            if (latency != latency_ || tail != tail_) {
                latency_ = latency;
                tail_ = tail;
                Reply({"latency", std::to_string(latency), std::to_string(tail)});
            }
        });
        loop_.Run();
        Shutdown();
        return 0;
    }

private:
    // The audio thread. Keep C++ objects with destructors out of this frame
    // (and out of the plugin Process calls under it): in the Windows bridge,
    // Wine can't unwind through such a frame, so a plugin crash never reaches
    // our handler, the process hangs, and the DAW never hears of the crash.
    void AudioLoop() {
        bool started = false;
        std::uint32_t handled = 0;
        const std::uint32_t inputs = plugin_->InputChannels();
        // Extra outputs: as many as both the plugin has and the block has room
        // for (worked out in Run: no C++ objects with destructors in this frame,
        // or Wine can't unwind through it to our crash handler).
        const std::uint32_t extraCount = std::min<std::uint32_t>(
            {shared_->extraOutputs, rgsdaw::audio::kMaxExtraOutputs, pluginExtraOutputs_});
        float* extraPtrs[2][rgsdaw::audio::kMaxExtraOutputs * kChannels] = {};
        for (std::uint32_t slot = 0; slot < 2 && extraCount > 0; ++slot) {
            ExtraOutSlot* x = ExtraOut(*shared_, slot);
            for (std::uint32_t c = 0; c < extraCount * kChannels; ++c) extraPtrs[slot][c] = x->samples[c];
        }
        while (true) {
            const std::uint32_t requested = shared_->requestSeq.load(std::memory_order_acquire);
            if (shared_->stop.load(std::memory_order_acquire) != 0) break;
            if (requested == handled) {
                request_->Wait(shared_->requestSeq, handled, 100);
                continue;
            }
            if (!started) started = plugin_->StartProcessing();
            const std::uint32_t slot = handled & 1u;
            AudioSlot& in = shared_->in[slot];
            AudioSlot& out = shared_->out[slot];
            const std::uint32_t frames = in.frames;
            float* inPtrs[2] = {in.samples[0], in.samples[1]};
            float* outPtrs[2] = {out.samples[0], out.samples[1]};
            if (started) {
                plugin_->Process(inputs > 0 ? inPtrs : nullptr, outPtrs, extraPtrs[slot], extraCount, frames, in.events,
                                 std::min<std::uint32_t>(in.eventCount, rgsdaw::audio::kMaxBlockEvents), in.params,
                                 std::min<std::uint32_t>(in.paramCount, rgsdaw::audio::kMaxBlockParamEvents));
            } else {
                std::memset(out.samples[0], 0, frames * sizeof(float));
                std::memset(out.samples[1], 0, frames * sizeof(float));
                for (std::uint32_t c = 0; c < extraCount * kChannels; ++c) std::memset(extraPtrs[slot][c], 0, frames * sizeof(float));
            }
            out.frames = frames;
            ++handled;
            shared_->doneSeq.store(handled, std::memory_order_release);
            done_->Wake(shared_->doneSeq); // an offline render (export) may be waiting for it
        }
        if (started) plugin_->StopProcessing();
    }

    void OnControl(short) {
        std::string line;
        while (reader_.TryReadLine(line)) HandleCommand(line);
        if (reader_.Eof()) loop_.Quit(); // the DAW went away
    }

    void HandleCommand(const std::string& line) {
        const auto f = SplitFields(line);
        if (f.empty()) return;
        if (f[0] == "editor") {
            std::string error;
            if (plugin_->EditorOpen() || plugin_->OpenEditor(error)) {
                Reply({"editor", "shown"});
            } else {
                Reply({"error", error});
            }
        } else if (f[0] == "state" && f.size() >= 2 && f[1] == "get") {
            std::string bytes;
            std::string error;
            if (plugin_->SaveState(bytes, error)) {
                Reply({"state", "data", EncodeBase64(bytes)});
            } else {
                Reply({"state", "error", error});
            }
        } else if (f[0] == "state" && f.size() >= 3 && f[1] == "set") {
            std::string bytes;
            std::string error;
            if (!DecodeBase64(f[2], bytes)) {
                Reply({"state", "error", "saved plugin settings are damaged"});
            } else if (plugin_->LoadState(bytes, error)) {
                plugin_->TakeChanged(); // the DAW asked for this; not a change to report
                Reply({"state", "loaded"});
            } else {
                Reply({"state", "error", error});
            }
        }
    }

    void Shutdown() {
        if (plugin_->EditorOpen()) {
            plugin_->CloseEditor();
            Reply({"editor", "closed"});
        }
        shared_->stop.store(1, std::memory_order_release);
        shared_->requestSeq.fetch_add(1, std::memory_order_release);
        request_->Wake(shared_->requestSeq);
        audioThread_.Join();
        plugin_.reset();
        control_.CloseWrite();
        if (controlThread_.joinable()) controlThread_.join(); // ends with the DAW's side of the pipe
    }

    void Reply(const std::vector<std::string>& fields) { WriteLine(control_, JoinFields(fields)); }
    static std::string Number(double v) {
        char buf[32];
        std::snprintf(buf, sizeof(buf), "%.6g", v);
        return buf;
    }

    SharedAudio* shared_;
    ipc::Stream control_;
    LineReader reader_;
    std::unique_ptr<ipc::Signal> request_;
    std::unique_ptr<ipc::Signal> done_;
    std::thread controlThread_; // Windows: reads the control pipe
    plughost::HostLoop loop_;
    std::unique_ptr<plughost::PluginInstance> plugin_;
    std::uint32_t pluginExtraOutputs_ = 0; // the plugin's outputs after the main one
    std::uint32_t paramCount_ = 0;         // automatable parameters reported to the DAW
    std::uint32_t latency_ = 0; // last reported to the DAW
    std::uint32_t tail_ = 0;
    plughost::PluginThread audioThread_; // calls the plugin: a Wine thread in the Windows bridge
};

// --host <memory> <control in> <control out> <request signal> <done signal>
int HostMode(char** args) {
    auto handle = [](const char* text) { return std::strcmp(text, "-") == 0 ? ipc::kNone : ipc::ParseHandle(text); };
    ipc::Stream control(handle(args[1]), handle(args[2]));
    std::string error;
    // "<handle>/<bytes>": the block's size (an instrument's has room for extra outputs).
    const std::string memArg = args[0];
    const auto slash = memArg.find('/');
    const std::size_t bytes = slash == std::string::npos ? sizeof(SharedAudio)
                                                         : static_cast<std::size_t>(std::strtoull(memArg.c_str() + slash + 1, nullptr, 10));
    const std::string memHandle = memArg.substr(0, slash);
    if (bytes < sizeof(SharedAudio)) {
        WriteLine(control, JoinFields({"error", "plugin host: shared memory too small"}));
        return 1;
    }
    auto memory = ipc::SharedMemory::Open(handle(memHandle.c_str()), bytes, error);
    if (!memory) {
        WriteLine(control, JoinFields({"error", "plugin host cannot map shared memory: " + error}));
        return 1;
    }
    auto* shared = static_cast<SharedAudio*>(memory->Data());
    if (shared->magic != kSharedAudioMagic || shared->version != kSharedAudioVersion) {
        WriteLine(control, JoinFields({"error", "plugin host version mismatch"}));
        return 1;
    }
    if (bytes < SharedAudioBytes(shared->extraOutputs)) {
        WriteLine(control, JoinFields({"error", "plugin host: shared memory smaller than its outputs need"}));
        return 1;
    }
    Host host(shared, std::move(control), ipc::Signal::Open(handle(args[3])), ipc::Signal::Open(handle(args[4])));
    return host.Run();
}

} // namespace

int main(int argc, char** argv) {
    plughost::InstallCrashHandling();
#if defined(_WIN32) && !defined(__WINE__)
    _setmode(_fileno(stdout), _O_BINARY); // scan output is "\n"-terminated protocol lines, not text
#endif
    if (argc == 3 && std::strcmp(argv[1], "--scan") == 0) return Scan(argv[2]);
    if (argc == 7 && std::strcmp(argv[1], "--host") == 0) return HostMode(argv + 2);
    std::fprintf(stderr, "usage: plughost --scan <file.clap | bundle.vst3> | --host <memory> <in> <out> <request> <done>\n");
    return 2;
}
