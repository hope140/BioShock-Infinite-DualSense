#include "transport/game_audio_capture.h"
#include "common/feedback_clock.h"
#include "common/logger.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <audioclient.h>
#include <mmdeviceapi.h>
#include <wrl/client.h>
#if __has_include(<audioclientactivationparams.h>)
#include <audioclientactivationparams.h>
#endif

#include <algorithm>
#include <cmath>
#include <cstring>
#include <cwchar>
#include <iterator>
#include <memory>
#include <utility>
#include <new>
#include <system_error>

namespace bsi_ds {
namespace game_audio {
namespace {

// Butterworth sections, Q = 1/sqrt(2), normalized for 48 kHz. Coefficients
// are made once, not in the inner loop. First remove DC and subsonic drift.
std::array<float, 5> Coeff(float hz, bool highpass) {
    const double w = 6.283185307179586 * hz / Analyzer::kRate;
    const double c = std::cos(w), a = std::sin(w) * 0.7071067811865476;
    const float b = static_cast<float>((1.0 + (highpass ? c : -c)) / (2.0 * (1.0 + a)));
    return {b, highpass ? -2*b : 2*b, b, static_cast<float>(-2*c / (1+a)), static_cast<float>((1-a) / (1+a))};
}

struct FilterBank {
    const std::array<float, 5> dc = Coeff(28, true), bass = Coeff(178, false);
    const std::array<float, 5> midLo = Coeff(620, true), midHi = Coeff(2050, false);
    const std::array<float, 5> presenceLo = Coeff(2650, true), presenceHi = Coeff(6300, false);
    const std::array<float, 5> air = Coeff(6800, true);
};

} // namespace

float Analyzer::Biquad::Run(float value, const std::array<float, 5>& b) {
    const float y = b[0] * value + z1;
    z1 = b[1] * value - b[3] * y + z2;
    z2 = b[2] * value - b[4] * y;
    if (std::fabs(z1) < 1e-18f) z1 = 0;
    if (std::fabs(z2) < 1e-18f) z2 = 0;
    return y;
}

float Analyzer::Channel::Sample(float x, unsigned frame) {
    static const FilterBank filters{};
    const float low = bass.Run(dc.Run(x, filters.dc), filters.bass);
    const float mid = midHi.Run(midLo.Run(x, filters.midLo), filters.midHi);
    const float high = presenceHi.Run(presenceLo.Run(x, filters.presenceLo), filters.presenceHi);
    const float detail = air.Run(x, filters.air);
    // A 32 ms history of the speech band at 8 kHz is enough for pitch rejection.
    midSample = mid;
    if (frame % 6 == 0) {
        midHistory[historyAt] = mid;
        historyAt = (historyAt + 1) & 255;
        if (historyUsed < 256) ++historyUsed;
    }
    lowSq += low * low;
    midSq += mid * mid;
    highSq += high * high;
    airSq += detail * detail;
    if (frame < kBlockFrames / 2) firstHalf += detail * detail;
    peak = std::max(peak, std::fabs(detail));
    if ((detail < 0) != (previousAir < 0)) ++crossings;
    previousAir = detail;
    return detail;
}

bool Analyzer::Channel::Periodic() const {
    // Normalized autocorrelation, 80..364 Hz. Only evaluate this when a
    // possible broadband hit also contains substantial voice-band energy.
    for (unsigned lag = 22; lag <= 100 && lag + 40 <= historyUsed; ++lag) {
        const unsigned n = std::min(80u, historyUsed - lag);
        float aa = 0, bb = 0, ab = 0;
        for (unsigned i = 1; i <= n; ++i) {
            const float a = midHistory[(historyAt - i) & 255];
            const float b = midHistory[(historyAt - i - lag) & 255];
            aa += a * a;
            bb += b * b;
            ab += a * b;
        }
        if (ab > 0 && ab * ab > 0.78f * aa * bb) return true;
    }
    return false;
}

bool Analyzer::Channel::Finish(bool stereo, bool centered) {
    const float low = std::sqrt(lowSq / kBlockFrames);
    const float mid = std::sqrt(midSq / kBlockFrames);
    const float high = std::sqrt(highSq / kBlockFrames);
    const float detail = std::sqrt(airSq / kBlockFrames);
    const float texture = high + detail;

    // Stereo loopback can downmix the mod's own rear-channel output. Demand
    // independent aperiodic upper-band energy across both half-windows. Neither
    // a bass tone, a single edge nor a sustained sound can sustain an impulse.
    const bool broadband = detail > (stereo ? 0.0025f : 0.0015f) && high > 0.002f && mid > 0.0018f &&
                           crossings >= 65 && peak > detail * 1.94f && peak < detail * 7.5f &&
                           firstHalf > airSq * 0.045f && firstHalf < airSq * 0.955f;
    // Centered dialogue is usually dominated by the mid band. A separate
    // wideband transient can still qualify on either side in the same block.
    const bool voiceLike = broadband && ((centered && mid > texture * 0.72f) ||
                                        (mid > texture * 1.8f && low < mid * 1.6f) ||
                                        (mid > texture * 0.95f && Periodic()));
    const bool impact = broadband && !voiceLike && low > (stereo ? 0.017f : 0.012f) &&
                        low > lastLow * 1.25f + 0.004f && texture > lastTexture * 1.45f + 0.002f &&
                        detail > low * (stereo ? 0.045f : 0.024f);
    if (cooldown) --cooldown;
    envelope *= 0.74f;
    if (envelope < 0.001f) envelope = 0;
    if (impact && !cooldown) {
        envelope = std::min(stereo ? 0.34f : 0.46f, low * 2.8f + texture * 0.6f);
        cooldown = 15; // at most one transient per side per 150 ms
    }

    // A texture heuristic, not recognition of weather. Reject bass-heavy
    // music, voiced material and sharp changes in the broadband noise floor.
    const bool diffuse = broadband && !voiceLike && texture < 0.16f && low < texture * 0.40f &&
                         mid < texture * 1.1f && detail > high * 0.26f &&
                         texture < lastTexture * 1.85f && texture > lastTexture * 0.54f;
    lastLow = low;
    lastTexture = texture;
    lowSq = midSq = highSq = airSq = firstHalf = peak = 0;
    crossings = 0;
    return diffuse;
}

GameAudioLevels Analyzer::Process(const int16_t* pcm, unsigned frames, unsigned channels, uint64_t nowMs) {
    if (!pcm || (channels != 6 && channels != 4 && channels != 2)) {
        Reset();
        return {};
    }
    if (channels != channels_ || (levels_.updatedMs && nowMs - levels_.updatedMs > 120)) Reset();
    channels_ = channels;
    for (unsigned i = 0; i < frames; ++i, pcm += channels) {
        // Ignore every rear/surround channel, including both DualSense grips.
        const float l = left_.Sample(pcm[0] * (1.0f / 32768.0f), buffered_);
        const float r = right_.Sample(pcm[1] * (1.0f / 32768.0f), buffered_);
        correlation_ += l * r;
        midCorrelation_ += left_.midSample * right_.midSample;
        if (++buffered_ < kBlockFrames) continue;
        buffered_ = 0;
        const bool stereo = channels == 2;
        const float scale = std::sqrt(left_.airSq * right_.airSq);
        const bool decorrelated = std::fabs(correlation_) < scale * (stereo ? 0.52f : 0.68f);
        const float midScale = std::sqrt(left_.midSq * right_.midSq);
        const bool centered = midCorrelation_ > 0.86f * midScale &&
                              std::min(left_.midSq, right_.midSq) > 0.35f * std::max(left_.midSq, right_.midSq);
        correlation_ = midCorrelation_ = 0;
        const bool leftDiffuse = left_.Finish(stereo, centered);
        const bool rightDiffuse = right_.Finish(stereo, centered);
        const float weak = std::min(left_.lastTexture, right_.lastTexture);
        const float strong = std::max(left_.lastTexture, right_.lastTexture);
        if (decorrelated && leftDiffuse && rightDiffuse && weak > strong * 0.35f) {
            if (diffuseBlocks_ < 100) ++diffuseBlocks_;
        } else {
            diffuseBlocks_ = diffuseBlocks_ > 5 ? diffuseBlocks_ - 5 : 0;
        }
        // Require sustained diffuse texture (at least 0.6 s; 0.8 s for stereo).
        if (diffuseBlocks_ >= (stereo ? 80u : 60u) && leftDiffuse && rightDiffuse && decorrelated) {
            const float target = std::min(stereo ? 0.18f : 0.25f, weak * 4.0f);
            rainEnvelope_ += 0.1f * (target - rainEnvelope_);
        } else {
            rainEnvelope_ *= 0.70f;
            if (rainEnvelope_ < 0.001f) rainEnvelope_ = 0;
        }
        levels_ = {left_.envelope, right_.envelope, rainEnvelope_, nowMs};
    }
    return levels_;
}

} // namespace game_audio

namespace {

constexpr DWORD kFreshMs = 120;
using Microsoft::WRL::ComPtr;
using Event = std::unique_ptr<void, decltype(&CloseHandle)>;

bool IsGameHost() {
    wchar_t name[32768]{};
    const DWORD length = GetModuleFileNameW(nullptr, name, static_cast<DWORD>(std::size(name)));
    if (!length || length >= std::size(name)) return false;
    const auto* slash = std::wcsrchr(name, L'\\');
    return slash && _wcsicmp(slash + 1, L"BioShockInfinite.exe") == 0;
}

#if defined(VIRTUAL_AUDIO_DEVICE_PROCESS_LOOPBACK)

template<class Function>
Function Resolve(HMODULE module, const char* name) {
    Function fn = nullptr;
    const auto raw = module ? GetProcAddress(module, name) : nullptr;
    static_assert(sizeof(fn) == sizeof(raw));
    std::memcpy(&fn, &raw, sizeof(fn));
    return fn;
}

bool ProcessLoopbackSupported() {
    using GetVersionFn = LONG(WINAPI*)(OSVERSIONINFOW*);
    const auto version = Resolve<GetVersionFn>(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion");
    OSVERSIONINFOW os{};
    os.dwOSVersionInfoSize = sizeof(os);
    return version && version(&os) == 0 && os.dwBuildNumber >= 20348;
}

// A late callback owns only its COM reference, event and activation parameters.
// It cannot dereference GameAudioCapture, its stop event or the game worker.
class Activation final : public IActivateAudioInterfaceCompletionHandler, public IAgileObject {
public:
    Activation() {
        activation_.ActivationType = AUDIOCLIENT_ACTIVATION_TYPE_PROCESS_LOOPBACK;
        activation_.ProcessLoopbackParams.TargetProcessId = GetCurrentProcessId();
        activation_.ProcessLoopbackParams.ProcessLoopbackMode = PROCESS_LOOPBACK_MODE_INCLUDE_TARGET_PROCESS_TREE;
        args.vt = VT_BLOB;
        args.blob.cbSize = sizeof(activation_);
        args.blob.pBlobData = reinterpret_cast<BYTE*>(&activation_);
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** out) override {
        if (!out) return E_POINTER;
        *out = nullptr;
        if (id == __uuidof(IUnknown) || id == __uuidof(IActivateAudioInterfaceCompletionHandler))
            *out = static_cast<IActivateAudioInterfaceCompletionHandler*>(this);
        else if (id == __uuidof(IAgileObject))
            *out = static_cast<IAgileObject*>(this);
        else return E_NOINTERFACE;
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs_; }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG refs = --refs_;
        if (!refs) delete this;
        return refs;
    }
    HRESULT STDMETHODCALLTYPE ActivateCompleted(IActivateAudioInterfaceAsyncOperation*) override {
        SetEvent(done.get());
        return S_OK;
    }
    bool Pending() const { return refs_.load() > 1; }

    Event done{CreateEventW(nullptr, TRUE, FALSE, nullptr), CloseHandle};
    PROPVARIANT args{}; // borrowed blob points to activation_ for the life of this object
private:
    std::atomic<ULONG> refs_{1};
    AUDIOCLIENT_ACTIVATION_PARAMS activation_{};
};

using ActivateFn = decltype(&ActivateAudioInterfaceAsync);

HRESULT ActivateGame(ActivateFn activate, HANDLE stop, ComPtr<IAudioClient>& client) {
    ComPtr<Activation> callback;
    callback.Attach(new (std::nothrow) Activation);
    if (!callback || !callback->done) return E_OUTOFMEMORY;
    ComPtr<IActivateAudioInterfaceAsyncOperation> operation;
    HRESULT hr = activate(VIRTUAL_AUDIO_DEVICE_PROCESS_LOOPBACK, __uuidof(IAudioClient),
                          &callback->args, callback.Get(), operation.GetAddressOf());
    if (SUCCEEDED(hr) && operation) {
        const HANDLE wait[] = {stop, callback->done.get()};
        const DWORD result = WaitForMultipleObjects(2, wait, FALSE, 2000);
        if (result == WAIT_OBJECT_0 + 1) {
            HRESULT status = E_FAIL;
            ComPtr<IUnknown> raw;
            hr = operation->GetActivateResult(&status, raw.GetAddressOf());
            if (SUCCEEDED(hr)) hr = status;
            if (SUCCEEDED(hr)) hr = raw ? raw.As(&client) : E_NOINTERFACE;
        } else {
            hr = result == WAIT_TIMEOUT ? HRESULT_FROM_WIN32(ERROR_TIMEOUT) : E_ABORT;
        }
    }
    operation.Reset();
    // Windows can still hold this callback when cancellation wins. Keep
    // its code resident in this exceptional case, never wait indefinitely
    // or free a callback which MMDevAPI may yet invoke.
    for (unsigned i = 0; callback->Pending() && i < 10; ++i) Sleep(1);
    if (callback->Pending()) {
        HMODULE retained = nullptr;
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                           reinterpret_cast<LPCWSTR>(&ActivateGame), &retained);
    }
    if (SUCCEEDED(hr) && !client) hr = E_NOINTERFACE;
    return hr;
}

struct ProcessStream {
    Event ready{CreateEventW(nullptr, FALSE, FALSE, nullptr), CloseHandle};
    ComPtr<IAudioClient> client;
    ComPtr<IAudioCaptureClient> frames;
    unsigned channels = 0;

    ~ProcessStream() { if (client) client->Stop(); }

    HRESULT Open(ActivateFn activate, HANDLE stop) {
        if (!ready) return E_OUTOFMEMORY;
        HRESULT hr = E_FAIL;
        for (const WORD count : {WORD{6}, WORD{4}, WORD{2}}) {
            if (WaitForSingleObject(stop, 0) != WAIT_TIMEOUT) return E_ABORT;
            // Process loopback may not implement GetMixFormat. Use a fresh
            // activation per attempted layout, never a physical device.
            ComPtr<IAudioClient> candidate;
            hr = ActivateGame(activate, stop, candidate);
            if (FAILED(hr)) return hr;
            if (WaitForSingleObject(stop, 0) != WAIT_TIMEOUT) return E_ABORT;

            WAVEFORMATEXTENSIBLE format{};
            auto& pcm = format.Format;
            pcm.wFormatTag = count == 2 ? WAVE_FORMAT_PCM : WAVE_FORMAT_EXTENSIBLE;
            pcm.nChannels = count;
            pcm.nSamplesPerSec = game_audio::Analyzer::kRate;
            pcm.wBitsPerSample = 16;
            pcm.nBlockAlign = static_cast<WORD>(count * sizeof(int16_t));
            pcm.nAvgBytesPerSec = pcm.nSamplesPerSec * pcm.nBlockAlign;
            if (count != 2) {
                pcm.cbSize = static_cast<WORD>(sizeof(format) - sizeof(pcm));
                format.Samples.wValidBitsPerSample = pcm.wBitsPerSample;
                format.dwChannelMask = count == 6 ? 0x3Fu : 0x33u; // 5.1 back or quad
                format.SubFormat = {1, 0, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}};
            }
            hr = candidate->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_LOOPBACK |
                                       AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM,
                                       1000000, 0, &pcm, nullptr);
            if (FAILED(hr)) continue;
            hr = candidate->SetEventHandle(ready.get());
            if (FAILED(hr)) return hr;
            hr = candidate->GetService(IID_PPV_ARGS(frames.GetAddressOf()));
            if (FAILED(hr)) return hr;
            hr = candidate->Start();
            if (FAILED(hr)) return hr;
            channels = count;
            client = std::move(candidate);
            return S_OK;
        }
        return hr;
    }
};

#endif

} // namespace

GameAudioCapture::~GameAudioCapture() { Stop(); }

void GameAudioCapture::Start() {
    std::lock_guard lock(lifecycle_);
    if (worker_.joinable()) return;
    stopEvent_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!stopEvent_) {
        log::Error("Game audio unavailable: cannot create worker event.");
        return;
    }
    try {
        worker_ = std::thread(&GameAudioCapture::Run, this);
    } catch (const std::system_error&) {
        CloseHandle(stopEvent_);
        stopEvent_ = nullptr;
        log::Error("Game audio unavailable: cannot start capture thread.");
    }
}

void GameAudioCapture::Stop() {
    std::lock_guard lock(lifecycle_);
    if (!worker_.joinable()) return;
    SetEvent(stopEvent_);
    worker_.join();
    CloseHandle(stopEvent_);
    stopEvent_ = nullptr;
    available_.store(false, std::memory_order_release);
    Publish({});
}

void GameAudioCapture::Publish(const GameAudioLevels& levels) {
    std::lock_guard lock(levelsLock_);
    levels_ = levels;
}

GameAudioLevels GameAudioCapture::Read() const {
    if (!Available()) return {};
    std::unique_lock lock(levelsLock_, std::try_to_lock);
    if (!lock || !levels_.updatedMs || bsi_ds::FeedbackNowMs() - levels_.updatedMs > kFreshMs) return {};
    return levels_;
}

void GameAudioCapture::Run() {
    if (!IsGameHost()) {
        log::Info("Game audio disabled outside the supported game process.");
        return;
    }
#if defined(VIRTUAL_AUDIO_DEVICE_PROCESS_LOOPBACK)
    if (!ProcessLoopbackSupported()) {
        log::Info("Game audio unavailable: process loopback requires Windows build 20348 or newer.");
        return;
    }
    const HRESULT init = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(init)) {
        log::Error("Game audio unavailable: COM 0x%08lX.", static_cast<unsigned long>(init));
        return;
    }
    HMODULE api = LoadLibraryExW(L"mmdevapi.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    const auto activate = Resolve<ActivateFn>(api, "ActivateAudioInterfaceAsync");
    const HANDLE stop = stopEvent_;
    HRESULT hr = E_NOINTERFACE;
    if (activate) {
        ProcessStream stream;
        hr = stream.Open(activate, stop);
        if (SUCCEEDED(hr)) {
            game_audio::Analyzer analyzer;
            available_.store(true, std::memory_order_release);
            log::Info("Game audio ready: current process tree only, %u channels, front pair, 48 kHz PCM16.",
                      stream.channels);
            const HANDLE wait[] = {stop, stream.ready.get()};
            while (SUCCEEDED(hr)) {
                const DWORD wake = WaitForMultipleObjects(2, wait, FALSE, kFreshMs);
                if (wake == WAIT_OBJECT_0) break;
                if (wake == WAIT_TIMEOUT) {
                    analyzer.Reset();
                    Publish({});
                    continue;
                }
                if (wake != WAIT_OBJECT_0 + 1) { hr = E_FAIL; break; }
                while (WaitForSingleObject(stop, 0) == WAIT_TIMEOUT) {
                    BYTE* data = nullptr;
                    UINT32 frames = 0;
                    DWORD flags = 0;
                    hr = stream.frames->GetBuffer(&data, &frames, &flags, nullptr, nullptr);
                    if (FAILED(hr) || hr == AUDCLNT_S_BUFFER_EMPTY) break;
                    if (flags & AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY) analyzer.Reset();
                    const auto* pcm = (flags & AUDCLNT_BUFFERFLAGS_SILENT) ? nullptr
                                      : reinterpret_cast<const int16_t*>(data);
                    const auto levels = analyzer.Process(pcm, frames, stream.channels, bsi_ds::FeedbackNowMs());
                    hr = stream.frames->ReleaseBuffer(frames);
                    if (FAILED(hr)) break;
                    Publish(levels);
                }
            }
            available_.store(false, std::memory_order_release);
            Publish({});
        }
    }
    if (FAILED(hr) && WaitForSingleObject(stop, 0) == WAIT_TIMEOUT)
        log::Error("Game audio disabled: process loopback 0x%08lX.", static_cast<unsigned long>(hr));
    if (api) FreeLibrary(api);
    CoUninitialize();
#else
    log::Info("Game audio unavailable: SDK lacks the process loopback API.");
#endif
}

} // namespace bsi_ds
