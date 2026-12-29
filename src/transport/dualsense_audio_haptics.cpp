#include "transport/dualsense_audio_haptics.h"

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

#include <memory>
#include <system_error>
#include <utility>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <cwctype>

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

struct Endpoint {
    ComPtr<IMMDevice> device;
    audio::EndpointIdentity identity;
    std::string name;
};

bool QueryEndpointAudible(IAudioEndpointVolume* volume, bool& audible) {
    audible = true;
    if (!volume) return true; // Some virtual adapters expose no volume controls.
    BOOL muted = FALSE;
    float gain = 1.0f;
    if (FAILED(volume->GetMute(&muted)) || FAILED(volume->GetMasterVolumeLevelScalar(&gain))) return false;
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

// Endpoint instance IDs are usually SWD\MMDEVAPI. Follow the audio connector
// to the adapter before deciding whether the actual bus is USB or virtual.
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

    // Accept a real 12-hex serial only. A Windows-generated location suffix
    // such as "7&...&0&0000" does not establish the identity of a controller.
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

} // namespace

// ============================================================================
// DualSenseHapticSynth -- Pure Deterministic Polyphonic Voice-Coil DSP Engine
// ============================================================================

void DualSenseHapticSynth::Reset() {
    immersive_ = {};
    for (auto& v : voices_) v.active = false;
    skylineActive_ = false;
    skylineSpeedNorm_ = 0.0f;
    skylineGain_ = 0.0f;
    skylineEnvGain_ = 0.0f;
    vigorHoldActive_ = false;
    vigorHoldGain_ = 0.0f;
    vigorEnvGain_ = 0.0f;
    lastHeartbeatMs_ = 0;
    lastGameEventMs_ = 0;
}

float DualSenseHapticSynth::NextNoise() {
    // Fast xorshift32 white noise in [-1.0, +1.0]
    uint32_t x = rngState_;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    rngState_ = x ? x : 0x13579BDFu;
    return (static_cast<float>(x & 0x00FFFFFFu) / 8388608.0f) - 1.0f;
}

void DualSenseHapticSynth::AddVoice(const HapticSynthVoice& voice) {
    // Find free slot, else evict oldest active slot
    int bestSlot = 0;
    float maxAge = -1.0f;
    for (int i = 0; i < kMaxVoices; ++i) {
        if (!voices_[i].active) {
            bestSlot = i;
            break;
        }
        if (voices_[i].elapsedSec > maxAge) {
            maxAge = voices_[i].elapsedSec;
            bestSlot = i;
        }
    }
    voices_[bestSlot] = voice;
    voices_[bestSlot].active = true;
    voices_[bestSlot].elapsedSec = 0.0f;
    voices_[bestSlot].phase = 0.0f;
    voices_[bestSlot].clickPhase = 0.0f;
    voices_[bestSlot].noiseLpState = 0.0f;
}

int DualSenseHapticSynth::ActiveVoiceCount() const {
    int n = 0;
    for (const auto& v : voices_) {
        if (v.active) ++n;
    }
    return n;
}

void DualSenseHapticSynth::TriggerEvent(const GameEvent& ev, float s) {
    // A release must work even when the gain has just been turned down to zero.
    const float gain = std::clamp(s, 0.0f, 1.5f);
    if (ev.type == GameEventType::AmbientStop ||
        (ev.type == GameEventType::VanillaRumbleAmbient &&
         (gain <= 0 || (ev.param1 <= 0 && ev.param2 <= 0)))) {
        immersive_.SetAmbient(0, 0);
        return;
    }
    if (ev.type == GameEventType::MenuNavigate || ev.type == GameEventType::MenuConfirm ||
        ev.type == GameEventType::MenuBack || ev.type == GameEventType::Footstep ||
        ev.type == GameEventType::Interaction) {
        immersive_.Trigger(ev, gain);
        return;
    }
    if (gain <= 0.01f && ev.type != GameEventType::VanillaRumbleAmbient) return;

    auto makeGun = [&](float f0, float f1, float dur, float clickF, float clickDur, float clickA,
                       float noiseA, float rGain, float lGain) {
        HapticSynthVoice v{};
        v.durationSec = dur;
        v.attackSec = 0.002f;
        v.decayExp = 4.2f;
        v.freqStartHz = f0;
        v.freqEndHz = f1;
        v.clickFreqHz = clickF;
        v.clickDurationSec = clickDur;
        v.clickAmp = clickA;
        v.noiseAmp = noiseA;
        v.noiseLpAlpha = 0.30f;
        v.rightGain = std::clamp(rGain * gain, 0.0f, 1.0f);
        v.leftGain = std::clamp(lGain * gain, 0.0f, 1.0f);
        AddVoice(v);
    };

    switch (ev.type) {
        case GameEventType::WeaponFired:
            lastGameEventMs_ = ev.timestampMs;
            switch (ev.weapon) {
                case WeaponCategory::Pistol:
                    makeGun(155.0f, 68.0f, 0.060f, 290.0f, 0.009f, 0.55f, 0.22f, 0.68f, 0.26f);
                    break;
                case WeaponCategory::HandCannon:
                    makeGun(132.0f, 40.0f, 0.125f, 270.0f, 0.013f, 0.72f, 0.36f, 0.96f, 0.52f);
                    break;
                case WeaponCategory::Carbine:
                    makeGun(168.0f, 72.0f, 0.062f, 305.0f, 0.009f, 0.58f, 0.26f, 0.76f, 0.34f);
                    break;
                case WeaponCategory::Burstgun:
                    makeGun(178.0f, 82.0f, 0.048f, 315.0f, 0.008f, 0.52f, 0.24f, 0.68f, 0.30f);
                    break;
                case WeaponCategory::MachineGun:
                    makeGun(142.0f, 62.0f, 0.045f, 260.0f, 0.007f, 0.48f, 0.28f, 0.64f, 0.30f);
                    break;
                case WeaponCategory::Repeater:
                    makeGun(162.0f, 76.0f, 0.038f, 285.0f, 0.006f, 0.45f, 0.24f, 0.58f, 0.25f);
                    break;
                case WeaponCategory::CrankGun:
                    makeGun(118.0f, 48.0f, 0.052f, 240.0f, 0.008f, 0.55f, 0.35f, 0.80f, 0.48f);
                    break;
                case WeaponCategory::Shotgun:
                    makeGun(102.0f, 34.0f, 0.155f, 265.0f, 0.016f, 0.80f, 0.52f, 1.00f, 0.64f);
                    break;
                case WeaponCategory::Heater:
                    makeGun(94.0f, 32.0f, 0.175f, 245.0f, 0.015f, 0.75f, 0.62f, 1.00f, 0.66f);
                    break;
                case WeaponCategory::SniperRifle:
                    makeGun(112.0f, 36.0f, 0.140f, 330.0f, 0.012f, 0.85f, 0.42f, 0.96f, 0.54f);
                    break;
                case WeaponCategory::RPG:
                    makeGun(76.0f, 28.0f, 0.210f, 195.0f, 0.018f, 0.65f, 0.58f, 1.00f, 0.78f);
                    break;
                case WeaponCategory::VolleyGun:
                case WeaponCategory::HailFire:
                    makeGun(92.0f, 35.0f, 0.150f, 220.0f, 0.014f, 0.62f, 0.45f, 0.92f, 0.62f);
                    break;
                case WeaponCategory::RadarRange:
                    makeGun(225.0f, 205.0f, 0.055f, 340.0f, 0.010f, 0.30f, 0.14f, 0.56f, 0.26f);
                    break;
                case WeaponCategory::Crossbow:
                    makeGun(235.0f, 108.0f, 0.072f, 320.0f, 0.010f, 0.65f, 0.10f, 0.66f, 0.24f);
                    break;
                default:
                    makeGun(150.0f, 65.0f, 0.065f, 275.0f, 0.009f, 0.50f, 0.22f, 0.68f, 0.28f);
                    break;
            }
            // Subtle crisp metallic bolt-lock / empty-clip tactile cue on final round (multi-round guns)
            if (ev.intParam == 2 && ev.weapon != WeaponCategory::RPG && ev.weapon != WeaponCategory::Crossbow) {
                HapticSynthVoice bolt{};
                bolt.durationSec = 0.036f;
                bolt.attackSec = 0.002f;
                bolt.decayExp = 5.5f;
                bolt.freqStartHz = 335.0f;
                bolt.freqEndHz = 265.0f;
                bolt.rightGain = std::clamp(0.40f * gain, 0.0f, 0.55f);
                bolt.leftGain = std::clamp(0.08f * gain, 0.0f, 0.20f);
                AddVoice(bolt);
            }
            break;

        case GameEventType::WeaponDryFire: {
            lastGameEventMs_ = ev.timestampMs;
            // Crisp dry metallic hammer click in Right Grip ONLY (zero heavy bass)
            HapticSynthVoice v{};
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
            break;
        }

        case GameEventType::ReloadStart: {
            lastGameEventMs_ = ev.timestampMs;
            HapticSynthVoice v{};
            v.durationSec = 0.032f;
            v.attackSec = 0.002f;
            v.decayExp = 6.0f;
            v.freqStartHz = 215.0f;
            v.freqEndHz = 140.0f;
            v.rightGain = std::clamp(0.32f * gain, 0.0f, 1.0f);
            v.leftGain = std::clamp(0.18f * gain, 0.0f, 1.0f);
            AddVoice(v);
            break;
        }

        case GameEventType::ReloadAmmoInsert: {
            lastGameEventMs_ = ev.timestampMs;
            // Crisp mechanical magazine/shell seat click
            HapticSynthVoice v{};
            v.durationSec = 0.038f;
            v.attackSec = 0.002f;
            v.decayExp = 5.5f;
            v.freqStartHz = 185.0f;
            v.freqEndHz = 115.0f;
            v.clickFreqHz = 310.0f;
            v.clickDurationSec = 0.009f;
            v.clickAmp = 0.60f;
            v.rightGain = std::clamp(0.42f * gain, 0.0f, 1.0f);
            v.leftGain = std::clamp(0.28f * gain, 0.0f, 1.0f);
            AddVoice(v);
            break;
        }

        case GameEventType::ReloadEnd: {
            lastGameEventMs_ = ev.timestampMs;
            // Bolt rack / slide snap ready-to-fire confirmation
            HapticSynthVoice v{};
            v.durationSec = 0.048f;
            v.attackSec = 0.002f;
            v.decayExp = 5.0f;
            v.freqStartHz = 240.0f;
            v.freqEndHz = 125.0f;
            v.clickFreqHz = 335.0f;
            v.clickDurationSec = 0.010f;
            v.clickAmp = 0.55f;
            v.rightGain = std::clamp(0.48f * gain, 0.0f, 1.0f);
            v.leftGain = std::clamp(0.16f * gain, 0.0f, 1.0f);
            AddVoice(v);
            break;
        }

        case GameEventType::VigorCast: {
            lastGameEventMs_ = ev.timestampMs;
            const bool isTrap = (ev.intParam == 1);
            const float mul = isTrap ? 1.15f : 1.0f;
            HapticSynthVoice v{};
            v.attackSec = 0.005f;
            v.decayExp = 3.2f;
            // Left Grip primary for Vigors!
            v.leftGain = std::clamp(0.84f * mul * gain, 0.0f, 1.0f);
            v.rightGain = std::clamp(0.24f * mul * gain, 0.0f, 1.0f);
            switch (ev.vigor) {
                case VigorCategory::ShockJockey:
                    v.durationSec = 0.135f;
                    v.freqStartHz = 265.0f;
                    v.freqEndHz = 145.0f;
                    v.clickFreqHz = 340.0f;
                    v.clickDurationSec = 0.025f;
                    v.clickAmp = 0.70f;
                    v.noiseAmp = 0.35f;
                    v.noiseLpAlpha = 0.45f;
                    break;
                case VigorCategory::DevilsKiss:
                    v.durationSec = 0.185f;
                    v.freqStartHz = 62.0f;
                    v.freqEndHz = 118.0f;
                    v.noiseAmp = 0.55f;
                    v.noiseLpAlpha = 0.22f;
                    break;
                case VigorCategory::Charge:
                    v.durationSec = 0.210f;
                    v.freqStartHz = 115.0f;
                    v.freqEndHz = 36.0f;
                    v.noiseAmp = 0.45f;
                    v.leftGain = std::clamp(0.95f * gain, 0.0f, 1.0f);
                    v.rightGain = std::clamp(0.85f * gain, 0.0f, 1.0f);
                    break;
                case VigorCategory::ReturnToSender:
                    v.durationSec = 0.170f;
                    v.freqStartHz = 128.0f;
                    v.freqEndHz = 44.0f;
                    v.clickFreqHz = 220.0f;
                    v.clickDurationSec = 0.020f;
                    v.clickAmp = 0.55f;
                    break;
                case VigorCategory::Undertow:
                    v.durationSec = 0.190f;
                    v.freqStartHz = 48.0f;
                    v.freqEndHz = 112.0f;
                    v.noiseAmp = 0.48f;
                    v.noiseLpAlpha = 0.18f;
                    break;
                case VigorCategory::MurderOfCrows:
                    v.durationSec = 0.150f;
                    v.freqStartHz = 215.0f;
                    v.freqEndHz = 155.0f;
                    v.clickFreqHz = 290.0f;
                    v.clickDurationSec = 0.045f;
                    v.clickAmp = 0.50f;
                    v.noiseAmp = 0.30f;
                    break;
                case VigorCategory::BuckingBronco:
                    v.durationSec = 0.180f;
                    v.freqStartHz = 42.0f;
                    v.freqEndHz = 140.0f;
                    v.leftGain = std::clamp(0.90f * gain, 0.0f, 1.0f);
                    v.rightGain = std::clamp(0.45f * gain, 0.0f, 1.0f);
                    break;
                case VigorCategory::OldManWinter:
                    v.durationSec = 0.155f;
                    v.freqStartHz = 285.0f;
                    v.freqEndHz = 165.0f;
                    v.clickFreqHz = 350.0f;
                    v.clickDurationSec = 0.022f;
                    v.clickAmp = 0.72f;
                    v.noiseAmp = 0.28f;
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
            v.durationSec = 0.190f;
            v.attackSec = 0.002f;
            v.decayExp = 3.2f;
            v.freqStartHz = 140.0f;
            v.freqEndHz = 36.0f;
            v.clickFreqHz = 270.0f;
            v.clickDurationSec = 0.018f;
            v.clickAmp = 0.75f;
            v.noiseAmp = 0.42f;
            v.leftGain = std::clamp(0.95f * gain, 0.0f, 1.0f);
            v.rightGain = std::clamp(0.65f * gain, 0.0f, 1.0f);
            AddVoice(v);
            break;
        }

        case GameEventType::VigorNoSalts: {
            lastGameEventMs_ = ev.timestampMs;
            // Hollow dull low tap in Left Grip ONLY
            HapticSynthVoice v{};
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
            HapticSynthVoice v{};
            v.durationSec = 0.068f;
            v.attackSec = 0.002f;
            v.decayExp = 4.8f;
            v.freqStartHz = 225.0f;
            v.freqEndHz = 165.0f;
            v.noiseAmp = 0.20f;
            v.leftGain = std::clamp(0.48f * f * gain, 0.0f, 1.0f);
            v.rightGain = std::clamp(0.48f * f * gain, 0.0f, 1.0f);
            AddVoice(v);
            break;
        }

        case GameEventType::ShieldBreak: {
            lastGameEventMs_ = ev.timestampMs;
            // Dual-voice shatter: glassy high-freq burst + deep collapse shockwave across BOTH grips
            HapticSynthVoice shatter{};
            shatter.durationSec = 0.075f;
            shatter.attackSec = 0.001f;
            shatter.decayExp = 5.0f;
            shatter.freqStartHz = 325.0f;
            shatter.freqEndHz = 190.0f;
            shatter.noiseAmp = 0.65f;
            shatter.noiseLpAlpha = 0.55f;
            shatter.leftGain = std::clamp(0.88f * gain, 0.0f, 1.0f);
            shatter.rightGain = std::clamp(0.88f * gain, 0.0f, 1.0f);
            AddVoice(shatter);

            HapticSynthVoice wave{};
            wave.durationSec = 0.220f;
            wave.attackSec = 0.004f;
            wave.decayExp = 3.0f;
            wave.freqStartHz = 115.0f;
            wave.freqEndHz = 30.0f;
            wave.leftGain = std::clamp(0.98f * gain, 0.0f, 1.0f);
            wave.rightGain = std::clamp(0.98f * gain, 0.0f, 1.0f);
            AddVoice(wave);
            break;
        }

        case GameEventType::ShieldRechargeStart: {
            lastGameEventMs_ = ev.timestampMs;
            HapticSynthVoice v{};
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
            v.durationSec = 0.085f + 0.115f * dmg;
            v.attackSec = 0.002f;
            v.decayExp = 3.5f;
            v.freqStartHz = 95.0f;
            v.freqEndHz = 34.0f;
            v.noiseAmp = 0.30f * dmg;
            const float a = std::clamp((0.36f + 0.62f * dmg) * gain, 0.0f, 1.0f);
            v.leftGain = a;
            v.rightGain = a;
            AddVoice(v);
            break;
        }

        case GameEventType::MeleeSwing: {
            lastGameEventMs_ = ev.timestampMs;
            HapticSynthVoice v{};
            v.durationSec = 0.062f;
            v.attackSec = 0.008f;
            v.decayExp = 4.0f;
            v.freqStartHz = 92.0f;
            v.freqEndHz = 148.0f;
            v.noiseAmp = 0.25f;
            v.rightGain = std::clamp(0.46f * gain, 0.0f, 1.0f);
            v.leftGain = std::clamp(0.20f * gain, 0.0f, 1.0f);
            AddVoice(v);
            break;
        }

        case GameEventType::MeleeHit: {
            lastGameEventMs_ = ev.timestampMs;
            HapticSynthVoice v{};
            v.durationSec = 0.125f;
            v.attackSec = 0.001f;
            v.decayExp = 3.8f;
            v.freqStartHz = 96.0f;
            v.freqEndHz = 36.0f;
            v.clickFreqHz = 265.0f;
            v.clickDurationSec = 0.014f;
            v.clickAmp = 0.80f;
            v.noiseAmp = 0.42f;
            v.rightGain = std::clamp(0.95f * gain, 0.0f, 1.0f);
            v.leftGain = std::clamp(0.58f * gain, 0.0f, 1.0f);
            AddVoice(v);
            break;
        }

        case GameEventType::MeleeMiss: {
            lastGameEventMs_ = ev.timestampMs;
            HapticSynthVoice v{};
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
            v.durationSec = 0.240f;
            v.attackSec = 0.002f;
            v.decayExp = 2.8f;
            v.freqStartHz = 128.0f;
            v.freqEndHz = 34.0f;
            v.clickFreqHz = 285.0f;
            v.clickDurationSec = 0.025f;
            v.clickAmp = 0.85f;
            v.noiseAmp = 0.50f;
            v.rightGain = std::clamp(1.00f * gain, 0.0f, 1.0f);
            v.leftGain = std::clamp(0.82f * gain, 0.0f, 1.0f);
            AddVoice(v);
            break;
        }

        case GameEventType::SkylineAttach: {
            lastGameEventMs_ = ev.timestampMs;
            // Heavy metallic iron clamp CLANK!
            HapticSynthVoice v{};
            v.durationSec = 0.082f;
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
            break;
        }

        case GameEventType::SkylineDetach: {
            lastGameEventMs_ = ev.timestampMs;
            HapticSynthVoice v{};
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
            v.durationSec = 0.080f + 0.095f * imp;
            v.attackSec = 0.002f;
            v.decayExp = 3.6f;
            v.freqStartHz = 76.0f;
            v.freqEndHz = 28.0f;
            v.noiseAmp = 0.30f * imp;
            const float a = std::clamp((0.30f + 0.65f * imp) * gain, 0.0f, 1.0f);
            v.leftGain = a;
            v.rightGain = a;
            AddVoice(v);
            break;
        }

        case GameEventType::VanillaRumbleAmbient: {
            if (lastGameEventMs_ != 0 &&
                (ev.timestampMs <= lastGameEventMs_ || ev.timestampMs - lastGameEventMs_ < 260)) return;
            // XInput publishes motor levels. Repeating a level refreshes its
            // lifetime without retriggering an attack or spawning another voice.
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
    immersive_.SetEnvironment(lowLeft, lowRight, rain);
}

void DualSenseHapticSynth::UpdateContinuous(const GameStateSnapshot& st, float intensityScale, uint64_t nowMs) {
    const float gain = std::clamp(intensityScale, 0.0f, 1.5f);
    const bool suspended = !st.inGameplay || st.paused || st.inMenu || st.inLoading ||
                           st.inCinematic || st.inputLocked || !st.playerAlive || gain <= 0.01f;
    if (suspended) {
        skylineActive_ = false;
        skylineGain_ = 0.0f;
        vigorHoldActive_ = false;
        vigorHoldGain_ = 0.0f;
        return;
    }

    // Continuous speed-modulated Sky-Line rail vibration
    if (st.onSkyline && st.horizontalSpeedUu > 45.0f) {
        skylineActive_ = true;
        skylineSpeedNorm_ = std::clamp(st.horizontalSpeedUu / 900.0f, 0.15f, 1.0f);
        skylineGain_ = std::clamp((0.12f + 0.24f * skylineSpeedNorm_) * gain, 0.0f, 0.45f);
    } else {
        skylineActive_ = false;
        skylineGain_ = 0.0f;
    }

    // Continuous left-grip vigor hold / charge / magnetic shield texture
    if (st.vigorHolding && st.vigorHasEnoughSalts && st.vigor != VigorCategory::None) {
        vigorHoldActive_ = true;
        vigorHoldCat_ = st.vigor;
        vigorHoldCharge_ = std::clamp(st.vigorHoldSeconds / 1.15f, 0.0f, 1.0f);
        vigorHoldGain_ = std::clamp((0.12f + 0.22f * vigorHoldCharge_) * gain, 0.0f, 0.42f);
    } else {
        vigorHoldActive_ = false;
        vigorHoldGain_ = 0.0f;
    }

    // Subtle low-HP heartbeat (< 22% health, every ~1150 ms)
    const float hpFrac = (st.maxHealth > 1.0f) ? (st.health / st.maxHealth) : 1.0f;
    if (hpFrac > 0.0f && hpFrac < 0.22f && (nowMs - lastHeartbeatMs_) >= 1150) {
        lastHeartbeatMs_ = nowMs;
        HapticSynthVoice beat{};
        beat.durationSec = 0.055f;
        beat.attackSec = 0.006f;
        beat.decayExp = 5.0f;
        beat.freqStartHz = 52.0f;
        beat.freqEndHz = 40.0f;
        beat.leftGain = std::clamp(0.24f * gain, 0.0f, 0.35f);
        beat.rightGain = std::clamp(0.18f * gain, 0.0f, 0.30f);
        AddVoice(beat);
    }
}

float DualSenseHapticSynth::Render4Ch(float* outInterleaved4Ch, size_t frameCount, float sampleRateHz) {
    if (!outInterleaved4Ch || frameCount == 0 || sampleRateHz <= 1000.0f) return 0.0f;
    const float dt = 1.0f / sampleRateHz;
    float peak = 0.0f;

    for (size_t f = 0; f < frameCount; ++f) {
        float mixL = 0.0f;
        float mixR = 0.0f;

        // 1. Mix all active polyphonic event voices
        for (auto& v : voices_) {
            if (!v.active) continue;
            if (v.elapsedSec >= v.durationSec) {
                v.active = false;
                continue;
            }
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
            float sig = std::sin(v.phase);

            // High-freq transient hammer/click layer
            if (v.clickAmp > 0.0f && v.elapsedSec < v.clickDurationSec) {
                const float cEnv = 1.0f - (v.elapsedSec / std::max(0.001f, v.clickDurationSec));
                v.clickPhase += kTwoPi * v.clickFreqHz * dt;
                if (v.clickPhase > kTwoPi) v.clickPhase -= kTwoPi;
                sig += std::sin(v.clickPhase) * v.clickAmp * cEnv * cEnv;
            }

            // Low-pass filtered noise grit layer
            if (v.noiseAmp > 0.0f) {
                v.noiseLpState += v.noiseLpAlpha * (NextNoise() - v.noiseLpState);
                sig += v.noiseLpState * v.noiseAmp;
            }

            const float sample = sig * env;
            mixL += sample * v.leftGain;
            mixR += sample * v.rightGain;
            v.elapsedSec += dt;
        }

        // 2. Mix continuous Sky-Line steel rail texture with 18ms smooth ramp (zero pop on stop/pause!)
        const float targetSky = skylineActive_ ? skylineGain_ : 0.0f;
        const float rampStep = dt / 0.018f;
        if (skylineEnvGain_ < targetSky) {
            skylineEnvGain_ = std::min(targetSky, skylineEnvGain_ + rampStep);
        } else if (skylineEnvGain_ > targetSky) {
            skylineEnvGain_ = std::max(targetSky, skylineEnvGain_ - rampStep);
        }
        if (skylineEnvGain_ > 0.0005f) {
            const float railFreq = 52.0f + 56.0f * skylineSpeedNorm_;
            skylinePhase1_ += kTwoPi * railFreq * dt;
            if (skylinePhase1_ > kTwoPi) skylinePhase1_ -= kTwoPi;
            skylinePhase2_ += kTwoPi * (railFreq * 2.13f) * dt;
            if (skylinePhase2_ > kTwoPi) skylinePhase2_ -= kTwoPi;

            // Periodic AC-centered rail-joint micro-thump (no DC step click!)
            skylineClickTimer_ += dt;
            const float jointInterval = 0.34f - 0.17f * skylineSpeedNorm_;
            float jointPulse = 0.0f;
            if (skylineClickTimer_ >= jointInterval) {
                skylineClickTimer_ = 0.0f;
            }
            if (skylineClickTimer_ < 0.014f) {
                const float jt = skylineClickTimer_ / 0.014f;
                jointPulse = 0.55f * (1.0f - jt) * std::sin(kTwoPi * 120.0f * skylineClickTimer_);
            }

            const float railSig = (0.65f * std::sin(skylinePhase1_) + 0.25f * std::sin(skylinePhase2_) + jointPulse) * skylineEnvGain_;
            mixL += railSig * 0.85f;
            mixR += railSig * 1.00f;
        }

        // 3. Mix continuous Left-Grip vigor charge/shield hum with 18ms smooth ramp
        const float targetVig = vigorHoldActive_ ? vigorHoldGain_ : 0.0f;
        if (vigorEnvGain_ < targetVig) {
            vigorEnvGain_ = std::min(targetVig, vigorEnvGain_ + rampStep);
        } else if (vigorEnvGain_ > targetVig) {
            vigorEnvGain_ = std::max(targetVig, vigorEnvGain_ - rampStep);
        }
        if (vigorEnvGain_ > 0.0005f) {
            float vFreq = 95.0f;
            if (vigorHoldCat_ == VigorCategory::ShockJockey) vFreq = 195.0f + 75.0f * vigorHoldCharge_;
            else if (vigorHoldCat_ == VigorCategory::DevilsKiss) vFreq = 55.0f + 55.0f * vigorHoldCharge_;
            else if (vigorHoldCat_ == VigorCategory::ReturnToSender) vFreq = 78.0f + 32.0f * vigorHoldCharge_;
            else if (vigorHoldCat_ == VigorCategory::Charge) vFreq = 65.0f + 85.0f * vigorHoldCharge_;
            else if (vigorHoldCat_ == VigorCategory::Undertow) vFreq = 58.0f + 42.0f * vigorHoldCharge_;

            vigorHoldPhase_ += kTwoPi * vFreq * dt;
            if (vigorHoldPhase_ > kTwoPi) vigorHoldPhase_ -= kTwoPi;
            const float vSig = std::sin(vigorHoldPhase_) * vigorEnvGain_;
            mixL += vSig;
            mixR += vSig * 0.15f;
        }

        immersive_.Mix(dt, mixL, mixR);

        // Soft-clipping limiter keeps voice-coils clean, musical, and never harshly distorted
        const float outL = std::tanh(mixL);
        const float outR = std::tanh(mixR);

        outInterleaved4Ch[f * 4 + 0] = 0.0f; // Speaker L = strictly silent
        outInterleaved4Ch[f * 4 + 1] = 0.0f; // Speaker R = strictly silent
        outInterleaved4Ch[f * 4 + 2] = outL; // Left Grip HD Voice-Coil
        outInterleaved4Ch[f * 4 + 3] = outR; // Right Grip HD Voice-Coil

        const float p = std::max(std::fabs(outL), std::fabs(outR));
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
    // Both Auto and Force honor the device binding and health checks.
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
    endpointName_.clear();
    synth_.Reset();
}

void DualSenseAudioHaptics::SetBinding(const DeviceBinding& binding) {
    std::lock_guard<std::mutex> lock(synthMtx_);
    if (binding_ == binding) return;
    // A second pad cannot invalidate a confirmed container match. Unproven
    // matches must go through endpoint selection again after topology changes.
    const bool same = matchedContainer_ && SameInputDevice(binding_, binding);
    binding_ = binding;
    if (same) return;
    generation_.fetch_add(1, std::memory_order_release);
    ClearStreamLocked();
    if (wakeEvent_) SetEvent(static_cast<HANDLE>(wakeEvent_));
}

bool DualSenseAudioHaptics::IsActive() const {
    // The consumer expires ownership even if WASAPI itself is stuck in a call.
    const uint64_t stamp = lastReadyMs_.load(std::memory_order_acquire);
    return stamp && running_.load(std::memory_order_acquire) &&
           audio::StreamHealth::Fresh(GetTickCount64(), stamp);
}

std::string DualSenseAudioHaptics::EndpointName() const {
    std::lock_guard<std::mutex> lk(synthMtx_);
    return endpointName_;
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
    const float scale = cfg.masterIntensity * cfg.hapticsIntensity;
    std::lock_guard<std::mutex> lk(synthMtx_);
    if (!cfg.enabled || !cfg.enableHaptics || !IsActive()) return false;
    if (!cfg.translateAmbientRumble || cfg.ambientHapticsGain <= 0 || scale <= 0.0f) {
        synth_.TriggerEvent({GameEventType::AmbientStop}, 0);
    }
    for (const auto& ev : events) {
        const float gain = audio::EventIntensity(ev.type, cfg);
        synth_.TriggerEvent(ev, gain);
        if (gain > 0.01f) batchLatency_.Observe(ev);
    }
    synth_.SetEnvironment(lowLeft, lowRight, rain);
    synth_.UpdateContinuous(st, scale, nowMs);
    return true;
}

void DualSenseAudioHaptics::SilenceAll() {
    std::lock_guard<std::mutex> lk(synthMtx_);
    synth_.Reset();
    batchLatency_.Cancel();
}

void DualSenseAudioHaptics::AudioLoop() {
    const HANDLE wake = static_cast<HANDLE>(wakeEvent_);
    while (FAILED(CoInitializeEx(nullptr, COINIT_MULTITHREADED))) {
        if (!running_.load(std::memory_order_acquire)) return;
        WaitForSingleObject(wake, 1000);
    }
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
            // Limit retries on missing, incompatible and persistently failing devices.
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

    // Keep the original shared-mode format, buffer duration and sample conversion.
    constexpr REFERENCE_TIME kBufDur = 100000;
    constexpr DWORD kFlags = AUDCLNT_STREAMFLAGS_EVENTCALLBACK;
    const Event buffer(CreateEventW(nullptr, FALSE, FALSE, nullptr), &CloseHandle);
    ComPtr<IAudioRenderClient> render;
    UINT32 frames = 0;
    if (!buffer || FAILED(client->Initialize(AUDCLNT_SHAREMODE_SHARED, kFlags, kBufDur, 0, mix.get(), nullptr)) ||
        FAILED(client->SetEventHandle(buffer.get())) ||
        FAILED(client->GetService(IID_PPV_ARGS(render.GetAddressOf()))) ||
        FAILED(client->GetBufferSize(&frames)) || !frames || frames > mix->nSamplesPerSec) return;

    BYTE* data = nullptr;
    if (FAILED(render->GetBuffer(frames, &data)) || !data ||
        FAILED(render->ReleaseBuffer(frames, AUDCLNT_BUFFERFLAGS_SILENT))) return;
    bool audible = false;
    if (!QueryEndpointAudible(volume.Get(), audible) || !current() || FAILED(client->Start())) return;

    {
        std::lock_guard<std::mutex> lock(synthMtx_);
        if (!current()) return;
        matchedContainer_ = audio::SameContainer(binding.containerId, endpoint.identity.containerId);
        endpointName_ = endpoint.name;
        isPhysicalUsb_.store(endpoint.identity.physicalUsb, std::memory_order_release);
        mutedOrSilent_.store(!audible, std::memory_order_release);
    }

    if (!audible) log::Info("USB Audio HD Haptics PAUSED: muted or quiet endpoint '%s'.", endpoint.name.c_str());
    const HANDLE waitHandles[] = {static_cast<HANDLE>(wakeEvent_), buffer.get()};
    const float sampleRate = static_cast<float>(mix->nSamplesPerSec);
    std::vector<float> samples(static_cast<size_t>(frames) * 4);
    uint64_t lastVolumeCheck = GetTickCount64();
    audio::StreamHealth health(lastVolumeCheck);

    while (current()) {
        const DWORD w = WaitForMultipleObjects(2, waitHandles, FALSE, 100);
        uint64_t now = GetTickCount64();
        if (!current() || w == WAIT_FAILED || health.Stalled(now)) break;

        if (now - lastVolumeCheck >= 250) {
            lastVolumeCheck = now;
            bool next = false;
            if (!QueryEndpointAudible(volume.Get(), next)) break;
            if (next != audible) {
                audible = next;
                health.Mute();
                {
                    std::lock_guard<std::mutex> lock(synthMtx_);
                    if (!current()) break;
                    lastReadyMs_.store(0, std::memory_order_release);
                    mutedOrSilent_.store(!audible, std::memory_order_release);
                    batchLatency_.Cancel();
                    synth_.Reset(); // A muted grip must not replay a previous gunshot on recovery.
                }
                if (!audible) log::Info("USB Audio HD Haptics PAUSED: '%s'.", endpoint.name.c_str());
            }
        }
        if (w != WAIT_OBJECT_0 + 1) continue;

        UINT32 padding = 0;
        if (FAILED(client->GetCurrentPadding(&padding)) || padding > frames) break;
        if (padding == frames) continue;
        const UINT32 available = frames - padding;
        BYTE* dst = nullptr;
        if (FAILED(render->GetBuffer(available, &dst)) || !dst) break;
        audio::AudioBatchLatency::Batch batch{};
        float peak = 0.0f;
        if (audible) {
            std::lock_guard<std::mutex> lock(synthMtx_);
            if (current() && !health.Stalled(GetTickCount64())) {
                batch = batchLatency_.Take();
                peak = synth_.Render4Ch(samples.data(), available, sampleRate);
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

        if (!current() || health.Stalled(GetTickCount64())) flags = AUDCLNT_BUFFERFLAGS_SILENT;
        const HRESULT result = render->ReleaseBuffer(available, flags);
        now = GetTickCount64();
        const bool wasReady = health.Ready();
        if (!health.Commit(now, SUCCEEDED(result), audible)) break;
        if (health.Ready()) {
            {
                std::lock_guard<std::mutex> lock(synthMtx_);
                if (!current()) break;
                batchLatency_.Commit(batch, now, flags == 0);
                lastReadyMs_.store(now, std::memory_order_release);
            }
            if (!wasReady) {
                log::Info("USB Audio HD Haptics ACTIVE: '%s' (4ch @ %lu Hz, %s, buf=%u, physUsb=%d)",
                          endpoint.name.c_str(), static_cast<unsigned long>(mix->nSamplesPerSec),
                          isFloat ? "float32" : "int16", static_cast<unsigned>(frames), endpoint.identity.physicalUsb);
            }
        }
    }

    // Withdraw ownership before COM teardown, which may itself block on a failing driver.
    ClearStream();
    client->Stop();
    log::Info("USB Audio HD Haptics stopped/disconnected ('%s').", endpoint.name.c_str());
}

} // namespace bsi_ds
