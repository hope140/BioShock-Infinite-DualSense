#pragma once

#include "common/game_state.h"
#include "common/latency_stats.h"
#include "transport/controller_backend.h"

#include <cstdint>
#include <string>
#include <type_traits>

namespace bsi_ds {

static constexpr uint32_t kTelemetryMagic = 0x42534954u; // 'BSIT'
static constexpr uint32_t kTelemetryVersion = 4u;
static constexpr wchar_t kDefaultTelemetryShmName[] = L"Local\\BSIDualSenseTelemetry_v4";

struct LiveTelemetryData {
    uint32_t gamePid = 0;
    uint32_t configReloadCount = 0;
    uint64_t lastUpdateTickMs = 0;

    // Runtime state flags
    uint8_t modEnabled = 0;
    uint8_t inGameplay = 0;
    uint8_t paused = 0;
    uint8_t inMenu = 1;
    uint8_t inLoading = 0;
    uint8_t inCinematic = 0;
    uint8_t inputLocked = 0;
    uint8_t playerAlive = 0;

    // Weapon state
    uint8_t weaponCategory = 0;
    uint8_t weaponReloading = 0;
    uint8_t weaponFiring = 0;
    uint8_t weaponZoomed = 0;
    int32_t ammoInMag = 0;
    int32_t maxMagAmmo = 0;
    int32_t spareAmmo = 0;
    float weaponHeatOrCharge = 0.0f;
    char weaponArchetype[64] = {};

    // Vigor state
    uint8_t vigorCategory = 0;
    uint8_t vigorHasEnoughSalts = 0;
    uint8_t vigorHolding = 0;
    uint8_t vigorFireMode = 0;
    int32_t currentSalts = 0;
    int32_t maxSalts = 0;
    int32_t vigorSaltCost = 0;
    float vigorHoldSeconds = 0.0f;
    char vigorArchetype[64] = {};

    // Vitals & movement
    float health = 0.0f;
    float maxHealth = 100.0f;
    uint8_t hasShield = 0;
    uint8_t shieldBroken = 0;
    uint8_t shieldRecharging = 0;
    uint8_t onSkyline = 0;
    uint8_t isFalling = 0;
    uint8_t rawLeftTrigger = 0;
    uint8_t rawRightTrigger = 0;
    uint8_t audioEndpointVolume = 255; // 0..100 Windows DualSense endpoint volume; 255 = unknown
    float shieldFraction = 0.0f;
    float horizontalSpeedUu = 0.0f;

    // Controller / transport status
    uint8_t serverReachable = 0;
    uint8_t controllerConnected = 0;
    uint8_t connectionKind = 0; // ConnectionKind
    uint8_t supportsAdaptiveTriggers = 0;
    uint8_t supportsLightbar = 0;
    uint8_t supportsRumble = 0;
    uint8_t supportsHdHaptics = 0;
    uint8_t usesDirectAudioHaptics = 0;
    uint8_t padSource = 0; // 0 missing, 1 bridged, 2 native XInput
    uint8_t inputAssigned = 0;
    uint8_t uncertainBinding = 0;
    uint8_t outputConfirmed = 0;
    int32_t dsxIndex = -1;
    uint32_t failedWrites = 0;
    uint32_t expiredPulses = 0;
    int32_t batteryLevel = 0;
    char backendName[32] = {};
    char deviceType[32] = {};
    char audioEndpoint[64] = {};

    uint32_t menuPulses = 0, footstepPulses = 0, ambientUpdates = 0;
    uint8_t gameAudioRequested = 0, gameAudioAvailable = 0;
    uint8_t bassLevel = 0, rainLevel = 0; // normalized 0..100
    uint8_t lighthouse = 0, menuActive = 0;

    // Active trigger & lightbar output state
    uint8_t leftTriggerMode = static_cast<uint8_t>(TriggerEffectMode::Off);
    uint8_t leftTriggerParamCount = 0;
    uint8_t rightTriggerMode = static_cast<uint8_t>(TriggerEffectMode::Off);
    uint8_t rightTriggerParamCount = 0;
    int32_t leftTriggerParams[11] = {};
    int32_t rightTriggerParams[11] = {};

    uint8_t lightbarR = 0;
    uint8_t lightbarG = 140;
    uint8_t lightbarB = 255;
    uint8_t lightbarBrightness = 165;

    // Latest haptic / gameplay event pulse
    uint8_t lastEventType = 0;
    // Reuse the three reserved v4 bytes. Older producers leave them zero.
    uint8_t lastInteraction = 0; // 1-based InteractionKind, 0 = none
    uint16_t interactionPulses = 0;
    int32_t lastHapticFreqHz = 0;
    int32_t lastHapticIntensity = 0;
    uint64_t lastEventTickMs = 0;

    // Hook & bridge statistics
    uint8_t buildVerified = 0;
    uint8_t inputBridgeConnected = 0;
    uint8_t psButtonIconsActive = 0;
    uint8_t audioEndpointMuted = 0; // 1 when DualSense 4ch audio endpoint is muted or <5%
    int32_t hooksInstalled = 0;
    int32_t hooksFailed = 0;
    uint32_t viewPointCalls = 0;
    uint32_t weaponFireEvents = 0;
    uint32_t vigorCastEvents = 0;
    uint32_t reloadEvents = 0;
    uint32_t shieldEvents = 0;
    uint32_t meleeEvents = 0;
    uint32_t skylineEvents = 0;
    uint32_t xinputGetCalls = 0;
    uint32_t xinputSetCalls = 0;
    uint32_t vanillaRumbleSuppressed = 0;
    uint32_t droppedEvents = 0;
    uint32_t coalescedEvents = 0;
    uint32_t filteredEvents = 0;
    LatencySummary feedbackTick{};
    LatencySummary queueToAck{};
    LatencySummary backendWrite{};
    LatencySummary eventToAck{};
    LatencySummary eventToBuffer{};
};

static_assert(std::is_trivially_copyable_v<LiveTelemetryData>,
              "LiveTelemetryData must remain trivially copyable for cross-process shared memory");

class TelemetryPublisher {
public:
    TelemetryPublisher() = default;
    ~TelemetryPublisher();

    TelemetryPublisher(const TelemetryPublisher&) = delete;
    TelemetryPublisher& operator=(const TelemetryPublisher&) = delete;

    bool Open(const wchar_t* shmName = kDefaultTelemetryShmName);
    void Publish(const LiveTelemetryData& data);
    void Close();
    bool IsOpen() const { return view_ != nullptr; }

private:
    void* mapping_ = nullptr;
    void* view_ = nullptr;
};

class TelemetryReader {
public:
    TelemetryReader() = default;
    ~TelemetryReader();

    TelemetryReader(const TelemetryReader&) = delete;
    TelemetryReader& operator=(const TelemetryReader&) = delete;

    bool TryConnect(const wchar_t* shmName = kDefaultTelemetryShmName);
    bool Read(LiveTelemetryData& outData);
    void Close();
    bool IsConnected() const { return view_ != nullptr; }

private:
    void* mapping_ = nullptr;
    const void* view_ = nullptr;
};

} // namespace bsi_ds
