#include "gui/live_controller_session.h"

#include "common/weapon_catalog.h"
#include "common/event_queue.h"

#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>

namespace bsi_gui {

LiveControllerSession::LiveControllerSession() = default;

LiveControllerSession::~LiveControllerSession() {
    Shutdown();
}

void LiveControllerSession::Initialize(const bsi_ds::ModConfig& cfg) {
    cfg_ = cfg;
    initialized_ = true;
    yieldedToGame_ = false;
    // The first Tick checks for an already running game before opening any devices.
    outputTimer_ = std::thread(&LiveControllerSession::MonitorOutput, this);
}

void LiveControllerSession::Shutdown() {
    {
        std::lock_guard<std::mutex> lock(outputMutex_);
        if (!initialized_) return;
        initialized_ = false;
        outputWake_.notify_one();
    }
    if (outputTimer_.joinable()) outputTimer_.join();
    StopOffline(true);
    telemetryReader_.Close();
}

bool LiveControllerSession::ResetOutput(bool force) {
    if (audioHaptics_) audioHaptics_->SilenceAll();
    const bool ok = !transport_ || (!force && !output_.controller) || transport_->Reset(force);
    if (engine_) engine_->ResetState();
    output_ = {};
    output_.controller = !ok; // Preserve a failed reset for manual retry or shutdown.
    forceSync_ = true;
    prevLiveOutputActive_ = false;
    return ok;
}

void LiveControllerSession::ArmOutput(bool live, bool controller, int durationMs) {
    const uint64_t previous = output_.stopAtMs;
    output_.Arm(GetTickCount64(), live, controller, durationMs);
    if (!previous || output_.stopAtMs < previous) outputWake_.notify_one();
}

void LiveControllerSession::MonitorOutput() {
    std::unique_lock<std::mutex> lock(outputMutex_);
    while (initialized_) {
        if (!output_.stopAtMs) {
            outputWake_.wait(lock);
            continue;
        }
        const uint64_t now = GetTickCount64();
        if (!output_.Expired(now)) {
            outputWake_.wait_for(lock, std::chrono::milliseconds(output_.stopAtMs - now));
            continue;
        }
        // A stalled render loop must not keep continuous audio or HID rumble alive.
        liveExpired_ = output_.live;
        ResetOutput(false);
    }
}

void LiveControllerSession::SuspendOutput() {
    std::lock_guard<std::mutex> lock(outputMutex_);
    sandbox_.liveOutputActive = false;
    sandbox_.weaponAutoFiring = false;
    pendingEvents_.clear();
    if (output_.stopAtMs) ResetOutput(false);
}

void LiveControllerSession::UpdateConfig(const bsi_ds::ModConfig& cfg) {
    std::lock_guard<std::mutex> lock(outputMutex_);
    const bool transportChanged =
        cfg_.transportMode != cfg.transportMode ||
        cfg_.directHidFallback != cfg.directHidFallback ||
        cfg_.dsxControllerIndex != cfg.dsxControllerIndex ||
        cfg_.preferredDevice != cfg.preferredDevice ||
        cfg_.dsxUdpPortOverride != cfg.dsxUdpPortOverride;

    if (output_.stopAtMs && (!cfg.enabled || transportChanged || (cfg_.enableHaptics && !cfg.enableHaptics))) {
        ResetOutput(false);
    }
    if (!cfg.enabled) {
        sandbox_.liveOutputActive = false;
        pendingEvents_.clear();
    }
    cfg_ = cfg;
    if (engine_) engine_->UpdateConfig(cfg_);
    if (inputBridge_) inputBridge_->UpdateOptions(cfg_.touchpadClickAsBack, cfg_.stickDeadzone);

    if (!yieldedToGame_ && transport_) transport_->UpdateConfig(cfg_);

    if (!yieldedToGame_ && audioHaptics_) {
        if (!cfg_.enableHaptics || cfg_.usbAudioHaptics == bsi_ds::UsbAudioHapticsMode::Off) {
            audioHaptics_->SilenceAll();
            audioHaptics_->Stop();
        } else {
            audioHaptics_->Start(cfg_.usbAudioHaptics);
            audioHaptics_->UpdateMode(cfg_.usbAudioHaptics);
        }
    }
    forceSync_ = true;
}

void LiveControllerSession::EnsureOfflineStarted() {
    if (yieldedToGame_) return;
    if (!transport_) {
        binding_ = {};
        binding_.ambiguous = true;
        routeEpoch_ = 0;
        routeBound_ = false;
        audioWasActive_ = false;
        transport_ = std::make_unique<bsi_ds::ControllerIo>(cfg_);
    }
    if (!engine_) {
        engine_ = std::make_unique<bsi_ds::FeedbackEngine>(cfg_);
    }
    if (!audioHaptics_) {
        audioHaptics_ = std::make_unique<bsi_ds::DualSenseAudioHaptics>();
        audioHaptics_->SetBinding(binding_);
        if (cfg_.enableHaptics && cfg_.usbAudioHaptics != bsi_ds::UsbAudioHapticsMode::Off) {
            audioHaptics_->Start(cfg_.usbAudioHaptics);
        }
    }
    if (!inputBridge_) {
        inputBridge_ = std::make_unique<bsi_ds::DualSenseInputBridge>();
        inputBridge_->SetBinding(binding_);
        inputBridge_->Start(cfg_.touchpadClickAsBack, cfg_.stickDeadzone);
    }
}

void LiveControllerSession::StopOffline(bool sendReset) {
    sandbox_.liveOutputActive = false;
    sandbox_.weaponAutoFiring = false;
    pendingEvents_.clear();

    if (audioHaptics_) {
        audioHaptics_->SilenceAll();
        audioHaptics_->Stop();
        audioHaptics_.reset();
    }
    if (inputBridge_) {
        inputBridge_->Stop();
        inputBridge_.reset();
    }
    if (transport_) {
        // Discard queued work before releasing the device to the game.
        transport_->Shutdown(sendReset);
        transport_.reset();
    }
    if (engine_) {
        engine_->ResetState();
    }
    output_ = {};
    prevLiveOutputActive_ = false;
    liveExpired_ = false;
}

void LiveControllerSession::ResetAndYieldForGame() {
    std::lock_guard<std::mutex> lock(outputMutex_);
    launchWait_.Begin();
    StopOffline(true);
    yieldedToGame_ = true;
}

bool LiveControllerSession::EmergencyReset() {
    std::lock_guard<std::mutex> lock(outputMutex_);
    sandbox_.liveOutputActive = false;
    sandbox_.weaponAutoFiring = false;
    sandbox_.onSkyline = false;
    pendingEvents_.clear();
    const bool ok = !yieldedToGame_ && ResetOutput(true);
    previewLeft_ = bsi_ds::TriggerCommand::MakeOff();
    previewRight_ = bsi_ds::TriggerCommand::MakeOff();
    return ok;
}

void LiveControllerSession::QueueTestEvent(bsi_ds::GameEventType type, float param1, float param2, int32_t intParam) {
    if (yieldedToGame_ || !cfg_.enabled || !cfg_.enableHaptics) return;
    bsi_ds::GameEvent ev{};
    ev.type = type;
    ev.weapon = sandbox_.weapon;
    ev.vigor = sandbox_.vigor;
    ev.param1 = param1;
    ev.param2 = param2;
    ev.intParam = intParam;
    pendingEvents_.push_back(ev);
}

bsi_ds::GameStateSnapshot LiveControllerSession::BuildSandboxSnapshot(uint64_t nowMs) const {
    bsi_ds::GameStateSnapshot st{};
    st.timestampMs = nowMs;
    st.inGameplay = true;
    st.paused = false;
    st.inMenu = false;
    st.inLoading = false;
    st.inCinematic = false;
    st.inputLocked = false;
    st.playerAlive = true;

    st.weapon = sandbox_.weapon;
    st.ammoInMag = sandbox_.weaponEmptyMag ? 0 : 12;
    st.maxMagAmmo = 12;
    st.spareAmmo = 60;
    st.weaponReloading = sandbox_.weaponReloading;
    st.weaponFiring = sandbox_.weaponAutoFiring;
    st.weaponZoomed = sandbox_.weaponZoomed;
    st.weaponHeatOrCharge = sandbox_.weaponHeat;

    st.vigor = sandbox_.vigor;
    st.currentSalts = sandbox_.vigorNoSalts ? 0 : 100;
    st.maxSalts = 100;
    st.vigorSaltCost = 20;
    st.vigorHasEnoughSalts = !sandbox_.vigorNoSalts;
    st.vigorHolding = sandbox_.vigorHolding;
    st.vigorFireMode = sandbox_.vigorHolding ? 1 : 0;
    st.vigorHoldSeconds = sandbox_.vigorHolding ? sandbox_.vigorHoldSec : 0.0f;

    st.health = std::clamp(sandbox_.healthFrac, 0.05f, 1.0f) * 100.0f;
    st.maxHealth = 100.0f;
    st.hasShield = sandbox_.hasShield;
    st.shieldBroken = sandbox_.shieldBroken;
    st.shieldFraction = sandbox_.shieldBroken ? 0.0f : 1.0f;

    st.onSkyline = sandbox_.onSkyline;
    st.horizontalSpeedUu = sandbox_.onSkyline ? sandbox_.skylineSpeedUu : 0.0f;

    st.rawLeftTrigger = LiveRawL2();
    st.rawRightTrigger = LiveRawR2();
    return st;
}

void LiveControllerSession::Tick(uint64_t nowMs, bool gameRunning, uint32_t gamePid) {
    std::lock_guard<std::mutex> lock(outputMutex_);
    if (!initialized_) return;
    if (launchWait_.Pending(gameRunning, nowMs)) return;
    if (liveExpired_) {
        liveExpired_ = false;
        sandbox_.liveOutputActive = false;
        sandbox_.weaponAutoFiring = false;
        pendingEvents_.clear();
    }

    if (gameRunning) {
        if (!yieldedToGame_) {
            // Game launched externally while GUI was open: drop offline handles cleanly without stepping on the game.
            StopOffline(false);
            yieldedToGame_ = true;
        }
        if (!telemetryReader_.IsConnected()) {
            telemetryReader_.TryConnect();
        }
        bsi_ds::LiveTelemetryData td{};
        if (telemetryReader_.Read(td) && td.gamePid != 0 && (gamePid == 0 || td.gamePid == gamePid) &&
            td.lastUpdateTickMs != 0 && (nowMs <= td.lastUpdateTickMs || nowMs - td.lastUpdateTickMs < 2000)) {
            telemetryData_ = td;
            telemetryFresh_ = true;
        } else {
            telemetryFresh_ = false;
        }
        return;
    }

    // Game is not running: resume offline sandbox & close telemetry reader
    telemetryFresh_ = false;
    if (telemetryReader_.IsConnected()) {
        telemetryReader_.Close();
    }
    if (yieldedToGame_) {
        yieldedToGame_ = false;
        forceSync_ = true;
    }

    EnsureOfflineStarted();

    const auto io = transport_->Snapshot();
    const bool reconnected = routeEpoch_ != io.epoch;
    routeEpoch_ = io.epoch;
    auto caps = io.caps;
    if (binding_ != caps.binding) {
        if (routeBound_ && !bsi_ds::SameInputDevice(binding_, caps.binding)) pendingEvents_.clear();
        binding_ = caps.binding;
        routeBound_ = !binding_.hidPath.empty() || io.Connected();
        inputBridge_->SetBinding(binding_);
        audioHaptics_->SetBinding(binding_);
    }
    if (reconnected) engine_->OutputChanged();
    if (output_.Expired(GetTickCount64())) {
        if (output_.live) {
            sandbox_.liveOutputActive = false;
            sandbox_.weaponAutoFiring = false;
            pendingEvents_.clear();
        }
        ResetOutput(false);
    }

    // Always compute live preview trigger/lightbar curves so the visual graph stays updated even before Live Output is enabled.
    const bsi_ds::GameStateSnapshot snap = BuildSandboxSnapshot(nowMs);
    previewRight_ = cfg_.enableWeaponTriggers
                        ? bsi_ds::BuildWeaponTrigger(snap, sandbox_.weaponAutoFiring, false, cfg_)
                        : bsi_ds::TriggerCommand::MakeOff();
    previewLeft_ = cfg_.enableVigorTriggers
                       ? bsi_ds::BuildVigorTrigger(snap, cfg_)
                       : bsi_ds::TriggerCommand::MakeOff();
    if (sandbox_.customLightbar) {
        previewLightbar_.r = static_cast<uint8_t>(std::clamp(sandbox_.customLightbarRgb[0] * 255.0f, 0.0f, 255.0f));
        previewLightbar_.g = static_cast<uint8_t>(std::clamp(sandbox_.customLightbarRgb[1] * 255.0f, 0.0f, 255.0f));
        previewLightbar_.b = static_cast<uint8_t>(std::clamp(sandbox_.customLightbarRgb[2] * 255.0f, 0.0f, 255.0f));
        previewLightbar_.brightness = static_cast<uint8_t>(std::clamp(cfg_.lightbarBrightness, 0, 255));
    } else {
        const auto vc = bsi_ds::VigorThemeColor(sandbox_.vigor);
        previewLightbar_.r = vc.r;
        previewLightbar_.g = vc.g;
        previewLightbar_.b = vc.b;
        previewLightbar_.brightness = static_cast<uint8_t>(std::clamp(cfg_.lightbarBrightness, 0, 255));
    }

    // Synthesize periodic fire events when "Auto Fire Test" is held ON
    if (sandbox_.liveOutputActive && sandbox_.weaponAutoFiring && !sandbox_.weaponEmptyMag && !sandbox_.weaponReloading) {
        const uint64_t intervalMs = bsi_ds::IsAutomaticWeapon(sandbox_.weapon) ? 105 : 260;
        if (nowMs - lastAutoFireShotMs_ >= intervalMs) {
            lastAutoFireShotMs_ = nowMs;
            bsi_ds::GameEvent shot{};
            shot.type = bsi_ds::GameEventType::WeaponFired;
            shot.timestampMs = nowMs;
            shot.weapon = sandbox_.weapon;
            pendingEvents_.push_back(shot);
        }
    }

    if (!cfg_.enabled) {
        sandbox_.liveOutputActive = false;
        pendingEvents_.clear();
    }
    const bool live = sandbox_.liveOutputActive;
    if (!live && prevLiveOutputActive_) ResetOutput(false);
    if (live && !prevLiveOutputActive_) {
        if (engine_) engine_->ResetState();
        forceSync_ = true;
    }
    prevLiveOutputActive_ = live;
    if (live && output_.live) ArmOutput(true, false);

    const bool hasOneShot = !pendingEvents_.empty();
    if (!live && !hasOneShot) return;

    // Throttle continuous output ticks to ~60Hz
    if (!hasOneShot && (nowMs - lastSandboxTickMs_ < 16) && !reconnected && !forceSync_) {
        return;
    }
    lastSandboxTickMs_ = nowMs;

    for (auto& ev : pendingEvents_) {
        ev.timestampMs = nowMs;
    }

    bsi_ds::NormalizeEventBatch(pendingEvents_);
    const auto state = live ? snap : PulseSnapshot(snap);
    caps.usesDirectAudioHaptics = audioHaptics_->SubmitEventsAndState(state, pendingEvents_, cfg_, nowMs);
    if (caps.usesDirectAudioHaptics) {
        caps.supportsHdHaptics = true;
        ArmOutput(live, false);
    }
    if (caps.usesDirectAudioHaptics != audioWasActive_) forceSync_ = true;
    audioWasActive_ = caps.usesDirectAudioHaptics;

    bsi_ds::ControllerOutputFrame frame{};
    const bool wantSync = reconnected || forceSync_;
    forceSync_ = false;

    if (engine_ && engine_->Tick(state, pendingEvents_, nowMs, wantSync, caps, frame)) {
        if (!live) {
            frame = PulseOnly(frame);
        } else if (sandbox_.customLightbar && cfg_.enableLightbar) {
            frame.hasLightbar = true;
            frame.lightbar = previewLightbar_;
        }
        if (frame.hasLeftTrigger) previewLeft_ = frame.leftTrigger;
        if (frame.hasRightTrigger) previewRight_ = frame.rightTrigger;
        if (frame.hasLightbar) previewLightbar_ = frame.lightbar;

        const bool frameHasWork = frame.resetToUserProfile || frame.hasLeftTrigger || frame.hasRightTrigger ||
                                  frame.hasLightbar || frame.hasPlayerLed || frame.hasAudioRouting ||
                                  frame.hasHapticPulse || frame.stopHaptics;
        if (frameHasWork && transport_ && (io.Connected() || frame.resetToUserProfile)) {
            if (transport_->Submit(frame, io.epoch)) ArmOutput(live, true, frame.haptic.durationMs);
        }
    } else if (sandbox_.liveOutputActive && sandbox_.customLightbar && cfg_.enableLightbar && wantSync && transport_) {
        bsi_ds::ControllerOutputFrame lbFrame{};
        lbFrame.hasLightbar = true;
        lbFrame.lightbar = previewLightbar_;
        if (transport_->Submit(lbFrame, io.epoch)) ArmOutput(true, true);
    }

    pendingEvents_.clear();
}

bsi_ds::BackendCapabilities LiveControllerSession::OfflineCapabilities() const {
    std::lock_guard<std::mutex> lock(outputMutex_);
    if (!transport_) return {};
    auto caps = transport_->Snapshot().caps;
    if (audioHaptics_ && audioHaptics_->IsActive()) {
        caps.usesDirectAudioHaptics = true;
        caps.supportsHdHaptics = true;
    }
    return caps;
}

std::string LiveControllerSession::OfflineAudioEndpoint() const {
    return audioHaptics_ ? audioHaptics_->EndpointName() : std::string{};
}

bool LiveControllerSession::OfflineAudioActive() const {
    return audioHaptics_ && audioHaptics_->IsActive();
}

bool LiveControllerSession::OfflineAudioMuted() const {
    return audioHaptics_ && audioHaptics_->IsMutedOrSilent();
}

bsi_ds::LiveTelemetryData LiveControllerSession::OfflineDiagnostics() const {
    std::lock_guard<std::mutex> lock(outputMutex_);
    bsi_ds::LiveTelemetryData td{};
    if (!transport_) return td;
    const auto io = transport_->Snapshot();
    td.controllerConnected = io.Connected();
    td.uncertainBinding = io.caps.binding.ambiguous;
    td.connectionKind = static_cast<uint8_t>(io.caps.connection);
    td.inputBridgeConnected = OfflineInputBridgeConnected();
    td.outputConfirmed = io.confirmed && io.Responsive(GetTickCount64());
    td.usesDirectAudioHaptics = OfflineAudioActive();
    td.failedWrites = io.failedWrites;
    td.expiredPulses = io.expiredPulses;
    td.eventToAck = io.eventToAck;
    return td;
}

bool LiveControllerSession::OfflineInputBridgeConnected() const {
    return inputBridge_ && inputBridge_->IsConnected();
}

uint8_t LiveControllerSession::LiveRawL2() const {
    if (yieldedToGame_ && telemetryFresh_) return telemetryData_.rawLeftTrigger;
    if (inputBridge_ && inputBridge_->IsConnected()) {
        bsi_ds::BridgedXInputState st{};
        if (inputBridge_->GetState(st)) return st.Gamepad.bLeftTrigger;
    }
    return 0;
}

uint8_t LiveControllerSession::LiveRawR2() const {
    if (yieldedToGame_ && telemetryFresh_) return telemetryData_.rawRightTrigger;
    if (inputBridge_ && inputBridge_->IsConnected()) {
        bsi_ds::BridgedXInputState st{};
        if (inputBridge_->GetState(st)) return st.Gamepad.bRightTrigger;
    }
    return 0;
}

bsi_ds::TriggerCommand LiveControllerSession::PreviewLeftTrigger() const {
    if (yieldedToGame_ && telemetryFresh_) {
        bsi_ds::TriggerCommand c{};
        c.mode = static_cast<bsi_ds::TriggerEffectMode>(telemetryData_.leftTriggerMode);
        c.paramCount = std::min<uint8_t>(telemetryData_.leftTriggerParamCount, 11);
        for (int i = 0; i < 11; ++i) c.params[i] = telemetryData_.leftTriggerParams[i];
        return c;
    }
    return previewLeft_;
}

bsi_ds::TriggerCommand LiveControllerSession::PreviewRightTrigger() const {
    if (yieldedToGame_ && telemetryFresh_) {
        bsi_ds::TriggerCommand c{};
        c.mode = static_cast<bsi_ds::TriggerEffectMode>(telemetryData_.rightTriggerMode);
        c.paramCount = std::min<uint8_t>(telemetryData_.rightTriggerParamCount, 11);
        for (int i = 0; i < 11; ++i) c.params[i] = telemetryData_.rightTriggerParams[i];
        return c;
    }
    return previewRight_;
}

bsi_ds::LightbarCommand LiveControllerSession::PreviewLightbar() const {
    if (yieldedToGame_ && telemetryFresh_) {
        bsi_ds::LightbarCommand lb{};
        lb.r = telemetryData_.lightbarR;
        lb.g = telemetryData_.lightbarG;
        lb.b = telemetryData_.lightbarB;
        lb.brightness = telemetryData_.lightbarBrightness;
        return lb;
    }
    return previewLightbar_;
}

const char* TriggerModeLabel(bsi_ds::TriggerEffectMode mode) {
    switch (mode) {
        case bsi_ds::TriggerEffectMode::Off: return "关闭 (Off)";
        case bsi_ds::TriggerEffectMode::Feedback: return "持续阻力 (Feedback)";
        case bsi_ds::TriggerEffectMode::Weapon: return "机械断点 (Weapon)";
        case bsi_ds::TriggerEffectMode::Vibration: return "连发脉冲 (Vibration)";
        case bsi_ds::TriggerEffectMode::SlopeFeedback: return "渐进坡度 (Slope)";
        case bsi_ds::TriggerEffectMode::MultiplePositionFeedback: return "多段二道火 (MultiPos)";
        case bsi_ds::TriggerEffectMode::MultiplePositionVibration: return "多段震动 (MultiVib)";
        case bsi_ds::TriggerEffectMode::Bow: return "弓弦张力 (Bow)";
        default: return "未知";
    }
}

const char* ConnectionKindLabel(bsi_ds::ConnectionKind kind) {
    switch (kind) {
        case bsi_ds::ConnectionKind::Usb: return "USB 有线";
        case bsi_ds::ConnectionKind::Bluetooth: return "蓝牙无线";
        case bsi_ds::ConnectionKind::Dongle: return "无线接收器";
        case bsi_ds::ConnectionKind::Disconnected:
        default: return "未连接";
    }
}

const char* GameEventLabel(bsi_ds::GameEventType type) {
    switch (type) {
        case bsi_ds::GameEventType::None: return "-";
        case bsi_ds::GameEventType::WeaponFired: return "枪械开火";
        case bsi_ds::GameEventType::WeaponDryFire: return "空仓干击";
        case bsi_ds::GameEventType::ReloadStart: return "开始换弹";
        case bsi_ds::GameEventType::ReloadAmmoInsert: return "装弹/上膛";
        case bsi_ds::GameEventType::ReloadEnd: return "换弹完成";
        case bsi_ds::GameEventType::VigorCast: return "释放异能";
        case bsi_ds::GameEventType::VigorNoSalts: return "盐值不足";
        case bsi_ds::GameEventType::VigorChargeStart: return "异能蓄力开始";
        case bsi_ds::GameEventType::VigorChargeEnd: return "异能蓄力结束";
        case bsi_ds::GameEventType::VigorShieldRelease: return "吸收护盾释放";
        case bsi_ds::GameEventType::DamageTaken: return "受到伤害";
        case bsi_ds::GameEventType::ShieldAbsorb: return "护盾吸收";
        case bsi_ds::GameEventType::ShieldBreak: return "护盾破碎";
        case bsi_ds::GameEventType::ShieldRechargeStart: return "护盾充能";
        case bsi_ds::GameEventType::MeleeSwing: return "近战挥击";
        case bsi_ds::GameEventType::MeleeHit: return "近战命中";
        case bsi_ds::GameEventType::MeleeMiss: return "近战挥空";
        case bsi_ds::GameEventType::MeleeExecution: return "近战处决";
        case bsi_ds::GameEventType::SkylineAttach: return "挂上天轨";
        case bsi_ds::GameEventType::SkylineDetach: return "脱离天轨";
        case bsi_ds::GameEventType::GroundLanding: return "高空落地";
        case bsi_ds::GameEventType::VanillaRumbleAmbient: return "环境震动转译";
        case bsi_ds::GameEventType::AmbientStop: return "环境震动停止";
        case bsi_ds::GameEventType::MenuNavigate: return "菜单切换";
        case bsi_ds::GameEventType::MenuConfirm: return "菜单确认";
        case bsi_ds::GameEventType::MenuBack: return "菜单返回";
        case bsi_ds::GameEventType::Footstep: return "脚步";
        case bsi_ds::GameEventType::Interaction: return "探索与交互";
        default: return "事件";
    }
}

void SampleTriggerResistanceCurve(const bsi_ds::TriggerCommand& cmd, float outZones[10]) {
    for (int i = 0; i < 10; ++i) outZones[i] = 0.0f;
    switch (cmd.mode) {
        case bsi_ds::TriggerEffectMode::Off:
            break;
        case bsi_ds::TriggerEffectMode::Feedback: {
            const int s = std::clamp(cmd.params[0], 0, 9);
            const float str = static_cast<float>(std::clamp(cmd.params[1], 0, 8));
            for (int i = s; i < 10; ++i) outZones[i] = str;
            break;
        }
        case bsi_ds::TriggerEffectMode::Weapon: {
            const int s = std::clamp(cmd.params[0], 0, 9);
            const int e = std::clamp(cmd.params[1], s, 9);
            const float str = static_cast<float>(std::clamp(cmd.params[2], 0, 8));
            for (int i = s; i <= e; ++i) outZones[i] = str;
            break;
        }
        case bsi_ds::TriggerEffectMode::Vibration: {
            const int s = std::clamp(cmd.params[0], 0, 9);
            const float amp = static_cast<float>(std::clamp(cmd.params[1], 0, 8));
            for (int i = s; i < 10; ++i) {
                outZones[i] = (i % 2 == 0) ? amp : amp * 0.55f;
            }
            break;
        }
        case bsi_ds::TriggerEffectMode::SlopeFeedback: {
            const int s = std::clamp(cmd.params[0], 0, 9);
            const int e = std::clamp(cmd.params[1], s + 1, 9);
            const float sStr = static_cast<float>(std::clamp(cmd.params[2], 0, 8));
            const float eStr = static_cast<float>(std::clamp(cmd.params[3], 0, 8));
            for (int i = s; i <= e; ++i) {
                const float t = (e > s) ? static_cast<float>(i - s) / static_cast<float>(e - s) : 1.0f;
                outZones[i] = sStr + (eStr - sStr) * t;
            }
            for (int i = e + 1; i < 10; ++i) outZones[i] = eStr;
            break;
        }
        case bsi_ds::TriggerEffectMode::MultiplePositionFeedback: {
            for (int i = 0; i < 10; ++i) outZones[i] = static_cast<float>(std::clamp(cmd.params[i], 0, 8));
            break;
        }
        case bsi_ds::TriggerEffectMode::MultiplePositionVibration: {
            for (int i = 0; i < 10; ++i) {
                const float v = static_cast<float>(std::clamp(cmd.params[1 + i], 0, 8));
                outZones[i] = (i % 2 == 0) ? v : v * 0.65f;
            }
            break;
        }
        case bsi_ds::TriggerEffectMode::Bow: {
            const int s = std::clamp(cmd.params[0], 0, 9);
            const int e = std::clamp(cmd.params[1], s, 9);
            const float f = static_cast<float>(std::clamp(cmd.params[2], 0, 8));
            for (int i = s; i <= e; ++i) outZones[i] = f;
            break;
        }
    }
}

} // namespace bsi_gui
