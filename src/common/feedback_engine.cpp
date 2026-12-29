#include "common/feedback_engine.h"
#include "common/weapon_catalog.h"

#include <algorithm>
#include <cmath>

namespace bsi_ds {
namespace {

constexpr uint64_t kMinHapticIntervalMs = 24;   // Safely respects DSX v3's 20ms rate limit
constexpr uint64_t kMinLightbarAnimIntervalMs = 55; // ~18 Hz smooth LED breathing without flooding DSX/BT
constexpr uint64_t kAmbientDedupWindowMs = 180; // Prevents double-stacking vanilla rumble with our events
constexpr uint64_t kHeartbeatIntervalMs = 4500; // Keeps DSX's 60s override lease alive cleanly

uint64_t AutoFireWindowMs(WeaponCategory cat) {
    switch (cat) {
        case WeaponCategory::CrankGun:   return 280; // covers rotary spin-up cadence without mode chatter
        case WeaponCategory::Repeater:   return 160;
        case WeaponCategory::MachineGun:
        case WeaponCategory::RadarRange:
        default:                         return 200;
    }
}

uint8_t LerpU8(uint8_t a, uint8_t b, float t) {
    t = std::clamp(t, 0.0f, 1.0f);
    const float v = static_cast<float>(a) + (static_cast<float>(b) - static_cast<float>(a)) * t;
    return static_cast<uint8_t>(std::clamp(static_cast<int>(std::lround(v)), 0, 255));
}

} // namespace

FeedbackEngine::FeedbackEngine(const ModConfig& cfg) : cfg_(cfg) {}

void FeedbackEngine::UpdateConfig(const ModConfig& cfg) {
    if (cfg != cfg_) deferred_ = {};
    cfg_ = cfg;
}

void FeedbackEngine::ResetState() {
    wasSuspended_ = true;
    initialized_ = false;
    lastLeftTrigger_ = TriggerCommand::MakeOff();
    lastRightTrigger_ = TriggerCommand::MakeOff();
    lastLightbar_ = LightbarCommand{};
    lastPlayerLed_ = -1;
    lightbarWasActive_ = false;
    audioRoutingActive_ = false;
    lastHapticSentMs_ = 0;
    lastLightbarSentMs_ = 0;
    lastHeartbeatMs_ = 0;
    ClearCombatState();
}

void FeedbackEngine::ClearCombatState() {
    deferred_ = {};
    activeWeapon_ = WeaponCategory::None;
    weaponGeneration_ = firingGeneration_ = 0;
    playerGeneration_ = 0;
    lastWeaponShotMs_ = 0;
    sawTriggerHeldSinceShot_ = false;
    recoilKickUntilMs_ = 0;
    lastGameHapticMs_ = 0;
    activeHapticUntilMs_ = 0;
    activeHapticPriority_ = 0;
    shieldBreakFlashUntilMs_ = 0;
    damageFlashUntilMs_ = 0;
    lastContinuousHapticMs_ = 0;
}

LightbarCommand FeedbackEngine::ComputeLightbar(const GameStateSnapshot& st, uint64_t nowMs) const {
    LightbarCommand lb;
    if (cfg_.lightbarBrightness <= 0) {
        lb.r = 0;
        lb.g = 0;
        lb.b = 0;
        lb.brightness = 0;
        return lb;
    }
    lb.brightness = static_cast<uint8_t>(std::clamp(cfg_.lightbarBrightness, 0, 255));

    // Flash priority 1: Shield break crisp white-cyan shock flash
    if (nowMs < shieldBreakFlashUntilMs_) {
        lb.r = 185;
        lb.g = 235;
        lb.b = 255;
        lb.brightness = static_cast<uint8_t>(std::min(255, cfg_.lightbarBrightness + 65));
        return lb;
    }
    // Flash priority 2: Incoming health damage crimson flash
    if (nowMs < damageFlashUntilMs_) {
        lb.r = 255;
        lb.g = 24;
        lb.b = 24;
        lb.brightness = static_cast<uint8_t>(std::min(255, cfg_.lightbarBrightness + 55));
        return lb;
    }

    const float hpFrac = (st.maxHealth > 1.0f)
        ? std::clamp(st.health / st.maxHealth, 0.0f, 1.0f)
        : 1.0f;

    // Low health gentle breathing red warning (< 28% HP)
    if (st.playerAlive && hpFrac < 0.28f) {
        const double phase = static_cast<double>(nowMs % 1400) / 1400.0 * 6.28318530718;
        const float wave = 0.55f + 0.45f * static_cast<float>(std::sin(phase));
        lb.r = 255;
        lb.g = static_cast<uint8_t>(std::lround(18.0f * (1.0f - wave)));
        lb.b = 14;
        lb.brightness = static_cast<uint8_t>(
            std::clamp(static_cast<int>(std::lround(static_cast<float>(cfg_.lightbarBrightness) * (0.45f + 0.70f * wave))), 35, 235));
        return lb;
    }

    // Base color from currently equipped Vigor (or Columbia sky blue if no vigor yet)
    RgbColor base = VigorThemeColor(st.vigor);

    // Subtle shield tint: when shield is broken, warm amber shift; when shield is intact, cool crisp clarity
    if (st.hasShield && st.shieldBroken) {
        base.r = LerpU8(base.r, 255, 0.35f);
        base.g = LerpU8(base.g, 130, 0.30f);
        base.b = LerpU8(base.b, 30, 0.35f);
    }

    // Moderate health loss (< 60% HP): gently blend toward warm warning red
    if (hpFrac < 0.60f) {
        const float warnT = std::clamp((0.60f - hpFrac) / 0.32f, 0.0f, 0.72f);
        base.r = LerpU8(base.r, 240, warnT);
        base.g = LerpU8(base.g, 45, warnT);
        base.b = LerpU8(base.b, 30, warnT);
    }

    // Slight brighten while holding/charging vigor
    if (st.vigorHolding && st.vigorHasEnoughSalts) {
        const float boost = 0.25f * std::clamp(st.vigorHoldSeconds, 0.0f, 1.0f);
        base.r = LerpU8(base.r, 255, boost);
        base.g = LerpU8(base.g, 255, boost);
        base.b = LerpU8(base.b, 255, boost);
    }

    lb.r = base.r;
    lb.g = base.g;
    lb.b = base.b;
    return lb;
}

int FeedbackEngine::ComputePlayerLed(const GameStateSnapshot& st) const {
    if (!st.inGameplay || !st.playerAlive) return 5; // AllOff
    const float hpFrac = (st.maxHealth > 1.0f) ? std::clamp(st.health / st.maxHealth, 0.0f, 1.0f) : 1.0f;
    if (hpFrac < 0.25f) return 0; // 1 LED
    if (st.hasShield && !st.shieldBroken) return 4; // 5 LEDs (shield up)
    return 2; // 3 LEDs (normal)
}

bool FeedbackEngine::Tick(const GameStateSnapshot& st,
                          const std::vector<GameEvent>& events,
                          uint64_t nowMs,
                          bool forceSync,
                          const BackendCapabilities& caps,
                          ControllerOutputFrame& outFrame) {
    outFrame = ControllerOutputFrame{};

    if (!cfg_.enabled) {
        if (!wasSuspended_) {
            ClearCombatState();
            wasSuspended_ = true;
            outFrame.resetToUserProfile = true;
            return true;
        }
        return false;
    }

    // Pause / Menu / Loading / Cutscene / Dead -> restore triggers & stop haptics cleanly
    const bool suspended = !st.inGameplay || st.paused || st.inMenu || st.inLoading ||
                           st.inCinematic || st.inputLocked || !st.playerAlive;
    if (suspended) {
        if (!wasSuspended_ || forceSync) {
            ClearCombatState();
            wasSuspended_ = true;
            lastLeftTrigger_ = TriggerCommand::MakeOff();
            lastRightTrigger_ = TriggerCommand::MakeOff();
            audioRoutingActive_ = false;
            outFrame.resetToUserProfile = true;
            outFrame.hasLeftTrigger = true;
            outFrame.leftTrigger = lastLeftTrigger_;
            outFrame.hasRightTrigger = true;
            outFrame.rightTrigger = lastRightTrigger_;
            outFrame.stopHaptics = true;
            return true;
        }
        return false;
    }

    if (playerGeneration_ != st.playerGeneration) {
        ClearCombatState();
        playerGeneration_ = st.playerGeneration;
        initialized_ = false;
    }
    const bool switched = st.weapon != activeWeapon_ || st.weaponGeneration != weaponGeneration_;
    // A real shot can arrive before the next 100 Hz snapshot. Keep that new
    // weapon's window until it is sampled, but never apply it to the old R2.
    const bool awaitingWeapon = firingGeneration_ > st.weaponGeneration;
    if (!awaitingWeapon && (st.weaponReloading ||
        (switched && (!firingGeneration_ || firingGeneration_ != st.weaponGeneration)))) {
        firingGeneration_ = 0;
        lastWeaponShotMs_ = recoilKickUntilMs_ = 0;
        sawTriggerHeldSinceShot_ = false;
    }
    activeWeapon_ = st.weapon;
    weaponGeneration_ = st.weaponGeneration;

    const bool resumingFromSuspend = wasSuspended_;
    wasSuspended_ = false;
    const bool needFullSync = forceSync || resumingFromSuspend || !initialized_;
    initialized_ = true;

    bool anyChange = false;
    auto scaleH = [&](int v) { return cfg_.scaleHapticIntensity(v); };

    // 1. Process discrete real-time game events
    HapticPulseCommand bestHaptic{};
    bool hasBestHaptic = false;
    uint64_t bestEventMs = 0;
    auto consider = [&](const HapticPulseCommand& cand, uint64_t sourceMs = 0) {
        if (cand.hdIntensity <= 0 && cand.largeMotorLeft <= 0 && cand.smallMotorRight <= 0) return;
        if (!hasBestHaptic || cand.priority > bestHaptic.priority ||
            (cand.priority == bestHaptic.priority && cand.hdIntensity > bestHaptic.hdIntensity)) {
            bestHaptic = cand;
            bestEventMs = sourceMs;
            hasBestHaptic = true;
        }
    };
    // Only a preempting critical pulse may survive the protocol's minimum interval.
    // Never defer a bullet, a repeating texture or a pulse for a different route.
    if (!caps.usesDirectAudioHaptics && cfg_.enableHaptics &&
        deferred_.expiresMs && nowMs <= deferred_.expiresMs)
        consider(deferred_.pulse, deferred_.sourceMs);
    deferred_ = {};

    for (const GameEvent& ev : events) {
        switch (ev.type) {
            case GameEventType::WeaponFired: {
                lastGameHapticMs_ = nowMs;
                if (!ev.weaponGeneration || ev.weaponGeneration >= st.weaponGeneration) {
                    const auto owner = ev.weaponGeneration ? ev.weaponGeneration : st.weaponGeneration;
                    if (owner != firingGeneration_) recoilKickUntilMs_ = 0;
                    firingGeneration_ = owner;
                    lastWeaponShotMs_ = (ev.timestampMs != 0 && ev.timestampMs <= nowMs) ? ev.timestampMs : nowMs;
                    sawTriggerHeldSinceShot_ = (st.rawRightTrigger >= 40);
                    // Brief recoil kickback window for heavy weapons (~1.7 full cycles at 18 Hz)
                    if (ev.weapon == WeaponCategory::Shotgun || ev.weapon == WeaponCategory::Heater ||
                        ev.weapon == WeaponCategory::RPG || ev.weapon == WeaponCategory::VolleyGun ||
                        ev.weapon == WeaponCategory::HailFire || ev.weapon == WeaponCategory::HandCannon ||
                        ev.weapon == WeaponCategory::SniperRifle) {
                        recoilKickUntilMs_ = nowMs + 95;
                    }
                }
                if (cfg_.enableHaptics) {
                    consider(BuildWeaponShotHaptic(ev.weapon, cfg_), ev.timestampMs);
                }
                break;
            }
            case GameEventType::WeaponDryFire: {
                lastGameHapticMs_ = nowMs;
                if (cfg_.enableHaptics) {
                    HapticPulseCommand c;
                    c.useHdPreset = true;
                    c.waveform = HapticWaveform::Square;
                    c.frequencyHz = 380;
                    c.hdIntensity = scaleH(72);
                    c.largeMotorLeft = 0;
                    c.smallMotorRight = scaleH(85);
                    c.durationMs = 32;
                    c.priority = 42;
                    consider(c, ev.timestampMs);
                }
                break;
            }
            case GameEventType::ReloadStart: {
                if (!ev.weaponGeneration || ev.weaponGeneration == firingGeneration_) {
                    recoilKickUntilMs_ = 0;
                    lastWeaponShotMs_ = 0;
                    sawTriggerHeldSinceShot_ = false;
                }
                if (cfg_.enableHaptics) {
                    HapticPulseCommand c;
                    c.useHdPreset = true;
                    c.waveform = HapticWaveform::Triangle;
                    c.frequencyHz = 230;
                    c.hdIntensity = scaleH(62);
                    c.largeMotorLeft = scaleH(35);
                    c.smallMotorRight = scaleH(70);
                    c.durationMs = 45;
                    c.priority = 38;
                    consider(c, ev.timestampMs);
                }
                break;
            }
            case GameEventType::ReloadAmmoInsert: {
                lastGameHapticMs_ = nowMs;
                if (cfg_.enableHaptics) {
                    HapticPulseCommand c;
                    c.useHdPreset = true;
                    c.waveform = HapticWaveform::Square;
                    c.frequencyHz = 260;
                    c.hdIntensity = scaleH(95);
                    c.largeMotorLeft = scaleH(55);
                    c.smallMotorRight = scaleH(110);
                    c.durationMs = 52;
                    c.priority = 52;
                    consider(c, ev.timestampMs);
                }
                break;
            }
            case GameEventType::ReloadEnd: {
                if (cfg_.enableHaptics) {
                    HapticPulseCommand c;
                    c.useHdPreset = true;
                    c.waveform = HapticWaveform::Triangle;
                    c.frequencyHz = 195;
                    c.hdIntensity = scaleH(80);
                    c.largeMotorLeft = scaleH(50);
                    c.smallMotorRight = scaleH(95);
                    c.durationMs = 48;
                    c.priority = 44;
                    consider(c, ev.timestampMs);
                }
                break;
            }
            case GameEventType::VigorCast: {
                lastGameHapticMs_ = nowMs;
                if (cfg_.enableHaptics) {
                    const bool isTrapOrRelease = (ev.intParam != 0);
                    consider(BuildVigorCastHaptic(ev.vigor, isTrapOrRelease, cfg_), ev.timestampMs);
                }
                break;
            }
            case GameEventType::VigorNoSalts: {
                if (cfg_.enableHaptics) {
                    HapticPulseCommand c;
                    c.useHdPreset = true;
                    c.waveform = HapticWaveform::Sine;
                    c.frequencyHz = 70;
                    c.hdIntensity = scaleH(55);
                    c.largeMotorLeft = scaleH(65);
                    c.smallMotorRight = 0;
                    c.durationMs = 55;
                    c.priority = 36;
                    consider(c, ev.timestampMs);
                }
                break;
            }
            case GameEventType::VigorShieldRelease: {
                lastGameHapticMs_ = nowMs;
                if (cfg_.enableHaptics) {
                    consider(BuildVigorCastHaptic(VigorCategory::ReturnToSender, true, cfg_), ev.timestampMs);
                }
                break;
            }
            case GameEventType::ShieldBreak: {
                lastGameHapticMs_ = nowMs;
                shieldBreakFlashUntilMs_ = nowMs + 320;
                if (cfg_.enableHaptics) {
                    HapticPulseCommand c;
                    c.useHdPreset = true;
                    c.waveform = HapticWaveform::WhiteNoise;
                    c.frequencyHz = 270;
                    c.hdIntensity = scaleH(245);
                    c.largeMotorLeft = scaleH(230);
                    c.smallMotorRight = scaleH(250);
                    c.durationMs = 230;
                    c.priority = 100;
                    consider(c, ev.timestampMs);
                }
                break;
            }
            case GameEventType::ShieldAbsorb: {
                lastGameHapticMs_ = nowMs;
                if (cfg_.enableHaptics) {
                    const float frac = std::clamp(ev.param1, 0.1f, 1.0f);
                    HapticPulseCommand c;
                    c.useHdPreset = true;
                    c.waveform = HapticWaveform::Sine;
                    c.frequencyHz = 240;
                    c.hdIntensity = scaleH(static_cast<int>(90.0f + frac * 110.0f));
                    c.largeMotorLeft = scaleH(static_cast<int>(80.0f + frac * 90.0f));
                    c.smallMotorRight = scaleH(static_cast<int>(100.0f + frac * 100.0f));
                    c.durationMs = 95;
                    c.priority = 58;
                    consider(c, ev.timestampMs);
                }
                break;
            }
            case GameEventType::ShieldRechargeStart: {
                if (cfg_.enableHaptics) {
                    HapticPulseCommand c;
                    c.useHdPreset = true;
                    c.waveform = HapticWaveform::Sine;
                    c.frequencyHz = 310;
                    c.hdIntensity = scaleH(70);
                    c.largeMotorLeft = scaleH(35);
                    c.smallMotorRight = scaleH(75);
                    c.durationMs = 130;
                    c.priority = 35;
                    consider(c, ev.timestampMs);
                }
                break;
            }
            case GameEventType::DamageTaken: {
                lastGameHapticMs_ = nowMs;
                const float frac = std::clamp(ev.param1, 0.05f, 1.0f);
                damageFlashUntilMs_ = nowMs + (frac > 0.25f ? 280u : 180u);
                if (cfg_.enableHaptics) {
                    HapticPulseCommand c;
                    c.useHdPreset = true;
                    c.waveform = (frac > 0.25f) ? HapticWaveform::Sawtooth : HapticWaveform::Triangle;
                    c.frequencyHz = (frac > 0.25f) ? 55 : 92;
                    c.hdIntensity = scaleH(static_cast<int>(105.0f + frac * 150.0f));
                    c.largeMotorLeft = scaleH(static_cast<int>(110.0f + frac * 145.0f));
                    c.smallMotorRight = scaleH(static_cast<int>(85.0f + frac * 140.0f));
                    c.durationMs = static_cast<int>(105.0f + frac * 135.0f);
                    c.priority = (frac > 0.25f) ? 92 : 66;
                    consider(c, ev.timestampMs);
                }
                break;
            }
            case GameEventType::MeleeSwing: {
                lastGameHapticMs_ = nowMs;
                if (cfg_.enableHaptics) {
                    HapticPulseCommand c;
                    c.useHdPreset = true;
                    c.waveform = HapticWaveform::Sine;
                    c.frequencyHz = 125;
                    c.hdIntensity = scaleH(85);
                    c.largeMotorLeft = scaleH(95);
                    c.smallMotorRight = scaleH(40);
                    c.durationMs = 75;
                    c.priority = 45;
                    consider(c, ev.timestampMs);
                }
                break;
            }
            case GameEventType::MeleeHit: {
                lastGameHapticMs_ = nowMs;
                if (cfg_.enableHaptics) {
                    HapticPulseCommand c;
                    c.useHdPreset = true;
                    c.waveform = HapticWaveform::Sawtooth;
                    c.frequencyHz = 68;
                    c.hdIntensity = scaleH(225);
                    c.largeMotorLeft = scaleH(225);
                    c.smallMotorRight = scaleH(190);
                    c.durationMs = 155;
                    c.priority = 78;
                    consider(c, ev.timestampMs);
                }
                break;
            }
            case GameEventType::MeleeMiss: {
                if (cfg_.enableHaptics) {
                    HapticPulseCommand c;
                    c.useHdPreset = true;
                    c.waveform = HapticWaveform::Triangle;
                    c.frequencyHz = 150;
                    c.hdIntensity = scaleH(55);
                    c.largeMotorLeft = scaleH(55);
                    c.smallMotorRight = scaleH(25);
                    c.durationMs = 50;
                    c.priority = 48;
                    consider(c, ev.timestampMs);
                }
                break;
            }
            case GameEventType::MeleeExecution: {
                lastGameHapticMs_ = nowMs;
                if (cfg_.enableHaptics) {
                    HapticPulseCommand c;
                    c.useHdPreset = true;
                    c.waveform = HapticWaveform::Sawtooth;
                    c.frequencyHz = 84;
                    c.hdIntensity = scaleH(240);
                    c.largeMotorLeft = scaleH(235);
                    c.smallMotorRight = scaleH(220);
                    c.durationMs = 360;
                    c.priority = 95;
                    consider(c, ev.timestampMs);
                }
                break;
            }
            case GameEventType::SkylineAttach: {
                lastGameHapticMs_ = nowMs;
                if (cfg_.enableHaptics) {
                    HapticPulseCommand c;
                    c.useHdPreset = true;
                    c.waveform = HapticWaveform::Square;
                    c.frequencyHz = 195;
                    c.hdIntensity = scaleH(185);
                    c.largeMotorLeft = scaleH(185);
                    c.smallMotorRight = scaleH(175);
                    c.durationMs = 120;
                    c.priority = 68;
                    consider(c, ev.timestampMs);
                }
                break;
            }
            case GameEventType::SkylineDetach: {
                lastGameHapticMs_ = nowMs;
                if (cfg_.enableHaptics) {
                    HapticPulseCommand c;
                    c.useHdPreset = true;
                    c.waveform = HapticWaveform::Triangle;
                    c.frequencyHz = 160;
                    c.hdIntensity = scaleH(105);
                    c.largeMotorLeft = scaleH(95);
                    c.smallMotorRight = scaleH(85);
                    c.durationMs = 75;
                    c.priority = 54;
                    consider(c, ev.timestampMs);
                }
                break;
            }
            case GameEventType::GroundLanding: {
                lastGameHapticMs_ = nowMs;
                if (cfg_.enableHaptics) {
                    const float impact = std::clamp(ev.param1, 0.15f, 1.0f);
                    HapticPulseCommand c;
                    c.useHdPreset = true;
                    c.waveform = HapticWaveform::Sine;
                    c.frequencyHz = static_cast<int>(65.0f - impact * 25.0f); // 65 -> 40 Hz heavy thud
                    c.hdIntensity = scaleH(static_cast<int>(80.0f + impact * 165.0f));
                    c.largeMotorLeft = scaleH(static_cast<int>(95.0f + impact * 155.0f));
                    c.smallMotorRight = scaleH(static_cast<int>(65.0f + impact * 130.0f));
                    c.durationMs = static_cast<int>(95.0f + impact * 135.0f);
                    c.priority = (impact > 0.65f) ? 75 : 58;
                    consider(c, ev.timestampMs);
                }
                break;
            }
            case GameEventType::MenuNavigate:
            case GameEventType::MenuConfirm:
            case GameEventType::MenuBack:
            case GameEventType::Footstep:
            case GameEventType::Interaction:
            case GameEventType::AmbientStop:
            case GameEventType::VanillaRumbleAmbient:
            case GameEventType::VigorChargeStart:
            case GameEventType::VigorChargeEnd:
            case GameEventType::None:
                break;
        }
    }

    // 1b. Second pass for VanillaRumbleAmbient: NEVER competes with or overrides explicit game events!
    if (!hasBestHaptic && cfg_.enableHaptics && cfg_.translateAmbientRumble &&
        (lastGameHapticMs_ == 0 || (nowMs >= lastGameHapticMs_ && (nowMs - lastGameHapticMs_ >= kAmbientDedupWindowMs)))) {
        for (const GameEvent& ev : events) {
            if (ev.type != GameEventType::VanillaRumbleAmbient) continue;
            const float l = std::clamp(ev.param1, 0.0f, 1.0f);
            const float r = std::clamp(ev.param2, 0.0f, 1.0f);
            const float mag = std::max(l, r);
            if (mag >= 0.14f) {
                HapticPulseCommand c;
                const bool blastLike = (l > 0.55f);
                c.useHdPreset = true;
                c.waveform = blastLike ? HapticWaveform::PinkNoise : HapticWaveform::Sine;
                c.frequencyHz = blastLike ? 46 : 78;
                c.hdIntensity = scaleH(static_cast<int>(mag * 215.0f));
                c.largeMotorLeft = scaleH(static_cast<int>(l * 210.0f));
                c.smallMotorRight = scaleH(static_cast<int>(r * 190.0f));
                c.durationMs = blastLike ? 190 : 120;
                c.priority = blastLike ? 56 : 26;
                consider(c, ev.timestampMs);
            }
        }
    }

    // 2. Continuous background mechanical haptics (Sky-Line rail ride & Vigor hold charge)
    if (cfg_.enableHaptics && !hasBestHaptic && (nowMs - lastContinuousHapticMs_ >= 85)) {
        if (st.onSkyline) {
            const float speedNorm = std::clamp(st.horizontalSpeedUu / 1200.0f, 0.18f, 1.0f);
            HapticPulseCommand c;
            c.useHdPreset = true;
            c.waveform = HapticWaveform::PinkNoise;
            c.frequencyHz = static_cast<int>(95.0f + speedNorm * 135.0f); // metallic rail clatter speeds up!
            c.hdIntensity = scaleH(static_cast<int>(58.0f + speedNorm * 82.0f));
            c.largeMotorLeft = scaleH(static_cast<int>(55.0f + speedNorm * 70.0f));
            c.smallMotorRight = scaleH(static_cast<int>(70.0f + speedNorm * 85.0f));
            c.durationMs = 115;
            c.priority = 24;
            consider(c);
            lastContinuousHapticMs_ = nowMs;
        } else if (st.vigorHolding && st.vigorHasEnoughSalts) {
            const float prog = std::clamp(st.vigorHoldSeconds / 1.2f, 0.15f, 1.0f);
            HapticPulseCommand c;
            c.useHdPreset = true;
            switch (st.vigor) {
                case VigorCategory::ShockJockey:
                    c.waveform = HapticWaveform::Square;
                    c.frequencyHz = 290 + static_cast<int>(prog * 90.0f);
                    break;
                case VigorCategory::DevilsKiss:
                    c.waveform = HapticWaveform::Sawtooth;
                    c.frequencyHz = 68 + static_cast<int>(prog * 55.0f);
                    break;
                case VigorCategory::ReturnToSender:
                    c.waveform = HapticWaveform::Sine;
                    c.frequencyHz = 82;
                    break;
                case VigorCategory::Undertow:
                    c.waveform = HapticWaveform::Triangle;
                    c.frequencyHz = 74 + static_cast<int>(prog * 40.0f);
                    break;
                default:
                    c.waveform = HapticWaveform::Sine;
                    c.frequencyHz = 95 + static_cast<int>(prog * 60.0f);
                    break;
            }
            c.hdIntensity = scaleH(static_cast<int>(45.0f + prog * 75.0f));
            c.largeMotorLeft = scaleH(static_cast<int>(55.0f + prog * 80.0f));
            c.smallMotorRight = scaleH(static_cast<int>(20.0f + prog * 35.0f));
            c.durationMs = 115;
            c.priority = 22;
            consider(c);
            lastContinuousHapticMs_ = nowMs;
        }
    }

    // Apply haptic selection with rate-limit & priority preemption.
    // When native USB 4-ch WASAPI voice-coil mixer owns HD haptics (caps.usesDirectAudioHaptics),
    // skip emitting DSX Type 9/10 rumble/haptics so triggers/lightbar stay clean with ZERO double-stacking!
    if (hasBestHaptic && !caps.usesDirectAudioHaptics) {
        const bool canPreempt = (nowMs >= activeHapticUntilMs_) || (bestHaptic.priority >= activeHapticPriority_);
        if (canPreempt && (nowMs - lastHapticSentMs_ >= kMinHapticIntervalMs)) {
            // Respect haptics_mode & controller capabilities
            if (cfg_.hapticsMode == HapticsMode::RumbleOnly ||
                (cfg_.hapticsMode == HapticsMode::Auto && !caps.supportsHdHaptics)) {
                bestHaptic.useHdPreset = false;
            } else {
                bestHaptic.useHdPreset = true;
            }
            outFrame.hasHapticPulse = true;
            outFrame.haptic = bestHaptic;
            outFrame.hapticEventMs = bestEventMs;
            lastHapticSentMs_ = nowMs;
            activeHapticUntilMs_ = nowMs + static_cast<uint64_t>(bestHaptic.durationMs);
            activeHapticPriority_ = bestHaptic.priority;
            anyChange = true;
        } else if (canPreempt && bestHaptic.priority >= 90 &&
                   bestHaptic.priority > activeHapticPriority_ && nowMs >= lastHapticSentMs_ &&
                   nowMs - lastHapticSentMs_ < kMinHapticIntervalMs) {
            deferred_ = {bestHaptic, bestEventMs, lastHapticSentMs_ + 2 * kMinHapticIntervalMs};
        }
    }

    // 3. Adaptive Triggers (R2 Weapon, L2 Vigor)
    if (st.rawRightTrigger >= 40) {
        sawTriggerHeldSinceShot_ = true;
    } else if (sawTriggerHeldSinceShot_ && st.rawRightTrigger < 25) {
        // Finger physically released R2 -> stop automatic vibration instantaneously (no mid-air buzz!)
        lastWeaponShotMs_ = 0;
        sawTriggerHeldSinceShot_ = false;
    }

    const uint64_t autoWindowMs = AutoFireWindowMs(st.weapon);
    const bool matchingGun = firingGeneration_ == st.weaponGeneration;
    const bool recentlyFired = matchingGun && (lastWeaponShotMs_ != 0) &&
                               (nowMs >= lastWeaponShotMs_) &&
                               (nowMs - lastWeaponShotMs_ <= autoWindowMs) &&
                               !st.weaponReloading &&
                               (st.maxMagAmmo == 0 || st.ammoInMag > 0);
    const bool inRecoilKick = matchingGun && (nowMs < recoilKickUntilMs_) && !st.weaponReloading;

    const TriggerCommand desiredR = BuildWeaponTrigger(st, recentlyFired, inRecoilKick, cfg_);
    const TriggerCommand desiredL = BuildVigorTrigger(st, cfg_);

    if (needFullSync || desiredR != lastRightTrigger_) {
        lastRightTrigger_ = desiredR;
        outFrame.hasRightTrigger = true;
        outFrame.rightTrigger = desiredR;
        anyChange = true;
    }
    if (needFullSync || desiredL != lastLeftTrigger_) {
        lastLeftTrigger_ = desiredL;
        outFrame.hasLeftTrigger = true;
        outFrame.leftTrigger = desiredL;
        anyChange = true;
    }

    // 4. Dynamic Lightbar (rate-limited for smooth breathing animation so we never flood DSX/BT at 125 Hz)
    if (cfg_.enableLightbar) {
        const LightbarCommand desiredLb = ComputeLightbar(st, nowMs);
        const bool colorJumped = (std::abs(static_cast<int>(desiredLb.r) - static_cast<int>(lastLightbar_.r)) > 16) ||
                                 (std::abs(static_cast<int>(desiredLb.g) - static_cast<int>(lastLightbar_.g)) > 16) ||
                                 (std::abs(static_cast<int>(desiredLb.b) - static_cast<int>(lastLightbar_.b)) > 16);
        const bool animIntervalReady = (lastLightbarSentMs_ == 0) ||
                                       (nowMs < lastLightbarSentMs_) ||
                                       (nowMs - lastLightbarSentMs_ >= kMinLightbarAnimIntervalMs);
        if (needFullSync || (desiredLb != lastLightbar_ && (colorJumped || animIntervalReady))) {
            lastLightbar_ = desiredLb;
            lastLightbarSentMs_ = nowMs;
            lightbarWasActive_ = true;
            outFrame.hasLightbar = true;
            outFrame.lightbar = desiredLb;
            anyChange = true;
        }
    } else if (lightbarWasActive_) {
        // Hot-disabled lightbar -> turn it off cleanly once
        lightbarWasActive_ = false;
        lastLightbar_ = LightbarCommand{0, 0, 0, 0};
        outFrame.hasLightbar = true;
        outFrame.lightbar = lastLightbar_;
        anyChange = true;
    }

    // 5. Optional Player LED
    if (cfg_.enablePlayerLed) {
        const int desiredLed = ComputePlayerLed(st);
        if (needFullSync || desiredLed != lastPlayerLed_) {
            lastPlayerLed_ = desiredLed;
            outFrame.hasPlayerLed = true;
            outFrame.playerLedMode = desiredLed;
            anyChange = true;
        }
    } else if (lastPlayerLed_ != -1 && lastPlayerLed_ != 5) {
        // Hot-disabled Player LED -> switch off cleanly once
        lastPlayerLed_ = 5;
        outFrame.hasPlayerLed = true;
        outFrame.playerLedMode = 5;
        anyChange = true;
    }

    // 6. Optional low-gain bass audio-to-haptics supplement (OFF by default; skipped when direct USB audio synth active)
    // Only explicitly selected DSX transports accept a DSX routing command.
    // Auto/virtual HID never falls back to unrelated system audio when a
    // game-only loopback endpoint is unavailable.
    const bool dsxRoute = (cfg_.transportMode == TransportMode::DsxPipe || cfg_.transportMode == TransportMode::DsxUdp) &&
                          (caps.backendName == "DSX-Pipe-v1" || caps.backendName == "DSX-UDP");
    const bool wantAudioRouting = dsxRoute && cfg_.enableAudioHapticsSupplement && cfg_.enableHaptics &&
                                  caps.supportsHdHaptics && !caps.usesDirectAudioHaptics;
    if (wantAudioRouting && (!audioRoutingActive_ || forceSync || sentAudioGain_ != cfg_.audioHapticsGain) &&
        !outFrame.hasHapticPulse) {
        audioRoutingActive_ = true;
        sentAudioGain_ = cfg_.audioHapticsGain;
        outFrame.hasAudioRouting = true;
        outFrame.audioRoutingGain = std::clamp(cfg_.audioHapticsGain, 1, 100);
        outFrame.audioRoutingBand = 1; // Low / bass only (avoids music/dialogue buzz)
        anyChange = true;
    } else if (!wantAudioRouting && audioRoutingActive_) {
        audioRoutingActive_ = false;
        if (!outFrame.hasHapticPulse) {
            outFrame.stopHaptics = true;
            anyChange = true;
        }
    }

    // 7. Periodic keep-alive sync (every 4.5s) to preserve DSX's 60s mod override lease
    if (!anyChange && (nowMs - lastHeartbeatMs_ >= kHeartbeatIntervalMs)) {
        lastHeartbeatMs_ = nowMs;
        outFrame.hasRightTrigger = true;
        outFrame.rightTrigger = lastRightTrigger_;
        outFrame.hasLeftTrigger = true;
        outFrame.leftTrigger = lastLeftTrigger_;
        if (cfg_.enableLightbar) {
            outFrame.hasLightbar = true;
            outFrame.lightbar = lastLightbar_;
        }
        anyChange = true;
    } else if (anyChange) {
        lastHeartbeatMs_ = nowMs;
    }

    return anyChange;
}

} // namespace bsi_ds
