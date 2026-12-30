// Standalone, deterministic output capture for scripts/Test_FeedbackParity.ps1.
// This binary never starts an audio client, enumerates controllers or sends packets.
#include "common/config.h"
#include "common/feedback_engine.h"
#include "common/weapon_catalog.h"
#include "game/feedback_state.h"
#include "game/exploration.h"
#include "transport/dsx_protocol.h"
#include "transport/dualsense_audio_haptics.h"
#include "transport/dualsense_hid_backend.h"

#include <windows.h>
#include <bcrypt.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using namespace bsi_ds;
using Event = GameEventType;
using Gun = WeaponCategory;
using Vigor = VigorCategory;

constexpr int kStepMs = 8;
constexpr int kSampleRate = 48000;
constexpr int kFrames = kSampleRate * kStepMs / 1000;
static_assert(kFrames * 1000 == kSampleRate * kStepMs && sizeof(float) == 4);

void Require(bool ok, const char* msg) {
    if (!ok) throw std::runtime_error(msg);
}

// One digest per channel per tick. Keep the captures compact while comparing
// every bit of every audio sample and every byte of the actual wire encodings.
class Sha256 {
    BCRYPT_ALG_HANDLE algorithm_ = nullptr;
    BCRYPT_HASH_HANDLE hash_ = nullptr;
public:
    Sha256() {
        Require(BCryptOpenAlgorithmProvider(&algorithm_, BCRYPT_SHA256_ALGORITHM, nullptr, 0) >= 0,
                "Cannot open SHA-256");
        if (BCryptCreateHash(algorithm_, &hash_, nullptr, 0, nullptr, 0, BCRYPT_HASH_REUSABLE_FLAG) < 0) {
            BCryptCloseAlgorithmProvider(algorithm_, 0);
            throw std::runtime_error("Cannot initialize SHA-256");
        }
    }
    ~Sha256() {
        BCryptDestroyHash(hash_);
        BCryptCloseAlgorithmProvider(algorithm_, 0);
    }
    Sha256(const Sha256&) = delete;
    Sha256& operator=(const Sha256&) = delete;

    std::string Digest(const void* bytes, size_t length) {
        auto* p = static_cast<const UCHAR*>(bytes);
        UCHAR hash[32]{};
        Require(BCryptHashData(hash_, const_cast<PUCHAR>(p), static_cast<ULONG>(length), 0) >= 0 &&
                BCryptFinishHash(hash_, hash, sizeof(hash), 0) >= 0, "Cannot finish SHA-256");
        constexpr char digits[] = "0123456789abcdef";
        std::string hex;
        hex.reserve(64);
        for (const auto b : hash) {
            hex += digits[b >> 4];
            hex += digits[b & 15];
        }
        return hex;
    }
    std::string Digest(const std::string& s) { return s.empty() ? "-" : Digest(s.data(), s.size()); }
};

// Serialize only semantic fields. Never hash C++ objects or inactive union storage.
void AppendTrigger(std::ostream& out, const TriggerCommand& command) {
    Require(command.paramCount <= command.params.size(), "Invalid trigger parameter count");
    out << ':' << static_cast<int>(command.mode) << ':' << int(command.paramCount);
    for (size_t i = 0; i < command.paramCount; ++i) out << ',' << command.params[i];
}

void AppendFrame(std::ostream& triggers, std::ostream& pulses, int route, const ControllerOutputFrame& f) {
    triggers << route << ':' << f.resetToUserProfile << ':' << f.hasLeftTrigger;
    if (f.hasLeftTrigger) AppendTrigger(triggers, f.leftTrigger);
    triggers << ':' << f.hasRightTrigger;
    if (f.hasRightTrigger) AppendTrigger(triggers, f.rightTrigger);
    triggers << ';';

    pulses << route << ':' << f.stopHaptics << ':' << f.hasHapticPulse;
    if (f.hasHapticPulse) {
        const auto& h = f.haptic;
        pulses << ':' << h.useHdPreset << ',' << static_cast<int>(h.waveform) << ',' << h.frequencyHz
               << ',' << h.hdIntensity << ',' << h.largeMotorLeft << ',' << h.smallMotorRight
               << ',' << h.durationMs << ',' << h.priority;
    }
    pulses << ':' << f.hasAudioRouting;
    if (f.hasAudioRouting) pulses << ':' << f.audioRoutingGain << ',' << f.audioRoutingBand;
    pulses << ';';
}

// Feed the same logical state to the pure USB and Bluetooth encoders, retaining
// prior trigger/light values across delta frames. This models no device I/O.
struct HidState {
    TriggerCommand left{}, right{};
    LightbarCommand light{};
    bool hasLight = false;
    int led = -1;
    uint8_t l = 0, r = 0;
    uint64_t until = 0;

    void Capture(const ControllerOutputFrame& f, bool sent, uint64_t now,
                 std::string& usb, std::string& bt) {
        const bool expired = until && now >= until;
        if (!sent && !expired) return;
        if (f.resetToUserProfile) {
            *this = {};
            light = {0, 0, 255, 90};
            hasLight = true;
            led = 5;
        } else {
            if (f.hasLeftTrigger) left = f.leftTrigger;
            if (f.hasRightTrigger) right = f.rightTrigger;
            if (f.hasLightbar) { light = f.lightbar; hasLight = true; }
            if (f.hasPlayerLed) led = f.playerLedMode;
            if (f.stopHaptics || expired) { l = r = 0; until = 0; }
            if (!f.stopHaptics && f.hasHapticPulse) {
                l = static_cast<uint8_t>(std::clamp(f.haptic.largeMotorLeft, 0, 255));
                r = static_cast<uint8_t>(std::clamp(f.haptic.smallMotorRight, 0, 255));
                until = now + std::clamp(f.haptic.durationMs, 20, 5000);
            }
        }
        uint8_t wired[48]{}, wireless[78]{};
        const bool motors = expired || f.stopHaptics || f.hasHapticPulse || f.resetToUserProfile;
        BuildDualSenseUsbReport(left, right, light, hasLight, l, r, wired, led, motors);
        BuildDualSenseBtReport(left, right, light, hasLight, l, r, wireless, led, motors);
        usb.assign(reinterpret_cast<const char*>(wired), sizeof(wired));
        bt.assign(reinterpret_cast<const char*>(wireless), sizeof(wireless));
    }
};

struct Trace {
    std::ofstream out{"trace.tsv", std::ios::binary | std::ios::trunc};
    Sha256 sha;
    int cases = 0, ticks = 0, pulses = 0, packets = 0, audible = 0;
    Trace() {
        Require(out.good(), "Cannot create trace.tsv");
        out << "profile\tscenario\tms\tevent\ttriggers\tpulses\tdsx\tusb\tbluetooth\tpcm48k4ch\ttriggerState\n";
    }

    template<class Step>
    void Run(const char* profile, const ModConfig& config, const char* name, int duration, Step step) {
        // Three independent paths: DSX HD preset, compatibility motors and 4-channel audio.
        FeedbackEngine engines[] = { FeedbackEngine(config), FeedbackEngine(config), FeedbackEngine(config) };
        DualSenseHapticSynth synth;
        HidState hid;
        TriggerCommand left[3]{}, right[3]{};
        GameStateSnapshot s{};
        s.inGameplay = s.playerAlive = s.hasShield = s.vigorHasEnoughSalts = true;
        s.inMenu = false;
        s.currentSalts = s.maxSalts = 100;
        s.vigorSaltCost = 20;
        s.ammoInMag = s.maxMagAmmo = 16;
        s.spareAmmo = 48;
        const int before = audible;
        ++cases;
        for (int t = 0; t < duration; t += kStepMs) {
            const uint64_t now = 10000 + t;
            s.timestampMs = now;
            GameEvent ev{};
            step(t, s, ev);
            ev.timestampMs = now;
            ev.weapon = s.weapon;
            ev.vigor = s.vigor;
            std::vector<GameEvent> events;
            if (ev.type != Event::None) events.push_back(ev);

            std::ostringstream triggers, pulsesThisTick, packetsThisTick, applied;
            std::string usb, bt;
            for (int route = 0; route < 3; ++route) {
                BackendCapabilities caps{};
                caps.controllerConnected = caps.serverReachable = caps.supportsAdaptiveTriggers = true;
                caps.supportsLightbar = caps.supportsRumble = true;
                caps.connection = route == 1 ? ConnectionKind::Bluetooth : ConnectionKind::Usb;
                caps.supportsHdHaptics = route != 1;
                caps.usesDirectAudioHaptics = route == 2;
                ControllerOutputFrame frame;
                const bool sent = engines[route].Tick(s, events, now, t == 0, caps, frame);
                if (sent) {
                    AppendFrame(triggers, pulsesThisTick, route, frame);
                    if (frame.resetToUserProfile) left[route] = right[route] = TriggerCommand::MakeOff();
                    if (frame.hasLeftTrigger) left[route] = frame.leftTrigger;
                    if (frame.hasRightTrigger) right[route] = frame.rightTrigger;
                    packetsThisTick << route << ':' << BuildDsxPacketJson(frame, 0) << '\n';
                    if (frame.hasHapticPulse) ++pulses;
                    ++packets;
                }
                if (route == 1) hid.Capture(frame, sent, now, usb, bt);
                AppendTrigger(applied,left[route]);
                AppendTrigger(applied,right[route]);
            }

            const float scale = config.masterIntensity * config.hapticsIntensity;
            if (s.paused || !s.playerAlive || s.inMenu || !s.inGameplay) {
                synth.Reset();
            } else if (config.enableHaptics) {
                if (!events.empty()) synth.TriggerEvent(ev, scale);
                synth.UpdateContinuous(s, scale, now);
            }
            std::array<float, kFrames * 4> pcm{};
            const float peak = synth.Render4Ch(pcm.data(), kFrames, float(kSampleRate));
            for (size_t i = 0; i < pcm.size(); ++i) {
                Require(std::isfinite(pcm[i]) && std::fabs(pcm[i]) <= 1.0001f, "Invalid PCM value");
                Require(i % 4 >= 2 || pcm[i] == 0, "Unexpected output on speaker channels");
            }
            if (peak > 0) ++audible;
            ++ticks;
            out << profile << '\t' << name << '\t' << t << '\t' << static_cast<int>(ev.type) << '\t'
                << sha.Digest(triggers.str()) << '\t' << sha.Digest(pulsesThisTick.str()) << '\t'
                << sha.Digest(packetsThisTick.str()) << '\t' << sha.Digest(usb) << '\t' << sha.Digest(bt)
                << '\t' << sha.Digest(pcm.data(), pcm.size() * sizeof(float))
                << '\t' << sha.Digest(applied.str()) << '\n';
        }
        Require(audible > before, "Scenario rendered no grip output");
    }
};

void CaptureProfile(Trace& trace, const char* profile, ModConfig cfg) {
    constexpr const char* guns[] = {
        "Weapon_Pistol", "Weapon_HandCannon", "Weapon_Carbine", "Weapon_Burstgun_Vox",
        "Weapon_MachineGun", "Weapon_Repeater_Vox", "Weapon_Gatling", "Weapon_Shotgun",
        "Weapon_Heater_Vox", "Weapon_SniperRifle", "Weapon_RPG", "Weapon_VolleyGun_Flak",
        "Weapon_HailFire_Vox", "Weapon_BeamCannon_DLC", "Weapon_Crossbow_BaS", "Weapon_UnknownModGun"
    };
    static_assert(std::size(guns) == static_cast<size_t>(Gun::GenericGun));
    for (size_t i = 0; i < std::size(guns); ++i) {
        const Gun gun = ClassifyWeaponArchetype(guns[i]);
        Require(static_cast<size_t>(gun) == i + 1, "Wrong gun classification");
        trace.Run(profile, cfg, guns[i], 2656, [gun](int t, auto& s, auto& e) {
            s.weapon = gun;
            s.weaponZoomed = t >= 56 && t < 704;
            s.rawRightTrigger = t >= 80 && t < 608 ? 222 : 0;
            s.weaponFiring = t >= 96 && t < (IsAutomaticWeapon(gun) ? 608 : 144);
            if (gun == Gun::CrankGun || gun == Gun::RadarRange) {
                s.weaponHeatOrCharge = std::clamp((t - 80) / 488.0f, 0.0f, 1.0f);
            }
            const bool burst = gun == Gun::Burstgun && (t == 176 || t == 256);
            const bool automatic = IsAutomaticWeapon(gun) && t > 96 && t < 608 && (t - 96) % 80 == 0;
            if (t == 96 || burst || automatic) { --s.ammoInMag; e.type = Event::WeaponFired; }

            // Keep the final-round cue and the subsequent empty pull separate.
            if (t == 800) s.ammoInMag = 2;
            if (t == 880 || t == 1216) {
                s.rawRightTrigger = 255;
                s.weaponFiring = true;
                e.type = Event::WeaponFired;
                e.intParam = --s.ammoInMag == 0 ? 2 : 1;
            }
            if (t == 1536) { s.rawRightTrigger = 250; e.type = Event::WeaponDryFire; }
            if (t == 1800) { s.weaponReloading = true; e.type = Event::ReloadStart; }
            if (t == 2016) { s.ammoInMag = 16; e.type = Event::ReloadAmmoInsert; }
            if (t == 2240) { s.weaponReloading = false; e.type = Event::ReloadEnd; }
        });
    }

    constexpr const char* vigors[] = {
        "Plasmid_Enrage", "Plasmid_DevilsKiss", "Plasmid_MurderOfCrows", "Plasmid_BuckingBronco",
        "Plasmid_VoltSwarm", "Plasmid_Undertow", "Plasmid_Charge", "Plasmid_ReturnToSender",
        "Plasmid_WinterBolt_DLC", "Plasmid_Chameleon_BaS", "Plasmid_CustomVigor"
    };
    static_assert(std::size(vigors) == static_cast<size_t>(Vigor::GenericVigor));
    for (size_t i = 0; i < std::size(vigors); ++i) {
        const Vigor vigor = ClassifyVigorArchetype(vigors[i]);
        Require(static_cast<size_t>(vigor) == i + 1, "Wrong vigor classification");
        trace.Run(profile, cfg, vigors[i], 3152, [vigor](int t, auto& s, auto& e) {
            s.vigor = vigor;
            s.vigorHolding = t >= 592 && t < 2096;
            s.rawLeftTrigger = s.vigorHolding || t == 104 || t == 2704 ? 234 : 0;
            s.vigorFireMode = s.vigorHolding ? 1 : 0;
            s.vigorHoldSeconds = s.vigorHolding ? (t - 592) / 1000.0f : 0.0f;
            if (t == 104) e.type = Event::VigorCast;
            if (t == 592) e.type = Event::VigorChargeStart;
            if (t == 2096) {
                e.type = vigor == Vigor::ReturnToSender ? Event::VigorShieldRelease : Event::VigorCast;
                e.intParam = 1;
            }
            if (t == 2560) { s.vigorHasEnoughSalts = false; s.currentSalts = 0; }
            if (t == 2704) e.type = Event::VigorNoSalts;
        });
    }

    trace.Run(profile, cfg, "shield_damage", 2928, [](int t, auto& s, auto& e) {
        if (t == 96) { s.shieldFraction = 0.78f; e.type = Event::ShieldAbsorb; e.param1 = 0.22f; }
        if (t == 416) { s.shieldFraction = 0.0f; s.shieldBroken = true; e.type = Event::ShieldBreak; }
        if (t == 880) { s.health = 76; e.type = Event::DamageTaken; e.param1 = 0.24f; }
        if (t == 1248) { s.health = 12; e.type = Event::DamageTaken; e.param1 = 0.64f; }
        if (t == 1824) { s.shieldBroken = false; s.shieldRecharging = true; e.type = Event::ShieldRechargeStart; }
        if (s.shieldRecharging) s.shieldFraction = (t - 1824) / 800.0f;
        if (t == 2624) s.shieldRecharging = false;
    });
    trace.Run(profile, cfg, "melee", 2048, [](int t, auto&, auto& e) {
        if (t == 96) e.type = Event::MeleeSwing;
        if (t == 448) e.type = Event::MeleeMiss;
        if (t == 832) e.type = Event::MeleeHit;
        if (t == 1280) e.type = Event::MeleeExecution;
    });
    trace.Run(profile, cfg, "skyline_landing", 3016, [](int t, auto& s, auto& e) {
        if (t == 96) { s.onSkyline = true; e.type = Event::SkylineAttach; }
        s.horizontalSpeedUu = s.onSkyline ? 80.0f + (t - 96) * 0.85f : 0.0f;
        if (t == 1840) { s.onSkyline = false; s.isFalling = true; e.type = Event::SkylineDetach; }
        if (t == 2304) { s.isFalling = false; e.type = Event::GroundLanding; e.param1 = 0.86f; }
    });
    // Compare identical confirmed contacts on both trees. Silence during
    // missing notifications is covered separately by TestStepSync.
    for (const float speed : {240.f, 600.f}) {
        hooks::exploration::Capture walk;
        int pawn = 0;
        trace.Run(profile, cfg, speed < 300 ? "walk" : "run", 4400, [&](int t, auto& s, auto& e) {
            const auto now = s.timestampMs;
            hooks::detail::PlayerInput pad{};
            pad.Observe(0, true, now, 0, 0, 0, hooks::PadSource::Bridge);
            walk.Poll(s, pad, false);
            s.groundSurface = t < 1200 ? SurfaceMaterial::Wood :
                              t < 2800 ? SurfaceMaterial::Metal : SurfaceMaterial::Stone;
            s.isCrouched = t >= 2800 && speed < 300;
            const hooks::capture::Position pos{speed*t*.001f,0,0};
            walk.Sample(s,1,&pos);
            if (t == 144 || t == 736 || t == 1200 || t == 2200 || t == 2992 || t == 3456)
                walk.PlayerEffect(&pawn,&pawn,now);
            e = walk.Take(s,hooks::PadSource::Bridge,false,now).event;
        });
    }
    trace.Run(profile, cfg, "environment", 1568, [](int t, auto&, auto& e) {
        if (t == 96 || t == 600 || t == 1096) {
            e.type = Event::VanillaRumbleAmbient;
            e.param1 = t == 96 ? 0.17f : 0.81f;
            e.param2 = t == 600 ? 0.23f : 0.69f;
        }
    });
    trace.Run(profile, cfg, "pause_resume", 1832, [](int t, auto& s, auto& e) {
        s.weapon = Gun::MachineGun;
        s.vigor = Vigor::ShockJockey;
        s.paused = t >= 608 && t < 960;
        s.weaponFiring = t == 96 || t == 1200;
        s.rawRightTrigger = s.weaponFiring ? 200 : 0;
        if (s.weaponFiring) e.type = Event::WeaponFired;
        if (t == 1512) s.playerAlive = false;
    });
}
} // namespace

int wmain(int argc, wchar_t** argv) {
    static_assert(sizeof(void*) == 4, "Build the same x86 target as the game.");
    try {
        ModConfig config{};
        Require(argc == 2 && LoadConfigFromFile(argv[1], config), "Cannot read config template");
        Trace trace;
        CaptureProfile(trace, "template", config);
        ModConfig soft{};
        soft.masterIntensity = 0.42f;
        soft.weaponTriggerIntensity = 0.72f;
        soft.vigorTriggerIntensity = 0.53f;
        soft.hapticsIntensity = 0.57f;
        soft.maxTriggerForce = 4;
        CaptureProfile(trace, "soft", soft);
        ModConfig strong{};
        strong.masterIntensity = 1.12f;
        strong.weaponTriggerIntensity = 1.22f;
        strong.vigorTriggerIntensity = 1.18f;
        strong.hapticsIntensity = 1.25f;
        strong.maxTriggerForce = 8;
        CaptureProfile(trace, "strong", strong);
        trace.out.close();
        Require(trace.out.good() && trace.pulses > 0 && trace.packets > 0, "Capture incomplete");
        std::printf("%d scenarios, %d ticks, %d feedback frames, %d pulses, %d audio frames x 4 channels\n",
                    trace.cases, trace.ticks, trace.packets, trace.pulses, trace.ticks * kFrames);
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "Parity capture failed: %s\n", error.what());
        return 1;
    }
}
