#pragma once
// One loaded plugin, whatever its format. plughost's control and audio code
// talks only to this interface; ClapInstance and Vst3Instance implement it.

#include "HostLoop.h"

#include "rgsdaw/audio/RenderGraph.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace plughost {

class PluginInstance {
public:
    virtual ~PluginInstance() = default;

    // Main thread. Loads, initialises and activates the plugin for stereo output.
    virtual bool Load(const std::string& path, const std::string& id, double sampleRate, std::uint32_t maxFrames,
                      std::string& error) = 0;
    virtual std::string Name() const = 0;
    // 0 for instruments, 1 or 2 for effects.
    virtual std::uint32_t InputChannels() const = 0;
    // Every audio output the plugin has, main first (a drum kit's "Main",
    // "Kick", "Snare", "OH"...): its name and 1 (mono) or 2 channels. Valid
    // after Load.
    struct OutputInfo {
        std::string name;
        std::uint32_t channels = 2;
    };
    virtual std::vector<OutputInfo> Outputs() const { return {{"Main", 2}}; }

    // Audio thread.
    virtual bool StartProcessing() = 0;
    // in: InputChannels() channels (may be null if 0); out: 2 channels (the
    // main output). extraOut: 2 channels for each of the first extraCount
    // outputs after the main one (extraOut[2*i], extraOut[2*i + 1]); a mono
    // output fills both. The plugin's outputs beyond those are processed and
    // dropped. events: note events at frames inside this block, in frame order.
    virtual void Process(float* const* in, float* const* out, float* const* extraOut, std::uint32_t extraCount,
                         std::uint32_t frames, const rgsdaw::audio::NoteEvent* events, std::uint32_t eventCount) = 0;
    virtual void StopProcessing() = 0;

    // Main thread. Editor windows.
    virtual bool OpenEditor(std::string& error) = 0;
    virtual bool EditorOpen() const = 0;
    virtual void CloseEditor() = 0;
    // Called (main thread) when the plugin closes its own editor.
    void SetOnEditorClosed(std::function<void()> callback) { onEditorClosed_ = std::move(callback); }

    // Main thread. The plugin's settings as an opaque blob (CLAP state
    // extension; VST3 component state, plus controller state when the
    // controller is separate), and restoring them.
    virtual bool SaveState(std::string& data, std::string& error) = 0;
    virtual bool LoadState(const std::string& data, std::string& error) = 0;

    // Any thread. True once since the last call if the plugin's settings
    // changed (it marked itself dirty, its window edited a parameter, or it
    // reported a parameter change while processing).
    bool TakeChanged() noexcept { return changed_.exchange(false, std::memory_order_acq_rel); }

    // Main thread. How late its output is (frames), and how long it keeps
    // sounding after its input goes silent: a number of frames, or one of these.
    static constexpr std::uint32_t kTailUnknown = 0xFFFFFFFEu;
    static constexpr std::uint32_t kTailInfinite = 0xFFFFFFFFu;
    virtual std::uint32_t LatencyFrames() const { return 0; }
    virtual std::uint32_t TailFrames() const { return kTailUnknown; }

protected:
    void MarkChanged() noexcept { changed_.store(true, std::memory_order_release); }
    std::function<void()> onEditorClosed_;

private:
    std::atomic<bool> changed_{false};
};

std::unique_ptr<PluginInstance> CreateClapInstance(HostLoop& loop);
std::unique_ptr<PluginInstance> CreateVst3Instance(HostLoop& loop);

// Writes "plugin ..." lines for every plugin in the file, then nothing else
// (the caller prints "done"). On failure writes one "error ..." line.
void ScanClap(const std::string& path);
void ScanVst3(const std::string& path);

} // namespace plughost
