#pragma once

#include <cstdint>
#include <cmath>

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

enum class SurfaceMaterial : uint8_t {
    Default = 0,
    Stone,
    Wood,
    Metal,
    Carpet,
    Dirt,
    Grass,
    Gravel,
    Water,
    Stairs,
    Ceramic, HollowWood, HollowMetal, Brick,
};

enum class DamageKind : uint8_t {
    Generic = 0,
    Bullet,
    Explosion,
    Fire,
    Shock,
    Melee,
    Fall,
};

enum class GameEventType : uint8_t {
    None = 0,
    WeaponFired,           // Real bullet fired (ConsumeAmmo / StandardFire on gun); intParam: 0=norm, 1=penultimate, 2=empty; param3=lowAmmoRatio
    WeaponDryFire,         // Trigger pulled with 0 rounds in mag
    ReloadStart,           // Weapon started reload (intParam: 1=empty reload, 0=tactical reload)
    ReloadAmmoInsert,      // Magazine or shell inserted (ReloadAmmo; intParam=inserted count)
    ReloadEnd,             // Reload finished or cancelled (intParam: 1=completed, 0=cancelled)
    VigorCast,             // Real vigor cast / trap thrown / release (ConsumeAmmo on vigor)
    VigorNoSalts,          // L2 pressed without enough salts
    VigorChargeStart,      // L2 vigor hold / charge / shield started
    VigorChargeEnd,        // L2 vigor hold / charge / shield ended (intParam: 1=cancelled, 0=released)
    VigorShieldRelease,    // Return to Sender shield dropped / projectile released
    DamageTaken,           // Health reduced (param1 = damageFraction 0..1; dirX/dirY = player-relative direction)
    ShieldAbsorb,          // Shield absorbed hit (param1 = absorbFraction 0..1; dirX/dirY optional)
    ShieldBreak,           // Shield fully discharged (AXRechargeShield::OnDischarge)
    ShieldRechargeStart,   // Shield began recharging (AXRechargeShield::OnRecharge)
    MeleeSwing,            // Sky-Hook melee swing started
    MeleeHit,              // Sky-Hook melee connected
    MeleeMiss,             // Sky-Hook melee whiffed
    MeleeExecution,        // Sky-Hook melee execution started
    SkylineAttach,         // Latched onto Sky-Line / Freight Hook
    SkylineDetach,         // Jumped / detached from Sky-Line
    GroundLanding,         // Pawn landing effect (param1 = impact; param2 = peak descent UU/s; surface = material)
    VanillaRumbleAmbient,  // Un-attributed explosion / environmental rumble (param1=left 0..1, param2=right 0..1)
    MenuNavigate, MenuConfirm, MenuBack,
    Footstep,              // param1=strength, param2=1 for player effect, intParam=side, surface=material
    AmbientStop,           // Release only the ambient layer, never a combat event
    Interaction,           // intParam = InteractionKind, four-channel grip cue only
    JumpTakeoff,           // Dedicated jump takeoff (never muted by combat or disabled interactions)
    SaltsReady,            // Salts recovered across castable threshold (false -> true)
    VigorTrapArmed,        // Vigor trap/preload armed threshold reached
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
    SurfaceMaterial surface = SurfaceMaterial::Default;
    DamageKind damageKind = DamageKind::Generic;
    float dirX = 0.0f;   // Player-relative horizontal direction: -1=left, +1=right (0,0 = non-directional)
    float dirY = 0.0f;   // Player-relative horizontal direction: +1=front, -1=back
    float param3 = 0.0f; // Extra continuous cue parameter (e.g. remaining mag ratio 0..1 on WeaponFired)
    // Internal capture provenance. Zero identifies legacy previews and tests.
    uint64_t capturedUs = 0;
    uint32_t sequence = 0, worldEpoch = 0, playerGeneration = 0;
    uint32_t vigorGeneration = 0, action = 0;
    bool inferred = false;
    uint64_t submitMs = 0; // worker submission for admitted PCM events
    uint64_t separateMotorMs = 0; // proven new, long native source after a dedicated cue
};

// Internal worker-to-render data only. No object identifiers or pointers.
struct SceneTexture {
    float windLeft = 0, windRight = 0;
    float impactLeft = 0, impactRight = 0;
    float impactHz = 0;
    float rail = 0; // Wwise evidence only, never a proxy for physical travel
    float railMotion = 0, railSlope = 0, railTurn = 0, railElectric = 0;
    float rain = 0;
    float machine = 0, machineHz = 0;
    float cueLeft = 0, cueRight = 0, cueHz = 0;
    struct Accent { float left = 0, right = 0, hz = 0; bool result = false; };
    Accent additional[3]{};
    float machinePan = 0; // signed listener-relative direction, 0 if unlocated
    bool cueResult = false;
    bool ownsRumble = false, caughtItem = false;
    float nativePitch = 0; // Hz offset on an existing translated motor only
};

// Validated copies only. Never transfer UE pointers to the worker.
struct WaveObservation {
    uint64_t observed = 0, onset = 0;
    uint32_t serial = 0;
    int length = 0, amplitude = 0, function = 0;
    bool sustained = false;
};
struct WeatherObservation {
    uint64_t observed = 0;
    float intensity = 0, x = 0, y = 0;
    uint8_t gust = 0;
};
struct SupportObservation {
    uint64_t observed = 0;
    uint32_t serial = 0;
    float speed = 0, vertical = 0, relative = 0;
    bool displaced = false;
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
    bool isCrouched = false;
    bool waitingForCatch = false;
    bool isOnStairs = false;
    float horizontalSpeedUu = 0.0f;  // UU/s for Sky-Line & locomotion modulation
    float verticalSpeedUu = 0.0f;    // UU/s signed vertical velocity (+up, -down)
    float skylineInputY = 0.0f;      // [-1..+1] real T-Bar stick (<0 brake, >0 boost)
    float skylineAccelDelta = 0.0f;  // live DynamicSpeedOffset on Sky-Line
    int32_t vigorPreloadLevel = 0;   // real AXWeapon preload/charge level (>0 = trap/preload armed)
    SurfaceMaterial groundSurface = SurfaceMaterial::Default;

    // Live raw XInput pad snapshot (read-only)
    uint8_t rawLeftTrigger = 0;
    uint8_t rawRightTrigger = 0;
    uint16_t rawButtons = 0;

    // Session-local serials, never raw UE pointers. Zero is valid for simulated snapshots.
    uint32_t inputEpoch = 0; // Slot loss/source changes, including a reconnect between drains.
    uint32_t worldEpoch = 0; // Pawn/map identity, stable across menu and scripted input locks.
    uint32_t playerGeneration = 0;
    uint32_t weaponGeneration = 0;
    uint32_t vigorGeneration = 0;
    WaveObservation wave{};
    SupportObservation support{};
    WeatherObservation weather{};
    uint64_t nativeSampleAt = 0;
    int nativeSegmentMs = 0;
    float velocityX = 0, velocityY = 0;
    SceneTexture scene{};

    // Both velocity components are from the same validated pawn displacement.
    // This is a travel estimate, not an additional attachment signal.
    float RailSpeed() const {
        if (!onSkyline || !std::isfinite(horizontalSpeedUu) || !std::isfinite(verticalSpeedUu) ||
            horizontalSpeedUu<0 || horizontalSpeedUu>3500 || std::abs(verticalSpeedUu)>4000) return 0;
        return std::sqrt(horizontalSpeedUu*horizontalSpeedUu+verticalSpeedUu*verticalSpeedUu);
    }
};

} // namespace bsi_ds
