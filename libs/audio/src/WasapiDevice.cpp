// Windows audio: WASAPI in shared mode, event-driven, with MIDI keyboards
// through WinMM.
//
// Output goes to the default render endpoint (follows the Windows default);
// input comes from a capture endpoint (the default, an M4 when there is one,
// or the one chosen). Both run float stereo at the output's mix rate, with
// Windows converting format, rate and channel count (AUTOCONVERTPCM). One
// thread does everything: it waits on the render event, takes what the
// capture side has, runs the engine in blocks of BlockFrames and writes the
// result. On Windows 10 and later it asks for the engine's smallest shared
// period (IAudioClient3), typically 128-480 frames at 48 kHz; otherwise the
// default 10 ms.

#include "rgsdaw/audio/AudioDevice.h"

#if defined(_WIN32)

#include "MidiInput.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
// clang-format off
#include <mmsystem.h>
#include <audioclient.h>
#include <avrt.h>
#include <mmdeviceapi.h>
#include <propidl.h>
#include <propkeydef.h>
// clang-format on

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>

namespace rgsdaw::audio {

namespace {

constexpr std::uint32_t kChannels = 2;
// Defined here: MinGW only declares them, and INITGUID would define every GUID in the headers.
const PROPERTYKEY kFriendlyName = {{0xa45c254e, 0xdf1c, 0x4efd, {0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0}}, 14};
const GUID kFloatSubtype = {0x00000003, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}};
constexpr REFERENCE_TIME kDefaultBuffer = 100000; // 10 ms, in 100 ns units

template <typename T>
void SafeRelease(T*& p) {
    if (p != nullptr) {
        p->Release();
        p = nullptr;
    }
}

std::string Utf8(const wchar_t* w) {
    if (w == nullptr) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
    if (n <= 1) return {};
    std::string out(static_cast<std::size_t>(n - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w, -1, out.data(), n, nullptr, nullptr);
    return out;
}

std::wstring Wide(const std::string& s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    std::wstring out(static_cast<std::size_t>(std::max(0, n - 1)), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, out.data(), n);
    return out;
}

std::string HrText(HRESULT hr) {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "0x%08lX", static_cast<unsigned long>(hr));
    return buf;
}

// COM for this thread, if it isn't on already (SDL may have it on, as STA).
struct ComScope {
    bool mine = false;
    ComScope() {
        const HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        mine = SUCCEEDED(hr); // S_OK or S_FALSE; RPC_E_CHANGED_MODE: already on, as STA, which is fine
    }
    ~ComScope() {
        if (mine) CoUninitialize();
    }
};

// Float stereo at `rate`: what we hand WASAPI; it converts to the device.
WAVEFORMATEXTENSIBLE FloatStereo(DWORD rate) {
    WAVEFORMATEXTENSIBLE f{};
    f.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
    f.Format.nChannels = kChannels;
    f.Format.nSamplesPerSec = rate;
    f.Format.wBitsPerSample = 32;
    f.Format.nBlockAlign = static_cast<WORD>(kChannels * 4);
    f.Format.nAvgBytesPerSec = rate * f.Format.nBlockAlign;
    f.Format.cbSize = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
    f.Samples.wValidBitsPerSample = 32;
    f.dwChannelMask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT;
    f.SubFormat = kFloatSubtype;
    return f;
}

// Capture endpoints: id (the endpoint id) and friendly name.
std::vector<InputDevice> CaptureEndpoints() {
    std::vector<InputDevice> out;
    IMMDeviceEnumerator* en = nullptr;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator),
                                reinterpret_cast<void**>(&en)))) {
        return out;
    }
    IMMDeviceCollection* list = nullptr;
    if (SUCCEEDED(en->EnumAudioEndpoints(eCapture, DEVICE_STATE_ACTIVE, &list))) {
        UINT count = 0;
        list->GetCount(&count);
        for (UINT i = 0; i < count; ++i) {
            IMMDevice* dev = nullptr;
            if (FAILED(list->Item(i, &dev))) continue;
            LPWSTR id = nullptr;
            InputDevice d;
            if (SUCCEEDED(dev->GetId(&id))) {
                d.id = Utf8(id);
                CoTaskMemFree(id);
            }
            IPropertyStore* props = nullptr;
            if (SUCCEEDED(dev->OpenPropertyStore(STGM_READ, &props))) {
                PROPVARIANT v;
                PropVariantInit(&v);
                if (SUCCEEDED(props->GetValue(kFriendlyName, &v)) && v.vt == VT_LPWSTR) d.name = Utf8(v.pwszVal);
                PropVariantClear(&v);
                SafeRelease(props);
            }
            if (d.name.empty()) d.name = d.id;
            d.channels = kChannels; // converted to stereo
            if (!d.id.empty()) out.push_back(std::move(d));
            SafeRelease(dev);
        }
        SafeRelease(list);
    }
    SafeRelease(en);
    return out;
}

// --- MIDI keyboards (WinMM) -----------------------------------------------------

class WinMidi {
public:
    explicit WinMidi(MidiInputQueues& queues) : queues_(queues) {}
    ~WinMidi() { CloseAll(); }

    // Opens every MIDI input not open yet (keyboards plugged in since), and
    // returns their names. WinMM numbers devices 0..n-1 and renumbers them
    // when one comes or goes, so a change of count reopens them all.
    std::vector<std::string> Refresh() {
        std::lock_guard lock(mutex_);
        const UINT count = std::min<UINT>(midiInGetNumDevs(), static_cast<UINT>(MidiInputQueues::kMaxPorts));
        if (count != open_.size()) {
            CloseAllLocked();
            for (UINT i = 0; i < count; ++i) {
                MIDIINCAPSW caps{};
                Port port;
                port.index = i;
                if (midiInGetDevCapsW(i, &caps, sizeof(caps)) == MMSYSERR_NOERROR) port.name = Utf8(caps.szPname);
                port.self = this;
                open_.push_back(port);
            }
            for (Port& p : open_) {
                if (midiInOpen(&p.handle, p.index, reinterpret_cast<DWORD_PTR>(&Callback), reinterpret_cast<DWORD_PTR>(&p),
                               CALLBACK_FUNCTION) == MMSYSERR_NOERROR) {
                    midiInStart(p.handle);
                } else {
                    p.handle = nullptr;
                }
            }
        }
        std::vector<std::string> names;
        for (const Port& p : open_) {
            if (p.handle != nullptr) names.push_back(p.name);
        }
        return names;
    }

    void CloseAll() {
        std::lock_guard lock(mutex_);
        CloseAllLocked();
    }

private:
    struct Port {
        UINT index = 0;
        HMIDIIN handle = nullptr;
        std::string name;
        WinMidi* self = nullptr;
    };

    void CloseAllLocked() {
        for (Port& p : open_) {
            if (p.handle == nullptr) continue;
            midiInStop(p.handle);
            midiInReset(p.handle);
            midiInClose(p.handle);
            p.handle = nullptr;
        }
        open_.clear();
    }

    // WinMM's thread: short messages into the port's queue.
    static void CALLBACK Callback(HMIDIIN, UINT msg, DWORD_PTR instance, DWORD_PTR param1, DWORD_PTR) {
        if (msg != MIM_DATA) return;
        const auto* port = reinterpret_cast<const Port*>(instance);
        const auto packed = static_cast<DWORD>(param1);
        port->self->queues_.Push(port->index, MidiMessage{static_cast<std::uint8_t>(packed & 0xFF),
                                                          static_cast<std::uint8_t>((packed >> 8) & 0xFF),
                                                          static_cast<std::uint8_t>((packed >> 16) & 0xFF)});
    }

    MidiInputQueues& queues_;
    std::mutex mutex_;
    std::vector<Port> open_; // reserved below: Port addresses are the callbacks' instance data
};

// --- Audio ----------------------------------------------------------------------

class WasapiDevice final : public AudioDevice {
public:
    WasapiDevice() = default;
    ~WasapiDevice() override { Stop(); }

    bool Start(Engine& engine, std::string& error) override {
        if (running_.load()) return true;
        engine_ = &engine;
        std::string capture;
        {
            ComScope com;
            const auto inputs = CaptureEndpoints();
            const int preferred = PreferredInputDevice(inputs);
            if (preferred >= 0 && IsM4Name(inputs[static_cast<std::size_t>(preferred)].name)) {
                capture = inputs[static_cast<std::size_t>(preferred)].id;
            }
        }
        if (!Open(capture, error)) return false;
        midi_.Refresh();
        return true;
    }

    void Stop() override {
        if (!running_.exchange(false)) return;
        if (thread_.joinable()) thread_.join();
        midi_.CloseAll();
    }

    double SampleRate() const override { return static_cast<double>(rate_.load()); }
    std::uint32_t BlockFrames() const override { return period_.load(); }
    std::uint64_t XrunCount() const override { return xruns_.load(); }
    std::string Name() const override { return "WASAPI"; }

    std::vector<InputDevice> ListInputDevices() override {
        ComScope com;
        return CaptureEndpoints();
    }

    bool SelectInputDevice(const std::string& id, std::string& error) override {
        if (engine_ == nullptr) {
            error = "audio is not running";
            return false;
        }
        Stop();
        const bool ok = Open(id, error);
        if (ok) midi_.Refresh();
        return ok;
    }

    std::string SelectedInputDevice() const override {
        std::lock_guard lock(mutex_);
        return captureId_;
    }
    std::uint32_t InputChannels() const override { return hasCapture_.load() ? kChannels : 0; }
    std::uint32_t RoundTripLatencyFrames() const override { return roundTrip_.load(); }

    std::vector<std::string> MidiInputs() override { return midi_.Refresh(); }

private:
    // Starts the audio thread, which opens the endpoints (COM stays on that
    // thread) and reports back before Open returns.
    bool Open(const std::string& captureId, std::string& error) {
        {
            std::lock_guard lock(mutex_);
            captureId_ = captureId;
            openDone_ = false;
            openError_.clear();
        }
        running_.store(true);
        thread_ = std::thread([this, captureId] { Run(captureId); });
        std::unique_lock lock(mutex_);
        openCv_.wait(lock, [this] { return openDone_; });
        if (!openError_.empty()) {
            error = openError_;
            lock.unlock();
            running_.store(false);
            if (thread_.joinable()) thread_.join();
            return false;
        }
        return true;
    }

    void ReportOpen(std::string error) {
        {
            std::lock_guard lock(mutex_);
            openError_ = std::move(error);
            openDone_ = true;
        }
        openCv_.notify_all();
    }

    void Run(std::string captureId) {
        ComScope com;
        IMMDeviceEnumerator* en = nullptr;
        IMMDevice* outDev = nullptr;
        IMMDevice* inDev = nullptr;
        IAudioClient* out = nullptr;
        IAudioClient* in = nullptr;
        IAudioRenderClient* render = nullptr;
        IAudioCaptureClient* capture = nullptr;
        HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        HANDLE task = nullptr;
        auto cleanup = [&] {
            if (out != nullptr) out->Stop();
            if (in != nullptr) in->Stop();
            SafeRelease(capture);
            SafeRelease(render);
            SafeRelease(in);
            SafeRelease(out);
            SafeRelease(inDev);
            SafeRelease(outDev);
            SafeRelease(en);
            if (event != nullptr) CloseHandle(event);
            if (task != nullptr) AvRevertMmThreadCharacteristics(task);
        };
        auto fail = [&](const std::string& what, HRESULT hr) {
            cleanup();
            ReportOpen(what + " (" + HrText(hr) + ")");
        };

        HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator),
                                      reinterpret_cast<void**>(&en));
        if (FAILED(hr)) return fail("cannot list audio devices", hr);
        hr = en->GetDefaultAudioEndpoint(eRender, eConsole, &outDev);
        if (FAILED(hr)) return fail("no audio output device", hr);
        hr = outDev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(&out));
        if (FAILED(hr)) return fail("cannot open the audio output", hr);

        // The output's own rate: no resampling of our mix.
        WAVEFORMATEX* mix = nullptr;
        hr = out->GetMixFormat(&mix);
        if (FAILED(hr)) return fail("cannot read the output format", hr);
        const DWORD rate = mix->nSamplesPerSec;
        CoTaskMemFree(mix);
        WAVEFORMATEXTENSIBLE fmt = FloatStereo(rate);
        const DWORD flags = AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;

        // The smallest shared period (Windows 10+), else 10 ms.
        UINT32 period = 0;
        bool lowLatency = false;
        IAudioClient3* out3 = nullptr;
        if (SUCCEEDED(out->QueryInterface(__uuidof(IAudioClient3), reinterpret_cast<void**>(&out3)))) {
            UINT32 def = 0, fundamental = 0, minP = 0, maxP = 0;
            if (SUCCEEDED(out3->GetSharedModeEnginePeriod(&fmt.Format, &def, &fundamental, &minP, &maxP)) && minP > 0 &&
                SUCCEEDED(out3->InitializeSharedAudioStream(AUDCLNT_STREAMFLAGS_EVENTCALLBACK, minP, &fmt.Format, nullptr))) {
                period = minP;
                lowLatency = true;
            }
            SafeRelease(out3);
        }
        if (!lowLatency) {
            // InitializeSharedAudioStream doesn't take AUTOCONVERTPCM; the
            // plain path does (and is what older Windows has).
            hr = out->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, kDefaultBuffer, 0, &fmt.Format, nullptr);
            if (FAILED(hr)) return fail("cannot start the audio output", hr);
            REFERENCE_TIME def = 0, minimum = 0;
            out->GetDevicePeriod(&def, &minimum);
            period = static_cast<UINT32>(static_cast<double>(def) * 1e-7 * rate + 0.5);
        }
        UINT32 bufferFrames = 0;
        out->GetBufferSize(&bufferFrames);
        period = std::clamp<UINT32>(period, 32, std::max<UINT32>(32, bufferFrames));
        hr = out->SetEventHandle(event);
        if (FAILED(hr)) return fail("cannot wait on the audio output", hr);
        hr = out->GetService(__uuidof(IAudioRenderClient), reinterpret_cast<void**>(&render));
        if (FAILED(hr)) return fail("cannot write to the audio output", hr);

        // Input: the chosen endpoint, else the default; none is fine (no input).
        if (!captureId.empty()) {
            const std::wstring wid = Wide(captureId);
            if (FAILED(en->GetDevice(wid.c_str(), &inDev))) inDev = nullptr;
        }
        if (inDev == nullptr && FAILED(en->GetDefaultAudioEndpoint(eCapture, eConsole, &inDev))) inDev = nullptr;
        if (inDev != nullptr && SUCCEEDED(inDev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(&in)))) {
            // Polled from the render loop (no event of its own), with room for a few periods.
            if (FAILED(in->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
                                      4 * kDefaultBuffer, 0, &fmt.Format, nullptr)) ||
                FAILED(in->GetService(__uuidof(IAudioCaptureClient), reinterpret_cast<void**>(&capture)))) {
                SafeRelease(capture);
                SafeRelease(in);
            }
        }
        if (captureId.empty() && inDev != nullptr) {
            LPWSTR id = nullptr;
            if (SUCCEEDED(inDev->GetId(&id))) {
                std::lock_guard lock(mutex_);
                captureId_ = Utf8(id);
                CoTaskMemFree(id);
            }
        }

        // Latency: each side's stream latency plus a period of buffering each.
        REFERENCE_TIME outLatency = 0, inLatency = 0;
        out->GetStreamLatency(&outLatency);
        if (in != nullptr) in->GetStreamLatency(&inLatency);
        rate_.store(rate);
        period_.store(period);
        hasCapture_.store(capture != nullptr);
        roundTrip_.store(static_cast<std::uint32_t>(static_cast<double>(outLatency + inLatency) * 1e-7 * rate) + 2 * period);

        // Pre-fill the output with silence, then start.
        BYTE* data = nullptr;
        if (SUCCEEDED(render->GetBuffer(bufferFrames, &data))) render->ReleaseBuffer(bufferFrames, AUDCLNT_BUFFERFLAGS_SILENT);
        if (in != nullptr) in->Start();
        hr = out->Start();
        if (FAILED(hr)) return fail("cannot start the audio output", hr);
        DWORD taskIndex = 0;
        task = AvSetMmThreadCharacteristicsW(L"Pro Audio", &taskIndex);
        ReportOpen({});

        std::vector<float> outL(period), outR(period), inL(period), inR(period);
        std::vector<float> ring(static_cast<std::size_t>(rate) * kChannels, 0.0f); // 1 s of captured input
        std::size_t ringRead = 0, ringCount = 0;
        const float* inputs[2] = {inL.data(), inR.data()};
        while (running_.load()) {
            if (WaitForSingleObject(event, 200) != WAIT_OBJECT_0) continue;
            // Input waiting: into the ring.
            for (UINT32 packet = 0; capture != nullptr && SUCCEEDED(capture->GetNextPacketSize(&packet)) && packet > 0;) {
                BYTE* src = nullptr;
                UINT32 frames = 0;
                DWORD bufFlags = 0;
                if (FAILED(capture->GetBuffer(&src, &frames, &bufFlags, nullptr, nullptr))) break;
                if (bufFlags & AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY) xruns_.fetch_add(1);
                const auto* f = reinterpret_cast<const float*>(src);
                for (UINT32 i = 0; i < frames; ++i) {
                    if (ringCount == ring.size() / kChannels) { // full: drop the oldest
                        ringRead = (ringRead + 1) % (ring.size() / kChannels);
                        --ringCount;
                    }
                    const std::size_t at = ((ringRead + ringCount) % (ring.size() / kChannels)) * kChannels;
                    const bool silent = (bufFlags & AUDCLNT_BUFFERFLAGS_SILENT) != 0;
                    ring[at] = silent ? 0.0f : f[i * kChannels];
                    ring[at + 1] = silent ? 0.0f : f[i * kChannels + 1];
                    ++ringCount;
                }
                capture->ReleaseBuffer(frames);
            }
            // Room in the output: fill it, a block (at most a period) at a time.
            UINT32 padding = 0;
            hr = out->GetCurrentPadding(&padding);
            if (hr == AUDCLNT_E_DEVICE_INVALIDATED) break; // unplugged; the app sees no more blocks
            if (FAILED(hr)) continue;
            if (padding == 0) xruns_.fetch_add(1); // ran dry before we got here
            UINT32 room = bufferFrames - padding;
            while (room > 0 && running_.load()) {
                const UINT32 frames = std::min(room, period);
                for (UINT32 i = 0; i < frames; ++i) {
                    if (ringCount > 0) {
                        inL[i] = ring[ringRead * kChannels];
                        inR[i] = ring[ringRead * kChannels + 1];
                        ringRead = (ringRead + 1) % (ring.size() / kChannels);
                        --ringCount;
                    } else {
                        inL[i] = inR[i] = 0.0f;
                    }
                }
                midiQueues_.Drain(*engine_); // keys pressed since the last block play in this one
                engine_->Process(inputs, capture != nullptr ? kChannels : 0, outL.data(), outR.data(), frames);
                if (FAILED(render->GetBuffer(frames, &data))) break;
                auto* dst = reinterpret_cast<float*>(data);
                for (UINT32 i = 0; i < frames; ++i) {
                    dst[i * kChannels] = outL[i];
                    dst[i * kChannels + 1] = outR[i];
                }
                render->ReleaseBuffer(frames, 0);
                room -= frames;
            }
        }
        cleanup();
    }

    Engine* engine_ = nullptr;
    std::thread thread_;
    std::atomic<bool> running_{false};
    std::atomic<DWORD> rate_{48000};
    std::atomic<std::uint32_t> period_{480};
    std::atomic<std::uint32_t> roundTrip_{0};
    std::atomic<bool> hasCapture_{false};
    std::atomic<std::uint64_t> xruns_{0};
    mutable std::mutex mutex_;
    std::condition_variable openCv_;
    bool openDone_ = false;
    std::string openError_;
    std::string captureId_;
    MidiInputQueues midiQueues_;
    WinMidi midi_{midiQueues_};
};

} // namespace

std::unique_ptr<AudioDevice> CreateWasapiDevice() { return std::make_unique<WasapiDevice>(); }

} // namespace rgsdaw::audio

#endif
