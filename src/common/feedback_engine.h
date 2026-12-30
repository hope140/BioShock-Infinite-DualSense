#pragma once

#include "common/config.h"
#include "common/game_state.h"
#include "transport/controller_backend.h"

#include <cmath>
#include <vector>

namespace bsi_ds {

// Pure deterministic feedback synthesis engine (zero Win32/game-memory coupling so it is 100% unit-testable).
class FeedbackEngine {
public:
    explicit FeedbackEngine(const ModConfig& cfg);

    void UpdateConfig(const ModConfig& cfg);
    void ResetState();
    // Invalidate only the endpoint cache. Shot/recoil timers and waveform selection stay intact.
    void OutputChanged() {
        initialized_ = false;
        audioRoutingActive_ = false;
        ambientOwnsPulse_ = false;
        deferred_ = {};
    }

    // Evaluates the current game state + any events accumulated since the last tick and produces
    // an incremental ControllerOutputFrame.
    // Returns true if anything needs to be sent to the controller backend.
    bool Tick(const GameStateSnapshot& state,
              const std::vector<GameEvent>& events,
              uint64_t nowMs,
              bool forceSync,
              const BackendCapabilities& caps,
              ControllerOutputFrame& outFrame);

    // Diagnostic telemetry
    uint64_t LastWeaponShotMs() const { return lastWeaponShotMs_; }
    uint64_t LastHighPriorityEventMs() const { return lastGameHapticMs_; }

private:
    LightbarCommand ComputeLightbar(const GameStateSnapshot& st, uint64_t nowMs) const;
    int ComputePlayerLed(const GameStateSnapshot& st) const;
    void ClearCombatState();
    struct DeferredPulse {
        HapticPulseCommand pulse{};
        uint64_t sourceMs = 0;
        uint64_t expiresMs = 0;
    };
    DeferredPulse deferred_{};
    uint32_t playerGeneration_ = 0;
    uint32_t weaponGeneration_ = 0;
    uint32_t firingGeneration_ = 0;
    WeaponCategory activeWeapon_ = WeaponCategory::None;

    ModConfig cfg_;
    bool wasSuspended_ = true;
    bool initialized_ = false;

    TriggerCommand lastLeftTrigger_{};
    TriggerCommand lastRightTrigger_{};
    LightbarCommand lastLightbar_{};
    int lastPlayerLed_ = -1;
    bool lightbarWasActive_ = false;
    bool audioRoutingActive_ = false;
    int sentAudioGain_ = 0;

    uint64_t lastWeaponShotMs_ = 0;
    uint64_t automaticSince_ = 0;
    float autoShotIntervalMs_ = 0.0f;
    bool sawTriggerHeldSinceShot_ = false;
    uint64_t recoilKickUntilMs_ = 0;
    uint64_t vigorCastKickUntilMs_ = 0;
    uint32_t castingGeneration_ = 0;
    VigorCategory castingVigor_ = VigorCategory::None;
    uint64_t lastGameHapticMs_ = 0;
    uint64_t ambientDedupUntilMs_ = 0;
    uint64_t lastHapticSentMs_ = 0;
    uint64_t activeHapticUntilMs_ = 0;
    int activeHapticPriority_ = 0;
    bool ambientOwnsPulse_ = false;

    uint64_t shieldBreakFlashUntilMs_ = 0;
    uint64_t damageFlashUntilMs_ = 0;
    uint64_t lastLightbarSentMs_ = 0;
    // Single-pulse backends cannot resolve the individual carrier textures.
    // Remember actual changes rather than continuously renewing motor pulses.
    struct Motion {
        uint64_t since = 0, last = 0;
        float level = 0, secondary = 0;
        uint32_t owner = 0;
        bool Observe(uint64_t now, uint32_t id, float a, float b, float threshold) {
            const bool initial = !last || owner != id || now < last || now-last > 260;
            last = now;
            if (!initial && std::abs(level-a) < threshold && std::abs(secondary-b) < threshold) return false;
            since = now;
            owner = id;
            level = a;
            secondary = b;
            return true;
        }
    } motion_, motor_;
    uint64_t lastContinuousHapticMs_ = 0;
    uint64_t lastHeartbeatMs_ = 0;
};

} // namespace bsi_ds
