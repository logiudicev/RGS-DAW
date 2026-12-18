// macOS audio: CoreAudio, with MIDI keyboards through CoreMIDI.
//
// Two AUHAL units: one plays to the default output device (its render
// callback runs the engine), one records from the input device (the default,
// an M4 when there is one, or the one chosen) into a lock-free ring the
// render callback reads. Separate units because the Mac's input and output
// are usually separate devices (built-in microphone and speakers); with an
// interface that does both they simply open the same device twice. Float
// stereo at the output device's own rate; the input unit converts its
// device's rate and channels to that. The output device's buffer is set to
// 256 frames (or the nearest it allows).

#include "rgsdaw/audio/AudioDevice.h"

#if defined(__APPLE__)

#include "MidiInput.h"
#include "rgsdaw/core/AudioRingBuffer.h"

#include <AudioToolbox/AudioToolbox.h>
#include <CoreAudio/CoreAudio.h>
#include <CoreMIDI/CoreMIDI.h>

#include <algorithm>
#include <atomic>
#include <memory>
#include <mutex>
#include <vector>

namespace rgsdaw::audio {

namespace {

constexpr std::uint32_t kChannels = 2;
constexpr UInt32 kWantedBufferFrames = 256;

std::string ToUtf8(CFStringRef s) {
    if (s == nullptr) return {};
    const CFIndex length = CFStringGetMaximumSizeForEncoding(CFStringGetLength(s), kCFStringEncodingUTF8) + 1;
    std::string out(static_cast<std::size_t>(length), '\0');
    if (!CFStringGetCString(s, out.data(), length, kCFStringEncodingUTF8)) return {};
    out.resize(std::strlen(out.c_str()));
    return out;
}

AudioObjectPropertyAddress Address(AudioObjectPropertySelector selector,
                                   AudioObjectPropertyScope scope = kAudioObjectPropertyScopeGlobal) {
    return AudioObjectPropertyAddress{selector, scope, kAudioObjectPropertyElementMain};
}

template <typename T>
bool GetProperty(AudioObjectID object, AudioObjectPropertySelector selector, AudioObjectPropertyScope scope, T& value) {
    AudioObjectPropertyAddress address = Address(selector, scope);
    UInt32 size = sizeof(T);
    return AudioObjectGetPropertyData(object, &address, 0, nullptr, &size, &value) == noErr;
}

std::string DeviceString(AudioObjectID device, AudioObjectPropertySelector selector) {
    CFStringRef value = nullptr;
    if (!GetProperty(device, selector, kAudioObjectPropertyScopeGlobal, value) || value == nullptr) return {};
    std::string out = ToUtf8(value);
    CFRelease(value);
    return out;
}

// How many channels a device has on one side (input or output).
std::uint32_t ChannelCount(AudioObjectID device, AudioObjectPropertyScope scope) {
    AudioObjectPropertyAddress address = Address(kAudioDevicePropertyStreamConfiguration, scope);
    UInt32 size = 0;
    if (AudioObjectGetPropertyDataSize(device, &address, 0, nullptr, &size) != noErr || size == 0) return 0;
    std::vector<std::uint8_t> storage(size);
    auto* list = reinterpret_cast<AudioBufferList*>(storage.data());
    if (AudioObjectGetPropertyData(device, &address, 0, nullptr, &size, list) != noErr) return 0;
    std::uint32_t channels = 0;
    for (UInt32 i = 0; i < list->mNumberBuffers; ++i) channels += list->mBuffers[i].mNumberChannels;
    return channels;
}

std::vector<AudioObjectID> AllDevices() {
    AudioObjectPropertyAddress address = Address(kAudioHardwarePropertyDevices);
    UInt32 size = 0;
    if (AudioObjectGetPropertyDataSize(kAudioObjectSystemObject, &address, 0, nullptr, &size) != noErr) return {};
    std::vector<AudioObjectID> devices(size / sizeof(AudioObjectID));
    if (AudioObjectGetPropertyData(kAudioObjectSystemObject, &address, 0, nullptr, &size, devices.data()) != noErr) return {};
    return devices;
}

// Input devices, by UID (stable across reboots) and name.
std::vector<InputDevice> InputDevices() {
    std::vector<InputDevice> out;
    for (AudioObjectID d : AllDevices()) {
        const std::uint32_t channels = ChannelCount(d, kAudioObjectPropertyScopeInput);
        if (channels == 0) continue;
        InputDevice in;
        in.id = DeviceString(d, kAudioDevicePropertyDeviceUID);
        in.name = DeviceString(d, kAudioObjectPropertyName);
        in.channels = kChannels; // converted to stereo
        if (in.name.empty()) in.name = in.id;
        if (!in.id.empty()) out.push_back(std::move(in));
    }
    return out;
}

AudioObjectID DeviceByUid(const std::string& uid) {
    for (AudioObjectID d : AllDevices()) {
        if (DeviceString(d, kAudioDevicePropertyDeviceUID) == uid) return d;
    }
    return kAudioObjectUnknown;
}

// Frames a device side adds: its latency, safety offset and stream latency.
UInt32 SideLatency(AudioObjectID device, AudioObjectPropertyScope scope) {
    UInt32 latency = 0, safety = 0, total = 0;
    if (GetProperty(device, kAudioDevicePropertyLatency, scope, latency)) total += latency;
    if (GetProperty(device, kAudioDevicePropertySafetyOffset, scope, safety)) total += safety;
    AudioObjectPropertyAddress address = Address(kAudioDevicePropertyStreams, scope);
    UInt32 size = 0;
    if (AudioObjectGetPropertyDataSize(device, &address, 0, nullptr, &size) == noErr && size >= sizeof(AudioStreamID)) {
        std::vector<AudioStreamID> streams(size / sizeof(AudioStreamID));
        if (AudioObjectGetPropertyData(device, &address, 0, nullptr, &size, streams.data()) == noErr) {
            UInt32 streamLatency = 0;
            if (GetProperty(streams[0], kAudioStreamPropertyLatency, kAudioObjectPropertyScopeGlobal, streamLatency)) total += streamLatency;
        }
    }
    return total;
}

AudioStreamBasicDescription FloatStereo(Float64 rate) {
    AudioStreamBasicDescription f{};
    f.mSampleRate = rate;
    f.mFormatID = kAudioFormatLinearPCM;
    f.mFormatFlags = kAudioFormatFlagsNativeFloatPacked | kAudioFormatFlagIsNonInterleaved;
    f.mBytesPerPacket = sizeof(float);
    f.mFramesPerPacket = 1;
    f.mBytesPerFrame = sizeof(float);
    f.mChannelsPerFrame = kChannels;
    f.mBitsPerChannel = 32;
    return f;
}

std::string OsText(const char* what, OSStatus status) { return std::string(what) + " (" + std::to_string(status) + ")"; }

// --- MIDI keyboards (CoreMIDI) ----------------------------------------------------

class MacMidi {
public:
    explicit MacMidi(MidiInputQueues& queues) : queues_(queues) {}
    ~MacMidi() {
        if (port_ != 0) MIDIPortDispose(port_);
        if (client_ != 0) MIDIClientDispose(client_);
    }

    // Connects every MIDI source not connected yet and returns all their names.
    std::vector<std::string> Refresh() {
        std::lock_guard lock(mutex_);
        if (client_ == 0) {
            if (MIDIClientCreate(CFSTR("RGS-DAW"), nullptr, nullptr, &client_) != noErr) return {};
            // MIDI 1.0 messages, as Universal MIDI Packets, on CoreMIDI's thread.
            const OSStatus st = MIDIInputPortCreateWithProtocol(client_, CFSTR("RGS-DAW in"), kMIDIProtocol_1_0, &port_,
                                                                 ^(const MIDIEventList* list, void* refCon) { Receive(list, refCon); });
            if (st != noErr) port_ = 0;
        }
        std::vector<std::string> names;
        if (port_ == 0) return names;
        const ItemCount count = MIDIGetNumberOfSources();
        for (ItemCount i = 0; i < count; ++i) {
            const MIDIEndpointRef src = MIDIGetSource(i);
            MIDIUniqueID uid = 0;
            MIDIObjectGetIntegerProperty(src, kMIDIPropertyUniqueID, &uid);
            CFStringRef name = nullptr;
            MIDIObjectGetStringProperty(src, kMIDIPropertyDisplayName, &name);
            names.push_back(name != nullptr ? ToUtf8(name) : "MIDI input");
            if (name != nullptr) CFRelease(name);
            if (std::find(connected_.begin(), connected_.end(), uid) != connected_.end()) continue;
            // Its queue: the order it was first seen (CoreMIDI calls us on one thread).
            const auto slot = static_cast<std::uintptr_t>(connected_.size() % MidiInputQueues::kMaxPorts);
            if (MIDIPortConnectSource(port_, src, reinterpret_cast<void*>(slot)) == noErr) connected_.push_back(uid);
        }
        return names;
    }

private:
    void Receive(const MIDIEventList* list, void* refCon) {
        const auto slot = static_cast<std::size_t>(reinterpret_cast<std::uintptr_t>(refCon));
        const MIDIEventPacket* packet = &list->packet[0];
        for (UInt32 p = 0; p < list->numPackets; ++p) {
            for (UInt32 w = 0; w < packet->wordCount; ++w) {
                const UInt32 word = packet->words[w];
                if ((word >> 28) != 0x2) continue; // MIDI 1.0 channel voice message
                queues_.Push(slot, MidiMessage{static_cast<std::uint8_t>((word >> 16) & 0xFF), static_cast<std::uint8_t>((word >> 8) & 0x7F),
                                               static_cast<std::uint8_t>(word & 0x7F)});
            }
            packet = MIDIEventPacketNext(packet);
        }
    }

    MidiInputQueues& queues_;
    std::mutex mutex_;
    MIDIClientRef client_ = 0;
    MIDIPortRef port_ = 0;
    std::vector<MIDIUniqueID> connected_;
};

// --- Audio ----------------------------------------------------------------------

class CoreAudioDevice final : public AudioDevice {
public:
    CoreAudioDevice() = default;
    ~CoreAudioDevice() override { Stop(); }

    bool Start(Engine& engine, std::string& error) override {
        if (running_.load()) return true;
        engine_ = &engine;
        std::string input;
        const auto inputs = InputDevices();
        const int preferred = PreferredInputDevice(inputs);
        if (preferred >= 0 && IsM4Name(inputs[static_cast<std::size_t>(preferred)].name)) input = inputs[static_cast<std::size_t>(preferred)].id;
        if (!Open(input, error)) return false;
        midi_.Refresh();
        return true;
    }

    void Stop() override {
        if (!running_.exchange(false)) return;
        Close();
    }

    double SampleRate() const override { return rate_; }
    std::uint32_t BlockFrames() const override { return blockFrames_; }
    std::uint64_t XrunCount() const override { return xruns_.load(); }
    std::string Name() const override { return "CoreAudio"; }

    std::vector<InputDevice> ListInputDevices() override { return InputDevices(); }

    bool SelectInputDevice(const std::string& id, std::string& error) override {
        if (engine_ == nullptr) {
            error = "audio is not running";
            return false;
        }
        Stop();
        return Open(id, error);
    }

    std::string SelectedInputDevice() const override {
        std::lock_guard lock(mutex_);
        return inputUid_;
    }
    std::uint32_t InputChannels() const override { return inputUnit_ != nullptr ? kChannels : 0; }
    std::uint32_t RoundTripLatencyFrames() const override { return roundTrip_; }

    std::vector<std::string> MidiInputs() override { return midi_.Refresh(); }

private:
    bool Open(const std::string& inputUid, std::string& error) {
        // The default output device and its rate.
        AudioObjectID out = kAudioObjectUnknown;
        if (!GetProperty(kAudioObjectSystemObject, kAudioHardwarePropertyDefaultOutputDevice, kAudioObjectPropertyScopeGlobal, out) ||
            out == kAudioObjectUnknown) {
            error = "no audio output device";
            return false;
        }
        Float64 rate = 48000.0;
        GetProperty(out, kAudioDevicePropertyNominalSampleRate, kAudioObjectPropertyScopeGlobal, rate);
        rate_ = rate > 0.0 ? rate : 48000.0;
        // A small buffer, within what the device allows.
        UInt32 frames = kWantedBufferFrames;
        AudioValueRange range{};
        if (GetProperty(out, kAudioDevicePropertyBufferFrameSizeRange, kAudioObjectPropertyScopeGlobal, range)) {
            frames = static_cast<UInt32>(std::clamp<Float64>(kWantedBufferFrames, range.mMinimum, range.mMaximum));
        }
        AudioObjectPropertyAddress bufAddr = Address(kAudioDevicePropertyBufferFrameSize);
        AudioObjectSetPropertyData(out, &bufAddr, 0, nullptr, sizeof(frames), &frames);
        GetProperty(out, kAudioDevicePropertyBufferFrameSize, kAudioObjectPropertyScopeGlobal, frames);
        blockFrames_ = std::max<UInt32>(32, frames);

        // Output unit: AUHAL on the output device, our render callback.
        AudioComponentDescription desc{kAudioUnitType_Output, kAudioUnitSubType_HALOutput, kAudioUnitManufacturer_Apple, 0, 0};
        AudioComponent comp = AudioComponentFindNext(nullptr, &desc);
        if (comp == nullptr) {
            error = "no CoreAudio output unit";
            return false;
        }
        OSStatus st = AudioComponentInstanceNew(comp, &outputUnit_);
        if (st != noErr) {
            error = OsText("cannot create the output unit", st);
            return false;
        }
        AudioUnitSetProperty(outputUnit_, kAudioOutputUnitProperty_CurrentDevice, kAudioUnitScope_Global, 0, &out, sizeof(out));
        const AudioStreamBasicDescription fmt = FloatStereo(rate_);
        AudioUnitSetProperty(outputUnit_, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Input, 0, &fmt, sizeof(fmt));
        UInt32 maxFrames = std::max<UInt32>(blockFrames_, 4096);
        AudioUnitSetProperty(outputUnit_, kAudioUnitProperty_MaximumFramesPerSlice, kAudioUnitScope_Global, 0, &maxFrames, sizeof(maxFrames));
        AURenderCallbackStruct render{&CoreAudioDevice::Render, this};
        st = AudioUnitSetProperty(outputUnit_, kAudioUnitProperty_SetRenderCallback, kAudioUnitScope_Input, 0, &render, sizeof(render));
        if (st == noErr) st = AudioUnitInitialize(outputUnit_);
        if (st != noErr) {
            error = OsText("cannot set up the audio output", st);
            Close();
            return false;
        }
        scratchL_.assign(maxFrames, 0.0f);
        scratchR_.assign(maxFrames, 0.0f);
        inL_.assign(maxFrames, 0.0f);
        inR_.assign(maxFrames, 0.0f);
        captureL_.assign(maxFrames, 0.0f);
        captureR_.assign(maxFrames, 0.0f);
        interleaved_.assign(static_cast<std::size_t>(maxFrames) * kChannels, 0.0f);

        // Input unit (optional): AUHAL with input on, output off.
        AudioObjectID in = kAudioObjectUnknown;
        if (!inputUid.empty()) in = DeviceByUid(inputUid);
        if (in == kAudioObjectUnknown) GetProperty(kAudioObjectSystemObject, kAudioHardwarePropertyDefaultInputDevice, kAudioObjectPropertyScopeGlobal, in);
        UInt32 inLatency = 0;
        if (in != kAudioObjectUnknown && OpenInput(in, comp, fmt, maxFrames)) {
            inLatency = SideLatency(in, kAudioObjectPropertyScopeInput);
            std::lock_guard lock(mutex_);
            inputUid_ = DeviceString(in, kAudioDevicePropertyDeviceUID);
        }
        roundTrip_ = SideLatency(out, kAudioObjectPropertyScopeOutput) + inLatency + 2 * blockFrames_;

        running_.store(true);
        if (inputUnit_ != nullptr) AudioOutputUnitStart(inputUnit_);
        st = AudioOutputUnitStart(outputUnit_);
        if (st != noErr) {
            error = OsText("cannot start the audio output", st);
            running_.store(false);
            Close();
            return false;
        }
        return true;
    }

    bool OpenInput(AudioObjectID device, AudioComponent comp, const AudioStreamBasicDescription& fmt, UInt32 maxFrames) {
        if (AudioComponentInstanceNew(comp, &inputUnit_) != noErr) {
            inputUnit_ = nullptr;
            return false;
        }
        UInt32 on = 1, off = 0;
        bool ok = AudioUnitSetProperty(inputUnit_, kAudioOutputUnitProperty_EnableIO, kAudioUnitScope_Input, 1, &on, sizeof(on)) == noErr &&
                  AudioUnitSetProperty(inputUnit_, kAudioOutputUnitProperty_EnableIO, kAudioUnitScope_Output, 0, &off, sizeof(off)) == noErr &&
                  AudioUnitSetProperty(inputUnit_, kAudioOutputUnitProperty_CurrentDevice, kAudioUnitScope_Global, 0, &device, sizeof(device)) == noErr;
        // What we read out of it (element 1, output scope): our format; it converts.
        ok = ok && AudioUnitSetProperty(inputUnit_, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Output, 1, &fmt, sizeof(fmt)) == noErr;
        AudioUnitSetProperty(inputUnit_, kAudioUnitProperty_MaximumFramesPerSlice, kAudioUnitScope_Global, 0, &maxFrames, sizeof(maxFrames));
        AURenderCallbackStruct cb{&CoreAudioDevice::InputArrived, this};
        ok = ok && AudioUnitSetProperty(inputUnit_, kAudioOutputUnitProperty_SetInputCallback, kAudioUnitScope_Global, 0, &cb, sizeof(cb)) == noErr;
        ok = ok && AudioUnitInitialize(inputUnit_) == noErr;
        if (!ok) {
            AudioComponentInstanceDispose(inputUnit_);
            inputUnit_ = nullptr;
        }
        return ok;
    }

    void Close() {
        if (outputUnit_ != nullptr) {
            AudioOutputUnitStop(outputUnit_);
            AudioUnitUninitialize(outputUnit_);
            AudioComponentInstanceDispose(outputUnit_);
            outputUnit_ = nullptr;
        }
        if (inputUnit_ != nullptr) {
            AudioOutputUnitStop(inputUnit_);
            AudioUnitUninitialize(inputUnit_);
            AudioComponentInstanceDispose(inputUnit_);
            inputUnit_ = nullptr;
        }
    }

    // The input device's thread: its samples into the ring (interleaved).
    static OSStatus InputArrived(void* self, AudioUnitRenderActionFlags* flags, const AudioTimeStamp* time, UInt32 bus, UInt32 frames,
                                 AudioBufferList*) {
        auto* d = static_cast<CoreAudioDevice*>(self);
        frames = std::min<UInt32>(frames, static_cast<UInt32>(d->captureL_.size()));
        struct {
            AudioBufferList list;
            AudioBuffer second;
        } buffers{};
        buffers.list.mNumberBuffers = 2;
        buffers.list.mBuffers[0] = {1, frames * static_cast<UInt32>(sizeof(float)), d->captureL_.data()};
        buffers.second = {1, frames * static_cast<UInt32>(sizeof(float)), d->captureR_.data()};
        if (AudioUnitRender(d->inputUnit_, flags, time, bus, frames, &buffers.list) != noErr) return noErr;
        for (UInt32 i = 0; i < frames; ++i) {
            d->interleaved_[i * kChannels] = d->captureL_[i];
            d->interleaved_[i * kChannels + 1] = d->captureR_[i];
        }
        if (d->ring_.Write(d->interleaved_.data(), frames * kChannels) < frames * kChannels) d->xruns_.fetch_add(1);
        return noErr;
    }

    // The output device's thread: MIDI, then the engine, a block at a time.
    static OSStatus Render(void* self, AudioUnitRenderActionFlags*, const AudioTimeStamp*, UInt32, UInt32 frames, AudioBufferList* io) {
        auto* d = static_cast<CoreAudioDevice*>(self);
        auto* outL = static_cast<float*>(io->mBuffers[0].mData);
        auto* outR = io->mNumberBuffers > 1 ? static_cast<float*>(io->mBuffers[1].mData) : nullptr;
        const bool input = d->inputUnit_ != nullptr;
        UInt32 done = 0;
        while (done < frames) {
            const UInt32 n = std::min(frames - done, d->blockFrames_);
            // Input for these frames, if it has arrived (silence if it hasn't).
            std::fill(d->inL_.begin(), d->inL_.begin() + n, 0.0f);
            std::fill(d->inR_.begin(), d->inR_.begin() + n, 0.0f);
            if (input) {
                float pair[2];
                for (UInt32 i = 0; i < n && d->ring_.AvailableToRead() >= kChannels; ++i) {
                    d->ring_.Read(pair, kChannels);
                    d->inL_[i] = pair[0];
                    d->inR_[i] = pair[1];
                }
            }
            const float* inputs[2] = {d->inL_.data(), d->inR_.data()};
            d->midiQueues_.Drain(*d->engine_);
            d->engine_->Process(inputs, input ? kChannels : 0, d->scratchL_.data(), d->scratchR_.data(), n);
            std::copy_n(d->scratchL_.begin(), n, outL + done);
            if (outR != nullptr) std::copy_n(d->scratchR_.begin(), n, outR + done);
            done += n;
        }
        return noErr;
    }

    Engine* engine_ = nullptr;
    AudioUnit outputUnit_ = nullptr;
    AudioUnit inputUnit_ = nullptr;
    Float64 rate_ = 48000.0;
    UInt32 blockFrames_ = kWantedBufferFrames;
    std::uint32_t roundTrip_ = 0;
    std::atomic<bool> running_{false};
    std::atomic<std::uint64_t> xruns_{0};
    core::AudioRingBuffer ring_{1 << 16}; // input waiting for the output side (~0.7 s stereo at 48 kHz)
    std::vector<float> scratchL_, scratchR_, inL_, inR_, captureL_, captureR_, interleaved_;
    mutable std::mutex mutex_;
    std::string inputUid_;
    MidiInputQueues midiQueues_;
    MacMidi midi_{midiQueues_};
};

} // namespace

std::unique_ptr<AudioDevice> CreateCoreAudioDevice() { return std::make_unique<CoreAudioDevice>(); }

} // namespace rgsdaw::audio

#endif
