#include "transport/dualsense_audio_haptics.h"
#include <bit>
#include "common/feedback_clock.h"

#include "common/logger.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <initguid.h>
#include <combaseapi.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <endpointvolume.h>
#include <devicetopology.h>
#include <functiondiscoverykeys_devpkey.h>
#include <propvarutil.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <cwctype>
#include <memory>
#include <system_error>
#include <utility>

namespace bsi_ds {

namespace {

constexpr float kTwoPi = 6.28318530718f;

constexpr GUID kKsSubtypePcm = {
    0x00000001u, 0x0000u, 0x0010u, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}
};
constexpr GUID kKsSubtypeIeeeFloat = {
    0x00000003u, 0x0000u, 0x0010u, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}
};

using Microsoft::WRL::ComPtr;
using MixFormat = std::unique_ptr<WAVEFORMATEX, decltype(&CoTaskMemFree)>;
using Event = std::unique_ptr<void, decltype(&CloseHandle)>;

using AvSetMmThreadCharacteristicsWFn = HANDLE(WINAPI*)(LPCWSTR, LPDWORD);
using AvRevertMmThreadCharacteristicsFn = BOOL(WINAPI*)(HANDLE);

class ScopedProAudioThread {
public:
    ScopedProAudioThread() {
        avrt_ = LoadLibraryW(L"avrt.dll");
        if (avrt_) {
            auto setFn = reinterpret_cast<AvSetMmThreadCharacteristicsWFn>(
                GetProcAddress(avrt_, "AvSetMmThreadCharacteristicsW"));
            revertFn_ = reinterpret_cast<AvRevertMmThreadCharacteristicsFn>(
                GetProcAddress(avrt_, "AvRevertMmThreadCharacteristics"));
            if (setFn) {
                DWORD taskIdx = 0;
                task_ = setFn(L"Pro Audio", &taskIdx);
            }
        }
        if (!task_) {
            SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
        }
    }
    ~ScopedProAudioThread() {
        if (task_ && revertFn_) revertFn_(task_);
        if (avrt_) FreeLibrary(avrt_);
    }

private:
    HMODULE avrt_ = nullptr;
    HANDLE task_ = nullptr;
    AvRevertMmThreadCharacteristicsFn revertFn_ = nullptr;
};

struct Endpoint {
    ComPtr<IMMDevice> device;
    audio::EndpointIdentity identity;
    std::string name;
};

bool QueryEndpointVolume(IAudioEndpointVolume* volume, bool& audible, uint8_t& outPercent) {
    audible = true;
    outPercent = 255;
    if (!volume) return true; // Some virtual adapters expose no volume controls.
    BOOL muted = FALSE;
    float gain = 1.0f;
    if (FAILED(volume->GetMute(&muted)) || FAILED(volume->GetMasterVolumeLevelScalar(&gain))) return false;
    outPercent = muted ? 0 : static_cast<uint8_t>(std::clamp<int>(static_cast<int>(std::lround(gain * 100.0f)), 0, 100));
    audible = !muted && gain >= 0.05f;
    return true;
}

std::wstring ToUpperW(std::wstring s) {
    for (wchar_t& c : s) c = static_cast<wchar_t>(std::towupper(c));
    return s;
}

std::string WideToUtf8(const std::wstring& text) {
    const int length = static_cast<int>(text.size());
    const int n = WideCharToMultiByte(CP_UTF8, 0, text.data(), length, nullptr, 0, nullptr, nullptr);
    if (n <= 0) return {};
    std::string out(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), length, out.data(), n, nullptr, nullptr);
    return out;
}

std::wstring Property(IPropertyStore* store, const PROPERTYKEY& key) {
    if (!store) return {};
    PROPVARIANT pv{};
    std::wstring value;
    if (SUCCEEDED(store->GetValue(key, &pv))) {
        if (pv.vt == VT_LPWSTR && pv.pwszVal) {
            value = pv.pwszVal;
        } else if (pv.vt == VT_CLSID && pv.puuid) {
            wchar_t id[40]{};
            if (StringFromGUID2(*pv.puuid, id, 40)) value = id;
        } else if (pv.vt == (VT_VECTOR | VT_LPWSTR)) {
            for (ULONG i = 0; i < pv.calpwstr.cElems; ++i) {
                if (pv.calpwstr.pElems[i]) {
                    value += pv.calpwstr.pElems[i];
                    value += L'\n';
                }
            }
        }
    }
    PropVariantClear(&pv);
    return value;
}

std::wstring ContainerId(IPropertyStore* store) {
    const auto id = ToUpperW(Property(store, PKEY_Device_ContainerId));
    if (id.size() != 38 || id == L"{00000000-0000-0000-0000-000000000000}" ||
        id == L"{00000000-0000-0000-FFFF-FFFFFFFFFFFF}") return {};
    return id;
}

bool ContainsDualSenseVidPid(const std::wstring& upper) {
    return upper.find(L"VID_054C") != std::wstring::npos &&
           (upper.find(L"PID_0CE6") != std::wstring::npos || upper.find(L"PID_0DF2") != std::wstring::npos);
}

ComPtr<IPropertyStore> AdapterProperties(IMMDeviceEnumerator* enumerator, IMMDevice* dev) {
    ComPtr<IDeviceTopology> topology, parent;
    ComPtr<IConnector> connector, peer;
    ComPtr<IPart> part;
    if (FAILED(dev->Activate(__uuidof(IDeviceTopology), CLSCTX_ALL, nullptr,
                             reinterpret_cast<void**>(topology.GetAddressOf()))) ||
        FAILED(topology->GetConnector(0, connector.GetAddressOf())) ||
        FAILED(connector->GetConnectedTo(peer.GetAddressOf())) || FAILED(peer.As(&part)) ||
        FAILED(part->GetTopologyObject(parent.GetAddressOf()))) return {};
    LPWSTR raw = nullptr;
    if (FAILED(parent->GetDeviceId(&raw)) || !raw) return {};
    std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> parentId(raw, &CoTaskMemFree);
    ComPtr<IMMDevice> parentDevice;
    ComPtr<IPropertyStore> props;
    if (FAILED(enumerator->GetDevice(parentId.get(), parentDevice.GetAddressOf())) ||
        FAILED(parentDevice->OpenPropertyStore(STGM_READ, props.GetAddressOf()))) return {};
    return props;
}

bool IdentifyEndpoint(IMMDeviceEnumerator* enumerator, const DeviceBinding& pad, Endpoint& ep) {
    ComPtr<IPropertyStore> store;
    if (FAILED(ep.device->OpenPropertyStore(STGM_READ, store.GetAddressOf()))) return false;
    const auto friendly = Property(store.Get(), PKEY_Device_FriendlyName);
    const auto label = ToUpperW(friendly + L" " + Property(store.Get(), PKEY_DeviceInterface_FriendlyName));
    const auto instance = ToUpperW(Property(store.Get(), PKEY_Device_InstanceId));
    auto adapter = AdapterProperties(enumerator, ep.device.Get());
    const auto parent = ToUpperW(Property(adapter.Get(), PKEY_Device_InstanceId));
    const auto hardware = ToUpperW(Property(adapter.Get(), PKEY_Device_HardwareIds));
    const bool sony = ContainsDualSenseVidPid(parent) || ContainsDualSenseVidPid(instance) ||
                      ContainsDualSenseVidPid(hardware);
    const bool named = label.find(L"DUALSENSE") != std::wstring::npos;
    if (!sony && !named) return false;
    const bool usb = parent.starts_with(L"USB\\") || instance.starts_with(L"USB\\") ||
                     hardware.find(L"USB\\") != std::wstring::npos;
    const auto bus = parent + L" " + hardware;
    const bool virtualBus = parent.starts_with(L"ROOT\\") || parent.starts_with(L"SWD\\") ||
                            bus.find(L"VIRTUAL") != std::wstring::npos || bus.find(L"DSX") != std::wstring::npos;
    auto container = ContainerId(adapter.Get());
    if (container.empty()) container = ContainerId(store.Get());
    const auto adapterNode = ReadDeviceIdentity(parent.empty() ? instance : parent);
    auto& id = ep.identity;
    id = audio::IdentifyAdapter(adapterNode, container, sony && usb, virtualBus);
    if (!sony && !id.virtualDevice && !audio::SameContainer(pad.containerId, id.containerId)) return false;

    const auto slash = parent.find_last_of(L'\\');
    if (sony && !id.virtualDevice && id.mac.empty() && slash != std::wstring::npos && parent.size() - slash == 13) {
        id.mac = NormalizeMac(WideToUtf8(parent.substr(slash + 1)));
    }
    ep.name = WideToUtf8(friendly);
    return true;
}

bool SupportedFormat(const WAVEFORMATEX* mix, bool& isFloat) {
    if (!mix || mix->nChannels != 4 || !mix->nSamplesPerSec || mix->nSamplesPerSec > 384000) return false;
    bool ieee = mix->wFormatTag == WAVE_FORMAT_IEEE_FLOAT;
    bool pcm = mix->wFormatTag == WAVE_FORMAT_PCM;
    if (mix->wFormatTag == WAVE_FORMAT_EXTENSIBLE && mix->cbSize >= 22) {
        const auto* ext = reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(mix);
        ieee = ext->SubFormat == kKsSubtypeIeeeFloat;
        pcm = ext->SubFormat == kKsSubtypePcm;
    }
    isFloat = ieee && mix->wBitsPerSample == 32;
    return (isFloat || (pcm && mix->wBitsPerSample == 16)) && mix->nBlockAlign == (isFloat ? 16 : 8);
}

Endpoint FindDualSense4ChEndpoint(IMMDeviceEnumerator* enumerator, const DeviceBinding& pad) {
    ComPtr<IMMDeviceCollection> devices;
    UINT count = 0;
    if (FAILED(enumerator->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, devices.GetAddressOf())) ||
        FAILED(devices->GetCount(&count))) return {};

    Endpoint best;
    audio::EndpointChoice choice;
    for (UINT i = 0; i < count; ++i) {
        Endpoint ep;
        if (FAILED(devices->Item(i, ep.device.GetAddressOf())) || !IdentifyEndpoint(enumerator, pad, ep)) continue;
        const int score = MatchScore(pad, ep.identity);
        if (!score || score < choice.best) continue;
        ComPtr<IAudioClient> client;
        WAVEFORMATEX* raw = nullptr;
        if (FAILED(ep.device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                                       reinterpret_cast<void**>(client.GetAddressOf()))) ||
            FAILED(client->GetMixFormat(&raw))) continue;
        MixFormat mix(raw, &CoTaskMemFree);
        bool isFloat = false;
        if (SupportedFormat(mix.get(), isFloat) && choice.Consider(score)) best = std::move(ep);
    }
    if (!choice.Unique()) return {};
    return best;
}

void InitButterworth2Lpf(HapticSynthVoice& v, float sampleRateHz) {
    const float fc = std::clamp(v.noiseCutoffHz > 20.0f ? v.noiseCutoffHz : 320.0f, 40.0f, sampleRateHz * 0.42f);
    const float w0 = kTwoPi * fc / sampleRateHz;
    const float cosW0 = std::cos(w0);
    const float sinW0 = std::sin(w0);
    const float alpha = sinW0 * 0.70710678118f; // Q = 1 / sqrt(2)
    const float a0 = 1.0f + alpha;
    v.bqB0 = (1.0f - cosW0) * 0.5f / a0;
    v.bqB1 = (1.0f - cosW0) / a0;
    v.bqB2 = v.bqB0;
    v.bqA1 = (-2.0f * cosW0) / a0;
    v.bqA2 = (1.0f - alpha) / a0;
    v.bqSampleRate = sampleRateHz;
}

void FollowEnv(float& value, float target, float dt, float attackSec, float releaseSec) {
    const float tau = (target > value) ? attackSec : releaseSec;
    value += (target - value) * (dt / (tau + dt));
    if (target == 0.0f && value < 0.0001f) value = 0.0f;
}

} // namespace

// ============================================================================
// DualSenseHapticSynth -- Pure Deterministic 8-Bus Polyphonic Voice-Coil DSP
// ============================================================================

void DualSenseHapticSynth::Reset() {
    immersive_ = {};
    for (auto& v : voices_) v.active = false;
    for (auto& sv : speakerVoices_) sv.active = false;
    rngState_ = 0x13579BDFu;
    haasL_.fill(0.0f);
    haasR_.fill(0.0f);
    haasIdx_ = 0;
    combatEnvL_ = combatEnvR_ = 0.0f;
    contEnvL_ = contEnvR_ = 0.0f;
    leftBed_ = rightBed_ = {};
    speedChange_ = brakeChange_ = loadChange_ = chargeChange_ = {};
    activeVoices_ = 0;
    delayDrain_ = 0;
    lowHealthSince_ = 0;
    dcPrevInL_ = dcPrevOutL_ = 0.0f;
    dcPrevInR_ = dcPrevOutR_ = 0.0f;
    softFadeActive_ = false;
    softFadeGain_ = 1.0f;
    controlLease_ = 0;
    skylineActive_ = false;
    skylineSpeedNorm_ = 0.0f;
    skylineBrakeNorm_ = 0.0f;
    skylinePhase1_ = skylinePhase2_ = skylineClickTimer_ = 0.0f;
    railTurn_ = railSlope_ = railElectric_ = railPan_ = 0;
    skylineDistance_ = travelSpeed_ = 0;
    jointIndex_ = 0;
    skylineGain_ = 0.0f;
    skylineEnvGain_ = 0.0f;
    vigorHoldActive_ = false;
    vigorHoldCat_ = VigorCategory::None;
    vigorHoldCharge_ = 0.0f;
    vigorHoldPhase_ = vigorHoldModPhase_ = 0.0f;
    vigorHoldGain_ = 0.0f;
    vigorEnvGain_ = 0.0f;
    lastHeartbeatMs_ = 0;
    lastGameEventMs_ = 0;
    lastSubmittedWeapon_ = WeaponCategory::None;
    lastWeaponGeneration_ = 0;
    lastSample_ = bridgeSample_ = {};
    bridgeRemaining_ = 0;
}

void DualSenseHapticSynth::BeginSoftSilence() {
    softFadeActive_ = true;
}

void DualSenseHapticSynth::StartFreshLayer() {
    if (!softFadeActive_) return;
    // A new menu cue must not revive the old gun, rumble, delay or speaker.
    // Crossfade the last sample for 2 ms to avoid a discontinuity.
    const auto previous = lastSample_;
    Reset();
    bridgeSample_ = previous;
    if (previous[0] != 0 || previous[1] != 0 || previous[2] != 0)
        bridgeRemaining_ = 1.0f;
}

void DualSenseHapticSynth::SelectWeapon(WeaponCategory weapon, uint32_t generation) {
    if (weapon == WeaponCategory::None) return;
    // A fire callback can precede its matching snapshot.
    if (generation && generation < lastWeaponGeneration_) return;
    if (lastSubmittedWeapon_ != WeaponCategory::None &&
        (weapon != lastSubmittedWeapon_ ||
         (generation && lastWeaponGeneration_ && generation != lastWeaponGeneration_))) {
        FadeWeaponVoices();
    }
    lastSubmittedWeapon_ = weapon;
    if (generation) lastWeaponGeneration_ = generation;
}

void DualSenseHapticSynth::FadeWeaponVoices() {
    for (auto& v : voices_) {
        if (v.active && v.isWeaponVoice && v.fadeOutSec <= 0.0f) {
            v.fadeOutSec = 0.010f;
            v.fadeOutElapsed = 0.0f;
        }
    }
}

void DualSenseHapticSynth::SetSpeakerOptions(bool enabled, int gainPercent) {
    speakerEnabled_ = enabled && gainPercent > 0;
    speakerGain_ = speakerEnabled_ ? (std::clamp(gainPercent, 0, 100) * 0.01f * 0.22f) : 0.0f;
    if (!speakerEnabled_) {
        for (auto& sv : speakerVoices_) sv.active = false;
    }
}

float DualSenseHapticSynth::NextNoise() {
    uint32_t x = rngState_;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    rngState_ = x ? x : 0x13579BDFu;
    return (static_cast<float>(x & 0x00FFFFFFu) / 8388608.0f) - 1.0f;
}

void DualSenseHapticSynth::AddSpeakerAccent(float f0, float f1, float durSec, float amp) {
    if (!speakerEnabled_ || speakerGain_ <= 0.0f || durSec <= 0.0f || amp <= 0.0f) return;
    int slot = 0;
    float maxAge = -1.0f;
    for (int i = 0; i < kMaxSpeakerVoices; ++i) {
        if (!speakerVoices_[i].active) {
            slot = i;
            break;
        }
        if (speakerVoices_[i].elapsedSec > maxAge) {
            maxAge = speakerVoices_[i].elapsedSec;
            slot = i;
        }
    }
    SpeakerAccentVoice sv{};
    sv.active = true;
    sv.durationSec = durSec;
    sv.freqStartHz = f0;
    sv.freqEndHz = f1;
    sv.amp = std::clamp(amp * speakerGain_, 0.0f, 0.35f);
    speakerVoices_[slot] = sv;
}

void DualSenseHapticSynth::AddVoice(const HapticSynthVoice& voice) {
    // Smart bus-priority voice stealing: prefer free slot, else evict lowest bus priority,
    // breaking ties by oldest/quietest voice.
    int bestSlot = 0;
    uint8_t lowestBus = 255;
    float bestScore = -1.0f;
    for (int i = 0; i < kMaxVoices; ++i) {
        if (!voices_[i].active) {
            bestSlot = i;
            break;
        }
        const uint8_t b = static_cast<uint8_t>(voices_[i].bus);
        const float progress = voices_[i].elapsedSec / std::max(0.005f, voices_[i].durationSec);
        if (b < lowestBus || (b == lowestBus && progress > bestScore)) {
            lowestBus = b;
            bestScore = progress;
            bestSlot = i;
        }
    }
    // A quiet heel, heartbeat or ammo detail cannot evict a critical impact.
    if (voices_[bestSlot].active && uint8_t(voice.bus) < lowestBus) return;
    activeVoices_ |= 1u << bestSlot;
    voices_[bestSlot] = voice;
    voices_[bestSlot].active = true;
    voices_[bestSlot].elapsedSec = 0.0f;
    voices_[bestSlot].phase = 0.0f;
    voices_[bestSlot].clickPhase = 0.0f;
    voices_[bestSlot].stage2Phase = 0.0f;
    voices_[bestSlot].noiseLpState = 0.0f;
    voices_[bestSlot].bqX1 = voices_[bestSlot].bqX2 = 0.0f;
    voices_[bestSlot].bqY1 = voices_[bestSlot].bqY2 = 0.0f;
    voices_[bestSlot].bqSampleRate = 0.0f;
    voices_[bestSlot].fadeOutSec = 0.0f;
    voices_[bestSlot].fadeOutElapsed = 0.0f;
}

int DualSenseHapticSynth::ActiveVoiceCount() const {
    return std::popcount(activeVoices_);
}

void DualSenseHapticSynth::TriggerEvent(const GameEvent& ev, float s) {
    if (ev.type != GameEventType::AmbientStop &&
        (!std::isfinite(ev.param1) || !std::isfinite(ev.param2) || !std::isfinite(ev.param3))) return;
    const float gain = std::isfinite(s) ? std::clamp(s,0.f,1.5f) : 0.f;
    if (ev.type == GameEventType::AmbientStop ||
        (ev.type == GameEventType::VanillaRumbleAmbient &&
         (gain <= 0 || (ev.param1 <= 0 && ev.param2 <= 0)))) {
        immersive_.SetAmbient(0, 0);
        return;
    }

    if (gain > 0.001f) StartFreshLayer();
    if (gain > .01f && HasDiscretePulse(ev.type) && EventRank(ev.type) >= 2 &&
        ev.type != GameEventType::Interaction && !IsNavigation(ev.type)) {
        // A motor copy already sent to WASAPI cannot be unplayed. Release
        // its remaining envelope, never the independent world or foot buses.
        immersive_.SetAmbient(0,0);
    }
    if (ev.type == GameEventType::WeaponFired || ev.type == GameEventType::WeaponDryFire ||
        ev.type == GameEventType::ReloadStart || ev.type == GameEventType::ReloadAmmoInsert ||
        ev.type == GameEventType::ReloadEnd) {
        if (ev.weaponGeneration && ev.weaponGeneration < lastWeaponGeneration_) return;
        SelectWeapon(ev.weapon, ev.weaponGeneration);
    }

    if (ev.type == GameEventType::MenuNavigate || ev.type == GameEventType::MenuConfirm ||
        ev.type == GameEventType::MenuBack || ev.type == GameEventType::Footstep ||
        ev.type == GameEventType::JumpTakeoff || ev.type == GameEventType::Interaction) {
        immersive_.Trigger(ev, gain);
        if (speakerEnabled_ && gain > 0.01f) {
            if (ev.type == GameEventType::MenuNavigate) AddSpeakerAccent(1450.0f, 1100.0f, 0.012f, 0.45f * gain);
            else if (ev.type == GameEventType::MenuConfirm) AddSpeakerAccent(1150.0f, 1680.0f, 0.020f, 0.55f * gain);
            else if (ev.type == GameEventType::Interaction) {
                const auto kind = static_cast<InteractionKind>(ev.intParam);
                if (kind == InteractionKind::Coins) AddSpeakerAccent(2650.0f, 2200.0f, 0.022f, 0.65f * gain);
                else if (kind == InteractionKind::Ammo) AddSpeakerAccent(1280.0f, 820.0f, 0.018f, 0.55f * gain);
                else if (kind == InteractionKind::Container) AddSpeakerAccent(760.0f, 480.0f, 0.024f, 0.50f * gain);
            }
        }
        return;
    }
    if (gain <= 0.01f && ev.type != GameEventType::VanillaRumbleAmbient) return;

    auto makeGun = [&](float f0, float f1, float dur, float decay,
                       float clickF, float clickDur, float clickA,
                       float noiseA, float noiseCutoff,
                       float s2Delay, float s2Dur, float s2F0, float s2F1, float s2Amp,
                       float rGain, float lGain) {
        // Saros-inspired progressive low-ammo brightness & mechanical ping (tracked multi-round magazines only)
        const bool trackLowAmmo = (ev.param3 > 0.0f && ev.param3 <= 0.30f &&
                                   ev.weapon != WeaponCategory::RPG &&
                                   ev.weapon != WeaponCategory::Crossbow &&
                                   ev.weapon != WeaponCategory::RadarRange &&
                                   ev.weapon != WeaponCategory::Heater);
        const float lowT = trackLowAmmo ? std::clamp((0.30f - ev.param3) / 0.30f, 0.0f, 1.0f) : 0.0f;

        HapticSynthVoice v{};
        v.bus = HapticBus::PrimaryCombat;
        v.isWeaponVoice = true;
        v.durationSec = dur;
        v.attackSec = 0.0018f;
        v.decayExp = decay;
        v.freqStartHz = f0 * (1.0f + 0.12f * lowT);
        v.freqEndHz = f1;
        v.clickFreqHz = clickF;
        v.clickDurationSec = clickDur;
        v.clickAmp = clickA * (1.0f + 0.16f * lowT);
        v.noiseAmp = noiseA;
        v.noiseCutoffHz = noiseCutoff;
        v.stage2DelaySec = s2Delay;
        v.stage2DurationSec = s2Dur;
        v.stage2FreqStartHz = s2F0;
        v.stage2FreqEndHz = s2F1;
        v.stage2Amp = s2Amp;
        v.rightGain = std::clamp(rGain * gain, 0.0f, 1.0f);
        v.leftGain = std::clamp(lGain * gain, 0.0f, 1.0f);
        AddVoice(v);

        if (trackLowAmmo && lowT > 0.15f) {
            HapticSynthVoice ping{};
            ping.bus = HapticBus::Mechanical;
            ping.isWeaponVoice = true;
            ping.durationSec = 0.024f;
            ping.attackSec = 0.001f;
            ping.decayExp = 6.5f;
            // Separate the magazine ring from the firing pin and the later
            // slide return. Its onset follows the length of this gun's snap.
            ping.stage2DelaySec = std::clamp(clickDur+.005f,.012f,.022f);
            ping.stage2DurationSec = 0.018f;
            ping.stage2FreqStartHz = 310.0f + 38.0f * lowT;
            ping.stage2FreqEndHz = 270.0f + 22.0f * lowT;
            ping.stage2Amp = 1.0f;
            ping.freqStartHz = 0.0f;
            ping.freqEndHz = 0.0f;
            ping.rightGain = std::clamp((0.12f + 0.16f * lowT) * gain, 0.0f, 0.32f);
            ping.leftGain = std::clamp(0.03f * lowT * gain, 0.0f, 0.08f);
            AddVoice(ping);
        }
    };

    switch (ev.type) {
        case GameEventType::WeaponFired:
            lastGameEventMs_ = ev.timestampMs;
            switch (ev.weapon) {
                case WeaponCategory::Pistol:
                    // Crisp firing snap + quick slide-return tap at +28ms
                    makeGun(155.0f, 68.0f, 0.056f, 4.4f, 295.0f, 0.008f, 0.56f, 0.22f, 320.0f,
                            0.028f, 0.018f, 250.0f, 185.0f, 0.34f, 0.68f, 0.24f);
                    break;
                case WeaponCategory::HandCannon:
                    // Massive revolver punch + heavy barrel/frame aftershock
                    makeGun(124.0f, 36.0f, 0.138f, 3.6f, 265.0f, 0.013f, 0.74f, 0.38f, 290.0f,
                            0.024f, 0.075f, 62.0f, 34.0f, 0.42f, 0.96f, 0.54f);
                    break;
                case WeaponCategory::Carbine:
                    // Tight crisp semi-auto rifle + clean bolt-carrier return
                    makeGun(166.0f, 70.0f, 0.060f, 4.3f, 310.0f, 0.008f, 0.60f, 0.26f, 320.0f,
                            0.030f, 0.016f, 232.0f, 155.0f, 0.28f, 0.76f, 0.34f);
                    break;
                case WeaponCategory::Burstgun:
                    // Ultra-clean staccato burst pulse so every round in a 3-round volley separates cleanly
                    makeGun(182.0f, 84.0f, 0.044f, 5.0f, 320.0f, 0.007f, 0.54f, 0.22f, 330.0f,
                            0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.68f, 0.28f);
                    break;
                case WeaponCategory::MachineGun:
                    // Industrial reciprocating mechanical punch + bolt-back bounce
                    makeGun(138.0f, 58.0f, 0.046f, 4.4f, 260.0f, 0.007f, 0.48f, 0.28f, 310.0f,
                            0.022f, 0.012f, 175.0f, 130.0f, 0.22f, 0.66f, 0.30f);
                    break;
                case WeaponCategory::Repeater:
                    // Light nimble high-cadence snap
                    makeGun(170.0f, 80.0f, 0.036f, 5.4f, 295.0f, 0.006f, 0.46f, 0.22f, 330.0f,
                            0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.58f, 0.24f);
                    break;
                case WeaponCategory::CrankGun:
                    // Heavy rotary barrel inertia + mechanical gear clank
                    makeGun(112.0f, 42.0f, 0.056f, 3.9f, 225.0f, 0.009f, 0.56f, 0.36f, 280.0f,
                            0.018f, 0.026f, 78.0f, 54.0f, 0.32f, 0.84f, 0.54f);
                    break;
                case WeaponCategory::Shotgun:
                    // Huge low-end chest blast + heavy receiver shock settle
                    makeGun(98.0f, 30.0f, 0.165f, 3.5f, 260.0f, 0.016f, 0.80f, 0.52f, 290.0f,
                            0.032f, 0.080f, 54.0f, 28.0f, 0.38f, 1.00f, 0.66f);
                    break;
                case WeaponCategory::Heater:
                    // Deep blazing cone boom + rising thermal flame tail
                    makeGun(86.0f, 28.0f, 0.185f, 3.2f, 240.0f, 0.015f, 0.74f, 0.64f, 260.0f,
                            0.038f, 0.095f, 68.0f, 112.0f, 0.34f, 1.00f, 0.68f);
                    break;
                case WeaponCategory::SniperRifle:
                    // Surgical precision crack + deep rifle kick + heavy settle
                    makeGun(108.0f, 34.0f, 0.145f, 3.7f, 338.0f, 0.011f, 0.88f, 0.40f, 310.0f,
                            0.036f, 0.055f, 64.0f, 38.0f, 0.30f, 0.96f, 0.56f);
                    break;
                case WeaponCategory::RPG:
                    // Deep tube ignition + delayed rocket booster propulsion swell across both grips
                    makeGun(76.0f, 30.0f, 0.155f, 3.4f, 192.0f, 0.018f, 0.64f, 0.58f, 240.0f,
                            0.034f, 0.165f, 48.0f, 84.0f, 0.55f, 1.00f, 0.82f);
                    break;
                case WeaponCategory::VolleyGun:
                    // Hollow mortar thoomp + brass breech tube resonance
                    makeGun(92.0f, 34.0f, 0.145f, 3.8f, 215.0f, 0.014f, 0.62f, 0.42f, 280.0f,
                            0.026f, 0.060f, 112.0f, 64.0f, 0.36f, 0.92f, 0.62f);
                    break;
                case WeaponCategory::HailFire:
                    // Pressurized pneumatic launch + delayed grenade arming hum
                    makeGun(106.0f, 42.0f, 0.130f, 4.0f, 255.0f, 0.012f, 0.64f, 0.36f, 300.0f,
                            0.032f, 0.055f, 145.0f, 195.0f, 0.28f, 0.88f, 0.58f);
                    break;
                case WeaponCategory::RadarRange:
                    // Non-mechanical microwave beam pulse + harmonic shimmer
                    makeGun(225.0f, 205.0f, 0.058f, 3.2f, 335.0f, 0.010f, 0.30f, 0.10f, 340.0f,
                            0.012f, 0.038f, 295.0f, 255.0f, 0.34f, 0.56f, 0.26f);
                    break;
                case WeaponCategory::Crossbow:
                    // Taut bowstring twang + crisp latch release + string harmonic decay
                    makeGun(245.0f, 118.0f, 0.078f, 3.6f, 330.0f, 0.009f, 0.66f, 0.06f, 320.0f,
                            0.016f, 0.048f, 178.0f, 132.0f, 0.32f, 0.66f, 0.24f);
                    break;
                default:
                    makeGun(150.0f, 65.0f, 0.064f, 4.2f, 275.0f, 0.009f, 0.50f, 0.22f, 320.0f,
                            0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.68f, 0.28f);
                    break;
            }
            // Crisp delayed metallic bolt-lock / empty-clip tactile snap on final round (multi-round guns)
            if (ev.intParam == 2 && ev.weapon != WeaponCategory::RPG &&
                ev.weapon != WeaponCategory::Crossbow && ev.weapon != WeaponCategory::Heater) {
                HapticSynthVoice bolt{};
                bolt.bus = HapticBus::Mechanical;
                bolt.isWeaponVoice = true;
                bolt.durationSec = 0.048f;
                bolt.attackSec = 0.002f;
                bolt.decayExp = 5.5f;
                bolt.freqStartHz = 0.0f;
                bolt.freqEndHz = 0.0f;
                bolt.stage2DelaySec = 0.014f;
                bolt.stage2DurationSec = 0.032f;
                bolt.stage2FreqStartHz = 338.0f;
                bolt.stage2FreqEndHz = 265.0f;
                bolt.stage2Amp = 1.0f;
                bolt.rightGain = std::clamp(0.42f * gain, 0.0f, 0.55f);
                bolt.leftGain = std::clamp(0.08f * gain, 0.0f, 0.20f);
                AddVoice(bolt);
                AddSpeakerAccent(2200.0f, 1550.0f, 0.022f, 0.65f * gain);
            }
            break;

        case GameEventType::WeaponDryFire: {
            lastGameEventMs_ = ev.timestampMs;
            HapticSynthVoice v{};
            v.bus = HapticBus::Mechanical;
            v.isWeaponVoice = true;
            v.durationSec = 0.022f;
            v.attackSec = 0.001f;
            v.decayExp = 7.5f;
            v.freqStartHz = 310.0f;
            v.freqEndHz = 210.0f;
            v.clickFreqHz = 360.0f;
            v.clickDurationSec = 0.008f;
            v.clickAmp = 0.70f;
            v.rightGain = std::clamp(0.46f * gain, 0.0f, 1.0f);
            v.leftGain = 0.04f;
            AddVoice(v);
            AddSpeakerAccent(2450.0f, 1850.0f, 0.016f, 0.80f * gain);
            break;
        }

        case GameEventType::ReloadStart: {
            lastGameEventMs_ = ev.timestampMs;
            const bool isEmpty = (ev.intParam == 1);
            HapticSynthVoice v{};
            v.bus = HapticBus::Mechanical;
            v.isWeaponVoice = true;
            v.durationSec = isEmpty ? 0.038f : 0.028f;
            v.attackSec = 0.0015f;
            v.decayExp = 5.8f;
            v.freqStartHz = isEmpty ? 228.0f : 196.0f;
            v.freqEndHz = isEmpty ? 142.0f : 128.0f;
            if (isEmpty) {
                v.clickFreqHz = 315.0f;
                v.clickDurationSec = 0.008f;
                v.clickAmp = 0.45f;
            }
            v.rightGain = std::clamp((isEmpty ? 0.36f : 0.28f) * gain, 0.0f, 1.0f);
            v.leftGain = std::clamp(0.18f * gain, 0.0f, 1.0f);
            AddVoice(v);
            break;
        }

        case GameEventType::ReloadAmmoInsert: {
            lastGameEventMs_ = ev.timestampMs;
            HapticSynthVoice v{};
            v.bus = HapticBus::Mechanical;
            v.isWeaponVoice = true;
            v.attackSec = 0.0015f;
            v.decayExp = 5.4f;
            if (ev.weapon == WeaponCategory::Shotgun || ev.weapon == WeaponCategory::Heater ||
                ev.weapon == WeaponCategory::VolleyGun || ev.weapon == WeaponCategory::HailFire) {
                // Rising-pitch single-shell push-in per shell
                const int shellIdx = std::clamp(ev.intParam, 0, 8);
                v.durationSec = 0.032f;
                v.freqStartHz = 165.0f + 14.0f * static_cast<float>(shellIdx);
                v.freqEndHz = 108.0f + 8.0f * static_cast<float>(shellIdx);
                v.clickFreqHz = 295.0f;
                v.clickDurationSec = 0.008f;
                v.clickAmp = 0.55f;
                v.rightGain = std::clamp(0.44f * gain, 0.0f, 1.0f);
                v.leftGain = std::clamp(0.22f * gain, 0.0f, 1.0f);
            } else if (ev.weapon == WeaponCategory::HandCannon) {
                // Heavy revolver cylinder snap
                v.durationSec = 0.044f;
                v.freqStartHz = 152.0f;
                v.freqEndHz = 92.0f;
                v.clickFreqHz = 295.0f;
                v.clickDurationSec = 0.011f;
                v.clickAmp = 0.65f;
                v.rightGain = std::clamp(0.48f * gain, 0.0f, 1.0f);
                v.leftGain = std::clamp(0.32f * gain, 0.0f, 1.0f);
            } else if (ev.weapon == WeaponCategory::CrankGun || ev.weapon == WeaponCategory::RPG) {
                // Heavy drum / rocket seat
                v.durationSec = 0.054f;
                v.freqStartHz = 128.0f;
                v.freqEndHz = 68.0f;
                v.clickFreqHz = 240.0f;
                v.clickDurationSec = 0.012f;
                v.clickAmp = 0.55f;
                v.rightGain = std::clamp(0.52f * gain, 0.0f, 1.0f);
                v.leftGain = std::clamp(0.38f * gain, 0.0f, 1.0f);
            } else if (ev.weapon == WeaponCategory::RadarRange) {
                // Smooth magnetic energy coil seat
                v.durationSec = 0.044f;
                v.freqStartHz = 210.0f;
                v.freqEndHz = 260.0f;
                v.rightGain = std::clamp(0.36f * gain, 0.0f, 1.0f);
                v.leftGain = std::clamp(0.22f * gain, 0.0f, 1.0f);
            } else {
                // Crisp box-magazine seat click
                v.durationSec = 0.038f;
                v.freqStartHz = 190.0f;
                v.freqEndHz = 118.0f;
                v.clickFreqHz = 315.0f;
                v.clickDurationSec = 0.009f;
                v.clickAmp = 0.62f;
                v.rightGain = std::clamp(0.42f * gain, 0.0f, 1.0f);
                v.leftGain = std::clamp(0.28f * gain, 0.0f, 1.0f);
            }
            AddVoice(v);
            AddSpeakerAccent(1550.0f, 980.0f, 0.018f, 0.60f * gain);
            break;
        }

        case GameEventType::ReloadEnd: {
            lastGameEventMs_ = ev.timestampMs;
            if (ev.intParam == -1) {
                // Cancelled/interrupted reload: soft subtle settle, NEVER a ready-to-fire confirmation!
                HapticSynthVoice v{};
                v.bus = HapticBus::Mechanical;
                v.isWeaponVoice = true;
                v.durationSec = 0.022f;
                v.attackSec = 0.003f;
                v.decayExp = 6.0f;
                v.freqStartHz = 135.0f;
                v.freqEndHz = 88.0f;
                v.rightGain = std::clamp(0.16f * gain, 0.0f, 1.0f);
                v.leftGain = std::clamp(0.10f * gain, 0.0f, 1.0f);
                AddVoice(v);
            } else {
                // Completed reload: unmistakable 2-stage bolt-rack / slide-snap confirmation
                HapticSynthVoice v{};
                v.bus = HapticBus::Mechanical;
                v.isWeaponVoice = true;
                v.durationSec = 0.052f;
                v.attackSec = 0.0018f;
                v.decayExp = 5.0f;
                v.freqStartHz = 235.0f;
                v.freqEndHz = 128.0f;
                v.clickFreqHz = 335.0f;
                v.clickDurationSec = 0.010f;
                v.clickAmp = 0.56f;
                v.stage2DelaySec = 0.022f;
                v.stage2DurationSec = 0.022f;
                v.stage2FreqStartHz = 285.0f;
                v.stage2FreqEndHz = 175.0f;
                v.stage2Amp = 0.42f;
                v.rightGain = std::clamp(0.48f * gain, 0.0f, 1.0f);
                v.leftGain = std::clamp(0.16f * gain, 0.0f, 1.0f);
                AddVoice(v);
                AddSpeakerAccent(1850.0f, 2350.0f, 0.024f, 0.72f * gain);
            }
            break;
        }

        case GameEventType::VigorChargeStart: {
            lastGameEventMs_ = ev.timestampMs;
            HapticSynthVoice v{};
            v.bus = HapticBus::Mechanical;
            v.durationSec = 0.052f;
            v.attackSec = 0.006f;
            v.decayExp = 4.2f;
            v.freqStartHz = 82.0f;
            v.freqEndHz = 152.0f;
            v.leftGain = std::clamp(0.34f * gain, 0.0f, 1.0f);
            v.rightGain = std::clamp(0.06f * gain, 0.0f, 1.0f);
            AddVoice(v);
            break;
        }

        case GameEventType::VigorChargeEnd: {
            lastGameEventMs_ = ev.timestampMs;
            HapticSynthVoice v{};
            v.bus = HapticBus::Mechanical;
            v.durationSec = 0.042f;
            v.attackSec = 0.004f;
            v.decayExp = 5.0f;
            v.freqStartHz = 132.0f;
            v.freqEndHz = 64.0f;
            v.leftGain = std::clamp(0.22f * gain, 0.0f, 1.0f);
            v.rightGain = std::clamp(0.04f * gain, 0.0f, 1.0f);
            AddVoice(v);
            break;
        }

        case GameEventType::VigorTrapArmed: {
            lastGameEventMs_ = ev.timestampMs;
            // Distinct crystalline lock-in chime in Left Grip so player knows trap is armed eyes-free
            HapticSynthVoice v{};
            v.bus = HapticBus::Mechanical;
            v.durationSec = 0.064f;
            v.attackSec = 0.002f;
            v.decayExp = 4.5f;
            v.freqStartHz = 155.0f;
            v.freqEndHz = 255.0f;
            v.clickFreqHz = 325.0f;
            v.clickDurationSec = 0.012f;
            v.clickAmp = 0.58f;
            v.leftGain = std::clamp(0.41f * gain, 0.0f, 1.0f);
            v.rightGain = std::clamp(0.09f * gain, 0.0f, 1.0f);
            AddVoice(v);
            AddSpeakerAccent(1350.0f, 2050.0f, 0.028f, 0.65f * gain);
            break;
        }

        case GameEventType::SaltsReady: {
            // Returnal-inspired eyes-free "vigor ready" left-grip chime
            HapticSynthVoice v{};
            v.bus = HapticBus::Locomotion;
            v.durationSec = 0.074f;
            v.attackSec = 0.008f;
            v.decayExp = 3.8f;
            v.freqStartHz = 126.0f;
            v.freqEndHz = 224.0f;
            v.stage2DelaySec = 0.026f;
            v.stage2DurationSec = 0.036f;
            v.stage2FreqStartHz = 195.0f;
            v.stage2FreqEndHz = 275.0f;
            v.stage2Amp = 0.45f;
            v.leftGain = std::clamp(0.27f * gain, 0.0f, 0.48f);
            v.rightGain = std::clamp(0.06f * gain, 0.0f, 0.14f);
            AddVoice(v);
            AddSpeakerAccent(1200.0f, 1850.0f, 0.032f, 0.55f * gain);
            break;
        }

        case GameEventType::VigorCast: {
            lastGameEventMs_ = ev.timestampMs;
            const bool isTrap = (ev.intParam == 1);
            const float mul = isTrap ? 1.15f : 1.0f;
            HapticSynthVoice v{};
            v.bus = HapticBus::PrimaryCombat;
            v.attackSec = 0.004f;
            v.decayExp = 3.2f;
            // Left Grip primary for Vigors!
            v.leftGain = std::clamp(0.84f * mul * gain, 0.0f, 1.0f);
            v.rightGain = std::clamp(0.24f * mul * gain, 0.0f, 1.0f);
            switch (ev.vigor) {
                case VigorCategory::ShockJockey:
                    v.durationSec = 0.140f;
                    v.freqStartHz = 265.0f;
                    v.freqEndHz = 145.0f;
                    v.clickFreqHz = 340.0f;
                    v.clickDurationSec = 0.025f;
                    v.clickAmp = 0.72f;
                    v.noiseAmp = 0.36f;
                    v.noiseCutoffHz = 335.0f;
                    v.stage2DelaySec = 0.035f;
                    v.stage2DurationSec = 0.045f;
                    v.stage2FreqStartHz = 295.0f;
                    v.stage2FreqEndHz = 185.0f;
                    v.stage2Amp = 0.38f;
                    break;
                case VigorCategory::DevilsKiss:
                    v.durationSec = 0.185f;
                    v.freqStartHz = 60.0f;
                    v.freqEndHz = 122.0f;
                    v.noiseAmp = 0.56f;
                    v.noiseCutoffHz = 270.0f;
                    v.stage2DelaySec = 0.042f;
                    v.stage2DurationSec = 0.088f;
                    v.stage2FreqStartHz = 84.0f;
                    v.stage2FreqEndHz = 136.0f;
                    v.stage2Amp = 0.36f;
                    break;
                case VigorCategory::Charge:
                    v.durationSec = 0.210f;
                    v.freqStartHz = 115.0f;
                    v.freqEndHz = 36.0f;
                    v.noiseAmp = 0.45f;
                    v.noiseCutoffHz = 280.0f;
                    v.leftGain = std::clamp(0.95f * mul * gain, 0.0f, 1.0f);
                    v.rightGain = std::clamp(0.85f * mul * gain, 0.0f, 1.0f);
                    break;
                case VigorCategory::ReturnToSender:
                    v.durationSec = 0.175f;
                    v.freqStartHz = 128.0f;
                    v.freqEndHz = 44.0f;
                    v.clickFreqHz = 220.0f;
                    v.clickDurationSec = 0.020f;
                    v.clickAmp = 0.55f;
                    break;
                case VigorCategory::Undertow:
                    v.durationSec = 0.195f;
                    v.freqStartHz = 48.0f;
                    v.freqEndHz = 116.0f;
                    v.noiseAmp = 0.48f;
                    v.noiseCutoffHz = 250.0f;
                    v.stage2DelaySec = 0.045f;
                    v.stage2DurationSec = 0.095f;
                    v.stage2FreqStartHz = 92.0f;
                    v.stage2FreqEndHz = 56.0f;
                    v.stage2Amp = 0.42f;
                    break;
                case VigorCategory::MurderOfCrows:
                    v.durationSec = 0.155f;
                    v.freqStartHz = 215.0f;
                    v.freqEndHz = 152.0f;
                    v.clickFreqHz = 290.0f;
                    v.clickDurationSec = 0.042f;
                    v.clickAmp = 0.52f;
                    v.noiseAmp = 0.34f;
                    v.noiseCutoffHz = 325.0f;
                    v.stage2DelaySec = 0.048f;
                    v.stage2DurationSec = 0.055f;
                    v.stage2FreqStartHz = 178.0f;
                    v.stage2FreqEndHz = 242.0f;
                    v.stage2Amp = 0.38f;
                    break;
                case VigorCategory::BuckingBronco:
                    v.durationSec = 0.185f;
                    v.freqStartHz = 42.0f;
                    v.freqEndHz = 148.0f;
                    v.stage2DelaySec = 0.028f;
                    v.stage2DurationSec = 0.070f;
                    v.stage2FreqStartHz = 112.0f;
                    v.stage2FreqEndHz = 175.0f;
                    v.stage2Amp = 0.35f;
                    v.leftGain = std::clamp(0.90f * mul * gain, 0.0f, 1.0f);
                    v.rightGain = std::clamp(0.45f * mul * gain, 0.0f, 1.0f);
                    break;
                case VigorCategory::Possession:
                    // Hypnotic undulating swell in Left Grip
                    v.durationSec = 0.165f;
                    v.attackSec = 0.014f;
                    v.freqStartHz = 72.0f;
                    v.freqEndHz = 148.0f;
                    v.stage2DelaySec = 0.040f;
                    v.stage2DurationSec = 0.085f;
                    v.stage2FreqStartHz = 110.0f;
                    v.stage2FreqEndHz = 165.0f;
                    v.stage2Amp = 0.40f;
                    v.leftGain = std::clamp(0.72f * mul * gain, 0.0f, 1.0f);
                    v.rightGain = std::clamp(0.22f * mul * gain, 0.0f, 1.0f);
                    break;
                case VigorCategory::OldManWinter:
                    v.durationSec = 0.160f;
                    v.freqStartHz = 285.0f;
                    v.freqEndHz = 165.0f;
                    v.clickFreqHz = 345.0f;
                    v.clickDurationSec = 0.022f;
                    v.clickAmp = 0.72f;
                    v.noiseAmp = 0.28f;
                    v.noiseCutoffHz = 340.0f;
                    break;
                case VigorCategory::PeepingTom:
                    // Delicate stealth veil shimmer (never a loud blast!)
                    v.durationSec = 0.095f;
                    v.attackSec = 0.012f;
                    v.decayExp = 3.8f;
                    v.freqStartHz = 185.0f;
                    v.freqEndHz = 235.0f;
                    v.leftGain = std::clamp(0.32f * gain, 0.0f, 0.45f);
                    v.rightGain = std::clamp(0.14f * gain, 0.0f, 0.25f);
                    break;
                default:
                    v.durationSec = 0.130f;
                    v.freqStartHz = 135.0f;
                    v.freqEndHz = 82.0f;
                    break;
            }
            AddVoice(v);
            break;
        }

        case GameEventType::VigorShieldRelease: {
            lastGameEventMs_ = ev.timestampMs;
            HapticSynthVoice v{};
            v.bus = HapticBus::PrimaryCombat;
            v.durationSec = 0.195f;
            v.attackSec = 0.002f;
            v.decayExp = 3.2f;
            v.freqStartHz = 140.0f;
            v.freqEndHz = 36.0f;
            v.clickFreqHz = 270.0f;
            v.clickDurationSec = 0.018f;
            v.clickAmp = 0.75f;
            v.noiseAmp = 0.42f;
            v.noiseCutoffHz = 300.0f;
            v.leftGain = std::clamp(0.95f * gain, 0.0f, 1.0f);
            v.rightGain = std::clamp(0.65f * gain, 0.0f, 1.0f);
            AddVoice(v);
            break;
        }

        case GameEventType::VigorNoSalts: {
            lastGameEventMs_ = ev.timestampMs;
            HapticSynthVoice v{};
            v.bus = HapticBus::Mechanical;
            v.durationSec = 0.045f;
            v.attackSec = 0.002f;
            v.decayExp = 6.5f;
            v.freqStartHz = 68.0f;
            v.freqEndHz = 52.0f;
            v.leftGain = std::clamp(0.42f * gain, 0.0f, 1.0f);
            v.rightGain = 0.04f;
            AddVoice(v);
            break;
        }

        case GameEventType::ShieldAbsorb: {
            lastGameEventMs_ = ev.timestampMs;
            const float f = std::clamp(ev.param1, 0.25f, 1.0f);
            const float baseA = std::clamp(0.48f * f * gain, 0.0f, 1.0f);
            HapticSynthVoice v{};
            v.bus = HapticBus::SecondaryCombat;
            v.durationSec = 0.068f;
            v.attackSec = 0.002f;
            v.decayExp = 4.8f;
            v.freqStartHz = 225.0f;
            v.freqEndHz = 165.0f;
            v.noiseAmp = 0.20f;
            v.noiseCutoffHz = 330.0f;
            const float dirMag = std::fabs(ev.dirX) + std::fabs(ev.dirY);
            if (dirMag > 0.05f) {
                const float rRatio = std::clamp(0.55f + 0.45f * ev.dirX, 0.24f, 1.0f);
                const float lRatio = std::clamp(0.55f - 0.45f * ev.dirX, 0.24f, 1.0f);
                const float norm = 1.0f / std::max(lRatio, rRatio);
                v.leftGain = std::clamp(baseA * lRatio * norm, 0.0f, 1.0f);
                v.rightGain = std::clamp(baseA * rRatio * norm, 0.0f, 1.0f);
                v.contraDelayMs = 3.0f * std::fabs(ev.dirX);
                v.delayLeftGrip = (ev.dirX > 0.0f);
            } else {
                v.leftGain = baseA;
                v.rightGain = baseA;
            }
            AddVoice(v);
            break;
        }

        case GameEventType::ShieldBreak: {
            lastGameEventMs_ = ev.timestampMs;
            HapticSynthVoice shatter{};
            shatter.bus = HapticBus::Critical;
            shatter.durationSec = 0.078f;
            shatter.attackSec = 0.001f;
            shatter.decayExp = 5.0f;
            shatter.freqStartHz = 325.0f;
            shatter.freqEndHz = 190.0f;
            shatter.noiseAmp = 0.65f;
            shatter.noiseCutoffHz = 340.0f;
            shatter.leftGain = std::clamp(0.88f * gain, 0.0f, 1.0f);
            shatter.rightGain = std::clamp(0.88f * gain, 0.0f, 1.0f);
            AddVoice(shatter);

            HapticSynthVoice wave{};
            wave.bus = HapticBus::Critical;
            wave.durationSec = 0.225f;
            wave.attackSec = 0.004f;
            wave.decayExp = 3.0f;
            wave.freqStartHz = 115.0f;
            wave.freqEndHz = 30.0f;
            wave.leftGain = std::clamp(0.98f * gain, 0.0f, 1.0f);
            wave.rightGain = std::clamp(0.98f * gain, 0.0f, 1.0f);
            AddVoice(wave);
            AddSpeakerAccent(2800.0f, 1150.0f, 0.042f, 0.85f * gain);
            break;
        }

        case GameEventType::ShieldRechargeStart: {
            lastGameEventMs_ = ev.timestampMs;
            HapticSynthVoice v{};
            v.bus = HapticBus::Locomotion;
            v.durationSec = 0.125f;
            v.attackSec = 0.025f;
            v.decayExp = 3.0f;
            v.freqStartHz = 78.0f;
            v.freqEndHz = 162.0f;
            v.leftGain = std::clamp(0.28f * gain, 0.0f, 1.0f);
            v.rightGain = std::clamp(0.28f * gain, 0.0f, 1.0f);
            AddVoice(v);
            break;
        }

        case GameEventType::DamageTaken: {
            lastGameEventMs_ = ev.timestampMs;
            const float dmg = std::clamp(ev.param1, 0.12f, 1.0f);
            HapticSynthVoice v{};
            v.bus = (dmg >= 0.45f || ev.damageKind == DamageKind::Explosion) ? HapticBus::Critical : HapticBus::SecondaryCombat;
            v.durationSec = 0.088f + 0.118f * dmg;
            v.attackSec = 0.0018f;
            v.decayExp = 3.5f;
            v.freqStartHz = 95.0f;
            v.freqEndHz = 34.0f;
            v.noiseAmp = 0.30f * dmg;
            v.noiseCutoffHz = 300.0f;

            // Elemental / physical damage texture differentiation
            switch (ev.damageKind) {
                case DamageKind::Bullet:
                    v.freqStartHz = 126.0f;
                    v.freqEndHz = 42.0f;
                    v.clickFreqHz = 280.0f;
                    v.clickDurationSec = 0.011f;
                    v.clickAmp = 0.65f;
                    break;
                case DamageKind::Explosion:
                    v.durationSec = 0.165f + 0.110f * dmg;
                    v.freqStartHz = 74.0f;
                    v.freqEndHz = 26.0f;
                    if (ev.param3>0) {
                        // Local pressure tail shares the injury's direction
                        // and voice. A rear warning below takes precedence.
                        v.stage2DelaySec=.035f;
                        v.stage2DurationSec=.120f;
                        v.stage2FreqStartHz=54.f;
                        v.stage2FreqEndHz=30.f;
                        v.stage2Amp=.34f*std::min(ev.param3,1.f);
                    }
                    v.noiseAmp = 0.56f;
                    v.noiseCutoffHz = 250.0f;
                    break;
                case DamageKind::Fire:
                    v.freqStartHz = 88.0f;
                    v.freqEndHz = 124.0f;
                    v.noiseAmp = 0.44f;
                    v.noiseCutoffHz = 300.0f;
                    break;
                case DamageKind::Shock:
                    v.freqStartHz = 240.0f;
                    v.freqEndHz = 135.0f;
                    v.clickFreqHz = 330.0f;
                    v.clickDurationSec = 0.022f;
                    v.clickAmp = 0.72f;
                    break;
                case DamageKind::Melee:
                    v.freqStartHz = 92.0f;
                    v.freqEndHz = 32.0f;
                    v.clickFreqHz = 225.0f;
                    v.clickDurationSec = 0.014f;
                    v.clickAmp = 0.60f;
                    break;
                case DamageKind::Fall:
                    v.freqStartHz = 70.0f;
                    v.freqEndHz = 26.0f;
                    break;
                default:
                    break;
            }

            const float baseA = std::clamp((0.36f + 0.62f * dmg) * gain, 0.0f, 1.0f);
            const float dirMag = std::fabs(ev.dirX) + std::fabs(ev.dirY);
            if (dirMag > 0.05f) {
                const float rRatio = std::clamp(0.54f + 0.46f * ev.dirX, 0.22f, 1.0f);
                const float lRatio = std::clamp(0.54f - 0.46f * ev.dirX, 0.22f, 1.0f);
                const float norm = 1.0f / std::max(lRatio, rRatio);
                v.leftGain = std::clamp(baseA * lRatio * norm, 0.0f, 1.0f);
                v.rightGain = std::clamp(baseA * rRatio * norm, 0.0f, 1.0f);
                const float maxDelay = (ev.damageKind == DamageKind::Explosion) ? 5.0f : 3.6f;
                v.contraDelayMs = maxDelay * std::fabs(ev.dirX);
                v.delayLeftGrip = (ev.dirX > 0.0f);

                // Rear attack warning: unmistakable rapid double-beat pulse when hit from behind!
                if (ev.dirY < -0.45f) {
                    v.stage2DelaySec = 0.044f;
                    v.stage2DurationSec = 0.058f;
                    v.stage2FreqStartHz = 74.0f;
                    v.stage2FreqEndHz = 42.0f;
                    v.stage2Amp = 0.60f;
                }
            } else {
                v.leftGain = baseA;
                v.rightGain = baseA;
            }
            AddVoice(v);
            break;
        }

        case GameEventType::MeleeSwing: {
            lastGameEventMs_ = ev.timestampMs;
            HapticSynthVoice v{};
            v.bus = HapticBus::SecondaryCombat;
            v.durationSec = 0.062f;
            v.attackSec = 0.008f;
            v.decayExp = 4.0f;
            v.freqStartHz = 92.0f;
            v.freqEndHz = 148.0f;
            v.noiseAmp = 0.25f;
            v.noiseCutoffHz = 300.0f;
            v.rightGain = std::clamp(0.46f * gain, 0.0f, 1.0f);
            v.leftGain = std::clamp(0.20f * gain, 0.0f, 1.0f);
            AddVoice(v);
            break;
        }

        case GameEventType::MeleeHit: {
            lastGameEventMs_ = ev.timestampMs;
            HapticSynthVoice v{};
            v.bus = HapticBus::SecondaryCombat;
            v.durationSec = 0.130f;
            v.attackSec = 0.001f;
            v.decayExp = 3.8f;
            v.freqStartHz = 96.0f;
            v.freqEndHz = 36.0f;
            v.clickFreqHz = 265.0f;
            v.clickDurationSec = 0.014f;
            v.clickAmp = 0.80f;
            v.noiseAmp = 0.42f;
            v.noiseCutoffHz = 310.0f;
            v.rightGain = std::clamp(0.95f * gain, 0.0f, 1.0f);
            v.leftGain = std::clamp(0.58f * gain, 0.0f, 1.0f);
            AddVoice(v);
            break;
        }

        case GameEventType::MeleeMiss: {
            lastGameEventMs_ = ev.timestampMs;
            HapticSynthVoice v{};
            v.bus = HapticBus::SecondaryCombat;
            v.durationSec = 0.042f;
            v.attackSec = 0.005f;
            v.decayExp = 5.0f;
            v.freqStartHz = 88.0f;
            v.freqEndHz = 62.0f;
            v.rightGain = std::clamp(0.24f * gain, 0.0f, 1.0f);
            v.leftGain = std::clamp(0.10f * gain, 0.0f, 1.0f);
            AddVoice(v);
            break;
        }

        case GameEventType::MeleeExecution: {
            lastGameEventMs_ = ev.timestampMs;
            HapticSynthVoice v{};
            v.bus = HapticBus::Critical;
            v.durationSec = 0.245f;
            v.attackSec = 0.002f;
            v.decayExp = 2.8f;
            v.freqStartHz = 128.0f;
            v.freqEndHz = 34.0f;
            v.clickFreqHz = 285.0f;
            v.clickDurationSec = 0.025f;
            v.clickAmp = 0.85f;
            v.noiseAmp = 0.50f;
            v.noiseCutoffHz = 300.0f;
            v.rightGain = std::clamp(1.00f * gain, 0.0f, 1.0f);
            v.leftGain = std::clamp(0.82f * gain, 0.0f, 1.0f);
            AddVoice(v);
            break;
        }

        case GameEventType::SkylineAttach: {
            lastGameEventMs_ = ev.timestampMs;
            HapticSynthVoice v{};
            v.bus = HapticBus::SecondaryCombat;
            v.durationSec = 0.086f;
            v.attackSec = 0.001f;
            v.decayExp = 4.6f;
            v.freqStartHz = 115.0f;
            v.freqEndHz = 52.0f;
            v.clickFreqHz = 295.0f;
            v.clickDurationSec = 0.015f;
            v.clickAmp = 0.82f;
            v.rightGain = std::clamp(0.76f * gain, 0.0f, 1.0f);
            v.leftGain = std::clamp(0.56f * gain, 0.0f, 1.0f);
            AddVoice(v);
            AddSpeakerAccent(1650.0f, 920.0f, 0.024f, 0.65f * gain);
            break;
        }

        case GameEventType::SkylineDetach: {
            lastGameEventMs_ = ev.timestampMs;
            HapticSynthVoice v{};
            v.bus = HapticBus::Mechanical;
            v.durationSec = 0.048f;
            v.attackSec = 0.002f;
            v.decayExp = 5.2f;
            v.freqStartHz = 185.0f;
            v.freqEndHz = 95.0f;
            v.rightGain = std::clamp(0.42f * gain, 0.0f, 1.0f);
            v.leftGain = std::clamp(0.32f * gain, 0.0f, 1.0f);
            AddVoice(v);
            break;
        }

        case GameEventType::GroundLanding: {
            lastGameEventMs_ = ev.timestampMs;
            const float imp = std::clamp(ev.param1, 0.18f, 1.0f);
            HapticSynthVoice v{};
            v.bus = (imp >= 0.65f) ? HapticBus::SecondaryCombat : HapticBus::Locomotion;
            v.durationSec = 0.082f + 0.098f * imp;
            v.attackSec = 0.0018f;
            v.decayExp = 3.6f;
            v.freqStartHz = 76.0f;
            v.freqEndHz = 28.0f;
            v.noiseAmp = 0.30f * imp;
            v.noiseCutoffHz = 270.0f;
            float surfMul = 1.0f;
            switch (ev.surface) {
                case SurfaceMaterial::Ceramic:
                    v.clickFreqHz = 249.f;
                    v.clickDurationSec = .012f;
                    v.clickAmp = .48f;
                    v.noiseAmp *= .55f;
                    break;
                case SurfaceMaterial::Brick:
                    v.noiseAmp = .43f*imp;
                    v.noiseCutoffHz = 211.f;
                    v.freqStartHz = 85.f;
                    v.decayExp = 4.1f;
                    break;
                case SurfaceMaterial::HollowMetal:
                case SurfaceMaterial::HollowWood: {
                    const bool metal = ev.surface == SurfaceMaterial::HollowMetal;
                    v.clickFreqHz = metal ? 224.f : 122.f;
                    v.clickDurationSec = .015f;
                    v.clickAmp = metal ? .42f : .22f;
                    v.stage2DelaySec = metal ? .008f : .014f;
                    v.stage2DurationSec = metal ? .080f : .096f;
                    v.stage2FreqStartHz = metal ? 151.f : 86.f;
                    v.stage2FreqEndHz = metal ? 106.f : 49.f;
                    v.stage2Amp = .34f;
                    break;
                }
                case SurfaceMaterial::Metal:
                    v.clickFreqHz = 235.0f;
                    v.clickDurationSec = 0.022f;
                    v.clickAmp = 0.55f;
                    surfMul = 1.08f;
                    break;
                case SurfaceMaterial::Wood:
                    v.stage2DelaySec = 0.010f;
                    v.stage2DurationSec = 0.055f;
                    v.stage2FreqStartHz = 92.0f;
                    v.stage2FreqEndHz = 54.0f;
                    v.stage2Amp = 0.42f;
                    break;
                case SurfaceMaterial::Water:
                    v.stage2DelaySec = 0.016f;
                    v.stage2DurationSec = 0.068f;
                    v.stage2FreqStartHz = 88.0f;
                    v.stage2FreqEndHz = 142.0f;
                    v.stage2Amp = 0.38f;
                    v.noiseAmp = 0.42f * imp;
                    break;
                case SurfaceMaterial::Carpet:
                case SurfaceMaterial::Grass:
                    surfMul = 0.74f;
                    v.attackSec = 0.0045f;
                    break;
                default:
                    break;
            }
            const float a = std::clamp((0.30f + 0.65f * imp) * surfMul * gain, 0.0f, 1.0f);
            v.leftGain = a;
            v.rightGain = a;
            AddVoice(v);
            break;
        }

        case GameEventType::VanillaRumbleAmbient: {
            // Keep the conservative anonymous guard. A separately timed
            // long player wave may enter the ducked bed after a shot.
            const bool separate = ev.separateMotorMs > lastGameEventMs_+24 &&
                                  ev.separateMotorMs <= ev.timestampMs;
            if (lastGameEventMs_ && !separate &&
                (ev.timestampMs <= lastGameEventMs_ || ev.timestampMs - lastGameEventMs_ < 260)) return;
            const float scale = std::min(gain, 1.0f);
            immersive_.SetAmbient(std::clamp(ev.param1, 0.0f, 1.0f) * scale,
                                  std::clamp(ev.param2, 0.0f, 1.0f) * scale);
            break;
        }

        default:
            break;
    }
}

void DualSenseHapticSynth::SetEnvironment(float lowLeft, float lowRight, float rain) {
    if (lowLeft > 0 || lowRight > 0 || rain > 0) StartFreshLayer();
    immersive_.SetEnvironment(lowLeft, lowRight, rain);
}

void DualSenseHapticSynth::UpdateContinuous(const GameStateSnapshot& st, float intensityScale, uint64_t nowMs) {
    const float gain = std::isfinite(intensityScale) ? std::clamp(intensityScale,0.f,1.5f) : 0.f;
    // Scene values have already been gated and scaled on the worker. A
    // scripted frame can contain wind while all weapon controls are inactive.
    if (st.scene.windLeft > 0 || st.scene.windRight > 0 ||
        st.scene.impactLeft > 0 || st.scene.impactRight > 0 || st.scene.machine > 0 ||
        st.scene.cueLeft > 0 || st.scene.cueRight > 0 ||
        st.scene.additional[0].hz > 0 || st.scene.additional[1].hz > 0 || st.scene.additional[2].hz > 0) StartFreshLayer();
    immersive_.SetScene(gain > .01f ? st.scene : SceneTexture{});
    if (st.scene.ownsRumble) immersive_.SetAmbient(0, 0);
    const bool suspended = !st.inGameplay || st.paused || st.inMenu || st.inLoading ||
                           st.inCinematic || st.inputLocked || !st.playerAlive || gain <= 0.01f;
    if (suspended) {
        skylineActive_ = false;
        skylineGain_ = 0.0f;
        skylineBrakeNorm_ = 0.0f;
        vigorHoldActive_ = false;
        vigorHoldGain_ = 0.0f;
        lowHealthSince_ = 0;
        return;
    }

    if (st.onSkyline || st.vigorHolding || (st.health > 0 && st.health < .22f * st.maxHealth)) StartFreshLayer();
    controlLease_ = .120f;
    SelectWeapon(st.weapon, st.weaponGeneration);

    // Continuous speed- & brake-modulated Sky-Line steel rail vibration
    travelSpeed_ = st.RailSpeed();
    auto control = [](float v) { return std::isfinite(v) ? std::clamp(v,-1.f,1.f) : 0.f; };
    railTurn_ = control(st.scene.railTurn);
    railSlope_ = control(st.scene.railSlope);
    railElectric_ = std::max(0.f,control(st.scene.railElectric));
    const float railLoad = std::max({0.f,control(st.scene.rail),control(st.scene.railMotion)});
    if (travelSpeed_ > 45.f) {
        if (!skylineActive_ && !skylineEnvGain_) {
            speedChange_.Begin();
            skylineDistance_ = 0;
            skylineClickTimer_ = .014f;
            jointIndex_ = 0;
        }
        skylineActive_ = true;
        skylineSpeedNorm_ = std::clamp(travelSpeed_ / 900.0f, 0.15f, 1.0f);
        skylineBrakeNorm_ = std::isfinite(st.skylineInputY) && st.skylineInputY < -.05f ?
                            std::min(-st.skylineInputY,1.f) : 0;
        // Modulate the existing physical roller rather than starting a second rail.
        skylineGain_ = std::clamp((0.085f + 0.16f * skylineSpeedNorm_ + 0.07f * skylineBrakeNorm_) * gain +
                                  0.09f * railLoad, 0.0f, 0.44f);
    } else {
        skylineActive_ = false;
        skylineGain_ = 0.0f;
        skylineBrakeNorm_ = 0.0f;
    }

    // Continuous left-grip vigor hold / charge / magnetic shield texture
    if (st.vigorHolding && st.vigorHasEnoughSalts && st.vigor != VigorCategory::None &&
        std::isfinite(st.vigorHoldSeconds)) {
        if ((!vigorHoldActive_ && !vigorEnvGain_) || vigorHoldCat_ != st.vigor) chargeChange_.Begin();
        vigorHoldActive_ = true;
        vigorHoldCat_ = st.vigor;
        const float timeCharge = std::clamp(st.vigorHoldSeconds / 1.15f, 0.0f, 1.0f);
        vigorHoldCharge_ = (st.vigorPreloadLevel > 0) ? std::max(timeCharge, 0.78f) : timeCharge;
        const float baseScale = (st.vigor == VigorCategory::PeepingTom) ? 0.45f : 1.0f;
        vigorHoldGain_ = std::clamp((0.075f + 0.155f * vigorHoldCharge_) * baseScale * gain, 0.0f, 0.40f);
    } else {
        vigorHoldActive_ = false;
        vigorHoldGain_ = 0.0f;
    }

    speedChange_.Observe(skylineActive_ ? skylineSpeedNorm_ : 0,.085f,.52f);
    brakeChange_.Observe(skylineActive_ ? skylineBrakeNorm_ : 0,.09f,.90f);
    loadChange_.Observe(skylineActive_ ? railLoad+.2f*std::abs(railTurn_)+.12f*railElectric_ : 0,.045f,.65f);
    chargeChange_.Observe(vigorHoldActive_ ? .25f+vigorHoldCharge_ : 0,.14f,.74f);

    // Maintain the initial low-health warning. Back off during a long
    // interval at low HP without suppressing new damage or shield breaks.
    const float hpFrac = (st.maxHealth > 1.0f) ? (st.health / st.maxHealth) : 1.0f;
    if (!(hpFrac > 0 && hpFrac < .22f)) { lowHealthSince_ = 0; return; }
    if (!lowHealthSince_ || nowMs < lowHealthSince_) lowHealthSince_ = nowMs;
    const float settle = std::clamp((float(nowMs-lowHealthSince_)-3500.f)/7000.f,0.f,1.f);
    if (nowMs >= lastHeartbeatMs_ && nowMs-lastHeartbeatMs_ >= 1150u+uint64_t(1650.f*settle)) {
        lastHeartbeatMs_ = nowMs;
        HapticSynthVoice beat{};
        beat.bus = HapticBus::Locomotion;
        beat.durationSec = 0.056f;
        beat.attackSec = 0.006f;
        beat.decayExp = 5.0f;
        beat.freqStartHz = 52.0f;
        beat.freqEndHz = 40.0f;
        beat.stage2DelaySec = 0.145f;
        beat.stage2DurationSec = 0.048f;
        beat.stage2FreqStartHz = 46.0f;
        beat.stage2FreqEndHz = 36.0f;
        beat.stage2Amp = 0.68f;
        beat.leftGain = std::clamp(0.24f * gain, 0.0f, 0.35f)*(1.f-.52f*settle);
        beat.rightGain = std::clamp(0.18f * gain, 0.0f, 0.30f)*(1.f-.52f*settle);
        AddVoice(beat);
    }
}

float DualSenseHapticSynth::Render4Ch(float* outInterleaved4Ch, size_t frameCount, float sampleRateHz) {
    if (!outInterleaved4Ch || !frameCount) return 0;
    if (!std::isfinite(sampleRateHz) || sampleRateHz <= 1000 || sampleRateHz > 384000) {
        std::fill_n(outInterleaved4Ch,4*frameCount,0.f);
        return 0;
    }
    leftBed_.Configure(sampleRateHz);
    rightBed_.Configure(sampleRateHz);
    // Even a silent stream must acknowledge WASAPI. Skip per-sample work
    // only after the propagation delay, filter tails and mode fades drain.
    if (!activeVoices_ && !immersive_.Busy() && !delayDrain_ && !skylineActive_ &&
        !vigorHoldActive_ && !skylineEnvGain_ && !vigorEnvGain_ && !softFadeActive_ &&
        !bridgeRemaining_ && !dcPrevInL_ && !dcPrevInR_ && !dcPrevOutL_ && !dcPrevOutR_ &&
        !combatEnvL_ && !combatEnvR_ && !contEnvL_ && !contEnvR_ &&
        (!speakerEnabled_ || std::none_of(speakerVoices_.begin(),speakerVoices_.end(),
                                        [](const auto& sv) { return sv.active; }))) {
        immersive_.RestMotors(float(frameCount)/sampleRateHz);
        leftBed_.Silence(frameCount);
        rightBed_.Silence(frameCount);
        lastSample_ = {};
        std::fill_n(outInterleaved4Ch,4*frameCount,0.f);
        return 0;
    }
    const float dt = 1.0f / sampleRateHz;
    const float dcR = std::exp(-kTwoPi * 20.0f * dt); // 20 Hz DC blocker pole
    const float rampStep = dt / .045f;
    const bool motorsOnly = !activeVoices_ && !skylineActive_ && !vigorHoldActive_ &&
        !skylineEnvGain_ && !vigorEnvGain_ && !combatEnvL_ && !combatEnvR_ &&
        !contEnvL_ && !contEnvR_ && immersive_.MotorsOnly();
    float peak = 0.0f;

    for (size_t f = 0; f < frameCount; ++f) {
        if (softFadeActive_) {
            softFadeGain_ -= dt / 0.012f;
            if (softFadeGain_ <= 0.0f) {
                Reset();
                for (size_t r = f; r < frameCount; ++r) {
                    outInterleaved4Ch[r * 4 + 0] = 0.0f;
                    outInterleaved4Ch[r * 4 + 1] = 0.0f;
                    outInterleaved4Ch[r * 4 + 2] = 0.0f;
                    outInterleaved4Ch[r * 4 + 3] = 0.0f;
                }
                return peak;
            }
        }

        float voiceL = 0.0f;
        float voiceR = 0.0f;
        float combatPeakL = 0.0f;
        float combatPeakR = 0.0f;

        // 1. Mix all active 8-bus polyphonic event voices
        for (uint32_t mask = activeVoices_; mask; mask &= mask-1) {
            const unsigned slotIndex = std::countr_zero(mask);
            auto& v = voices_[slotIndex];
            const float endSec = std::max(v.durationSec,
                v.stage2DurationSec > 0.0f ? (v.stage2DelaySec + v.stage2DurationSec) : 0.0f);
            if (v.elapsedSec >= endSec) {
                v.active = false;
                activeVoices_ &= ~(1u << slotIndex);
                continue;
            }

            float sig = 0.0f;
            if (v.elapsedSec < v.durationSec && v.freqStartHz > 0.0f) {
                const float normT = v.elapsedSec / std::max(0.001f, v.durationSec);
                float env = 1.0f;
                if (v.attackSec > 0.0f && v.elapsedSec < v.attackSec) {
                    env = v.elapsedSec / v.attackSec;
                } else {
                    const float decaySpan = std::max(0.001f, v.durationSec - v.attackSec);
                    const float decayT = std::clamp((v.elapsedSec - v.attackSec) / decaySpan, 0.0f, 1.0f);
                    env = std::exp(-v.decayExp * decayT) * (1.0f - decayT);
                }
                const float curFreq = v.freqStartHz + (v.freqEndHz - v.freqStartHz) * normT;
                v.phase += kTwoPi * curFreq * dt;
                if (v.phase > kTwoPi) v.phase -= kTwoPi;
                float body = std::sin(v.phase);

                // High-freq transient hammer/click layer
                if (v.clickAmp > 0.0f && v.elapsedSec < v.clickDurationSec) {
                    const float cEnv = 1.0f - (v.elapsedSec / std::max(0.001f, v.clickDurationSec));
                    v.clickPhase += kTwoPi * v.clickFreqHz * dt;
                    if (v.clickPhase > kTwoPi) v.clickPhase -= kTwoPi;
                    body += std::sin(v.clickPhase) * v.clickAmp * cEnv * cEnv;
                }

                // 2nd-order Butterworth LPF filtered noise (eliminates >400 Hz plastic buzz!)
                if (v.noiseAmp > 0.0f) {
                    if (v.bqSampleRate != sampleRateHz) InitButterworth2Lpf(v, sampleRateHz);
                    const float x = NextNoise();
                    const float y = v.bqB0 * x + v.bqB1 * v.bqX1 + v.bqB2 * v.bqX2
                                  - v.bqA1 * v.bqY1 - v.bqA2 * v.bqY2;
                    v.bqX2 = v.bqX1; v.bqX1 = x;
                    v.bqY2 = v.bqY1; v.bqY1 = y;
                    // Compensate narrow-band Butterworth passband (~300 Hz / 24 kHz) for crisp tactile weight
                    body += (y * 2.6f) * v.noiseAmp;
                }
                sig += body * env;
            }

            // Optional Stage 2 delayed mechanical/aftershock layer
            if (v.stage2Amp > 0.0f && v.stage2DurationSec > 0.0f &&
                v.elapsedSec >= v.stage2DelaySec && v.elapsedSec < v.stage2DelaySec + v.stage2DurationSec) {
                const float s2Age = v.elapsedSec - v.stage2DelaySec;
                const float s2T = s2Age / v.stage2DurationSec;
                const float s2Env = (s2Age < 0.002f ? (s2Age / 0.002f) : 1.0f) *
                                    std::exp(-3.2f * s2T) * (1.0f - s2T);
                const float s2Hz = v.stage2FreqStartHz + (v.stage2FreqEndHz - v.stage2FreqStartHz) * s2T;
                v.stage2Phase += kTwoPi * s2Hz * dt;
                if (v.stage2Phase > kTwoPi) v.stage2Phase -= kTwoPi;
                sig += std::sin(v.stage2Phase) * v.stage2Amp * s2Env;
            }

            // Smooth voice fade-out (weapon switch / stealing)
            if (v.fadeOutSec > 0.0f) {
                v.fadeOutElapsed += dt;
                if (v.fadeOutElapsed >= v.fadeOutSec) {
                    v.active = false;
                    activeVoices_ &= ~(1u << slotIndex);
                    continue;
                }
                sig *= (1.0f - v.fadeOutElapsed / v.fadeOutSec);
            }

            const float sampleL = sig * v.leftGain;
            const float sampleR = sig * v.rightGain;

            if (v.contraDelayMs > 0.1f) {
                const size_t delaySamples = std::clamp<size_t>(
                    static_cast<size_t>(std::lround(v.contraDelayMs * 0.001f * sampleRateHz)), 1, kHaasSize - 2);
                delayDrain_ = std::max(delayDrain_,delaySamples+1);
                const size_t slot = (haasIdx_ + delaySamples) & kHaasMask;
                if (v.delayLeftGrip) {
                    haasL_[slot] += sampleL;
                    voiceR += sampleR;
                } else {
                    voiceL += sampleL;
                    haasR_[slot] += sampleR;
                }
            } else {
                voiceL += sampleL;
                voiceR += sampleR;
            }

            if (static_cast<uint8_t>(v.bus) >= static_cast<uint8_t>(HapticBus::SecondaryCombat)) {
                combatPeakL = std::max(combatPeakL, std::fabs(sampleL));
                combatPeakR = std::max(combatPeakR, std::fabs(sampleR));
            }

            v.elapsedSec += dt;
        }

        // Drain cross-grip Haas delay buffer for this sample
        voiceL += haasL_[haasIdx_];
        voiceR += haasR_[haasIdx_];
        haasL_[haasIdx_] = 0.0f;
        haasR_[haasIdx_] = 0.0f;
        haasIdx_ = (haasIdx_ + 1) & kHaasMask;

        // 2. Mix Continuous Bus (Sky-Line + elemental VigorHold) with slew-limited attack and release
        float contL = 0.0f;
        float contR = 0.0f;
        if (delayDrain_) --delayDrain_;
        float rail = 0, joint = 0, hold = 0;

        // The WASAPI thread must release its own continuous voices if the
        // producer stalls. The existing ramp handles the release smoothly.
        if (controlLease_ > 0.f && (controlLease_ -= dt) <= 0.f) {
            skylineActive_ = vigorHoldActive_ = false;
        }
        const float targetSky = skylineActive_ ? skylineGain_ : 0.0f;
        if (skylineEnvGain_ < targetSky) skylineEnvGain_ = std::min(targetSky, skylineEnvGain_ + rampStep);
        else if (skylineEnvGain_ > targetSky) skylineEnvGain_ = std::max(targetSky, skylineEnvGain_ - rampStep);

        if (skylineEnvGain_ > 0.0005f) {
            const float railFreq = 52.0f + 56.0f * skylineSpeedNorm_ + 22.0f * skylineBrakeNorm_ - 13.f*railSlope_;
            railPan_ += (railTurn_-railPan_)*std::min(1.f,dt*55.f);
            skylinePhase1_ += kTwoPi * railFreq * dt;
            if (skylinePhase1_ > kTwoPi) skylinePhase1_ -= kTwoPi;
            skylinePhase2_ += kTwoPi * (railFreq * (2.13f + 0.35f * skylineBrakeNorm_ + .49f*railElectric_)) * dt;
            if (skylinePhase2_ > kTwoPi) skylinePhase2_ -= kTwoPi;

            // Approximate roller joints by travelled distance. Start between
            // joints so the real attach event owns the initial contact.
            constexpr float spacing[]{162,171,159,166,164,157,169,163};
            if (skylineActive_) skylineDistance_ += std::min(1600.f,travelSpeed_)*dt;
            if (skylineDistance_ >= spacing[jointIndex_]) {
                skylineDistance_ -= spacing[jointIndex_];
                jointIndex_ = (jointIndex_+1) % std::size(spacing);
                skylineClickTimer_ = 0;
            }
            float jointPulse = 0.0f;
            if (skylineClickTimer_ < 0.014f) {
                const float jt = skylineClickTimer_ / 0.014f;
                jointPulse = 0.55f * (1.0f - jt) * std::sin(kTwoPi * 120.0f * skylineClickTimer_);
                skylineClickTimer_ += dt;
            }

            rail = (0.62f * audio::Carrier(skylinePhase1_) +
                    (0.24f + 0.18f * skylineBrakeNorm_ + .09f*railElectric_) * audio::Carrier(skylinePhase2_)) * skylineEnvGain_;
            joint = jointPulse * skylineEnvGain_;
            contL = rail * .85f;
            contR = rail;
        }

        const float targetVig = vigorHoldActive_ ? vigorHoldGain_ : 0.0f;
        if (vigorEnvGain_ < targetVig) vigorEnvGain_ = std::min(targetVig, vigorEnvGain_ + rampStep);
        else if (vigorEnvGain_ > targetVig) vigorEnvGain_ = std::max(targetVig, vigorEnvGain_ - rampStep);

        if (vigorEnvGain_ > 0.0005f) {
            float vFreq = 95.0f;
            float vModHz = 0.0f;
            float vModDepth = 0.0f;
            float vHarm = 0.0f;
            switch (vigorHoldCat_) {
                case VigorCategory::ShockJockey:
                    vFreq = 170.0f + 60.0f * vigorHoldCharge_;
                    vModHz = 28.0f + 16.0f * vigorHoldCharge_;
                    vModDepth = 0.45f;
                    break;
                case VigorCategory::DevilsKiss:
                    vFreq = 58.0f + 56.0f * vigorHoldCharge_;
                    vModHz = 9.0f + 6.0f * vigorHoldCharge_;
                    vModDepth = 0.25f;
                    vHarm = 0.22f;
                    break;
                case VigorCategory::MurderOfCrows:
                    vFreq = 148.0f + 46.0f * vigorHoldCharge_;
                    vModHz = 15.0f + 8.0f * vigorHoldCharge_; // fluttering wing-beat AM
                    vModDepth = 0.50f;
                    break;
                case VigorCategory::BuckingBronco:
                    vFreq = 52.0f + 92.0f * vigorHoldCharge_;
                    vHarm = 0.30f;
                    break;
                case VigorCategory::Undertow:
                    vFreq = 54.0f + 42.0f * vigorHoldCharge_;
                    vModHz = 3.6f; // hydraulic swirl
                    vModDepth = 0.35f;
                    break;
                case VigorCategory::Charge:
                    vFreq = 64.0f + 90.0f * vigorHoldCharge_;
                    vHarm = 0.28f;
                    break;
                case VigorCategory::ReturnToSender:
                    vFreq = 76.0f + 34.0f * vigorHoldCharge_;
                    vHarm = 0.32f;
                    break;
                case VigorCategory::Possession:
                    vFreq = 86.0f + 40.0f * vigorHoldCharge_;
                    vModHz = 5.0f;
                    vModDepth = 0.30f;
                    break;
                case VigorCategory::OldManWinter:
                    vFreq = 220.0f + 65.0f * vigorHoldCharge_;
                    vModHz = 11.0f;
                    vModDepth = 0.28f;
                    break;
                case VigorCategory::PeepingTom:
                    vFreq = 138.0f + 26.0f * vigorHoldCharge_;
                    vModHz = 4.0f;
                    vModDepth = 0.20f;
                    break;
                default:
                    break;
            }
            vigorHoldPhase_ += kTwoPi * vFreq * dt;
            if (vigorHoldPhase_ > kTwoPi) vigorHoldPhase_ -= kTwoPi;
            float vWave = audio::Carrier(vigorHoldPhase_);
            if (vHarm > 0.0f) vWave = (1.0f - vHarm) * vWave + vHarm * std::sin(vigorHoldPhase_ * 2.0f);
            if (vModHz > 0.0f) {
                vigorHoldModPhase_ += kTwoPi * vModHz * dt;
                if (vigorHoldModPhase_ > kTwoPi) vigorHoldModPhase_ -= kTwoPi;
                const float am = 1.0f - vModDepth * 0.5f * (1.0f - audio::Carrier(vigorHoldModPhase_));
                vWave *= am;
            }
            hold = vWave * vigorEnvGain_;
            contL += hold;
            contR += hold * 0.14f;
        }

        // Update smoothed per-hand envelopes for sidechain ducking
        FollowEnv(combatEnvL_, combatPeakL, dt, 0.002f, 0.045f);
        FollowEnv(combatEnvR_, combatPeakR, dt, 0.002f, 0.045f);
        FollowEnv(contEnvL_, std::fabs(contL), dt, 0.010f, 0.050f);
        FollowEnv(contEnvR_, std::fabs(contR), dt, 0.010f, 0.050f);

        float tactileL = voiceL, tactileR = voiceR, menuL = 0, menuR = 0;
        audio::ImmersiveSynth::Background bed{};
        if (motorsOnly) immersive_.MixMotors(dt,bed);
        else immersive_.MixSplit(dt,tactileL,tactileR,menuL,menuR,
                                 combatEnvL_,combatEnvR_,contEnvL_,contEnvR_,bed);
        const float railChange = std::max({speedChange_.Next(dt),brakeChange_.Next(dt),loadChange_.Next(dt)});
        const float holdChange = chargeChange_.Next(dt);
        auto sustained = [&](audio::Sustain& meter, float input, float ambient, float motion,
                             float roller, float element, float combat) {
            const float gain = meter.Advance(input+ambient);
            const float detail = 1.f-gain;
            // Only the changing source comes forward. Do not raise the wind
            // on a brake edge or restore a held charge on a rail joint.
            const float rolling = (rail*(gain+detail*railChange) + joint*(gain+detail*.32f))*roller;
            const float charged = hold*element*(gain+detail*holdChange);
            const float duck = 1.f-std::min(.65f,combat*1.6f);
            return (rolling+charged)*duck + ambient*gain + detail*motion;
        };
        tactileL += sustained(leftBed_,contL,bed.left,bed.restoreL,.85f-.32f*railPan_,1.f,combatEnvL_);
        tactileR += sustained(rightBed_,contR,bed.right,bed.restoreR,1.f+.32f*railPan_,.14f,combatEnvR_);

        // 20 Hz DC blocker strictly on tactile buses (with fast clean zero-flush on silence)
        if (std::fabs(tactileL) < 1e-6f && std::fabs(dcPrevOutL_) < 5e-5f) {
            dcPrevInL_ = dcPrevOutL_ = 0.0f;
            tactileL = 0.0f;
        } else {
            const float rL = (std::fabs(tactileL) < 1e-6f) ? 0.985f : dcR;
            const float yL = tactileL - dcPrevInL_ + rL * dcPrevOutL_;
            dcPrevInL_ = tactileL;
            dcPrevOutL_ = yL;
            tactileL = yL;
        }
        if (std::fabs(tactileR) < 1e-6f && std::fabs(dcPrevOutR_) < 5e-5f) {
            dcPrevInR_ = dcPrevOutR_ = 0.0f;
            tactileR = 0.0f;
        } else {
            const float rR = (std::fabs(tactileR) < 1e-6f) ? 0.985f : dcR;
            const float yR = tactileR - dcPrevInR_ + rR * dcPrevOutR_;
            dcPrevInR_ = tactileR;
            dcPrevOutR_ = yR;
            tactileR = yR;
        }

        float mixL = (tactileL + menuL) * softFadeGain_;
        float mixR = (tactileR + menuR) * softFadeGain_;

        // Stereo-linked soft-knee peak limiter (unity <= 0.78, smooth ceiling 0.95 -> preserves L/R ratio!)
        const float mag = std::max(std::fabs(mixL), std::fabs(mixR));
        if (mag > 0.78f) {
            const float limited = 0.78f + 0.17f * std::tanh((mag - 0.78f) / 0.17f);
            const float scale = limited / mag;
            mixL *= scale;
            mixR *= scale;
        }

        // Opt-in USB DualSense built-in speaker accents (ch0/ch1); strictly 0.0f when disabled!
        float spk = 0.0f;
        if (speakerEnabled_) {
            for (auto& sv : speakerVoices_) {
                if (!sv.active) continue;
                if (sv.elapsedSec >= sv.durationSec) {
                    sv.active = false;
                    continue;
                }
                const float u = sv.elapsedSec / std::max(0.001f, sv.durationSec);
                const float env = std::sin(std::min(1.0f, u * 8.0f) * 1.5707963f) * (1.0f - u) * (1.0f - u);
                const float hz = sv.freqStartHz + (sv.freqEndHz - sv.freqStartHz) * u;
                sv.phase += kTwoPi * hz * dt;
                if (sv.phase > kTwoPi) sv.phase -= kTwoPi;
                spk += std::sin(sv.phase) * sv.amp * env;
                sv.elapsedSec += dt;
            }
            spk = std::clamp(spk * softFadeGain_, -0.35f, 0.35f);
        }

        if (bridgeRemaining_ > 0.0f) {
            bridgeRemaining_ = std::max(0.0f, bridgeRemaining_ - dt / 0.002f);
            mixL += (bridgeSample_[0] - mixL) * bridgeRemaining_;
            mixR += (bridgeSample_[1] - mixR) * bridgeRemaining_;
            if (speakerEnabled_) spk += (bridgeSample_[2] - spk) * bridgeRemaining_;
        }
        lastSample_ = {mixL, mixR, spk};
        outInterleaved4Ch[f * 4 + 0] = spk;  // Speaker L (0.0f by default)
        outInterleaved4Ch[f * 4 + 1] = spk;  // Speaker R (0.0f by default)
        outInterleaved4Ch[f * 4 + 2] = mixL; // Left Grip HD Voice-Coil
        outInterleaved4Ch[f * 4 + 3] = mixR; // Right Grip HD Voice-Coil

        const float p = std::max(std::max(std::fabs(mixL), std::fabs(mixR)), std::fabs(spk));
        if (p > peak) peak = p;
    }
    return peak;
}

// ============================================================================
// DualSenseAudioHaptics -- Native Windows WASAPI 4-Ch Shared Stream Runner
// ============================================================================

DualSenseAudioHaptics::~DualSenseAudioHaptics() {
    Stop();
}

void DualSenseAudioHaptics::Start(UsbAudioHapticsMode mode) {
    if (mode == UsbAudioHapticsMode::Off) {
        Stop();
        return;
    }
    if (running_.load(std::memory_order_acquire)) return;
    wakeEvent_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!wakeEvent_) return;
    running_.store(true, std::memory_order_release);
    try {
        audioThread_ = std::thread(&DualSenseAudioHaptics::AudioLoop, this);
    } catch (const std::system_error&) {
        running_.store(false, std::memory_order_release);
        CloseHandle(static_cast<HANDLE>(wakeEvent_));
        wakeEvent_ = nullptr;
        log::Error("Unable to start the USB Audio HD Haptics thread.");
    }
}

void DualSenseAudioHaptics::UpdateMode(UsbAudioHapticsMode mode) {
    Start(mode);
}

void DualSenseAudioHaptics::Stop() {
    if (!running_.exchange(false)) return;
    SetEvent(static_cast<HANDLE>(wakeEvent_));
    if (audioThread_.joinable()) audioThread_.join();
    CloseHandle(static_cast<HANDLE>(wakeEvent_));
    wakeEvent_ = nullptr;
    ClearStream();
}

void DualSenseAudioHaptics::ClearStream() {
    std::lock_guard<std::mutex> lock(synthMtx_);
    ClearStreamLocked();
}

void DualSenseAudioHaptics::ClearStreamLocked() {
    matchedContainer_ = false;
    batchLatency_.Clear();
    lastReadyMs_.store(0, std::memory_order_release);
    isPhysicalUsb_.store(false, std::memory_order_release);
    mutedOrSilent_.store(false, std::memory_order_release);
    endpointVolumePercent_.store(255, std::memory_order_release);
    endpointName_.clear();
    commands_[pending_].Silence(false);
}

void DualSenseAudioHaptics::SetBinding(const DeviceBinding& binding) {
    std::lock_guard<std::mutex> lock(synthMtx_);
    if (binding_ == binding) return;
    const bool same = matchedContainer_ && SameInputDevice(binding_, binding);
    binding_ = binding;
    if (same) return;
    generation_.fetch_add(1, std::memory_order_release);
    ClearStreamLocked();
    if (wakeEvent_) SetEvent(static_cast<HANDLE>(wakeEvent_));
}

bool DualSenseAudioHaptics::IsActive() const {
    const uint64_t stamp = lastReadyMs_.load(std::memory_order_acquire);
    return stamp && running_.load(std::memory_order_acquire) &&
           audio::StreamHealth::Fresh(bsi_ds::FeedbackNowMs(), stamp);
}

std::string DualSenseAudioHaptics::EndpointName() const {
    std::lock_guard<std::mutex> lk(synthMtx_);
    return endpointName_;
}

audio::RenderReport DualSenseAudioHaptics::RenderStats() const {
    std::lock_guard lock(synthMtx_);
    return batchLatency_.ReadReport();
}

LatencySummary DualSenseAudioHaptics::EventToBuffer() const {
    std::lock_guard<std::mutex> lock(synthMtx_);
    return batchLatency_.Summary();
}

bool DualSenseAudioHaptics::SubmitEventsAndState(const GameStateSnapshot& st,
                                                 const std::vector<GameEvent>& events,
                                                 const ModConfig& cfg,
                                                 uint64_t nowMs,
                                                 float lowLeft, float lowRight, float rain) {
    std::lock_guard<std::mutex> lk(synthMtx_);
    if (!cfg.enabled || !cfg.enableHaptics || !IsActive()) return false;
    measureRender_.store(cfg.enableDiagnosticTrace || cfg.logLevel>=3,std::memory_order_relaxed);
    commands_[pending_].Submit(st,events,cfg,std::max(nowMs,bsi_ds::FeedbackNowMs()),lowLeft,lowRight,rain);
    return true;
}

void DualSenseAudioHaptics::SilenceAll(bool softFade) {
    std::lock_guard<std::mutex> lk(synthMtx_);
    commands_[pending_].Silence(softFade);
    batchLatency_.Cancel();
}

void DualSenseAudioHaptics::AudioLoop() {
    const HANDLE wake = static_cast<HANDLE>(wakeEvent_);
    while (FAILED(CoInitializeEx(nullptr, COINIT_MULTITHREADED))) {
        if (!running_.load(std::memory_order_acquire)) return;
        WaitForSingleObject(wake, 1000);
    }
    ScopedProAudioThread proAudio;
    while (running_.load(std::memory_order_acquire)) {
        DeviceBinding binding;
        uint64_t generation;
        {
            std::lock_guard<std::mutex> lock(synthMtx_);
            binding = binding_;
            generation = generation_.load(std::memory_order_relaxed);
        }
        if (!binding.ambiguous) RunStream(binding, generation);
        ClearStream();
        if (running_.load(std::memory_order_acquire) && generation == generation_.load(std::memory_order_acquire)) {
            WaitForSingleObject(wake, 1000);
        }
    }
    CoUninitialize();
}

void DualSenseAudioHaptics::RunStream(const DeviceBinding& binding, uint64_t generation) {
    const auto current = [this, generation]() {
        return running_.load(std::memory_order_acquire) &&
               generation_.load(std::memory_order_acquire) == generation;
    };

    ComPtr<IMMDeviceEnumerator> enumerator;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                IID_PPV_ARGS(enumerator.GetAddressOf())))) return;
    Endpoint endpoint = FindDualSense4ChEndpoint(enumerator.Get(), binding);
    if (!endpoint.device || !current()) return;

    ComPtr<IAudioEndpointVolume> volume;
    endpoint.device->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, nullptr,
                              reinterpret_cast<void**>(volume.GetAddressOf()));
    ComPtr<IAudioClient> client;
    if (FAILED(endpoint.device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                                         reinterpret_cast<void**>(client.GetAddressOf())))) return;

    WAVEFORMATEX* raw = nullptr;
    if (FAILED(client->GetMixFormat(&raw))) return;
    MixFormat mix(raw, &CoTaskMemFree);
    bool isFloat = false;
    if (!SupportedFormat(mix.get(), isFloat)) return;

    constexpr REFERENCE_TIME kBufDur = 100000;
    constexpr DWORD kFlags = AUDCLNT_STREAMFLAGS_EVENTCALLBACK;
    const Event buffer(CreateEventW(nullptr, FALSE, FALSE, nullptr), &CloseHandle);
    if (!buffer) return;

    // Prefer Windows 10/11 low-latency IAudioClient3 shared stream when supported, else fall back cleanly.
    bool lowLatency = false;
    UINT32 enginePeriod = 0;
    bool initialized = false;
    ComPtr<IAudioClient3> client3;
    if (SUCCEEDED(client.As(&client3))) {
        UINT32 defPeriod = 0, fundPeriod = 0, minPeriod = 0, maxPeriod = 0;
        if (SUCCEEDED(client3->GetSharedModeEnginePeriod(mix.get(), &defPeriod, &fundPeriod, &minPeriod, &maxPeriod)) &&
            minPeriod > 0 && minPeriod <= defPeriod) {
            if (SUCCEEDED(client3->InitializeSharedAudioStream(kFlags, minPeriod, mix.get(), nullptr))) {
                initialized = true;
                enginePeriod=minPeriod;
                lowLatency = (minPeriod < defPeriod);
            }
        }
    }
    if (!initialized && FAILED(client->Initialize(AUDCLNT_SHAREMODE_SHARED, kFlags, kBufDur, 0, mix.get(), nullptr))) {
        return;
    }

    ComPtr<IAudioRenderClient> render;
    UINT32 frames = 0;
    if (FAILED(client->SetEventHandle(buffer.get())) ||
        FAILED(client->GetService(IID_PPV_ARGS(render.GetAddressOf()))) ||
        FAILED(client->GetBufferSize(&frames)) || !frames || frames > mix->nSamplesPerSec) return;

    if (!enginePeriod) {
        REFERENCE_TIME period=0;
        if (SUCCEEDED(client->GetDevicePeriod(&period,nullptr)) && period>0 && period<=1000000)
            enginePeriod=UINT32((period*mix->nSamplesPerSec+9999999)/10000000);
    }
    audio::RenderAhead ahead(frames,enginePeriod,mix->nSamplesPerSec);
    BYTE* data = nullptr;
    if (FAILED(render->GetBuffer(frames, &data)) || !data ||
        FAILED(render->ReleaseBuffer(frames, AUDCLNT_BUFFERFLAGS_SILENT))) return;
    bool audible = false;
    uint8_t volPct = 255;
    if (!QueryEndpointVolume(volume.Get(), audible, volPct) || !current() || FAILED(client->Start())) return;

    {
        std::lock_guard<std::mutex> lock(synthMtx_);
        if (!current()) return;
        matchedContainer_ = audio::SameContainer(binding.containerId, endpoint.identity.containerId);
        endpointName_ = endpoint.name;
        isPhysicalUsb_.store(endpoint.identity.physicalUsb, std::memory_order_release);
        mutedOrSilent_.store(!audible, std::memory_order_release);
        endpointVolumePercent_.store(volPct, std::memory_order_release);
    }

    if (!audible) log::Info("USB Audio HD Haptics PAUSED: muted or quiet endpoint '%s' (vol=%u%%).", endpoint.name.c_str(), volPct);
    const HANDLE waitHandles[] = {static_cast<HANDLE>(wakeEvent_), buffer.get()};
    const float sampleRate = static_cast<float>(mix->nSamplesPerSec);
    std::vector<float> samples(static_cast<size_t>(frames) * 4);
    DualSenseHapticSynth synth;
    synth.Reset();
    std::vector<GameEvent> scratch;
    scratch.reserve(GameEventQueue::kCapacity + 1);
    uint64_t lastVolumeCheck = bsi_ds::FeedbackNowMs();
    audio::StreamHealth health(lastVolumeCheck);
    bool stall=false, failed=false;

    while (current()) {
        const DWORD w = WaitForMultipleObjects(2, waitHandles, FALSE, 100);
        uint64_t now = bsi_ds::FeedbackNowMs();
        if (!current()) break;
        if (w==WAIT_FAILED) { failed=true; break; }
        if (health.Stalled(now)) { stall=true; break; }

        if (now - lastVolumeCheck >= 250) {
            lastVolumeCheck = now;
            bool next = false;
            uint8_t nextVol = 255;
            if (!QueryEndpointVolume(volume.Get(), next, nextVol)) break;
            endpointVolumePercent_.store(nextVol, std::memory_order_release);
            if (next != audible) {
                audible = next;
                health.Mute();
                {
                    std::lock_guard<std::mutex> lock(synthMtx_);
                    if (!current()) break;
                    lastReadyMs_.store(0, std::memory_order_release);
                    mutedOrSilent_.store(!audible, std::memory_order_release);
                    batchLatency_.Cancel();
                    commands_[pending_].Silence(false);
                }
                if (!audible) log::Info("USB Audio HD Haptics PAUSED: '%s' (vol=%u%%).", endpoint.name.c_str(), nextVol);
            }
        }
        if (w != WAIT_OBJECT_0 + 1) continue;

        UINT32 padding = 0;
        if (FAILED(client->GetCurrentPadding(&padding)) || padding>frames) { failed=true; break; }
        const UINT32 available=ahead.Request(padding);
        if (!available) continue;
        BYTE* dst = nullptr;
        if (FAILED(render->GetBuffer(available,&dst)) || !dst) { failed=true; break; }
        audio::AudioBatchLatency::Batch batch{};
        float peak = 0.0f;
        if (audible) {
            audio::RenderCommands* work = nullptr;
            {
                std::lock_guard<std::mutex> lock(synthMtx_);
                if (current() && !health.Stalled(bsi_ds::FeedbackNowMs())) {
                    batch = batchLatency_.Take();
                    work = &commands_[pending_];
                    pending_ ^= 1;
                }
            }
            if (work) {
                work->Apply(synth, scratch, bsi_ds::FeedbackNowMs(),&batch);
                peak = synth.Render4Ch(samples.data(), available, sampleRate);
            }
        }

        DWORD flags = AUDCLNT_BUFFERFLAGS_SILENT;
        if (peak >= 1e-5f) {
            flags = 0;
            if (isFloat) {
                std::memcpy(dst, samples.data(), static_cast<size_t>(available) * 4 * sizeof(float));
            } else {
                auto* dst16 = reinterpret_cast<int16_t*>(dst);
                for (size_t i = 0; i < static_cast<size_t>(available) * 4; ++i) {
                    const float v = std::clamp(samples[i], -1.0f, 1.0f);
                    dst16[i] = static_cast<int16_t>(std::lround(v * 32767.0f));
                }
            }
        }

        if (!current() || health.Stalled(bsi_ds::FeedbackNowMs())) flags = AUDCLNT_BUFFERFLAGS_SILENT;
        const HRESULT result = render->ReleaseBuffer(available, flags);
        now = bsi_ds::FeedbackNowMs();
        const bool wasReady = health.Ready();
        if (!health.Commit(now, SUCCEEDED(result), audible)) {
            failed=FAILED(result);
            stall=!failed && current();
            break;
        }
        const bool measure=measureRender_.load(std::memory_order_relaxed);
        double left=0,right=0;
        unsigned knee=0;
        if (measure && !flags) {
            for (UINT32 i=0;i<available;++i) {
                const float l=samples[4*i+2],r=samples[4*i+3];
                left+=l*l;
                right+=r*r;
                if (std::max(std::abs(l),std::abs(r))>.78f) ++knee;
            }
        }
        if (health.Ready()) {
            {
                std::lock_guard<std::mutex> lock(synthMtx_);
                if (!current()) break;
                batchLatency_.Commit(batch, now, flags == 0);
                if (measure) {
                    auto& q=batchLatency_.Report();
                    ++q.blocks; q.silent+=(flags!=0); q.empty+=(padding==0);
                    q.padding=padding; q.period=enginePeriod; q.target=ahead.Target();
                    q.frames+=available; q.knee+=knee;
                    q.leftPower+=left; q.rightPower+=right;
                    if (!flags) q.peak=std::max(q.peak,peak);
                }
                lastReadyMs_.store(now, std::memory_order_release);
            }
            if (!wasReady) {
                log::Info("USB Audio HD Haptics ACTIVE: '%s' (4ch @ %lu Hz, %s, buf=%u, lowLat=%d, vol=%u%%, physUsb=%d)",
                          endpoint.name.c_str(), static_cast<unsigned long>(mix->nSamplesPerSec),
                          isFloat ? "float32" : "int16", static_cast<unsigned>(frames),
                          lowLatency ? 1 : 0, static_cast<unsigned>(endpointVolumePercent_.load(std::memory_order_relaxed)),
                          endpoint.identity.physicalUsb);
            }
        }
    }

    {
        std::lock_guard lock(synthMtx_);
        auto& q=batchLatency_.Report();
        q.failures+=failed;
        q.stalls+=stall;
        ClearStreamLocked();
    }
    client->Stop();
    log::Info("USB Audio HD Haptics stopped/disconnected ('%s').", endpoint.name.c_str());
}

} // namespace bsi_ds
