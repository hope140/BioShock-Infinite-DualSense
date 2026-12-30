#pragma once

#include "common/config.h"
#include "common/game_state.h"
#include "transport/device_identity.h"

#include <atomic>
#include <cstdint>
#include <vector>

namespace bsi_ds::scene { struct Batch; struct View; }

namespace bsi_ds::hooks {

enum class PadSource : uint8_t { Missing, Bridge, Native };

namespace detail {

constexpr bool OwnsInput(PadSource source, bool nativeSlotIsDualSense) {
    return source == PadSource::Bridge || (source == PadSource::Native && nativeSlotIsDualSense);
}

// Both sources are necessary for gameplay feedback. Other features are optional.
constexpr bool CanCaptureGameplay(bool verified, bool viewPoint, bool consumeAmmo) {
    return verified && viewPoint && consumeAmmo;
}

inline constexpr uint64_t kSampleTimeoutMs = 700;

constexpr bool IsFresh(uint64_t timestampMs, uint64_t nowMs) {
    // A callback may have published a newer sample since the worker read its clock.
    return timestampMs != 0 && (nowMs <= timestampMs || nowMs - timestampMs <= kSampleTimeoutMs);
}

constexpr bool LiveControl(uint64_t stamp, uint64_t now) {
    return stamp && (now <= stamp || now-stamp <= 180);
}

constexpr bool CanHandleRumble(bool hooksReady, uint64_t outputReadyMs,
                               const GameStateSnapshot& state, uint64_t nowMs) {
    return hooksReady && LiveControl(outputReadyMs, nowMs) && LiveControl(state.timestampMs, nowMs) &&
           state.inGameplay && state.playerAlive && !state.paused && !state.inMenu &&
           !state.inLoading && !state.inCinematic && !state.inputLocked;
}

// Publish the pad as a unit. A failed read of slot zero invalidates both triggers
// and buttons. Other slots must not establish or invalidate a player sample.
struct PlayerInput {
    uint64_t timestampMs = 0;
    uint8_t left = 0;
    uint8_t right = 0;
    uint16_t buttons = 0;
    PadSource source = PadSource::Missing;

    bool ChangedSource(PadSource next, uint64_t now) const {
        return next != source || (next != PadSource::Missing && !LiveControl(timestampMs,now));
    }

    void Observe(uint32_t slot, bool success, uint64_t nowMs,
                 uint8_t l = 0, uint8_t r = 0, uint16_t mask = 0, PadSource origin = PadSource::Native) {
        if (slot == 0) *this = success ? PlayerInput{nowMs, l, r, mask, origin} : PlayerInput{};
    }

    bool Apply(GameStateSnapshot& state, uint64_t nowMs) const {
        const bool fresh = LiveControl(timestampMs, nowMs);
        state.rawLeftTrigger = fresh ? left : 0;
        state.rawRightTrigger = fresh ? right : 0;
        state.rawButtons = fresh ? buttons : 0;
        return fresh;
    }
};

} // namespace detail

struct HookStats {
    bool buildVerified = false;
    int installedCount = 0;
    int failedCount = 0;
    bool xinputGetWrapped = false;
    bool xinputSetWrapped = false;
    bool inputBridgeConnected = false;
    bool psButtonIconsActive = false;
    uint32_t viewPointCalls = 0;
    uint32_t samplesPublished = 0;
    uint32_t playingSamples = 0;
    uint32_t playerStepEffects = 0;
    const char* sampleStage = "idle";
    uint32_t weaponFireEvents = 0;
    uint32_t vigorCastEvents = 0;
    uint32_t reloadEvents = 0;
    uint32_t shieldEvents = 0;
    uint32_t meleeEvents = 0;
    uint32_t skylineEvents = 0;
    uint32_t xinputGetCalls = 0;
    uint32_t xinputSetCalls = 0;
    uint32_t bridgeReads = 0, nativeReads = 0, missingReads = 0, lastInputError = 0;
    uint32_t nonzeroRumble = 0;
    uint32_t translatedRumble = 0;
    uint32_t vanillaRumbleSuppressed = 0;
    uint32_t droppedEvents = 0;
    uint32_t coalescedEvents = 0;
};

// False means passthrough. Do not start device output without both required hooks.
bool Install(const ModConfig& cfg);

// Worker thread only, outside DllMain. Drains callbacks before releasing resources.
void Uninstall();

// Updates live config and whether a DualSense controller is currently active (gates vanilla rumble suppression).
void SetRuntimeFlags(const ModConfig& cfg, bool dualSenseActive, bool sceneAudioReady = false,
                     bool fourChannel = false, bool foreground = true, bool newRoute = false);
void BindInput(const DeviceBinding& binding);
void WaitForFeedback(uint32_t timeoutMs);
bool DrainScene(scene::Batch& batch);

// Menu eligibility is independent of combat. A confirmed menu may still
// receive fresh navigation input while its viewpoint clock is paused.
PadSource ConsumeStateAndEvents(GameStateSnapshot& outSnapshot,
                           std::vector<GameEvent>& outEvents,
                           uint64_t nowMs,
                           bool* menuActive = nullptr, scene::View* view = nullptr, uint64_t* nextInteraction = nullptr);

HookStats GetStats();
// Worker-only. Excludes the host's original view function and unselected callbacks.
void LogSamplingCost();
void DrainProof(bool enabled);

} // namespace bsi_ds::hooks
