#pragma once

#include <cstdint>

namespace bsi_ds {

enum class WeaponCategory : uint8_t {
    None = 0,
    Pistol,          // Broadsider Pistol
    HandCannon,      // Paddywhacker Hand Cannon (Revolver)
    Carbine,         // Triple-R Carbine / Fairground Carbine
    Burstgun,        // Vox Burstgun (3-round burst)
    MachineGun,      // Triple-R Machine Gun
    Repeater,        // Vox Repeater (fast auto)
    CrankGun,        // Founder Portable Gatling / Crank Gun (spin-up)
    Shotgun,         // China Broom Shotgun / Fairground Shotgun
    Heater,          // Vox Heater (incinerator shotgun)
    SniperRifle,     // Bird's Eye Sniper Rifle
    RPG,             // Barnstormer RPG
    VolleyGun,       // Founder Volley Gun (Flak)
    HailFire,        // Vox Hail Fire (Flak remote-detonate)
    RadarRange,      // DLC BeamCannon / Microwave
    Crossbow,        // DLC Crossbow (bolts)
    GenericGun,      // Safe fallback for unknown/modded guns
};

enum class VigorCategory : uint8_t {
    None = 0,
    Possession,      // Enrage / Mesmerize
    DevilsKiss,      // DevilsKiss / Incinerate (fire bomb / trap)
    MurderOfCrows,   // MurderOfCrows (swarm)
    BuckingBronco,   // BuckingBronco / RollingThunder (levitation)
    ShockJockey,     // VoltSwarm / ElectricTouch (high-freq electric)
    Undertow,        // Undertow / RiftTethers (water push / pull)
    Charge,          // Charge (lock-on kinetic dash)
    ReturnToSender,  // ReturnToSender (magnetic absorb shield & throw)
    OldManWinter,    // DLC WinterBolt / Frostbite (ice)
    PeepingTom,      // DLC Chameleon (stealth)
    GenericVigor,    // Safe fallback for unknown vigors
};

enum class GameEventType : uint8_t {
    None = 0,
    WeaponFired,           // Real bullet fired (ConsumeAmmo / StandardFire on gun)
    WeaponDryFire,         // Trigger pulled with 0 rounds in mag
    ReloadStart,           // Weapon started reload
    ReloadAmmoInsert,      // Magazine or shell inserted (ReloadAmmo)
    ReloadEnd,             // Reload finished or cancelled
    VigorCast,             // Real vigor cast / trap thrown / release (ConsumeAmmo on vigor)
    VigorNoSalts,          // L2 pressed without enough salts
    VigorChargeStart,      // L2 vigor hold / charge / shield started
    VigorChargeEnd,        // L2 vigor hold / charge / shield ended
    VigorShieldRelease,    // Return to Sender shield dropped / projectile released
    DamageTaken,           // Health reduced (param1 = damageFraction 0..1)
    ShieldAbsorb,          // Shield absorbed hit (param1 = absorbFraction 0..1)
    ShieldBreak,           // Shield fully discharged (AXRechargeShield::OnDischarge)
    ShieldRechargeStart,   // Shield began recharging (AXRechargeShield::OnRecharge)
    MeleeSwing,            // Sky-Hook melee swing started
    MeleeHit,              // Sky-Hook melee connected
    MeleeMiss,             // Sky-Hook melee whiffed
    MeleeExecution,        // Sky-Hook melee execution started
    SkylineAttach,         // Latched onto Sky-Line / Freight Hook
    SkylineDetach,         // Jumped / detached from Sky-Line
    GroundLanding,         // Landed from fall (param1 = impactIntensity 0..1)
    VanillaRumbleAmbient,  // Un-attributed explosion / environmental rumble (param1=left 0..1, param2=right 0..1)
    MenuNavigate, MenuConfirm, MenuBack,
    Footstep,              // param1=strength, param2=1 for player effect (0 for estimate), intParam=side
    AmbientStop,           // Release only the ambient layer, never a combat event
    Interaction,           // intParam = InteractionKind, four-channel grip cue only
};

enum class InteractionKind : int32_t {
    Use, Container, Pickup, Coins, Health, Salts, Ammo,
    Weapon, Vigor, ZoomIn, ZoomOut, Jump, Crouch, Stand, Transfer, Reverse, ShieldFull, Count
};

struct GameEvent {
    GameEventType type = GameEventType::None;
    uint64_t timestampMs = 0;
    WeaponCategory weapon = WeaponCategory::None;
    VigorCategory vigor = VigorCategory::None;
    float param1 = 0.0f;
    float param2 = 0.0f;
    int32_t intParam = 0;
    uint32_t weaponGeneration = 0; // Zero when the producer cannot identify a specific equipped instance.
};

struct GameStateSnapshot {
    uint64_t timestampMs = 0;
    bool inGameplay = false;
    bool paused = false;
    bool inMenu = true;
    bool inLoading = false;
    bool inCinematic = false;
    bool inputLocked = false;
    bool playerAlive = false;
    bool lighthouse = false; // Verified level package, not an inferred weather condition.

    // Right hand: Weapon
    WeaponCategory weapon = WeaponCategory::None;
    char weaponArchetype[64] = {};
    int32_t ammoInMag = 0;
    int32_t maxMagAmmo = 0;
    int32_t spareAmmo = 0;
    bool weaponReloading = false;
    bool weaponFiring = false;
    bool weaponZoomed = false;
    float weaponHeatOrCharge = 0.0f; // 0..1 normalized (CrankGun spin-up / RadarRange heat)

    // Left hand: Vigor
    VigorCategory vigor = VigorCategory::None;
    char vigorArchetype[64] = {};
    int32_t currentSalts = 0;
    int32_t maxSalts = 0;
    int32_t vigorSaltCost = 0;
    bool vigorHasEnoughSalts = false;
    bool vigorHolding = false;       // L2 actively charging/holding vigor
    uint8_t vigorFireMode = 0;       // 0 = tap/primary, 1 = hold/trap
    float vigorHoldSeconds = 0.0f;   // elapsed hold duration for progressive charge feel

    // Player Vitals
    float health = 100.0f;
    float maxHealth = 100.0f;
    bool hasShield = false;
    bool shieldBroken = false;
    bool shieldRecharging = false;
    float shieldFraction = 1.0f;     // 0..1 (exact if shield property derived, else 1 or 0)

    // Movement / Environment
    bool onSkyline = false;
    bool isFalling = false;
    float horizontalSpeedUu = 0.0f;  // UU/s for Sky-Line speed modulation

    // Live raw XInput pad snapshot (read-only)
    uint8_t rawLeftTrigger = 0;
    uint8_t rawRightTrigger = 0;
    uint16_t rawButtons = 0;

    // Session-local serials, never raw UE pointers. Zero is valid for simulated snapshots.
    uint32_t playerGeneration = 0;
    uint32_t weaponGeneration = 0;
    uint32_t vigorGeneration = 0;
};

} // namespace bsi_ds
