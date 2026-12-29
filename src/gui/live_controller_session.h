#pragma once

#include "common/config.h"
#include "common/feedback_engine.h"
#include "common/game_state.h"
#include "common/telemetry.h"
#include "gui/session_policy.h"
#include "transport/controller_backend.h"
#include "transport/dualsense_audio_haptics.h"
#include "transport/dualsense_input_bridge.h"
#include "transport/controller_io.h"

#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace bsi_gui {

struct SandboxControls {
    bool liveOutputActive = false; // Single pulses never drive triggers.

    bsi_ds::WeaponCategory weapon = bsi_ds::WeaponCategory::HandCannon;
    bool weaponZoomed = false;
    bool weaponReloading = false;
    bool weaponEmptyMag = false;
    bool weaponAutoFiring = false;
    float weaponHeat = 0.0f;

    bsi_ds::VigorCategory vigor = bsi_ds::VigorCategory::ShockJockey;
    bool vigorNoSalts = false;
    bool vigorHolding = false;
    float vigorHoldSec = 0.8f;

    float healthFrac = 1.0f;
    bool hasShield = true;
    bool shieldBroken = false;
    bool onSkyline = false;
    float skylineSpeedUu = 650.0f;

    bool customLightbar = false;
    float customLightbarRgb[3] = { 0.12f, 0.55f, 1.0f };
};

class LiveControllerSession {
public:
    LiveControllerSession();
    ~LiveControllerSession();

    void Initialize(const bsi_ds::ModConfig& cfg);
    void Shutdown();

    void UpdateConfig(const bsi_ds::ModConfig& cfg);

    // Called once per GUI frame (~60 Hz). Handles automatic yield when BioShockInfinite.exe is running.
    void Tick(uint64_t nowMs, bool gameRunning, uint32_t gamePid);

    // Call BEFORE launching the game from GUI so triggers are reset and handles released cleanly.
    void ResetAndYieldForGame();
    void FinishLaunch(bool success, uint64_t nowMs) { launchWait_.Finish(success, nowMs); }
    // Stop only our own output before minimizing or entering a modal dialog.
    void SuspendOutput();

    // Emergency reset button (works anytime game is not running).
    bool EmergencyReset();

    // Queue a one-shot event on the offline test bench (auto-wakes audio/transport for pulse).
    void QueueTestEvent(bsi_ds::GameEventType type, float param1 = 0.0f, float param2 = 0.0f, int32_t intParam = 0);

    SandboxControls& Sandbox() { return sandbox_; }
    const SandboxControls& Sandbox() const { return sandbox_; }

    // Live status queries
    bool IsYieldedToGame() const { return yieldedToGame_; }
    bool HasLiveTelemetry() const { return telemetryFresh_; }
    const bsi_ds::LiveTelemetryData& Telemetry() const { return telemetryData_; }

    // Offline controller capabilities (when not yielded to game)
    bsi_ds::BackendCapabilities OfflineCapabilities() const;
    std::string OfflineAudioEndpoint() const;
    bool OfflineAudioActive() const;
    bool OfflineAudioMuted() const;
    bsi_ds::LiveTelemetryData OfflineDiagnostics() const;
    bool OfflineInputBridgeConnected() const;
    uint8_t LiveRawL2() const;
    uint8_t LiveRawR2() const;

    // Preview of active trigger & lightbar commands (offline sandbox or live game telemetry)
    bsi_ds::TriggerCommand PreviewLeftTrigger() const;
    bsi_ds::TriggerCommand PreviewRightTrigger() const;
    bsi_ds::LightbarCommand PreviewLightbar() const;

private:
    void EnsureOfflineStarted();
    void StopOffline(bool sendReset);
    bool ResetOutput(bool force);
    void ArmOutput(bool live, bool controller, int durationMs = 0);
    void MonitorOutput();
    bsi_ds::GameStateSnapshot BuildSandboxSnapshot(uint64_t nowMs) const;

    bsi_ds::ModConfig cfg_{};
    SandboxControls sandbox_{};

    bool initialized_ = false;
    bool yieldedToGame_ = false;
    LaunchWait launchWait_;
    // The timer owns no UI controls. All transport and timer changes share this lock.
    mutable std::mutex outputMutex_;
    std::condition_variable outputWake_;
    std::thread outputTimer_;
    OutputDeadline output_;
    bool liveExpired_ = false;
    bool prevLiveOutputActive_ = false;

    std::unique_ptr<bsi_ds::ControllerIo> transport_;
    uint64_t routeEpoch_ = 0;
    bsi_ds::DeviceBinding binding_{};
    bool routeBound_ = false;
    bool audioWasActive_ = false;
    std::unique_ptr<bsi_ds::DualSenseAudioHaptics> audioHaptics_;
    std::unique_ptr<bsi_ds::DualSenseInputBridge> inputBridge_;
    std::unique_ptr<bsi_ds::FeedbackEngine> engine_;

    bsi_ds::TelemetryReader telemetryReader_;
    bsi_ds::LiveTelemetryData telemetryData_{};
    bool telemetryFresh_ = false;

    std::vector<bsi_ds::GameEvent> pendingEvents_;
    uint64_t lastAutoFireShotMs_ = 0;
    uint64_t lastSandboxTickMs_ = 0;
    bool forceSync_ = true;

    bsi_ds::TriggerCommand previewLeft_ = bsi_ds::TriggerCommand::MakeOff();
    bsi_ds::TriggerCommand previewRight_ = bsi_ds::TriggerCommand::MakeOff();
    bsi_ds::LightbarCommand previewLightbar_{};
};

// Helper for human-readable labels & curve visualization
const char* TriggerModeLabel(bsi_ds::TriggerEffectMode mode);
const char* ConnectionKindLabel(bsi_ds::ConnectionKind kind);
const char* GameEventLabel(bsi_ds::GameEventType type);
void SampleTriggerResistanceCurve(const bsi_ds::TriggerCommand& cmd, float outZones[10]);

} // namespace bsi_gui
