#include "common/weapon_catalog.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <string>

namespace bsi_ds {
namespace {

std::string LowerStr(const char* s) {
    if (!s) return {};
    std::string out(s);
    for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

bool Has(const std::string& haystack, const char* needle) {
    return haystack.find(needle) != std::string::npos;
}

int ScaleAmp(int base, float mult, int maxCap = 8) {
    if (base <= 0 || mult <= 0.001f || maxCap <= 0) return 0;
    int v = static_cast<int>(std::lround(static_cast<float>(base) * mult));
    if (v < 1 && mult > 0.05f) v = 1;
    return std::clamp(v, 0, std::clamp(maxCap, 1, 8));
}

} // namespace

WeaponCategory ClassifyWeaponArchetype(const char* archetypeName) {
    if (!archetypeName || !archetypeName[0]) return WeaponCategory::None;
    const std::string s = LowerStr(archetypeName);
    if (s == "noweapon" || Has(s, "noweapon") || Has(s, "plasmid") || Has(s, "vigor")) {
        return WeaponCategory::None;
    }
    if (Has(s, "handcannon") || Has(s, "revolver") || Has(s, "paddywhacker")) {
        return WeaponCategory::HandCannon;
    }
    if (Has(s, "pistol") || Has(s, "broadsider")) {
        return WeaponCategory::Pistol;
    }
    if (Has(s, "gatling") || Has(s, "crank")) {
        return WeaponCategory::CrankGun;
    }
    if (Has(s, "repeater") || (Has(s, "machinegun") && (Has(s, "vp") || Has(s, "vox")))) {
        return WeaponCategory::Repeater;
    }
    if (Has(s, "machinegun") || Has(s, "smg")) {
        return WeaponCategory::MachineGun;
    }
    if (Has(s, "heater") || (Has(s, "shotgun") && (Has(s, "vp") || Has(s, "vox")))) {
        return WeaponCategory::Heater;
    }
    if (Has(s, "shotgun") || Has(s, "chinabroom")) {
        return WeaponCategory::Shotgun;
    }
    if (Has(s, "burst") || (Has(s, "carbine") && (Has(s, "vp") || Has(s, "vox")))) {
        return WeaponCategory::Burstgun;
    }
    if (Has(s, "carbine") || Has(s, "threeshot")) {
        return WeaponCategory::Carbine;
    }
    if (Has(s, "sniper") || Has(s, "birdseye")) {
        return WeaponCategory::SniperRifle;
    }
    if (Has(s, "rpg") || Has(s, "rocket") || Has(s, "barnstormer")) {
        return WeaponCategory::RPG;
    }
    if (Has(s, "hailfire") || (Has(s, "flak") && (Has(s, "vp") || Has(s, "vox")))) {
        return WeaponCategory::HailFire;
    }
    if (Has(s, "flak") || Has(s, "volley") || Has(s, "mortar")) {
        return WeaponCategory::VolleyGun;
    }
    if (Has(s, "beamcannon") || Has(s, "radarrange") || Has(s, "microwave") || Has(s, "futureweapon")) {
        return WeaponCategory::RadarRange;
    }
    if (Has(s, "crossbow") || Has(s, "bolt")) {
        return WeaponCategory::Crossbow;
    }
    if (Has(s, "skyhook") || Has(s, "melee")) {
        return WeaponCategory::None;
    }
    return WeaponCategory::GenericGun;
}

VigorCategory ClassifyVigorArchetype(const char* archetypeName) {
    if (!archetypeName || !archetypeName[0]) return VigorCategory::None;
    const std::string s = LowerStr(archetypeName);
    if (s == "novigor" || Has(s, "novigor")) {
        return VigorCategory::None;
    }
    if (Has(s, "enrage") || Has(s, "possess") || Has(s, "mesmerize")) {
        return VigorCategory::Possession;
    }
    if (Has(s, "devilskiss") || Has(s, "incinerate")) {
        return VigorCategory::DevilsKiss;
    }
    if (Has(s, "murderofcrows") || Has(s, "crow")) {
        return VigorCategory::MurderOfCrows;
    }
    if (Has(s, "buckingbronco") || Has(s, "rollingthunder") || Has(s, "bronco")) {
        return VigorCategory::BuckingBronco;
    }
    if (Has(s, "voltswarm") || Has(s, "shockjockey") || Has(s, "electrictouch") || Has(s, "shock")) {
        return VigorCategory::ShockJockey;
    }
    if (Has(s, "undertow") || Has(s, "rifttethers")) {
        return VigorCategory::Undertow;
    }
    if (Has(s, "charge")) {
        return VigorCategory::Charge;
    }
    if (Has(s, "returntosender") || Has(s, "ironside")) {
        return VigorCategory::ReturnToSender;
    }
    if (Has(s, "winterbolt") || Has(s, "oldmanwinter") || Has(s, "frostbite")) {
        return VigorCategory::OldManWinter;
    }
    if (Has(s, "chameleon") || Has(s, "peepingtom")) {
        return VigorCategory::PeepingTom;
    }
    if (Has(s, "plasmid") || Has(s, "vigor")) {
        return VigorCategory::GenericVigor;
    }
    return VigorCategory::None;
}

const char* WeaponCategoryName(WeaponCategory cat) {
    switch (cat) {
        case WeaponCategory::None: return "None";
        case WeaponCategory::Pistol: return "Pistol";
        case WeaponCategory::HandCannon: return "HandCannon";
        case WeaponCategory::Carbine: return "Carbine";
        case WeaponCategory::Burstgun: return "Burstgun";
        case WeaponCategory::MachineGun: return "MachineGun";
        case WeaponCategory::Repeater: return "Repeater";
        case WeaponCategory::CrankGun: return "CrankGun";
        case WeaponCategory::Shotgun: return "Shotgun";
        case WeaponCategory::Heater: return "Heater";
        case WeaponCategory::SniperRifle: return "SniperRifle";
        case WeaponCategory::RPG: return "RPG";
        case WeaponCategory::VolleyGun: return "VolleyGun";
        case WeaponCategory::HailFire: return "HailFire";
        case WeaponCategory::RadarRange: return "RadarRange";
        case WeaponCategory::Crossbow: return "Crossbow";
        case WeaponCategory::GenericGun: return "GenericGun";
    }
    return "Unknown";
}

const char* VigorCategoryName(VigorCategory cat) {
    switch (cat) {
        case VigorCategory::None: return "None";
        case VigorCategory::Possession: return "Possession";
        case VigorCategory::DevilsKiss: return "DevilsKiss";
        case VigorCategory::MurderOfCrows: return "MurderOfCrows";
        case VigorCategory::BuckingBronco: return "BuckingBronco";
        case VigorCategory::ShockJockey: return "ShockJockey";
        case VigorCategory::Undertow: return "Undertow";
        case VigorCategory::Charge: return "Charge";
        case VigorCategory::ReturnToSender: return "ReturnToSender";
        case VigorCategory::OldManWinter: return "OldManWinter";
        case VigorCategory::PeepingTom: return "PeepingTom";
        case VigorCategory::GenericVigor: return "GenericVigor";
    }
    return "Unknown";
}

bool IsAutomaticWeapon(WeaponCategory cat) {
    switch (cat) {
        case WeaponCategory::MachineGun:
        case WeaponCategory::Repeater:
        case WeaponCategory::CrankGun:
        case WeaponCategory::RadarRange:
            return true;
        default:
            return false;
    }
}

TriggerCommand BuildWeaponTrigger(const GameStateSnapshot& st,
                                  bool recentlyFired,
                                  bool inRecoilKick,
                                  const ModConfig& cfg,
                                  int measuredAutoHz) {
    const float wMult = cfg.masterIntensity * cfg.weaponTriggerIntensity;
    if (!cfg.enableWeaponTriggers || st.weapon == WeaponCategory::None || wMult <= 0.001f) {
        return TriggerCommand::MakeOff();
    }

    auto f = [&](int base) { return cfg.scaleTriggerForce(base, true); };

    // Priority 1: Brief post-shot recoil kickback ALWAYS wins over empty-mag / auto-reload
    // so single-shot weapons (RPG, Heater) and final rounds NEVER lose their mechanical kick!
    if (inRecoilKick) {
        switch (st.weapon) {
            case WeaponCategory::RPG:
                return TriggerCommand::MakeVibration(1, ScaleAmp(8, wMult, cfg.maxTriggerForce), 14);
            case WeaponCategory::Shotgun:
                return TriggerCommand::MakeVibration(1, ScaleAmp(7, wMult, cfg.maxTriggerForce), 16);
            case WeaponCategory::Heater:
                return TriggerCommand::MakeVibration(1, ScaleAmp(7, wMult, cfg.maxTriggerForce), 14);
            case WeaponCategory::VolleyGun:
                return TriggerCommand::MakeVibration(1, ScaleAmp(7, wMult, cfg.maxTriggerForce), 17);
            case WeaponCategory::HailFire:
                return TriggerCommand::MakeVibration(1, ScaleAmp(6, wMult, cfg.maxTriggerForce), 19);
            case WeaponCategory::HandCannon:
                return TriggerCommand::MakeVibration(1, ScaleAmp(6, wMult, cfg.maxTriggerForce), 18);
            case WeaponCategory::SniperRifle:
                return TriggerCommand::MakeVibration(1, ScaleAmp(6, wMult, cfg.maxTriggerForce), 20);
            case WeaponCategory::Carbine:
                return TriggerCommand::MakeVibration(1, ScaleAmp(4, wMult, cfg.maxTriggerForce), 24);
            case WeaponCategory::Burstgun:
                return TriggerCommand::MakeVibration(1, ScaleAmp(4, wMult, cfg.maxTriggerForce), 30);
            case WeaponCategory::Pistol:
                return TriggerCommand::MakeVibration(1, ScaleAmp(3, wMult, cfg.maxTriggerForce), 28);
            case WeaponCategory::Crossbow:
                return TriggerCommand::MakeFeedback(1, f(3));
            default:
                break;
        }
    }

    // Priority 2: Reloading pauses firing trigger resistance cleanly once any final-shot kick ends.
    if (st.weaponReloading) {
        return TriggerCommand::MakeOff();
    }

    // Priority 3: Empty magazine -> light mechanical dry-click stop, NEVER active shooting vibration!
    if (st.maxMagAmmo > 0 && st.ammoInMag <= 0) {
        return TriggerCommand::MakeWeapon(3, 4, f(2));
    }

    // Priority 4: Automatic weapons vibrate ONLY while actively firing real shots,
    // synced to live measured fire rate when available.
    if (IsAutomaticWeapon(st.weapon) && recentlyFired) {
        switch (st.weapon) {
            case WeaponCategory::MachineGun: {
                const int hz = (measuredAutoHz > 0) ? std::clamp(measuredAutoHz, 8, 24) : 14;
                return TriggerCommand::MakeVibration(2, ScaleAmp(5, wMult, cfg.maxTriggerForce), hz);
            }
            case WeaponCategory::Repeater: {
                const int hz = (measuredAutoHz > 0) ? std::clamp(measuredAutoHz, 12, 30) : 20;
                return TriggerCommand::MakeVibration(2, ScaleAmp(5, wMult, cfg.maxTriggerForce), hz);
            }
            case WeaponCategory::CrankGun: {
                const float spin = std::clamp(st.weaponHeatOrCharge, 0.0f, 1.0f);
                const int spinHz = 11 + static_cast<int>(std::lround(spin * 16.0f));
                const int hz = (measuredAutoHz > 0) ? std::clamp((measuredAutoHz + spinHz) / 2, 10, 28) : spinHz;
                const int amp = ScaleAmp(5 + (spin > 0.5f ? 2 : 1), wMult, cfg.maxTriggerForce);
                return TriggerCommand::MakeVibration(2, amp, hz);
            }
            case WeaponCategory::RadarRange: {
                const float heat = std::clamp(st.weaponHeatOrCharge, 0.0f, 1.0f);
                const int freq = 24 + static_cast<int>(std::lround(heat * 12.0f));
                return TriggerCommand::MakeVibration(2, ScaleAmp(4, wMult, cfg.maxTriggerForce), freq);
            }
            default:
                break;
        }
    }

    // HailFire hold-to-cook grenade feedback when trigger stays held right after launch
    if (st.weapon == WeaponCategory::HailFire && recentlyFired && st.rawRightTrigger >= 96) {
        return TriggerCommand::MakeFeedback(3, f(3));
    }

    // Priority 5: Base mechanical trigger wall aligned near UE3 fire threshold (early crisp break!)
    switch (st.weapon) {
        case WeaponCategory::Pistol:
            // Crisp short-travel semi-auto break (tighter when ADS)
            return TriggerCommand::MakeWeapon(2, st.weaponZoomed ? 3 : 4, f(4));

        case WeaponCategory::HandCannon:
            // Heavy double-action revolver wall with authoritative break
            return TriggerCommand::MakeWeapon(2, 5, f(7));

        case WeaponCategory::Carbine:
            // Tight mid-weight rifle break (hair-trigger precision when ADS)
            return TriggerCommand::MakeWeapon(2, st.weaponZoomed ? 3 : 4, f(5));

        case WeaponCategory::Burstgun:
            // Short staccato burst break
            return TriggerCommand::MakeWeapon(2, 4, f(5));

        case WeaponCategory::MachineGun:
            // Ready wall before full-auto vibration engages on live shots
            return TriggerCommand::MakeWeapon(2, 4, f(4));

        case WeaponCategory::Repeater:
            // Light fast-cycling Vox trigger wall
            return TriggerCommand::MakeWeapon(2, 3, f(3));

        case WeaponCategory::CrankGun: {
            // Heavy rotary crank resistance reacting to pre-fire spin-up heat/charge
            const float spin = std::clamp(st.weaponHeatOrCharge, 0.0f, 1.0f);
            const int startF = f(3 + static_cast<int>(std::lround(spin * 2.0f)));
            const int endF = f(7 + (spin > 0.55f ? 1 : 0));
            return TriggerCommand::MakeSlopeFeedback(1, 7, startF, endF);
        }

        case WeaponCategory::Shotgun:
            // Heavy deliberate break wall
            return TriggerCommand::MakeWeapon(2, 6, f(8));

        case WeaponCategory::Heater:
            // Heavy incinerator break slightly deeper than Shotgun
            return TriggerCommand::MakeWeapon(3, 6, f(8));

        case WeaponCategory::SniperRifle: {
            // True two-stage precision take-up leading into a crisp early break shelf
            const int s1 = f(2);
            const int s2 = f(4);
            const int wall = f(st.weaponZoomed ? 7 : 6);
            if (st.weaponZoomed) {
                return TriggerCommand::MakeMultiPosFeedback(
                    {0, s1, s2, wall, wall, 1, 0, 0, 0, 0});
            }
            return TriggerCommand::MakeMultiPosFeedback(
                {0, s1, s1, s2, wall, wall, 1, 0, 0, 0});
        }

        case WeaponCategory::RPG:
            // Thick industrial launcher resistance ramping to ignition release
            return TriggerCommand::MakeSlopeFeedback(1, 7, f(4), f(8));

        case WeaponCategory::VolleyGun:
            // Deep heavy mortar launcher break
            return TriggerCommand::MakeWeapon(2, 6, f(7));

        case WeaponCategory::HailFire:
            // Distinct crisp pneumatic launcher break (lighter & shorter than VolleyGun)
            return TriggerCommand::MakeWeapon(2, 5, f(6));

        case WeaponCategory::RadarRange:
            // Smooth electronic actuator ramp
            return TriggerCommand::MakeSlopeFeedback(2, 8, f(2), f(5));

        case WeaponCategory::Crossbow:
            // Authentic DualSense Bow (0x22) draw-tension + taut string release snap!
            return TriggerCommand::MakeBow(1, 6, f(5), f(7));

        case WeaponCategory::GenericGun:
            return TriggerCommand::MakeWeapon(2, 4, f(4));

        case WeaponCategory::None:
        default:
            return TriggerCommand::MakeOff();
    }
}

TriggerCommand BuildVigorTrigger(const GameStateSnapshot& st,
                                 const ModConfig& cfg,
                                 bool inVigorReleaseKick) {
    const float vMult = cfg.masterIntensity * cfg.vigorTriggerIntensity;
    if (!cfg.enableVigorTriggers || vMult <= 0.001f) {
        return TriggerCommand::MakeOff();
    }
    auto f = [&](int base) { return cfg.scaleTriggerForce(base, false); };

    // On Sky-Line, L2 acts as T-Bar brake/zoom -> dynamic brake tension reacting to real TBarProcessedYStick!
    if (st.onSkyline) {
        if (std::isfinite(st.skylineInputY) && st.skylineInputY < -0.05f) {
            const float brake = std::clamp(-st.skylineInputY, 0.0f, 1.0f);
            const int force = f(2 + static_cast<int>(std::lround(brake * 4.0f)));
            return TriggerCommand::MakeFeedback(1, force);
        }
        return TriggerCommand::MakeFeedback(2, f(2));
    }
    if (st.vigor == VigorCategory::None) {
        return TriggerCommand::MakeOff();
    }
    // Insufficient Salts: cancel normal vigor resistance immediately!
    if (!st.vigorHasEnoughSalts) {
        return TriggerCommand::MakeOff();
    }

    // Brief mechanical L2 cast-release kickback on unleashing a Vigor
    if (inVigorReleaseKick && st.vigor != VigorCategory::PeepingTom) {
        return TriggerCommand::MakeVibration(1, ScaleAmp(5, vMult, cfg.maxTriggerForce), 22);
    }

    const float seconds = std::isfinite(st.vigorHoldSeconds) ? std::max(0.f,st.vigorHoldSeconds) : 0.f;
    const float timeCharge = std::clamp(seconds / 1.15f, 0.0f, 1.0f);
    const float charge = (st.vigorPreloadLevel > 0) ? std::max(timeCharge, 0.85f) : timeCharge;
    const bool holding = st.vigorHolding || st.vigorPreloadLevel > 0 ||
                         (st.rawLeftTrigger >= 96 && st.vigorFireMode == 1);

    const auto chargeVibration = [&](int amplitude, int frequency) {
        if (seconds >= 5.2f) return TriggerCommand::MakeFeedback(2,f(2));
        const float ease = seconds >= 3.6f ? .40f : seconds >= 2.1f ? .68f : 1.f;
        return TriggerCommand::MakeVibration(2,ScaleAmp(amplitude,vMult*ease,cfg.maxTriggerForce),frequency);
    };
    switch (st.vigor) {
        case VigorCategory::ShockJockey:
            if (holding) {
                const int freq = 30 + static_cast<int>(std::lround(charge * 10.0f));
                return chargeVibration(4 + (charge > 0.5f ? 2 : 0),freq);
            }
            return TriggerCommand::MakeWeapon(2, 4, f(4));

        case VigorCategory::DevilsKiss:
            if (holding) {
                const int startF = f(2 + static_cast<int>(std::lround(charge * 2.0f)));
                const int endF = f(4 + static_cast<int>(std::lround(charge * 4.0f)));
                return TriggerCommand::MakeSlopeFeedback(1, 8, startF, endF);
            }
            return TriggerCommand::MakeSlopeFeedback(2, 7, f(2), f(5));

        case VigorCategory::MurderOfCrows:
            if (holding) {
                const int freq = (charge >= 0.80f) ? 28 : 22;
                return chargeVibration(4 + (charge >= 0.80f ? 1 : 0),freq);
            }
            return TriggerCommand::MakeWeapon(2, 4, f(4));

        case VigorCategory::BuckingBronco:
            if (holding) {
                const int endF = f(5 + static_cast<int>(std::lround(charge * 3.0f)));
                return TriggerCommand::MakeSlopeFeedback(1, 8, f(3), endF);
            }
            return TriggerCommand::MakeWeapon(2, 5, f(5));

        case VigorCategory::Possession:
            if (holding) {
                return chargeVibration(3 + (charge > 0.6f ? 1 : 0),14);
            }
            return TriggerCommand::MakeSlopeFeedback(2, 7, f(2), f(4));

        case VigorCategory::Undertow:
            if (holding) {
                const int startF = f(3);
                const int endF = f(5 + static_cast<int>(std::lround(charge * 3.0f)));
                return TriggerCommand::MakeSlopeFeedback(1, 9, startF, endF);
            }
            return TriggerCommand::MakeWeapon(2, 5, f(6));

        case VigorCategory::Charge:
            if (holding) {
                const int startF = f(3 + static_cast<int>(std::lround(charge * 2.0f)));
                const int endF = f(6 + static_cast<int>(std::lround(charge * 2.0f)));
                return TriggerCommand::MakeSlopeFeedback(1, 8, startF, endF);
            }
            return TriggerCommand::MakeWeapon(2, 5, f(5));

        case VigorCategory::ReturnToSender:
            if (holding) {
                const int str = f(5 + (charge > 0.6f ? 1 : 0));
                return TriggerCommand::MakeFeedback(2, str);
            }
            return TriggerCommand::MakeFeedback(3, f(4));

        case VigorCategory::OldManWinter:
            if (holding) {
                const int wall = f(4 + static_cast<int>(std::lround(charge * 3.0f)));
                const int lip = std::min(2,wall);
                return TriggerCommand::MakeMultiPosFeedback({0, std::min(1,lip), lip, wall, wall, wall, lip, std::min(1,lip), 0, 0});
            }
            return TriggerCommand::MakeWeapon(2, 4, f(5));

        case VigorCategory::PeepingTom:
            if (holding) {
                return TriggerCommand::MakeFeedback(2, f(3));
            }
            return TriggerCommand::MakeFeedback(3, f(2));

        case VigorCategory::GenericVigor:
            return TriggerCommand::MakeSlopeFeedback(2, 7, f(2), f(5));

        case VigorCategory::None:
        default:
            return TriggerCommand::MakeOff();
    }
}

HapticPulseCommand BuildWeaponShotHaptic(WeaponCategory cat, const ModConfig& cfg) {
    HapticPulseCommand cmd;
    cmd.useHdPreset = true;
    cmd.priority = 72;

    auto s = [&](int v) { return cfg.scaleHapticIntensity(v); };

    switch (cat) {
        case WeaponCategory::Pistol:
            cmd.waveform = HapticWaveform::Triangle;
            cmd.frequencyHz = 165;
            cmd.hdIntensity = s(125);
            cmd.largeMotorLeft = s(65);
            cmd.smallMotorRight = s(150); // right-hand crisp muzzle snap
            cmd.durationMs = 65;
            break;

        case WeaponCategory::HandCannon:
            cmd.waveform = HapticWaveform::Sawtooth;
            cmd.frequencyHz = 78;
            cmd.hdIntensity = s(215);
            cmd.largeMotorLeft = s(155);
            cmd.smallMotorRight = s(230);
            cmd.durationMs = 115;
            cmd.priority = 80;
            break;

        case WeaponCategory::Carbine:
            cmd.waveform = HapticWaveform::Triangle;
            cmd.frequencyHz = 135;
            cmd.hdIntensity = s(150);
            cmd.largeMotorLeft = s(95);
            cmd.smallMotorRight = s(175);
            cmd.durationMs = 75;
            break;

        case WeaponCategory::Burstgun:
            cmd.waveform = HapticWaveform::Square;
            cmd.frequencyHz = 155;
            cmd.hdIntensity = s(145);
            cmd.largeMotorLeft = s(85);
            cmd.smallMotorRight = s(175);
            cmd.durationMs = 65;
            break;

        case WeaponCategory::MachineGun:
            cmd.waveform = HapticWaveform::Square;
            cmd.frequencyHz = 125;
            cmd.hdIntensity = s(135);
            cmd.largeMotorLeft = s(90);
            cmd.smallMotorRight = s(165);
            cmd.durationMs = 55;
            break;

        case WeaponCategory::Repeater:
            cmd.waveform = HapticWaveform::Triangle;
            cmd.frequencyHz = 175;
            cmd.hdIntensity = s(120);
            cmd.largeMotorLeft = s(70);
            cmd.smallMotorRight = s(155);
            cmd.durationMs = 45;
            break;

        case WeaponCategory::CrankGun:
            cmd.waveform = HapticWaveform::Sawtooth;
            cmd.frequencyHz = 90;
            cmd.hdIntensity = s(175);
            cmd.largeMotorLeft = s(140);
            cmd.smallMotorRight = s(195);
            cmd.durationMs = 65;
            cmd.priority = 76;
            break;

        case WeaponCategory::Shotgun:
            cmd.waveform = HapticWaveform::Sawtooth;
            cmd.frequencyHz = 52;
            cmd.hdIntensity = s(245);
            cmd.largeMotorLeft = s(215);
            cmd.smallMotorRight = s(245);
            cmd.durationMs = 150;
            cmd.priority = 84;
            break;

        case WeaponCategory::Heater:
            cmd.waveform = HapticWaveform::PinkNoise;
            cmd.frequencyHz = 65;
            cmd.hdIntensity = s(245);
            cmd.largeMotorLeft = s(225);
            cmd.smallMotorRight = s(240);
            cmd.durationMs = 165;
            cmd.priority = 84;
            break;

        case WeaponCategory::SniperRifle:
            cmd.waveform = HapticWaveform::Sawtooth;
            cmd.frequencyHz = 68;
            cmd.hdIntensity = s(225);
            cmd.largeMotorLeft = s(170);
            cmd.smallMotorRight = s(235);
            cmd.durationMs = 135;
            cmd.priority = 82;
            break;

        case WeaponCategory::RPG:
            cmd.waveform = HapticWaveform::PinkNoise;
            cmd.frequencyHz = 40;
            cmd.hdIntensity = s(255);
            cmd.largeMotorLeft = s(250);
            cmd.smallMotorRight = s(220);
            cmd.durationMs = 230;
            cmd.priority = 86;
            break;

        case WeaponCategory::VolleyGun:
        case WeaponCategory::HailFire:
            cmd.waveform = HapticWaveform::Sawtooth;
            cmd.frequencyHz = 58;
            cmd.hdIntensity = s(210);
            cmd.largeMotorLeft = s(185);
            cmd.smallMotorRight = s(195);
            cmd.durationMs = 140;
            cmd.priority = 80;
            break;

        case WeaponCategory::RadarRange:
            cmd.waveform = HapticWaveform::Sine;
            cmd.frequencyHz = 285;
            cmd.hdIntensity = s(130);
            cmd.largeMotorLeft = s(65);
            cmd.smallMotorRight = s(155);
            cmd.durationMs = 80;
            break;

        case WeaponCategory::Crossbow:
            cmd.waveform = HapticWaveform::Sine;
            cmd.frequencyHz = 210;
            cmd.hdIntensity = s(100);
            cmd.largeMotorLeft = s(40);
            cmd.smallMotorRight = s(125);
            cmd.durationMs = 60;
            break;

        default:
            cmd.waveform = HapticWaveform::Triangle;
            cmd.frequencyHz = 140;
            cmd.hdIntensity = s(130);
            cmd.largeMotorLeft = s(85);
            cmd.smallMotorRight = s(150);
            cmd.durationMs = 70;
            break;
    }
    return cmd;
}

HapticPulseCommand BuildVigorCastHaptic(VigorCategory cat, bool isTrapOrChargeRelease, const ModConfig& cfg) {
    HapticPulseCommand cmd;
    cmd.useHdPreset = true;
    cmd.priority = isTrapOrChargeRelease ? 82 : 76;

    const float trapBoost = isTrapOrChargeRelease ? 1.18f : 1.0f;
    auto s = [&](int v) {
        return cfg.scaleHapticIntensity(static_cast<int>(std::lround(static_cast<float>(v) * trapBoost)));
    };

    // Left-hand Vigors emphasize heavier left-grip motor + distinctive elemental HD waveform
    switch (cat) {
        case VigorCategory::ShockJockey:
            cmd.waveform = HapticWaveform::Square;
            cmd.frequencyHz = 310;
            cmd.hdIntensity = s(175);
            cmd.largeMotorLeft = s(150);
            cmd.smallMotorRight = s(110);
            cmd.durationMs = isTrapOrChargeRelease ? 170 : 120;
            break;

        case VigorCategory::DevilsKiss:
            cmd.waveform = HapticWaveform::PinkNoise;
            cmd.frequencyHz = 72;
            cmd.hdIntensity = s(205);
            cmd.largeMotorLeft = s(210);
            cmd.smallMotorRight = s(95);
            cmd.durationMs = isTrapOrChargeRelease ? 210 : 155;
            break;

        case VigorCategory::MurderOfCrows:
            cmd.waveform = HapticWaveform::WhiteNoise;
            cmd.frequencyHz = 215;
            cmd.hdIntensity = s(160);
            cmd.largeMotorLeft = s(145);
            cmd.smallMotorRight = s(90);
            cmd.durationMs = 150;
            break;

        case VigorCategory::BuckingBronco:
            cmd.waveform = HapticWaveform::Sawtooth;
            cmd.frequencyHz = 56;
            cmd.hdIntensity = s(210);
            cmd.largeMotorLeft = s(220);
            cmd.smallMotorRight = s(85);
            cmd.durationMs = 180;
            break;

        case VigorCategory::Possession:
            cmd.waveform = HapticWaveform::Sine;
            cmd.frequencyHz = 138;
            cmd.hdIntensity = s(135);
            cmd.largeMotorLeft = s(135);
            cmd.smallMotorRight = s(55);
            cmd.durationMs = 165;
            break;

        case VigorCategory::Undertow:
            cmd.waveform = HapticWaveform::Triangle;
            cmd.frequencyHz = 82;
            cmd.hdIntensity = s(195);
            cmd.largeMotorLeft = s(200);
            cmd.smallMotorRight = s(80);
            cmd.durationMs = 185;
            break;

        case VigorCategory::Charge:
            cmd.waveform = HapticWaveform::Sawtooth;
            cmd.frequencyHz = 46;
            cmd.hdIntensity = s(235);
            cmd.largeMotorLeft = s(240);
            cmd.smallMotorRight = s(135);
            cmd.durationMs = 220;
            cmd.priority = 84;
            break;

        case VigorCategory::ReturnToSender:
            cmd.waveform = HapticWaveform::Sine;
            cmd.frequencyHz = 95;
            cmd.hdIntensity = s(190);
            cmd.largeMotorLeft = s(195);
            cmd.smallMotorRight = s(110);
            cmd.durationMs = 175;
            break;

        case VigorCategory::OldManWinter:
            cmd.waveform = HapticWaveform::WhiteNoise;
            cmd.frequencyHz = 360;
            cmd.hdIntensity = s(170);
            cmd.largeMotorLeft = s(145);
            cmd.smallMotorRight = s(120);
            cmd.durationMs = 140;
            break;

        case VigorCategory::PeepingTom:
            cmd.waveform = HapticWaveform::Sine;
            cmd.frequencyHz = 115;
            cmd.hdIntensity = s(85);
            cmd.largeMotorLeft = s(70);
            cmd.smallMotorRight = s(30);
            cmd.durationMs = 110;
            break;

        default:
            cmd.waveform = HapticWaveform::Triangle;
            cmd.frequencyHz = 120;
            cmd.hdIntensity = s(150);
            cmd.largeMotorLeft = s(155);
            cmd.smallMotorRight = s(75);
            cmd.durationMs = 130;
            break;
    }
    return cmd;
}

RgbColor VigorThemeColor(VigorCategory cat) {
    switch (cat) {
        case VigorCategory::Possession:     return {45, 220, 130};  // Emerald green
        case VigorCategory::DevilsKiss:     return {255, 85, 18};   // Fiery ember orange
        case VigorCategory::MurderOfCrows:  return {150, 55, 235};  // Deep raven violet
        case VigorCategory::BuckingBronco:  return {255, 185, 35};  // Warm amber gold
        case VigorCategory::ShockJockey:    return {40, 195, 255};  // Electric cyan
        case VigorCategory::Undertow:       return {25, 125, 255};  // Deep ocean blue
        case VigorCategory::Charge:         return {235, 50, 75};   // Kinetic crimson
        case VigorCategory::ReturnToSender: return {235, 135, 220}; // Magnetic rose-gold
        case VigorCategory::OldManWinter:   return {165, 235, 255}; // Crystalline frost
        case VigorCategory::PeepingTom:     return {115, 125, 180}; // Stealth indigo
        default:                            return {70, 165, 235};  // Columbia sky blue
    }
}

} // namespace bsi_ds
