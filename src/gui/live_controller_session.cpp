#include "gui/live_controller_session.h"
#include "common/feedback_clock.h"
#include "bsi_version.h"

#include "common/event_queue.h"
#include "common/footsteps.h"
#include "common/weapon_catalog.h"

#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>

namespace bsi_gui {
namespace {

int RealisticMagCapacity(bsi_ds::WeaponCategory cat) {
    switch (cat) {
        case bsi_ds::WeaponCategory::Pistol:      return 10;
        case bsi_ds::WeaponCategory::HandCannon:  return 6;
        case bsi_ds::WeaponCategory::Carbine:     return 8;
        case bsi_ds::WeaponCategory::Burstgun:    return 18;
        case bsi_ds::WeaponCategory::MachineGun:  return 35;
        case bsi_ds::WeaponCategory::Repeater:    return 35;
        case bsi_ds::WeaponCategory::CrankGun:    return 50;
        case bsi_ds::WeaponCategory::Shotgun:     return 4;
        case bsi_ds::WeaponCategory::Heater:      return 1;
        case bsi_ds::WeaponCategory::SniperRifle: return 4;
        case bsi_ds::WeaponCategory::RPG:         return 1;
        case bsi_ds::WeaponCategory::VolleyGun:   return 4;
        case bsi_ds::WeaponCategory::HailFire:    return 6;
        case bsi_ds::WeaponCategory::RadarRange:  return 30;
        case bsi_ds::WeaponCategory::Crossbow:    return 1;
        default:                                  return 12;
    }
}

uint64_t RealisticFireIntervalMs(bsi_ds::WeaponCategory cat) {
    switch (cat) {
        case bsi_ds::WeaponCategory::Repeater:   return 75;
        case bsi_ds::WeaponCategory::CrankGun:   return 85;
        case bsi_ds::WeaponCategory::RadarRange: return 90;
        case bsi_ds::WeaponCategory::MachineGun: return 100;
        case bsi_ds::WeaponCategory::Burstgun:   return 140;
        case bsi_ds::WeaponCategory::Pistol:     return 190;
        case bsi_ds::WeaponCategory::Carbine:    return 220;
        default:                                 return 280;
    }
}

// Chapter timing boundaries in ms (total 45,000 ms)
struct ChapterSpan { uint64_t startMs; uint64_t endMs; };
constexpr ChapterSpan kChapters[LiveControllerSession::kShowcaseChapterCount] = {
    {     0,  9000 }, // 0: Footsteps & 5 surfaces + jump/landing
    {  9000, 14000 }, // 1: Rain & ambient
    { 14000, 23000 }, // 2: Weapons + Saros low-ammo + empty + reload + shotgun + MG
    { 23000, 30000 }, // 3: Vigors + trap armed + salts ready + lightbar
    { 30000, 35000 }, // 4: Melee hit + Sky-Line cruise/brake/detach
    { 35000, 42000 }, // 5: 360 directional damage + shield break + run&gun sidechain
    { 42000, 45000 }, // 6: Smooth fade-out & reset
};

} // namespace

LiveControllerSession::LiveControllerSession() = default;

LiveControllerSession::~LiveControllerSession() {
    Shutdown();
}

void LiveControllerSession::Initialize(const bsi_ds::ModConfig& cfg) {
    cfg_ = cfg;
    initialized_ = true;
    yieldedToGame_ = false;
    outputTimer_ = std::thread(&LiveControllerSession::MonitorOutput, this);
}

void LiveControllerSession::Shutdown() {
    {
        std::lock_guard<std::mutex> lock(outputMutex_);
        if (!initialized_) return;
        initialized_ = false;
        showcaseRunning_ = false;
        outputWake_.notify_one();
    }
    if (outputTimer_.joinable()) outputTimer_.join();
    StopOffline(true);
    telemetryReader_.Close();
}

void LiveControllerSession::CancelPreviewLocked() {
    showcaseRunning_ = false;
    showcaseStatus_.clear();
    showcaseProgress_ = 0;
    sandbox_.liveOutputActive = false;
    sandbox_.weaponAutoFiring = false;
    pendingEvents_.clear();
    liveExpired_ = false;
    pipeline_.Reset();
}

bool LiveControllerSession::ResetOutput(bool force) {
    pipeline_.Reset();
    if (audioHaptics_) audioHaptics_->SilenceAll(!force);
    const bool ok = !transport_ || (!force && !output_.controller) || transport_->Reset(force);
    if (engine_) engine_->ResetState();
    output_ = {};
    output_.controller = !ok;
    forceSync_ = true;
    prevLiveOutputActive_ = false;
    return ok;
}

void LiveControllerSession::ArmOutput(bool live, bool controller, int durationMs) {
    const uint64_t previous = output_.stopAtMs;
    output_.Arm(bsi_ds::FeedbackNowMs(), live, controller, durationMs);
    if (!previous || output_.stopAtMs < previous) outputWake_.notify_one();
}

void LiveControllerSession::MonitorOutput() {
    std::unique_lock<std::mutex> lock(outputMutex_);
    while (initialized_) {
        if (!output_.stopAtMs) {
            outputWake_.wait(lock);
            continue;
        }
        const uint64_t now = bsi_ds::FeedbackNowMs();
        if (!output_.Expired(now)) {
            outputWake_.wait_for(lock, std::chrono::milliseconds(output_.stopAtMs - now));
            continue;
        }
        liveExpired_ = output_.live;
        showcaseRunning_ = false;
        ResetOutput(false);
    }
}

void LiveControllerSession::SuspendOutput() {
    std::lock_guard<std::mutex> lock(outputMutex_);
    CancelPreviewLocked();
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

    const bool disabledHaptics = (cfg_.enableHaptics && !cfg.enableHaptics) ||
        (cfg_.usbAudioHaptics != cfg.usbAudioHaptics && cfg.usbAudioHaptics == bsi_ds::UsbAudioHapticsMode::Off);
    if (!cfg.enabled || transportChanged || disabledHaptics) {
        CancelPreviewLocked();
        if (output_.stopAtMs || output_.controller || prevLiveOutputActive_) ResetOutput(false);
    }
    cfg_ = cfg;
    if (engine_) engine_->UpdateConfig(cfg_);
    if (inputBridge_) inputBridge_->UpdateOptions(cfg_.touchpadClickAsBack, cfg_.stickDeadzone, cfg_.touchpadSplitClick);

    if (!yieldedToGame_ && transport_) transport_->UpdateConfig(cfg_);

    if (!yieldedToGame_ && audioHaptics_) {
        if (!cfg_.enableHaptics || cfg_.usbAudioHaptics == bsi_ds::UsbAudioHapticsMode::Off) {
            audioHaptics_->SilenceAll(false);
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
        inputBridge_->Start(cfg_.touchpadClickAsBack, cfg_.stickDeadzone, cfg_.touchpadSplitClick);
    }
}

void LiveControllerSession::StopOffline(bool sendReset) {
    CancelPreviewLocked();
    if (audioHaptics_) {
        audioHaptics_->SilenceAll(false);
        audioHaptics_->Stop();
        audioHaptics_.reset();
    }
    if (inputBridge_) {
        inputBridge_->Stop();
        inputBridge_.reset();
    }
    if (transport_) {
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
    CancelPreviewLocked();
    sandbox_.onSkyline = false;
    sandbox_.rainLevel = 0.0f;
    const bool ok = !yieldedToGame_ && ResetOutput(true);
    previewLeft_ = bsi_ds::TriggerCommand::MakeOff();
    previewRight_ = bsi_ds::TriggerCommand::MakeOff();
    return ok;
}

void LiveControllerSession::StartShowcase(int singleChapter, bool abCompare) {
    std::lock_guard<std::mutex> lock(outputMutex_);
    if (yieldedToGame_ || !cfg_.enabled) return;
    CancelPreviewLocked();
    if (output_.stopAtMs || output_.controller) ResetOutput(false);
    showcaseRunning_ = true;
    showcaseAbCompare_ = abCompare;
    showcaseSingleChapter_ = (singleChapter >= 0 && singleChapter < kShowcaseChapterCount) ? singleChapter : -1;
    showcaseChapter_ = (showcaseSingleChapter_ >= 0) ? showcaseSingleChapter_ : 0;
    showcaseStartMs_ = bsi_ds::FeedbackNowMs();
    showcaseLastCueMs_ = 0;
    showcaseCueStep_ = 0;
    showcaseProgress_ = 0.0f;
    showcaseStatus_ = abCompare ? "A/B 对比演示中..." : ShowcaseChapterLabel(showcaseChapter_);
    sandbox_.liveOutputActive = true;
    sandbox_.weaponAutoFiring = false;
    pendingEvents_.clear();
    if (engine_) engine_->ResetState();
    forceSync_ = true;
}

void LiveControllerSession::StopShowcase() {
    std::lock_guard<std::mutex> lock(outputMutex_);
    if (!showcaseRunning_) return;
    CancelPreviewLocked();
    ResetOutput(false);
}

void LiveControllerSession::QueueTestEvent(bsi_ds::GameEventType type,
                                           float param1,
                                           float param2,
                                           int32_t intParam,
                                           bsi_ds::SurfaceMaterial surface,
                                           bsi_ds::DamageKind dmgKind,
                                           float dirX,
                                           float dirY) {
    if (yieldedToGame_ || !cfg_.enabled || !cfg_.enableHaptics) return;
    bsi_ds::GameEvent ev{};
    ev.type = type;
    ev.weapon = sandbox_.weapon;
    ev.weaponGeneration = sandboxWeaponGen_;
    ev.vigor = sandbox_.vigor;
    ev.param1 = param1;
    ev.param2 = param2;
    ev.intParam = intParam;
    ev.surface = (surface != bsi_ds::SurfaceMaterial::Default) ? surface : sandbox_.surface;
    ev.damageKind = dmgKind;
    ev.dirX = dirX;
    ev.dirY = dirY;

    // Realistic mag tracking for WeaponFired so low-ammo Saros cue & final-round bolt-lock work identically to game!
    if (type == bsi_ds::GameEventType::WeaponFired) {
        const int cap = RealisticMagCapacity(sandbox_.weapon);
        if (lastSandboxWeapon_ != sandbox_.weapon) {
            lastSandboxWeapon_ = sandbox_.weapon;
            sandboxAmmoInMag_ = cap;
            ++sandboxWeaponGen_;
            ev.weaponGeneration = sandboxWeaponGen_;
        }
        if (sandbox_.weaponEmptyMag) {
            ev.type = bsi_ds::GameEventType::WeaponDryFire;
        } else {
            if (sandboxAmmoInMag_ <= 0) sandboxAmmoInMag_ = cap;
            --sandboxAmmoInMag_;
            if (sandboxAmmoInMag_ == 0) {
                ev.intParam = 2; // final round
                sandboxAmmoInMag_ = cap; // wrap smoothly for manual single-shot test clicks
            } else if (cap > 1) {
                ev.param3 = static_cast<float>(sandboxAmmoInMag_) / static_cast<float>(cap);
            }
        }
    }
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

    const int cap = RealisticMagCapacity(sandbox_.weapon);
    st.weapon = sandbox_.weapon;
    st.weaponGeneration = sandboxWeaponGen_;
    st.maxMagAmmo = cap;
    st.ammoInMag = sandbox_.weaponEmptyMag ? 0 : std::clamp(sandboxAmmoInMag_, 1, cap);
    st.spareAmmo = cap * 4;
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
    st.shieldRecharging = sandbox_.shieldRecharging;
    st.shieldFraction = sandbox_.shieldBroken ? 0.0f : (sandbox_.shieldRecharging ? 0.45f : 1.0f);

    st.onSkyline = sandbox_.onSkyline;
    st.horizontalSpeedUu = sandbox_.onSkyline ? sandbox_.skylineSpeedUu : 0.0f;
    st.skylineInputY = sandbox_.onSkyline ? -std::clamp(sandbox_.skylineBrake, 0.0f, 1.0f) : 0.0f;
    st.groundSurface = sandbox_.surface;

    st.rawLeftTrigger = LiveRawL2();
    st.rawRightTrigger = LiveRawR2();
    return st;
}

void LiveControllerSession::StepShowcase(uint64_t nowMs,
                                         bsi_ds::GameStateSnapshot& snap,
                                         std::vector<bsi_ds::GameEvent>& events,
                                         float& outRain,
                                         bsi_ds::ModConfig& activeCfg) {
    using E = bsi_ds::GameEventType;
    using W = bsi_ds::WeaponCategory;
    using V = bsi_ds::VigorCategory;
    using S = bsi_ds::SurfaceMaterial;

    outRain = 0.0f;
    activeCfg = cfg_;
    snap = BuildSandboxSnapshot(nowMs);
    snap.weaponReloading = false;
    snap.weaponZoomed = false;
    snap.weaponFiring = false;
    snap.vigorHolding = false;
    snap.vigorHasEnoughSalts = true;
    snap.onSkyline = false;
    snap.hasShield = true;
    snap.shieldBroken = false;
    snap.shieldRecharging = false;
    snap.health = 100.0f;
    snap.maxHealth = 100.0f;

    const uint64_t elapsed = (nowMs >= showcaseStartMs_) ? (nowMs - showcaseStartMs_) : 0;

    // Same timeline and current synth in both halves. Only simulate V1.0 gains and gait.
    if (showcaseAbCompare_) {
        constexpr uint64_t kTotalAbMs = 12000;
        if (elapsed >= kTotalAbMs) {
            showcaseRunning_ = false;
            showcaseProgress_ = 1.0f;
            showcaseStatus_ = "A/B 对比已完成";
            sandbox_.liveOutputActive = false;
            ResetOutput(false);
            return;
        }
        showcaseProgress_ = static_cast<float>(elapsed) / static_cast<float>(kTotalAbMs);
        const bool isLegacyA = (elapsed < 6000);
        const uint64_t localMs = isLegacyA ? elapsed : (elapsed - 6000);
        snap.weapon = W::Pistol;
        snap.weaponGeneration = isLegacyA ? 901u : 902u;
        snap.maxMagAmmo = 10;
        snap.ammoInMag = 6;
        if (isLegacyA) {
            // Respect the user's caps and disabled layers, including zero gain.
            activeCfg.masterIntensity = std::min(cfg_.masterIntensity, 0.78f);
            activeCfg.weaponTriggerIntensity = std::min(cfg_.weaponTriggerIntensity, 0.85f);
            activeCfg.hapticsIntensity = std::min(cfg_.hapticsIntensity, 0.85f);
            activeCfg.footstepGain = std::min(cfg_.footstepGain, 48);
            showcaseStatus_ = "[A · V1.0 参数模拟] 步行与手枪点射";
        } else {
            if (showcaseChapter_ == 0) {
                showcaseChapter_ = 1;
                showcaseCueStep_ = 0;
                showcaseLastCueMs_ = 0;
            }
            showcaseStatus_ = "[B · V" BSI_VERSION " 当前配置] 步行与手枪点射";
        }
        if (localMs < 3800) {
            if (showcaseLastCueMs_ == 0 || nowMs - showcaseLastCueMs_ >= 470) {
                showcaseLastCueMs_ = nowMs;
                bsi_ds::GameEvent step{E::Footstep, nowMs};
                step.intParam = (showcaseCueStep_++ & 1);
                constexpr float walkSpeed = 240.0f;
                step.param1 = isLegacyA ? 0.08f + 0.14f * (walkSpeed / 340.0f)
                                        : bsi_ds::FootstepAtSpeed(walkSpeed).strength;
                step.param2 = 1.0f;
                step.surface = isLegacyA ? S::Default : ((showcaseCueStep_ % 4 < 2) ? S::Wood : S::Metal);
                events.push_back(step);
            }
        } else if (localMs >= 4200 && localMs < 5600) {
            if (nowMs - showcaseLastCueMs_ >= 420) {
                showcaseLastCueMs_ = nowMs;
                bsi_ds::GameEvent shot{E::WeaponFired, nowMs, W::Pistol};
                shot.weaponGeneration = snap.weaponGeneration;
                shot.param3 = 0.60f;
                events.push_back(shot);
            }
        }
        return;
    }

    // Standard 45-second showcase (or single-chapter replay)
    const uint64_t spanStart = (showcaseSingleChapter_ >= 0) ? kChapters[showcaseSingleChapter_].startMs : 0;
    const uint64_t spanEnd = (showcaseSingleChapter_ >= 0) ? kChapters[showcaseSingleChapter_].endMs : 45000;
    const uint64_t totalDur = std::max<uint64_t>(1000, spanEnd - spanStart);
    if (elapsed >= totalDur) {
        showcaseRunning_ = false;
        showcaseProgress_ = 1.0f;
        showcaseStatus_ = "手感演示已完成并自动复位";
        sandbox_.liveOutputActive = false;
        ResetOutput(false);
        return;
    }
    const uint64_t t = spanStart + elapsed;
    showcaseProgress_ = static_cast<float>(elapsed) / static_cast<float>(totalDur);

    int ch = 0;
    for (int i = 0; i < kShowcaseChapterCount; ++i) {
        if (t >= kChapters[i].startMs && t < kChapters[i].endMs) { ch = i; break; }
    }
    if (ch != showcaseChapter_) {
        showcaseChapter_ = ch;
        showcaseCueStep_ = 0;
        showcaseLastCueMs_ = 0;
    }
    showcaseStatus_ = ShowcaseChapterLabel(ch);

    switch (ch) {
        case 0: {
            // 0-9s: Footsteps across 5 surfaces (Stone -> Wood -> Metal -> Water -> Gravel) + Jump & Landing
            const uint64_t rel = t - kChapters[0].startMs;
            const S mats[5] = {S::Stone, S::Wood, S::Metal, S::Water, S::Gravel};
            if (rel < 7400) {
                const int seg = std::clamp<int>(static_cast<int>(rel / 1480), 0, 4);
                const float speed = (rel < 1480) ? 160.0f : (rel < 4440 ? 240.0f : 560.0f);
                const uint64_t stepGap = (speed > 400.0f) ? 310 : 480;
                snap.groundSurface = mats[seg];
                if (showcaseLastCueMs_ == 0 || nowMs - showcaseLastCueMs_ >= stepGap) {
                    showcaseLastCueMs_ = nowMs;
                    bsi_ds::GameEvent ev{E::Footstep, nowMs};
                    ev.intParam = (showcaseCueStep_++ & 1);
                    ev.param1 = bsi_ds::FootstepAtSpeed(speed).strength;
                    ev.param2 = 1.0f;
                    ev.surface = mats[seg];
                    events.push_back(ev);
                }
            } else if (rel >= 7600 && showcaseCueStep_ < 100) {
                showcaseCueStep_ = 100;
                events.push_back({E::JumpTakeoff, nowMs});
            } else if (rel >= 8250 && showcaseCueStep_ < 101) {
                showcaseCueStep_ = 101;
                bsi_ds::GameEvent land{E::GroundLanding, nowMs};
                land.param1 = 0.72f;
                land.surface = S::Metal;
                events.push_back(land);
            }
            break;
        }
        case 1: {
            // 9-14s: Procedural rain + subtle low ambient swell
            const uint64_t rel = t - kChapters[1].startMs;
            const float env = (rel < 1000) ? (rel / 1000.0f) : (rel > 4000 ? (5000 - rel) / 1000.0f : 1.0f);
            outRain = std::clamp(env * 0.90f, 0.0f, 1.0f);
            if (rel >= 2200 && showcaseCueStep_ == 0) {
                showcaseCueStep_ = 1;
                bsi_ds::GameEvent amb{E::VanillaRumbleAmbient, nowMs};
                amb.param1 = 0.55f;
                amb.param2 = 0.25f;
                events.push_back(amb);
            }
            break;
        }
        case 2: {
            // 14-23s: Pistol (normal -> low-ammo -> last round -> empty click -> reload) -> Shotgun -> MachineGun burst
            const uint64_t rel = t - kChapters[2].startMs;
            if (rel < 4400) {
                snap.weapon = W::Pistol;
                snap.weaponGeneration = 101;
                snap.maxMagAmmo = 10;
                snap.ammoInMag = 0;
                if (rel < 2200) {
                    if (showcaseCueStep_ < 4 && (!showcaseLastCueMs_ || nowMs - showcaseLastCueMs_ >= 480)) {
                        showcaseLastCueMs_ = nowMs;
                        const int remaining = 4 - ++showcaseCueStep_;
                        bsi_ds::GameEvent ev{E::WeaponFired, nowMs, W::Pistol};
                        ev.weaponGeneration = snap.weaponGeneration;
                        ev.param3 = remaining / static_cast<float>(snap.maxMagAmmo);
                        ev.intParam = remaining == 0 ? 2 : (remaining == 1 ? 1 : 0);
                        events.push_back(ev);
                    }
                    snap.ammoInMag = 4 - showcaseCueStep_;
                } else if (rel < 2850) {
                    if (showcaseCueStep_ < 10) {
                        showcaseCueStep_ = 10;
                        events.push_back({E::WeaponDryFire, nowMs, W::Pistol});
                    }
                } else {
                    snap.weaponReloading = (rel < 4100);
                    if (rel >= 3450) snap.ammoInMag = snap.maxMagAmmo;
                    if (showcaseCueStep_ < 11) {
                        showcaseCueStep_ = 11;
                        bsi_ds::GameEvent ev{E::ReloadStart, nowMs, W::Pistol};
                        ev.intParam = 1;
                        events.push_back(ev);
                    } else if (rel >= 3450 && showcaseCueStep_ < 12) {
                        showcaseCueStep_ = 12;
                        bsi_ds::GameEvent ev{E::ReloadAmmoInsert, nowMs, W::Pistol};
                        ev.intParam = 1;
                        events.push_back(ev);
                    } else if (rel >= 4100 && showcaseCueStep_ < 13) {
                        showcaseCueStep_ = 13;
                        bsi_ds::GameEvent ev{E::ReloadEnd, nowMs, W::Pistol};
                        ev.intParam = 1;
                        events.push_back(ev);
                    }
                }
            } else if (rel < 6400) {
                snap.weapon = W::Shotgun;
                snap.weaponGeneration = 102;
                snap.maxMagAmmo = 4;
                snap.ammoInMag = 3;
                if (rel >= 4700 && showcaseCueStep_ < 20) {
                    showcaseCueStep_ = 20;
                    bsi_ds::GameEvent ev{E::WeaponFired, nowMs, W::Shotgun};
                    ev.weaponGeneration = 102;
                    events.push_back(ev);
                } else if (rel >= 5650 && showcaseCueStep_ < 21) {
                    showcaseCueStep_ = 21;
                    bsi_ds::GameEvent ev{E::WeaponFired, nowMs, W::Shotgun};
                    ev.weaponGeneration = 102;
                    events.push_back(ev);
                }
            } else {
                snap.weapon = W::MachineGun;
                snap.weaponGeneration = 103;
                snap.maxMagAmmo = 35;
                snap.ammoInMag = 24;
                snap.weaponFiring = (rel < 8400);
                if (snap.weaponFiring && (showcaseLastCueMs_ == 0 || nowMs - showcaseLastCueMs_ >= 100)) {
                    showcaseLastCueMs_ = nowMs;
                    bsi_ds::GameEvent ev{E::WeaponFired, nowMs, W::MachineGun};
                    ev.weaponGeneration = 103;
                    events.push_back(ev);
                }
            }
            break;
        }
        case 3: {
            // 23-30s: Left-hand Vigors (Shock Jockey -> Devil's Kiss charge + Trap Armed -> Salts Ready)
            const uint64_t rel = t - kChapters[3].startMs;
            if (rel < 2400) {
                snap.vigor = V::ShockJockey;
                if (rel >= 400 && showcaseCueStep_ < 1) {
                    showcaseCueStep_ = 1;
                    bsi_ds::GameEvent ev{E::VigorCast, nowMs};
                    ev.vigor = V::ShockJockey;
                    events.push_back(ev);
                }
            } else if (rel < 5600) {
                snap.vigor = V::DevilsKiss;
                snap.vigorHolding = (rel < 4600);
                snap.vigorHoldSeconds = std::clamp(static_cast<float>(rel - 2400) / 1000.0f, 0.0f, 2.2f);
                snap.vigorPreloadLevel = (rel >= 3500 && rel < 4600) ? 1 : 0;
                if (rel >= 3500 && showcaseCueStep_ < 2) {
                    showcaseCueStep_ = 2;
                    bsi_ds::GameEvent ev{E::VigorTrapArmed, nowMs};
                    ev.vigor = V::DevilsKiss;
                    events.push_back(ev);
                } else if (rel >= 4600 && showcaseCueStep_ < 3) {
                    showcaseCueStep_ = 3;
                    bsi_ds::GameEvent ev{E::VigorCast, nowMs};
                    ev.vigor = V::DevilsKiss;
                    ev.intParam = 1;
                    events.push_back(ev);
                }
            } else {
                snap.vigor = V::Undertow;
                if (rel >= 5900 && showcaseCueStep_ < 4) {
                    showcaseCueStep_ = 4;
                    bsi_ds::GameEvent ev{E::SaltsReady, nowMs};
                    ev.vigor = V::Undertow;
                    events.push_back(ev);
                }
            }
            break;
        }
        case 4: {
            // 30-35s: Melee swing -> hit -> Sky-Line attach -> cruise & brake -> detach
            const uint64_t rel = t - kChapters[4].startMs;
            if (rel >= 200 && showcaseCueStep_ < 1) {
                showcaseCueStep_ = 1;
                events.push_back({E::MeleeSwing, nowMs});
            } else if (rel >= 650 && showcaseCueStep_ < 2) {
                showcaseCueStep_ = 2;
                events.push_back({E::MeleeHit, nowMs});
            } else if (rel >= 1500 && rel < 4400) {
                snap.onSkyline = true;
                snap.horizontalSpeedUu = (rel < 3000) ? 820.0f : 420.0f;
                snap.skylineInputY = (rel >= 3000) ? -0.85f : 0.3f;
                if (showcaseCueStep_ < 3) {
                    showcaseCueStep_ = 3;
                    events.push_back({E::SkylineAttach, nowMs});
                }
            } else if (rel >= 4400 && showcaseCueStep_ < 4) {
                showcaseCueStep_ = 4;
                events.push_back({E::SkylineDetach, nowMs});
            }
            break;
        }
        case 5: {
            // 35-42s: 360 directional damage (Left -> Right Explosion -> Rear double-beat -> Shield Break) + Run&Gun sidechain
            const uint64_t rel = t - kChapters[5].startMs;
            snap.weapon = W::Pistol;
            snap.weaponGeneration = 104;
            if (rel >= 250 && showcaseCueStep_ < 1) {
                showcaseCueStep_ = 1;
                bsi_ds::GameEvent ev{E::DamageTaken, nowMs};
                ev.param1 = 0.45f;
                ev.damageKind = bsi_ds::DamageKind::Bullet;
                ev.dirX = -1.0f;
                ev.dirY = 0.0f;
                events.push_back(ev);
            } else if (rel >= 1450 && showcaseCueStep_ < 2) {
                showcaseCueStep_ = 2;
                bsi_ds::GameEvent ev{E::DamageTaken, nowMs};
                ev.param1 = 0.80f;
                ev.damageKind = bsi_ds::DamageKind::Explosion;
                ev.dirX = 0.90f;
                ev.dirY = 0.25f;
                events.push_back(ev);
            } else if (rel >= 2800 && showcaseCueStep_ < 3) {
                showcaseCueStep_ = 3;
                bsi_ds::GameEvent ev{E::DamageTaken, nowMs};
                ev.param1 = 0.55f;
                ev.damageKind = bsi_ds::DamageKind::Melee;
                ev.dirX = 0.0f;
                ev.dirY = -1.0f; // Rear double-beat warning!
                events.push_back(ev);
            } else if (rel >= 4000 && showcaseCueStep_ < 4) {
                showcaseCueStep_ = 4;
                snap.shieldBroken = true;
                events.push_back({E::ShieldBreak, nowMs});
            } else if (rel >= 5000) {
                // Concurrent sprinting + shooting demonstrates per-hand sidechain ducking!
                if (nowMs - showcaseLastCueMs_ >= 340) {
                    showcaseLastCueMs_ = nowMs;
                    bsi_ds::GameEvent step{E::Footstep, nowMs};
                    step.intParam = 0; // Left grip keeps locomotion alive!
                    step.param1 = bsi_ds::FootstepAtSpeed(580.0f).strength;
                    step.param2 = 1.0f;
                    step.surface = S::Metal;
                    events.push_back(step);
                    bsi_ds::GameEvent shot{E::WeaponFired, nowMs, W::Pistol};
                    shot.weaponGeneration = 104;
                    events.push_back(shot);
                }
            }
            break;
        }
        case 6:
        default:
            // 42-45s: Gentle shield recharge shimmer & clean finish
            snap.shieldRecharging = true;
            if (showcaseCueStep_ == 0) {
                showcaseCueStep_ = 1;
                events.push_back({E::ShieldRechargeStart, nowMs});
            }
            break;
    }
}

void LiveControllerSession::Tick(uint64_t nowMs, bool gameRunning, uint32_t gamePid) {
    std::lock_guard<std::mutex> lock(outputMutex_);
    if (!initialized_) return;
    if (launchWait_.Pending(gameRunning, nowMs)) return;
    if (liveExpired_) CancelPreviewLocked();

    if (gameRunning) {
        if (!yieldedToGame_) {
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
        if (routeBound_ && !bsi_ds::SameInputDevice(binding_, caps.binding)) {
            CancelPreviewLocked();
            // The I/O thread already retired the previous route. Do not send
            // the old session's reset or preview to the replacement device.
            output_ = {};
            prevLiveOutputActive_ = false;
            engine_->ResetState();
        }
        binding_ = caps.binding;
        routeBound_ = !binding_.hidPath.empty() || io.Connected();
        inputBridge_->SetBinding(binding_);
        audioHaptics_->SetBinding(binding_);
    }
    if (reconnected) engine_->OutputChanged();
    if (output_.Expired(bsi_ds::FeedbackNowMs())) {
        if (output_.live) CancelPreviewLocked();
        ResetOutput(false);
    }

    // Track sandbox weapon switch so mag capacity & generation mirror live gameplay
    if (sandbox_.weapon != lastSandboxWeapon_) {
        lastSandboxWeapon_ = sandbox_.weapon;
        sandboxAmmoInMag_ = RealisticMagCapacity(sandbox_.weapon);
        ++sandboxWeaponGen_;
    }

    bsi_ds::GameStateSnapshot snap = BuildSandboxSnapshot(nowMs);
    bsi_ds::ModConfig activeCfg = cfg_;
    float rainMix = std::clamp(sandbox_.rainLevel, 0.0f, 1.0f);

    if (showcaseRunning_) {
        StepShowcase(nowMs, snap, pendingEvents_, rainMix, activeCfg);
        if (!showcaseRunning_) return;
    } else {
        // Compute static preview curves ONLY when live output is off (when live is ON, engine_ owns real curves!)
        if (!sandbox_.liveOutputActive) {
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
        }

        // Synthesize realistic-cadence fire events when "Auto Fire Test" is ON
        if (sandbox_.liveOutputActive && sandbox_.weaponAutoFiring && !sandbox_.weaponEmptyMag && !sandbox_.weaponReloading) {
            const uint64_t intervalMs = RealisticFireIntervalMs(sandbox_.weapon);
            if (nowMs - lastAutoFireShotMs_ >= intervalMs) {
                lastAutoFireShotMs_ = nowMs;
                QueueTestEvent(bsi_ds::GameEventType::WeaponFired);
            }
        }
    }

    if (!cfg_.enabled) {
        showcaseRunning_ = false;
        sandbox_.liveOutputActive = false;
        pendingEvents_.clear();
    }
    const bool live = sandbox_.liveOutputActive || showcaseRunning_;
    if (!live && prevLiveOutputActive_) ResetOutput(false);
    if (live && !prevLiveOutputActive_) {
        if (engine_) engine_->ResetState();
        forceSync_ = true;
    }
    prevLiveOutputActive_ = live;
    if (live && output_.live) ArmOutput(true, false);

    const bool hasOneShot = !pendingEvents_.empty();
    if (!live && !hasOneShot) return;

    if (!hasOneShot && (nowMs - lastSandboxTickMs_ < 16) && !reconnected && !forceSync_) {
        return;
    }
    lastSandboxTickMs_ = nowMs;

    for (auto& ev : pendingEvents_) {
        ev.timestampMs = nowMs;
    }

    const auto state = live ? snap : PulseSnapshot(snap);
    const bool menuPreview = std::any_of(pendingEvents_.begin(), pendingEvents_.end(),
        [](const auto& event) { return bsi_ds::IsNavigation(event.type); });
    const auto mode = menuPreview ? bsi_ds::immersion::Mode::Menu : bsi_ds::immersion::Mode::Gameplay;
    pipeline_.Prepare(pendingEvents_, activeCfg, mode, nowMs, live ? rainMix : 0.0f);
    caps.usesDirectAudioHaptics = pipeline_.Submit(*audioHaptics_, state, activeCfg, nowMs, reconnected);
    if (caps.usesDirectAudioHaptics) {
        caps.supportsHdHaptics = true;
        ArmOutput(live, false);
    }
    if (caps.usesDirectAudioHaptics != audioWasActive_) forceSync_ = true;
    audioWasActive_ = caps.usesDirectAudioHaptics;

    bsi_ds::ControllerOutputFrame frame{};
    const bool wantSync = reconnected || forceSync_;
    forceSync_ = false;

    if (engine_) {
        engine_->UpdateConfig(activeCfg);
    }
    if (engine_ && engine_->Tick(state, pendingEvents_, nowMs, wantSync, caps, frame)) {
        if (!live) {
            frame = PulseOnly(frame);
        } else if (!showcaseRunning_ && sandbox_.customLightbar && activeCfg.enableLightbar) {
            frame.hasLightbar = true;
            frame.lightbar.r = static_cast<uint8_t>(std::clamp(sandbox_.customLightbarRgb[0] * 255.0f, 0.0f, 255.0f));
            frame.lightbar.g = static_cast<uint8_t>(std::clamp(sandbox_.customLightbarRgb[1] * 255.0f, 0.0f, 255.0f));
            frame.lightbar.b = static_cast<uint8_t>(std::clamp(sandbox_.customLightbarRgb[2] * 255.0f, 0.0f, 255.0f));
            frame.lightbar.brightness = static_cast<uint8_t>(std::clamp(activeCfg.lightbarBrightness, 0, 255));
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

uint8_t LiveControllerSession::OfflineAudioVolumePercent() const {
    return audioHaptics_ ? audioHaptics_->EndpointVolumePercent() : 255;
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
    td.outputConfirmed = io.confirmed && io.Responsive(bsi_ds::FeedbackNowMs());
    td.usesDirectAudioHaptics = OfflineAudioActive();
    td.audioEndpointVolume = OfflineAudioVolumePercent();
    td.audioEndpointMuted = OfflineAudioMuted() ? 1 : 0;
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
        case bsi_ds::TriggerEffectMode::Machine: return "双频机械脉冲 (Machine)";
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
        case bsi_ds::GameEventType::JumpTakeoff: return "起跳蹬地";
        case bsi_ds::GameEventType::SaltsReady: return "盐值就绪";
        case bsi_ds::GameEventType::VigorTrapArmed: return "异能陷阱就绪";
        default: return "事件";
    }
}

const char* ShowcaseChapterLabel(int chapter) {
    switch (chapter) {
        case 0: return "1/7 脚步层次与 5 种材质（石/木/铁/水/碎石）";
        case 1: return "2/7 程序化雨滴与环境氛围";
        case 2: return "3/7 枪械差异 · 低弹药提示 · 空仓与换弹";
        case 3: return "4/7 左手异能蓄力 · 陷阱就绪 · 灯条联动";
        case 4: return "5/7 天钩近战命中 · 天轨滑行与刹车";
        case 5: return "6/7 360° 方向受击 · 破盾 · 跑打分握把混音";
        case 6: return "7/7 护盾充能与平滑复位";
        default: return "手感演示";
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
            const int s = std::clamp(cmd.params[0], 0, 8);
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
            const int s = std::clamp(cmd.params[0], 0, 8);
            const int e = std::clamp(cmd.params[1], s + 1, 9);
            const float f = static_cast<float>(std::clamp(cmd.params[2], 0, 8));
            const float snap = static_cast<float>(std::clamp(cmd.params[3], 0, 8));
            for (int i = s; i < e; ++i) outZones[i] = f;
            outZones[e] = std::max(f, snap);
            break;
        }
        case bsi_ds::TriggerEffectMode::Machine: {
            const int s = std::clamp(cmd.params[0], 0, 8);
            const int e = std::clamp(cmd.params[1], s + 1, 9);
            const float a = static_cast<float>(std::clamp(cmd.params[2], 0, 7));
            const float b = static_cast<float>(std::clamp(cmd.params[3], 0, 7));
            for (int i = s; i <= e; ++i) outZones[i] = ((i - s) % 2 == 0) ? a : b;
            break;
        }
    }
}

} // namespace bsi_gui
