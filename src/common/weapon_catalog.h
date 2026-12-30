#pragma once

#include "common/config.h"
#include "common/game_state.h"
#include "transport/controller_backend.h"

namespace bsi_ds {

struct RgbColor {
    uint8_t r;
    uint8_t g;
    uint8_t b;
};

// Classifies an XWeapon ObjectArchetype name into a WeaponCategory (guns) or VigorCategory (vigors).
WeaponCategory ClassifyWeaponArchetype(const char* archetypeName);
VigorCategory ClassifyVigorArchetype(const char* archetypeName);

const char* WeaponCategoryName(WeaponCategory cat);
const char* VigorCategoryName(VigorCategory cat);

// Computes the right-trigger (R2) profile for the current weapon and live state.
// measuredAutoHz > 0 dynamically syncs automatic weapon trigger vibration to live measured fire cadence.
TriggerCommand BuildWeaponTrigger(const GameStateSnapshot& st,
                                  bool recentlyFired,
                                  bool inRecoilKick,
                                  const ModConfig& cfg,
                                  int measuredAutoHz = 0);

// Computes the left-trigger (L2) profile for the current vigor and live state.
TriggerCommand BuildVigorTrigger(const GameStateSnapshot& st,
                                 const ModConfig& cfg,
                                 bool inVigorReleaseKick = false);

// Computes the per-shot HD haptic / asymmetric rumble pulse for a real weapon shot.
HapticPulseCommand BuildWeaponShotHaptic(WeaponCategory cat, const ModConfig& cfg);

// Computes the HD haptic / asymmetric rumble pulse for a real vigor cast or release.
HapticPulseCommand BuildVigorCastHaptic(VigorCategory cat, bool isTrapOrChargeRelease, const ModConfig& cfg);

// Returns the signature lightbar theme color for a vigor.
RgbColor VigorThemeColor(VigorCategory cat);

// Returns true for automatic / continuous-fire weapons that transition to trigger vibration while actively firing.
bool IsAutomaticWeapon(WeaponCategory cat);

} // namespace bsi_ds
