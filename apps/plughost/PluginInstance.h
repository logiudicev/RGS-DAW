#pragma once
// One loaded plugin, whatever its format. plughost's control and audio code
// talks only to this interface; ClapInstance and Vst3Instance implement it.

#include "HostLoop.h"

#include "rgsdaw/audio/RenderGraph.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>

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

    // Audio thread.
    virtual bool StartProcessing() = 0;
    // in: InputChannels() channels (may be null if 0); out: 2 channels.
    // events: note events at frames inside this block, in frame order.
    virtual void Process(float* const* in, float* const* out, std::uint32_t frames,
                         const rgsdaw::audio::NoteEvent* events, std::uint32_t eventCount) = 0;
    virtual void StopProcessing() = 0;

    // Main thread. Editor windows.
    virtual bool OpenEditor(std::string& error) = 0;
    virtual bool EditorOpen() const = 0;
    virtual void CloseEditor() = 0;
    // Called (main thread) when the plugin closes its own editor.
    void SetOnEditorClosed(std::function<void()> callback) { onEditorClosed_ = std::move(callback); }

protected:
    std::function<void()> onEditorClosed_;
};

std::unique_ptr<PluginInstance> CreateClapInstance(HostLoop& loop);
std::unique_ptr<PluginInstance> CreateVst3Instance(HostLoop& loop);

// Writes "plugin ..." lines for every plugin in the file, then nothing else
// (the caller prints "done"). On failure writes one "error ..." line.
void ScanClap(const std::string& path);
void ScanVst3(const std::string& path);

} // namespace plughost
