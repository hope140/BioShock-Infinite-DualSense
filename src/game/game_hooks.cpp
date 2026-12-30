#include "game/game_hooks.h"
#include "game/exploration.h"
#include "game/interaction_points.h"
#include "game/interactions.h"
#include "game/feedback_state.h"
#include "game/immersion.h"

#include "common/event_queue.h"
#include "common/logger.h"
#include "game/event_capture.h"
#include "common/weapon_catalog.h"
#include "game/patterns.h"
#include "game/ue3_reflect.h"
#include "transport/dualsense_input_bridge.h"

#include <MinHook.h>
#include <windows.h>
#include <Xinput.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <mutex>

namespace bsi_ds::hooks {
namespace {

using FVector = capture::Position;

struct FRotator {
    int32_t pitch, yaw, roll;
};

// ---- Shared thread-safe telemetry bridge (Game/XInput threads -> Worker thread) ----
std::mutex g_stateMtx;
GameStateSnapshot g_snapshot{};
detail::PlayerInput g_playerInput{};
exploration::Capture g_exploration{};
exploration::Interactions g_interactions{};
detail::SceneRumble g_sceneRumble{};
bool g_gameMotorActive = false; // Protected by g_stateMtx.
uint64_t g_nextLevelCheck = 0;
bool g_inLighthouse = false;
std::atomic<bool> g_sceneAudioReady{false};
GameEventQueue g_eventQueue;

std::atomic<bool> g_hooksActive{false};
std::atomic<uint32_t> g_callbacksInFlight{0};
std::mutex g_dynamicHookMtx;
bool g_enableDetailedMelee = false; // Published at Install, immutable until callbacks drain.
bool g_footstepHook = false; // Same lifetime as g_enableDetailedMelee.

// Count the original call too: its MinHook trampoline must stay allocated
// until every detour that entered before disabling hooks has returned.
struct CallbackScope {
    CallbackScope() { g_callbacksInFlight.fetch_add(1, std::memory_order_acq_rel); }
    ~CallbackScope() { g_callbacksInFlight.fetch_sub(1, std::memory_order_acq_rel); }
    CallbackScope(const CallbackScope&) = delete;
    CallbackScope& operator=(const CallbackScope&) = delete;
};

bool HooksActive() { return g_hooksActive.load(std::memory_order_acquire); }

std::atomic<bool> g_nativeSlotIsDualSense{false};
std::atomic<bool> g_suppressVanillaRumble{true};
std::atomic<bool> g_translateAmbientRumble{true};
std::atomic<uint64_t> g_outputReadyMs{0};
std::atomic<bool> g_inputBridgeEnabled{false};
std::atomic<bool> g_enablePsButtonIcons{true};
std::atomic<bool> g_psButtonIconsActive{false};
std::atomic<bool> g_enableDiagnosticTrace{false};

DualSenseInputBridge& InputBridge() {
    // Process lifetime. A static DualSenseInputBridge would join its reader
    // from CRT process detach under the loader lock. Uninstall stops it explicitly.
    static auto* bridge = new DualSenseInputBridge();
    return *bridge;
}

std::atomic<uint32_t> g_gameTid{0};
std::atomic<void*> g_latchedPc{nullptr};
std::atomic<void*> g_latchedPawn{nullptr};
std::atomic<void*> g_latchedShield{nullptr};

bool OnGameThread() {
    return HooksActive() && g_gameTid.load(std::memory_order_relaxed) == GetCurrentThreadId();
}

// Telemetry counters
std::atomic<uint32_t> g_viewPointCalls{0};
std::atomic<uint32_t> g_samplesPublished{0};
std::atomic<uint32_t> g_playingSamples{0};
std::atomic<uint32_t> g_playerStepEffects{0};
std::atomic<const char*> g_sampleStage{"idle"};
std::atomic<uint32_t> g_weaponFireEvents{0};
std::atomic<uint32_t> g_vigorCastEvents{0};
std::atomic<uint32_t> g_reloadEvents{0};
std::atomic<uint32_t> g_shieldEvents{0};
std::atomic<uint32_t> g_meleeEvents{0};
std::atomic<uint32_t> g_skylineEvents{0};
std::atomic<uint32_t> g_xinputGetCalls{0};
std::atomic<uint32_t> g_xinputSetCalls{0};
std::atomic<uint32_t> g_nonzeroRumble{0};
std::atomic<uint32_t> g_bridgeReads{0}, g_nativeReads{0}, g_missingReads{0}, g_lastInputError{0};
std::atomic<uint32_t> g_translatedRumble{0};
std::atomic<uint32_t> g_vanillaRumbleSuppressed{0};
int g_installedCount = 0;
int g_failedCount = 0;
bool g_mhInit = false;

void PushEvent(const GameEvent& ev) {
    std::lock_guard<std::mutex> lock(g_stateMtx);
    g_eventQueue.Push(ev);
}

// Cache only successfully resolved names. A reused actor with a different
// archetype or a transient reflection miss must not permanently select a wrong category.
struct CachedWeaponId {
    capture::Equipment id{};
    bool identified = false;
    WeaponCategory weaponCat = WeaponCategory::None;
    VigorCategory vigorCat = VigorCategory::None;
    int32_t maxMag = 0;
    char name[64] = {};
};
CachedWeaponId g_cachedRh{};
CachedWeaponId g_cachedLh{};

bool RefreshWeaponId(const void* obj, bool isVigor, CachedWeaponId& cache) {
    const void* archetype = nullptr;
    if (obj) patterns::ReadField(obj, patterns::kUObjectArchetypeOffset, archetype);
    const bool changed = cache.id.Observe(obj, archetype);
    cache.identified = archetype != nullptr;
    if (changed) {
        cache.name[0] = '\0';
        cache.weaponCat = WeaponCategory::None;
        cache.vigorCat = VigorCategory::None;
        cache.maxMag = 0;
    }
    if (!archetype || cache.name[0]) return changed;
    char name[64]{};
    if (!reflect::ObjectName(archetype, name, sizeof(name)) || !name[0]) return changed;
    strcpy_s(cache.name, name);
    if (isVigor) {
        cache.vigorCat = ClassifyVigorArchetype(cache.name);
        log::Info("Equipped Vigor changed -> '%s' (%s)", cache.name, VigorCategoryName(cache.vigorCat));
    } else {
        cache.weaponCat = ClassifyWeaponArchetype(cache.name);
        log::Info("Equipped Gun changed -> '%s' (%s)", cache.name, WeaponCategoryName(cache.weaponCat));
    }
    return changed;
}

// ---- Safe SEH-isolated engine getter calls (verified C++ RVA + arity) ----
using IntGetterFn = int32_t(__fastcall*)(void* self, void* edx);
using IntArgGetterFn = int32_t(__fastcall*)(void* self, void* edx, uint32_t arg);

bool SafeCallIntGetter(uint32_t rva, void* obj, int32_t& outVal) {
    if (!obj || !patterns::IsBuildVerified()) return false;
    const uint8_t* fnPtr = patterns::RvaToPtr(rva, 8);
    if (!fnPtr) return false;
    __try {
        auto fn = reinterpret_cast<IntGetterFn>(const_cast<uint8_t*>(fnPtr));
        outVal = fn(obj, nullptr);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool SafeCallIntArgGetter(uint32_t rva, void* obj, uint32_t arg, int32_t& outVal) {
    if (!obj || !patterns::IsBuildVerified()) return false;
    const uint8_t* fnPtr = patterns::RvaToPtr(rva, 8);
    if (!fnPtr) return false;
    __try {
        auto fn = reinterpret_cast<IntArgGetterFn>(const_cast<uint8_t*>(fnPtr));
        outVal = fn(obj, nullptr, arg);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void* ReadPawnFromPc(void* pc) {
    void* pawn = nullptr;
    if (!patterns::ReadField(pc, patterns::kPcPawnOffset, pawn) ||
        !patterns::IsMemoryReadable(pawn, patterns::kPawnDeadFlagsOffset + 4)) return nullptr;
    return pawn;
}

void* ReadWeaponOwner(void* weapon) {
    void* owner = nullptr;
    return patterns::ReadField(weapon, patterns::kWeaponOwnerPawnOffset, owner) ? owner : nullptr;
}

bool IsPlayerWeapon(void* weapon) {
    if (!OnGameThread()) return false;
    void* playerPawn = g_latchedPawn.load(std::memory_order_relaxed);
    if (!playerPawn || !weapon) return false;
    return ReadWeaponOwner(weapon) == playerPawn;
}

using capture::Hand;

Hand WeaponHand(void* weapon) {
    uint8_t ownAmmo = 0;
    if (!patterns::ReadField(weapon, patterns::kWeaponUsesOwnAmmoOffset, ownAmmo)) return Hand::Unknown;
    return ownAmmo ? Hand::Gun : Hand::Vigor;
}

struct Inventory {
    capture::HandSlot gun{}, vigor{};
    void* melee = nullptr;
};

Inventory ReadEquippedWeapons(void* pawn) {
    Inventory slots{};
    void* mgr = nullptr;
    if (!patterns::ReadField(pawn, patterns::kPawnInventoryMgrOffset, mgr) || !mgr ||
        !patterns::ReadField(mgr, patterns::kMgrMeleeSlotOffset, slots.melee)) return slots;
    auto readSlot = [mgr](uint32_t indexOffset) -> capture::HandSlot {
        uint32_t index = 0;
        if (!patterns::ReadField(mgr, indexOffset, index)) return {};
        if (!capture::IsHandIndex(index, patterns::kMgrMaxSlotIndex)) return {nullptr, true};
        void* item = nullptr;
        if (!patterns::ReadField(mgr, patterns::kMgrMeleeSlotOffset + index * sizeof(void*), item)) return {};
        return {item, true};
    };
    slots.gun = readSlot(patterns::kMgrRhIndexOffset);
    slots.vigor = readSlot(patterns::kMgrLhIndexOffset);
    return slots;
}

// ---- Dynamic reflection properties scoped to the current object/class ----
struct BoolProp {
    const char* name;
    uint32_t off = 0;
    uint32_t mask = 0;
    int state = 0; // 0=pending, 1=ok, -1=absent
};
BoolProp g_propCine{"bCinematicMode"};
BoolProp g_propInCine{"bInCinematicMode"};

int32_t g_fnMoveIgnoredIdx = -1;
int32_t g_fnLookIgnoredIdx = -1;
bool g_fnIgnoredTried = false;

uint32_t g_pawnMaxHealthOff = 0;
int g_pawnMaxHealthState = 0;

uint32_t g_pawnShieldOff = 0;
int g_pawnShieldState = 0;

uint32_t g_shieldCurOff = 0;
uint32_t g_shieldMaxOff = 0;
int g_shieldPropsState = 0;

bool ReadBoolProp(const void* obj, const BoolProp& p) {
    uint32_t value = 0;
    return p.state == 1 && patterns::ReadField(obj, p.off, value) && (value & p.mask) != 0;
}

// ---- Game-thread sampler state ----
capture::SampleGate g_sampleGate{};
uint64_t g_lastSlowPollMs = 0;
bool g_cachedInputLocked = false;
capture::PlayerLife g_life{};
capture::Movement g_movement{};
capture::Shield g_shield{};
capture::VigorHold g_hold{};
capture::Reload g_reload{};
capture::FireAttempt* g_attempt = nullptr;
capture::Retry g_healthRetry{}, g_shieldRetry{}, g_meterRetry{}, g_cineRetry{};
capture::ClassKey g_pcClass{}, g_pawnClass{}, g_meterClass{};
const void* g_shieldClass = nullptr;
float g_prevHealth = -1.0f;
float g_observedMaxHealth = 100.0f;
uint64_t g_lastDryFireMs = 0;
uint64_t g_lastNoSaltsMs = 0;
uint64_t g_lastDirectDamageMs = 0;
uint64_t g_lastDirectSkylineDetachMs = 0;
uint64_t g_lastTraceFireMs = 0;
FVector g_lastViewLoc{};
int32_t g_lastViewYaw = 0;
bool g_hasViewPose = false;
const void* g_lastFloorMatPtr = nullptr;
SurfaceMaterial g_lastFloorMat = SurfaceMaterial::Default;
bool g_vigorTrapArmedNotified = false;
capture::SaltsThreshold g_saltsThreshold{};

SurfaceMaterial ResolveFloorSurface(void* pawn) {
    void* physMat = nullptr;
    if (!pawn || !patterns::ReadField(pawn, patterns::kPawnFloorPhysMatOffset, physMat) || !physMat) {
        return SurfaceMaterial::Default;
    }
    if (physMat == g_lastFloorMatPtr) return g_lastFloorMat;
    g_lastFloorMatPtr = physMat;
    g_lastFloorMat = SurfaceMaterial::Default;

    const void* obj = physMat;
    char firstName[96]{};
    for (int depth = 0; depth < 4 && obj; ++depth) {
        int32_t nameIdx = -1;
        char nameBuf[96]{};
        if (patterns::ReadField(obj, patterns::kUObjectNameIndexOffset, nameIdx) &&
            patterns::FNameText(nameIdx, nameBuf, sizeof(nameBuf)) && nameBuf[0]) {
            if (depth == 0) strcpy_s(firstName, nameBuf);
            const SurfaceMaterial mat = ClassifySurfaceMaterial(nameBuf);
            if (mat != SurfaceMaterial::Default) {
                g_lastFloorMat = mat;
                if (g_enableDiagnosticTrace.load(std::memory_order_relaxed)) {
                    log::Info("Trace: Surface '%s' -> %s (depth=%d)", nameBuf, SurfaceMaterialName(mat), depth);
                }
                break;
            }
        }
        const void* arch = nullptr;
        if (!patterns::ReadField(obj, patterns::kUObjectArchetypeOffset, arch) || arch == obj) break;
        obj = arch;
    }
    if (g_lastFloorMat == SurfaceMaterial::Default && firstName[0] &&
        g_enableDiagnosticTrace.load(std::memory_order_relaxed)) {
        log::Info("Trace: Unmapped PhysicalMaterial '%s' -> Default", firstName);
    }
    return g_lastFloorMat;
}

DamageKind ClassifyDamageTypeObject(const void* dmgType) {
    if (!dmgType) return DamageKind::Generic;
    const void* obj = dmgType;
    for (int depth = 0; depth < 3 && obj; ++depth) {
        int32_t nameIdx = -1;
        char nameBuf[96]{};
        if (patterns::ReadField(obj, patterns::kUObjectNameIndexOffset, nameIdx) &&
            patterns::FNameText(nameIdx, nameBuf, sizeof(nameBuf)) && nameBuf[0]) {
            char low[96]{};
            size_t len = 0;
            for (; nameBuf[len] && len + 1 < sizeof(low); ++len) {
                low[len] = (nameBuf[len] >= 'A' && nameBuf[len] <= 'Z')
                    ? static_cast<char>(nameBuf[len] + ('a' - 'A')) : nameBuf[len];
            }
            low[len] = '\0';
            auto has = [&](const char* needle) { return std::strstr(low, needle) != nullptr; };
            if (has("explos") || has("rpg") || has("rocket") || has("grenade") || has("flak") || has("blast") || has("mortar"))
                return DamageKind::Explosion;
            if (has("fire") || has("burn") || has("flame") || has("incin") || has("devil") || has("heater"))
                return DamageKind::Fire;
            if (has("shock") || has("electr") || has("volt") || has("lightning") || has("arc"))
                return DamageKind::Shock;
            if (has("melee") || has("hook") || has("bash") || has("handyman") || has("punch") || has("slam"))
                return DamageKind::Melee;
            if (has("fall") || has("crush"))
                return DamageKind::Fall;
            if (has("bullet") || has("shot") || has("pistol") || has("rifle") || has("carbine") || has("sniper") || has("gun"))
                return DamageKind::Bullet;
        }
        const void* arch = nullptr;
        if (!patterns::ReadField(obj, patterns::kUObjectArchetypeOffset, arch) || arch == obj) break;
        obj = arch;
    }
    return DamageKind::Generic;
}

bool IsTrapCapableVigor(VigorCategory v) {
    switch (v) {
        case VigorCategory::DevilsKiss:
        case VigorCategory::MurderOfCrows:
        case VigorCategory::BuckingBronco:
        case VigorCategory::ShockJockey:
        case VigorCategory::OldManWinter:
            return true;
        default:
            return false;
    }
}

void SelectShield(void* shield) {
    const void* cls = nullptr;
    if (shield) patterns::ReadField(shield, patterns::kUObjectClassOffset, cls);
    if (shield == g_latchedShield.load(std::memory_order_relaxed) && cls == g_shieldClass) return;
    g_latchedShield.store(shield, std::memory_order_relaxed);
    g_shieldClass = cls;
    g_shield = {};
    if (g_meterClass.Changed(cls)) {
        g_shieldPropsState = 0;
        g_meterRetry = {};
    }
}

void ResetPerPawnTransientState() {
    g_prevHealth = -1.0f;
    g_observedMaxHealth = 100.0f;
    g_movement = {};
    g_hold = {};
    g_reload = {};
    g_shield = {};
    g_lastDryFireMs = g_lastNoSaltsMs = 0;
    g_lastDirectDamageMs = g_lastDirectSkylineDetachMs = 0;
    g_hasViewPose = false;
    g_lastFloorMatPtr = nullptr;
    g_lastFloorMat = SurfaceMaterial::Default;
    g_vigorTrapArmedNotified = false;
    g_saltsThreshold = {};
    SelectShield(nullptr);
    RefreshWeaponId(nullptr, false, g_cachedRh);
    RefreshWeaponId(nullptr, true, g_cachedLh);
}

bool SelectHand(void* obj, Hand hand) {
    if (hand == Hand::Gun && RefreshWeaponId(obj, false, g_cachedRh)) {
        g_lastDryFireMs = 0;
        g_reload = {};
    }
    if (hand == Hand::Vigor && RefreshWeaponId(obj, true, g_cachedLh)) {
        g_lastNoSaltsMs = 0;
        g_hold = {};
        g_vigorTrapArmedNotified = false;
        g_saltsThreshold = {};
    }
    return hand == Hand::Gun ? g_cachedRh.identified && g_cachedRh.weaponCat != WeaponCategory::None
                             : g_cachedLh.identified && g_cachedLh.vigorCat != VigorCategory::None;
}

// Do not call engine getters on unowned items, empty-hand placeholders or
// melee objects. Some getters dispatch through object-specific virtual methods.
bool SelectEquippedHand(const Inventory& slots, void* pawn, Hand hand) {
    void* item = (hand == Hand::Gun ? slots.gun : slots.vigor).item;
    void* other = (hand == Hand::Gun ? slots.vigor : slots.gun).item;
    if (item && !capture::ValidHand(item, slots.melee, other, pawn, ReadWeaponOwner(item),
                                    WeaponHand(item), hand)) item = nullptr;
    return SelectHand(item, hand);
}

// The old weapon can finish firing or reloading after the slot changed.
// Verify the live slot before changing the new hand's hold/reload state.
Hand EquippedHand(void* obj) {
    if (!IsPlayerWeapon(obj)) return Hand::Unknown;
    const auto hand = WeaponHand(obj);
    if (hand == Hand::Unknown) return hand;
    const auto slots = ReadEquippedWeapons(g_latchedPawn.load(std::memory_order_relaxed));
    const auto& slot = hand == Hand::Gun ? slots.gun : slots.vigor;
    const auto& cached = hand == Hand::Gun ? g_cachedRh : g_cachedLh;
    const auto& opposite = hand == Hand::Gun ? slots.vigor : slots.gun;
    if (obj == slots.melee || obj == opposite.item || !slot.Matches(obj, cached.id.object)) return Hand::Unknown;
    return SelectHand(obj, hand) ? hand : Hand::Unknown;
}

bool LocalController(void* self);

// Static startup melee hooks (all 3 melee classes share identical vtable targets 0x833480 & 0x834890).
// Eliminates mid-frame SuspendThread hooking completely!
using VoidThiscallFn = void(__fastcall*)(void* self, void* edx);
VoidThiscallFn g_origStaticMeleePerform = nullptr;
VoidThiscallFn g_origStaticMeleeMiss = nullptr;
bool g_staticMeleeReady = false;
capture::MeleeSwing* g_swing = nullptr;
const void* g_meleeObject = nullptr;

void __fastcall DetourStaticMeleePerform(void* self, void* edx) {
    CallbackScope callback;
    if (!g_staticMeleeReady || !OnGameThread() || !self || self != g_meleeObject) {
        if (g_origStaticMeleePerform) g_origStaticMeleePerform(self, edx);
        return;
    }
    const auto generation = g_life.generation;
    capture::MeleeSwing swing{self};
    auto* previous = g_swing;
    g_swing = &swing;
    if (g_origStaticMeleePerform) g_origStaticMeleePerform(self, edx);
    g_swing = previous;
    const auto outcome = swing.Result(HooksActive() && generation == g_life.generation &&
                                      self == g_meleeObject && g_staticMeleeReady);
    if (outcome != GameEventType::None) {
        g_meleeEvents.fetch_add(1, std::memory_order_relaxed);
        PushEvent({outcome, GetTickCount64()});
    }
}

void __fastcall DetourStaticMeleeMiss(void* self, void* edx) {
    CallbackScope callback;
    if (g_staticMeleeReady && OnGameThread() && g_swing) g_swing->Miss(self);
    if (g_origStaticMeleeMiss) g_origStaticMeleeMiss(self, edx);
}

// 360-degree directional & typed damage observer: AXPlayerController::OnPlayerTookDamage (RVA 0x6F18B0, ret 4)
using OnPlayerTookDamageFn = void(__fastcall*)(void* self, void* edx, const void* dmgInfo);
OnPlayerTookDamageFn g_origOnPlayerTookDamage = nullptr;

void __fastcall DetourOnPlayerTookDamage(void* self, void* edx, const void* dmgInfo) {
    CallbackScope callback;
    if (g_origOnPlayerTookDamage) g_origOnPlayerTookDamage(self, edx, dmgInfo);
    if (!dmgInfo || !LocalController(self) || !g_life.playing) return;

    float dmgAmount = 0.0f;
    if (!patterns::ReadField(dmgInfo, patterns::kDmgInfoAmountOffset, dmgAmount) ||
        !std::isfinite(dmgAmount) || dmgAmount <= 0.1f) return;

    const void* dmgType = nullptr;
    const void* causer = nullptr;
    FVector origin{};
    FVector hitLoc{};
    patterns::ReadField(dmgInfo, patterns::kDmgInfoTypeOffset, dmgType);
    patterns::ReadField(dmgInfo, patterns::kDmgInfoCauserOffset, causer);
    const bool hasOrigin = patterns::ReadField(dmgInfo, patterns::kDmgInfoOriginOffset, origin) &&
                           std::isfinite(origin.x) && std::isfinite(origin.y) && std::isfinite(origin.z) &&
                           (std::fabs(origin.x) + std::fabs(origin.y) + std::fabs(origin.z) > 0.5f);
    const bool hasHitLoc = patterns::ReadField(dmgInfo, patterns::kDmgInfoHitLocOffset, hitLoc) &&
                           std::isfinite(hitLoc.x) && std::isfinite(hitLoc.y) && std::isfinite(hitLoc.z) &&
                           (std::fabs(hitLoc.x) + std::fabs(hitLoc.y) + std::fabs(hitLoc.z) > 0.5f);

    FVector src{};
    bool hasSrc = false;
    if (hasOrigin) {
        src = origin;
        hasSrc = true;
    } else if (causer && patterns::ReadField(causer, patterns::kActorLocationOffset, src) &&
               std::isfinite(src.x) && std::isfinite(src.y)) {
        hasSrc = true;
    } else if (hasHitLoc) {
        src = hitLoc;
        hasSrc = true;
    }

    float dirX = 0.0f;
    float dirY = 0.0f;
    if (hasSrc && g_hasViewPose) {
        const float vx = src.x - g_lastViewLoc.x;
        const float vy = src.y - g_lastViewLoc.y;
        const float dist = std::sqrt(vx * vx + vy * vy);
        if (dist > 1.0f) {
            const float inv = 1.0f / dist;
            const float nx = vx * inv;
            const float ny = vy * inv;
            const float yawRad = static_cast<float>(g_lastViewYaw) * (6.28318530718f / 65536.0f);
            const float cy = std::cos(yawRad);
            const float sy = std::sin(yawRad);
            // UE3 left-handed Z-up: Forward=(cos, sin), Right=(-sin, cos)
            dirY = std::clamp(nx * cy + ny * sy, -1.0f, 1.0f);
            dirX = std::clamp(-nx * sy + ny * cy, -1.0f, 1.0f);
        }
    }

    const uint64_t now = GetTickCount64();
    g_lastDirectDamageMs = now;
    GameEvent ev{GameEventType::DamageTaken, now};
    ev.param1 = std::clamp(dmgAmount / std::max(50.0f, g_observedMaxHealth), 0.08f, 1.0f);
    ev.damageKind = ClassifyDamageTypeObject(dmgType);
    ev.dirX = dirX;
    ev.dirY = dirY;
    PushEvent(ev);

    if (g_enableDiagnosticTrace.load(std::memory_order_relaxed)) {
        log::Info("Trace: DamageTaken amt=%.1f kind=%u dir=(%.2f,%.2f)",
                  dmgAmount, static_cast<unsigned>(ev.damageKind), dirX, dirY);
    }
}

// Verified Sky-Line native detach observer: AXPlayerController::OnPlayerLeftSkyline (RVA 0x6F17E0, ret 0)
VoidThiscallFn g_origOnPlayerLeftSkyline = nullptr;

void __fastcall DetourOnPlayerLeftSkyline(void* self, void* edx) {
    CallbackScope callback;
    if (g_origOnPlayerLeftSkyline) g_origOnPlayerLeftSkyline(self, edx);
    if (!LocalController(self) || !g_life.playing) return;
    const uint64_t now = GetTickCount64();
    g_lastDirectSkylineDetachMs = now;
    g_skylineEvents.fetch_add(1, std::memory_order_relaxed);
    PushEvent({GameEventType::SkylineDetach, now});
}

void SampleGameStateOnGameThread(void* pc, uint64_t nowMs, uint64_t previousMs) {
    const bool gap = !detail::IsFresh(previousMs, nowMs);
    const float dtSec = gap ? 0.016f : std::max(0.005f, static_cast<float>(nowMs - previousMs) * 0.001f);
    g_sampleStage.store("controller", std::memory_order_relaxed);
    const bool namesReady = reflect::EnsureDerived(pc);
    const void* pcClass = nullptr;
    patterns::ReadField(pc, patterns::kUObjectClassOffset, pcClass);
    const bool classChanged = g_pcClass.Changed(pcClass);
    if (pc != g_life.controller || classChanged) {
        g_lastSlowPollMs = 0;
        g_cachedInputLocked = false;
    }
    if (classChanged) {
        g_propCine.state = g_propInCine.state = 0;
        g_cineRetry = {};
        if (g_fnMoveIgnoredIdx < 0 || g_fnLookIgnoredIdx < 0) g_fnIgnoredTried = false;
    }
    if (pcClass && namesReady && (g_propCine.state != 1 || g_propInCine.state != 1) && g_cineRetry.Try(nowMs)) {
        for (auto* prop : {&g_propCine, &g_propInCine}) {
            if (prop->state != 1) prop->state = reflect::FindBoolPropertyBit(pc, prop->name, &prop->off, &prop->mask) ? 1 : -1;
        }
    }

    // Slow 500ms poll for IsMoveInputIgnored / IsLookInputIgnored via cached FName indices
    if (nowMs - g_lastSlowPollMs >= 500) {
        g_sampleStage.store("input-lock", std::memory_order_relaxed);
        g_lastSlowPollMs = nowMs;
        if (!g_fnIgnoredTried && patterns::FNameCount() > 0) {
            g_fnIgnoredTried = true;
            g_fnMoveIgnoredIdx = patterns::FNameFind("IsMoveInputIgnored");
            g_fnLookIgnoredIdx = patterns::FNameFind("IsLookInputIgnored");
        }
        bool locked = false;
        for (int32_t idx : {g_fnMoveIgnoredIdx, g_fnLookIgnoredIdx}) {
            if (idx > 0) {
                uint8_t parms[64] = {};
                if (reflect::CallByNameIndex(pc, idx, parms)) {
                    int32_t ret = 0;
                    std::memcpy(&ret, parms, sizeof(ret));
                    if (ret != 0) locked = true;
                }
            }
        }
        g_cachedInputLocked = locked;
    }

    g_sampleStage.store("player", std::memory_order_relaxed);
    int32_t pauseVal = 0;
    int32_t loadVal = 0;
    SafeCallIntGetter(patterns::kPcIsInPauseScreenFlowRva, pc, pauseVal);
    SafeCallIntGetter(patterns::kPcIsLoadingMovieShowingRva, pc, loadVal);

    const bool cineBit = pcClass && (ReadBoolProp(pc, g_propCine) || ReadBoolProp(pc, g_propInCine));
    void* pawn = ReadPawnFromPc(pc);

    GameStateSnapshot snap{};
    snap.timestampMs = nowMs;
    snap.paused = (pauseVal != 0);
    snap.inLoading = (loadVal != 0);
    snap.inCinematic = cineBit;
    snap.inputLocked = g_cachedInputLocked;

    bool validPlayerInput = false;
    {
        std::lock_guard<std::mutex> lock(g_stateMtx);
        validPlayerInput = g_playerInput.Apply(snap, nowMs);
    }

    uint32_t deadFlags = 0;
    float curHealth = 0;
    uint8_t phys = 0;
    const void* pawnClass = nullptr;
    const bool readable = pawn && patterns::ReadField(pawn, patterns::kPawnDeadFlagsOffset, deadFlags) &&
                          patterns::ReadField(pawn, patterns::kPawnHealthOffset, curHealth) &&
                          patterns::ReadField(pawn, patterns::kActorPhysicsOffset, phys);
    if (readable) patterns::ReadField(pawn, patterns::kUObjectClassOffset, pawnClass);
    snap.inGameplay = readable;
    snap.inMenu = !readable;
    snap.playerAlive = readable && (deadFlags & 1u) == 0;
    const bool playing = snap.playerAlive && !snap.paused && !snap.inLoading &&
                         !snap.inCinematic && !snap.inputLocked;
    const bool newLife = g_life.Observe(pc, pawn, pawnClass, playing, gap);
    if (newLife) ResetPerPawnTransientState();
    if (g_pawnClass.Changed(pawnClass)) {
        g_pawnMaxHealthState = g_pawnShieldState = 0;
        g_healthRetry = g_shieldRetry = {};
    }
    g_latchedPawn.store(playing ? pawn : nullptr, std::memory_order_relaxed);
    snap.playerGeneration = g_life.generation;
    if (!readable || snap.inLoading) {
        g_inLighthouse = false;
        g_nextLevelCheck = 0;
    } else if (namesReady && (nowMs >= g_nextLevelCheck || newLife)) {
        char package[96]{};
        const bool known = reflect::LevelPackage(pawn, package, sizeof(package)) ||
                           reflect::LevelPackage(pc, package, sizeof(package));
        g_inLighthouse = known && immersion::LighthousePackage(package);
        g_nextLevelCheck = nowMs + 1000;
    }
    snap.lighthouse = g_inLighthouse;

    // At most one damage event, shield hit, movement transition, hold release, and vigor ready/trap cue.
    // Publish the sampled events and their corresponding snapshot under one lock.
    std::array<GameEvent, 6> sampled{};
    exploration::Readings readings{};
    auto publish = [&](const FVector* position) {
        g_sampleStage.store("publish", std::memory_order_relaxed);
        snap.weaponGeneration = g_cachedRh.id.generation;
        snap.vigorGeneration = g_cachedLh.id.generation;
        std::lock_guard lock(g_stateMtx);
        if (newLife || !playing) {
            g_eventQueue.Clear();
            g_gameMotorActive = false;
        }
        g_snapshot = snap;
        g_exploration.Sample(snap, phys, position, g_footstepHook);
        if (validPlayerInput && detail::OwnsInput(g_playerInput.source, g_nativeSlotIsDualSense.load()))
            g_interactions.Sample(snap, readings);
        else g_interactions = {};
        if (playing) for (const auto& ev : sampled) g_eventQueue.Push(ev);
        g_samplesPublished.fetch_add(1, std::memory_order_relaxed);
        if (playing) g_playingSamples.fetch_add(1, std::memory_order_relaxed);
    };
    if (!playing) {
        g_meleeObject = nullptr;
        if (std::isfinite(curHealth)) snap.health = curHealth;
        publish(nullptr);
        return;
    }
    g_sampleStage.store("vitals", std::memory_order_relaxed);
    const uint8_t* p = static_cast<const uint8_t*>(pawn);

    // Health & incoming damage detection
    if (std::isfinite(curHealth) && curHealth >= 0.0f && curHealth < 100000.0f) {
        readings.health = curHealth;
        if (pawnClass && namesReady && g_pawnMaxHealthState != 1 && g_healthRetry.Try(nowMs)) {
            g_pawnMaxHealthState = reflect::FindAnyPropertyOffset(
                pawn, {"HealthMax", "MaxHealth"}, "FloatProperty", &g_pawnMaxHealthOff) ? 1 : -1;
        }
        float maxHp = g_observedMaxHealth;
        float m = 0;
        if (pawnClass && g_pawnMaxHealthState == 1 && patterns::ReadField(p, g_pawnMaxHealthOff, m)) {
            if (std::isfinite(m) && m >= 10.0f && m < 100000.0f) maxHp = m;
        }
        if (curHealth > maxHp) {
            maxHp = curHealth;
            g_observedMaxHealth = maxHp;
        }
        snap.health = curHealth;
        snap.maxHealth = maxHp;

        if (g_prevHealth >= 0.0f && curHealth < g_prevHealth - 0.5f && snap.playerAlive) {
            // Suppress scalar poll duplicate when OnPlayerTookDamage already emitted directional damage!
            const bool recentDirect = g_lastDirectDamageMs && nowMs >= g_lastDirectDamageMs &&
                                      (nowMs - g_lastDirectDamageMs) < 100;
            if (!recentDirect) {
                const float delta = g_prevHealth - curHealth;
                GameEvent dmgEv{};
                dmgEv.type = GameEventType::DamageTaken;
                dmgEv.timestampMs = nowMs;
                dmgEv.param1 = std::clamp(delta / std::max(50.0f, maxHp), 0.05f, 1.0f);
                sampled[0] = dmgEv;
            }
        }
        g_prevHealth = curHealth;
    } else {
        g_prevHealth = -1.0f;
    }

    // Re-read the actor pointer on every sample, even if a callback previously
    // latched a shield. The object may change independently of the pawn.
    if (pawnClass && namesReady && g_pawnShieldState != 1 && g_shieldRetry.Try(nowMs)) {
        g_pawnShieldState = reflect::FindAnyPropertyOffset(
            pawn, {"RechargeShield", "XRechargeShield", "Shield", "ShieldActor", "ActiveShield", "PersonalShield"},
            "ObjectProperty", &g_pawnShieldOff) ? 1 : -1;
    }
    void* shield = g_latchedShield.load(std::memory_order_relaxed);
    if (pawnClass && g_pawnShieldState == 1) patterns::ReadField(p, g_pawnShieldOff, shield);
    void* sOwner = nullptr;
    uint32_t sFlags = 0;
    if (shield && patterns::ReadField(shield, patterns::kShieldOwnerPawnOffset, sOwner) && sOwner == pawn &&
        patterns::ReadField(shield, patterns::kShieldStateFlagsOffset, sFlags)) {
        SelectShield(shield);
        if (g_shieldClass && namesReady && g_shieldPropsState != 1 && g_meterRetry.Try(nowMs)) {
            const bool okCur = reflect::FindAnyPropertyOffset(
                shield, {"CurrentShield", "ShieldHealth", "Health"}, "FloatProperty", &g_shieldCurOff);
            const bool okMax = reflect::FindAnyPropertyOffset(
                shield, {"MaxShield", "MaxShieldHealth", "HealthMax"}, "FloatProperty", &g_shieldMaxOff);
            g_shieldPropsState = okCur && okMax ? 1 : -1;
        }
        float curS = -1, maxS = 0, absorbed = 0;
        if (g_shieldClass && g_shieldPropsState == 1) {
            patterns::ReadField(shield, g_shieldCurOff, curS);
            patterns::ReadField(shield, g_shieldMaxOff, maxS);
        }
        // A missing shield reading falls back to 100% in the HUD. It must
        // not announce a refill or bridge two different shield instances.
        if (g_shield.previous >= 0 && g_shield.maximum == maxS && maxS > 1 && std::isfinite(maxS) &&
            curS >= 0 && curS <= maxS) readings.shield = curS / maxS;
        if (g_shield.Update(snap, sFlags, curS, maxS, absorbed)) {
            sampled[1] = {GameEventType::ShieldAbsorb, nowMs};
            sampled[1].param1 = absorbed;
        }
    } else {
        SelectShield(nullptr);
    }

    FVector pos{};
    uint32_t stance = 0;
    if (phys == 1 && patterns::ReadField(p, points::kPawnStance, stance)) {
        readings.crouched = (stance & 8u) != 0;
        snap.isCrouched = (readings.crouched != 0);
    }
    snap.groundSurface = ResolveFloorSurface(pawn);
    const bool knownPos = patterns::ReadField(p, patterns::kActorLocationOffset, pos);
    sampled[2] = g_movement.Update(snap, phys, knownPos ? &pos : nullptr, dtSec);
    if (sampled[2].type == GameEventType::GroundLanding) {
        sampled[2].surface = snap.groundSurface;
    } else if (sampled[2].type == GameEventType::SkylineDetach) {
        const bool recentDirectDetach = g_lastDirectSkylineDetachMs && nowMs >= g_lastDirectSkylineDetachMs &&
                                        (nowMs - g_lastDirectSkylineDetachMs) < 150;
        if (recentDirectDetach) sampled[2] = {};
    }
    if (sampled[2].type == GameEventType::SkylineAttach || sampled[2].type == GameEventType::SkylineDetach)
        g_skylineEvents.fetch_add(1, std::memory_order_relaxed);

    if (snap.onSkyline) {
        float tbarY = 0.0f;
        if (patterns::ReadField(pc, patterns::kPcTBarStickYOffset, tbarY) && std::isfinite(tbarY)) {
            snap.skylineInputY = std::clamp(tbarY, -1.0f, 1.0f);
        }
        float dynSpd = 0.0f;
        if (patterns::ReadField(p, patterns::kPawnTBarDynSpeedOffset, dynSpd) && std::isfinite(dynSpd)) {
            snap.skylineAccelDelta = std::clamp(dynSpd, -2000.0f, 2000.0f);
        }
    }

    // Equipped RH Gun & LH Vigor (fast direct AXInventoryManager read)
    g_sampleStage.store("inventory", std::memory_order_relaxed);
    const auto slots = ReadEquippedWeapons(pawn);
    const bool gunReady = SelectEquippedHand(slots, pawn, Hand::Gun);
    const bool vigorReady = SelectEquippedHand(slots, pawn, Hand::Vigor);
    if (g_staticMeleeReady) {
        void* owner = (gunReady || vigorReady) && slots.melee ? ReadWeaponOwner(slots.melee) : nullptr;
        const bool eligible = capture::CanInspectMelee(true, gunReady, vigorReady, slots.melee, pawn, owner);
        g_meleeObject = eligible ? slots.melee : nullptr;
    } else {
        g_meleeObject = nullptr;
    }
    void* rhGun = gunReady ? slots.gun.item : nullptr;
    void* lhVigor = vigorReady ? slots.vigor.item : nullptr;

    g_sampleStage.store("gun", std::memory_order_relaxed);
    uint32_t wFlags = 0;
    if (rhGun && patterns::IsMemoryReadable(rhGun, patterns::kWeaponCurChargeOffset + 4) &&
        patterns::ReadField(rhGun, patterns::kWeaponFlagsOffset, wFlags)) {
        snap.weapon = g_cachedRh.weaponCat;
        readings.gun = true;
        strcpy_s(snap.weaponArchetype, g_cachedRh.name);

        snap.weaponFiring = (wFlags & 0x14u) != 0;
        snap.weaponReloading = (wFlags & 0x4000u) != 0;
        snap.weaponZoomed = (wFlags & 0x00400000u) != 0;

        g_reload.Sample(snap.weaponReloading);
        const bool mag = patterns::ReadField(rhGun, patterns::kWeaponAmmoCountOffset, snap.ammoInMag);
        const bool reserve = patterns::ReadField(rhGun, patterns::kWeaponSpareAmmoOffset, snap.spareAmmo);
        if (mag && reserve && snap.ammoInMag >= 0 && snap.ammoInMag < 100000 &&
            snap.spareAmmo >= 0 && snap.spareAmmo < 100000)
            readings.ammo = snap.ammoInMag + snap.spareAmmo;
        int32_t maxMag = 0;
        if (SafeCallIntGetter(patterns::kWeaponGetRawMaxAmmoCountRva, rhGun, maxMag) && maxMag > 0) {
            snap.maxMagAmmo = maxMag;
            g_cachedRh.maxMag = maxMag;
        }
        float curHeat = 0, maxHeat = 0;
        if (patterns::ReadField(rhGun, patterns::kWeaponCurChargeOffset, curHeat) &&
            patterns::ReadField(rhGun, patterns::kWeaponMaxChargeOffset, maxHeat) &&
            std::isfinite(curHeat) && std::isfinite(maxHeat) && maxHeat > 0.01f) {
            snap.weaponHeatOrCharge = std::clamp(curHeat / maxHeat, 0.0f, 1.0f);
        }
    }

    g_sampleStage.store("vigor", std::memory_order_relaxed);
    uint32_t vFlags = 0;
    if (lhVigor && patterns::ReadField(lhVigor, patterns::kWeaponFlagsOffset, vFlags) &&
        patterns::ReadField(lhVigor, patterns::kWeaponFireModeOffset, snap.vigorFireMode)) {
        snap.vigor = g_cachedLh.vigorCat;
        readings.vigor = true;
        strcpy_s(snap.vigorArchetype, g_cachedLh.name);

        const bool pending = g_hold.pending;
        snap.vigorHolding = g_hold.Update(nowMs, (vFlags & 0x14u) != 0, validPlayerInput, snap.rawLeftTrigger);
        if (pending && !snap.vigorHolding) {
            sampled[3] = {GameEventType::VigorChargeEnd, nowMs};
            sampled[3].vigor = snap.vigor;
        }
        snap.vigorHoldSeconds = static_cast<float>(g_hold.Elapsed(nowMs)) * 0.001f;

        // Read verified real UE3 vigor preload/trap-arming fields (+0x3E3 & +0x74C)
        uint8_t preloadState = 0;
        int32_t preloadLvl = 0;
        patterns::ReadField(lhVigor, patterns::kWeaponPreloadStateOffset, preloadState);
        patterns::ReadField(lhVigor, patterns::kWeaponPreloadLevelOffset, preloadLvl);
        snap.vigorPreloadLevel = (preloadState == 5 || preloadLvl > 0) ? std::max(1, preloadLvl) : 0;
        const bool trapArmedNow = (snap.vigorPreloadLevel > 0) ||
                                  (snap.vigorHolding && IsTrapCapableVigor(snap.vigor) && snap.vigorHoldSeconds >= 0.65f);
        if (!snap.vigorHolding && snap.vigorPreloadLevel == 0) {
            g_vigorTrapArmedNotified = false;
        } else if (trapArmedNow && !g_vigorTrapArmedNotified) {
            g_vigorTrapArmedNotified = true;
            sampled[4] = {GameEventType::VigorTrapArmed, nowMs};
            sampled[4].vigor = snap.vigor;
        }

        int32_t curSalts = 0;
        int32_t maxSalts = 0;
        int32_t cost = 0;
        const bool okCur = SafeCallIntGetter(patterns::kWeaponGetRawAmmoCountRva, lhVigor, curSalts);
        const bool okMax = SafeCallIntGetter(patterns::kWeaponGetRawMaxAmmoCountRva, lhVigor, maxSalts);
        const bool okCost = capture::ValidFireMode(snap.vigorFireMode) &&
            SafeCallIntArgGetter(patterns::kWeaponGetAmmoCostRva, lhVigor, snap.vigorFireMode, cost);
        if (okCur) snap.currentSalts = curSalts;
        if (okMax) snap.maxSalts = maxSalts;
        if (okCur && okMax && curSalts >= 0 && maxSalts > 0 && curSalts <= maxSalts)
            readings.salts = curSalts;
        if (okCost && cost > 0) snap.vigorSaltCost = cost;
        if (g_saltsThreshold.Observe(okCur && okMax && okCost && maxSalts > 0 &&
                                     curSalts <= maxSalts, curSalts, cost)) {
            sampled[5] = {GameEventType::SaltsReady, nowMs};
            sampled[5].vigor = snap.vigor;
        }
        // The capacity getter is only needed for validating the notification.
        // A known amount and cost still determine L2 when capacity is unavailable.
        snap.vigorHasEnoughSalts = okCur && curSalts >= 0 && okCost && cost >= 0
            ? curSalts >= std::max(1, cost) : g_saltsThreshold.enough;
    } else {
        g_saltsThreshold = {};
        g_hold = {};
        g_vigorTrapArmedNotified = false;
    }

    publish(knownPos ? &pos : nullptr);
}

// ============================================================================
// VERIFIED ENGINE DETOURS (Every arity matches dumpbin ret imm / 4)
// ============================================================================

// 1. APlayerController::GetPlayerViewPoint (RVA 0x3931F0, ret 8 -> 2 stack args)
using GetPlayerViewPointFn = void(__fastcall*)(void* self, void* edx, FVector* outLoc, FRotator* outRot);
GetPlayerViewPointFn g_origGetPlayerViewPoint = nullptr;

void __fastcall DetourGetPlayerViewPoint(void* self, void* edx, FVector* outLoc, FRotator* outRot) {
    CallbackScope callback;
    if (g_origGetPlayerViewPoint) g_origGetPlayerViewPoint(self, edx, outLoc, outRot);
    if (!self || !HooksActive()) return;

    const uint32_t tid = GetCurrentThreadId();
    uint32_t owner = g_gameTid.load(std::memory_order_relaxed);
    if (!owner && g_gameTid.compare_exchange_strong(owner, tid, std::memory_order_relaxed)) owner = tid;
    if (owner != tid) return;

    if (outLoc && outRot && std::isfinite(outLoc->x) && std::isfinite(outLoc->y) && std::isfinite(outLoc->z)) {
        g_lastViewLoc = *outLoc;
        g_lastViewYaw = outRot->yaw;
        g_hasViewPose = true;
    }
    g_viewPointCalls.fetch_add(1, std::memory_order_relaxed);
    const uint64_t now = GetTickCount64();
    const uint64_t previous = g_sampleGate.last;
    if (!g_sampleGate.Begin(now)) return;
    g_latchedPc.store(self, std::memory_order_relaxed);
    SampleGameStateOnGameThread(self, now, previous);
    g_sampleStage.store("idle", std::memory_order_relaxed);
    g_sampleGate.Finish();
}

// Forward the five x86 argument words unchanged, including the by-value name.
// Only observe the player's effect after dispatch. Never call the engine
// while holding our lock, or start a second sound / audio capture stream.
using PlayFootStepEffectsFn = void(__fastcall*)(void*, void*, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t);
PlayFootStepEffectsFn g_origPlayFootStepEffects = nullptr;

void __fastcall DetourPlayFootStepEffects(void* self, void* edx, uint32_t kind, uint32_t name,
                                         uint32_t number, uint32_t arg4, uint32_t arg5) {
    CallbackScope callback;
    g_origPlayFootStepEffects(self, edx, kind, name, number, arg4, arg5);
    if (!self || !OnGameThread()) return;
    const auto player = g_latchedPawn.load(std::memory_order_relaxed);
    if (self != player) return;
    const auto now = GetTickCount64();
    g_playerStepEffects.fetch_add(1, std::memory_order_relaxed);
    std::lock_guard lock(g_stateMtx);
    g_exploration.PlayerEffect(self, player, now);
}

// Observe results only. No game calls while holding the shared snapshot lock.
using Action = InteractionKind;
using ResultFn = int32_t(__fastcall*)(void*, void*);
using WordFn = int32_t(__fastcall*)(void*, void*, int32_t);
using GrantFn = int32_t(__fastcall*)(void*, void*, const void*, uint32_t, uint32_t, uint32_t, uint32_t);
VoidThiscallFn g_origSelection = nullptr, g_origCompleted = nullptr;
WordFn g_origOpen = nullptr, g_origCredit = nullptr, g_origJump = nullptr;
GrantFn g_origGrant = nullptr;
ResultFn g_origTransfer = nullptr, g_origReverse = nullptr;

void NotifyAction(Action kind) {
    const auto now = GetTickCount64();
    std::lock_guard lock(g_stateMtx);
    g_interactions.Notify(kind, now);
}

bool LocalController(void* self) {
    return self && OnGameThread() && self == g_latchedPc.load(std::memory_order_relaxed);
}

void __fastcall DetourSelection(void* self, void* edx) {
    CallbackScope callback;
    g_origSelection(self, edx);
    if (!self || !HooksActive()) return;
    std::lock_guard lock(g_stateMtx);
    g_exploration.SelectionChanged(g_snapshot, GetTickCount64());
}

void __fastcall DetourCompleted(void* self, void* edx) {
    CallbackScope callback;
    g_origCompleted(self, edx);
    // Local HUD completion, never the start or cancellation of a hold.
    if (self && OnGameThread() && g_latchedPawn.load(std::memory_order_relaxed))
        NotifyAction(Action::Use);
}

int32_t __fastcall DetourOpen(void* self, void* edx, int32_t arg) {
    CallbackScope callback;
    const auto result = g_origOpen(self, edx, arg);
    const void* screen = nullptr;
    if (LocalController(self) && patterns::ReadField(self, points::kContainerScreen, screen) && screen)
        NotifyAction(Action::Container);
    return result;
}

int32_t __fastcall DetourGrant(void* self, void* edx, const void* item, uint32_t a,
                              uint32_t b, uint32_t c, uint32_t d) {
    CallbackScope callback;
    const auto result = g_origGrant(self, edx, item, a, b, c, d);
    if (item && LocalController(self)) NotifyAction(Action::Pickup);
    return result;
}

int32_t __fastcall DetourCredit(void* self, void* edx, int32_t amount) {
    CallbackScope callback;
    const auto* pc = static_cast<const uint8_t*>(g_latchedPc.load(std::memory_order_relaxed));
    const void* wallet = nullptr;
    int32_t before = 0;
    const bool local = self && amount > 0 && pc && OnGameThread() &&
        patterns::ReadField(pc, points::kWalletOverride, wallet) &&
        self == (wallet ? wallet : pc + points::kInlineWallet) &&
        patterns::ReadField(self, points::kBalance, before);
    const auto balance = g_origCredit(self, edx, amount);
    if (local && before >= 0 && balance > before && balance - before <= amount)
        NotifyAction(Action::Coins);
    return balance;
}

int32_t __fastcall DetourJump(void* self, void* edx, int32_t arg) {
    CallbackScope callback;
    const auto success = g_origJump(self, edx, arg);
    if (success && self && OnGameThread() && self == g_latchedPawn.load(std::memory_order_relaxed)) {
        GameEvent ev{GameEventType::JumpTakeoff, GetTickCount64()};
        ev.param1 = 1.0f;
        PushEvent(ev);
    }
    return success;
}

template<Action kind>
int32_t __fastcall DetourRail(void* self, void* edx) {
    CallbackScope callback;
    const auto original = kind == Action::Transfer ? g_origTransfer : g_origReverse;
    const auto success = original(self, edx);
    if (success && LocalController(self)) NotifyAction(kind);
    return success;
}

// 2. AXWeapon::ConsumeAmmo (RVA 0x821CE0, ret 0) - REAL gunshot or REAL vigor cast!
VoidThiscallFn g_origConsumeAmmo = nullptr;

void __fastcall DetourConsumeAmmo(void* self, void* edx) {
    CallbackScope callback;
    if (g_origConsumeAmmo) g_origConsumeAmmo(self, edx);
    if (!OnGameThread()) return;
    if (g_attempt) g_attempt->Consumed(self);
    const Hand hand = EquippedHand(self);
    if (hand == Hand::Unknown) return;

    const uint64_t now = GetTickCount64();
    GameEvent ev{};
    ev.timestampMs = now;
    if (hand == Hand::Gun) {
        g_weaponFireEvents.fetch_add(1, std::memory_order_relaxed);
        ev.type = GameEventType::WeaponFired;
        ev.weapon = g_cachedRh.weaponCat;
        ev.weaponGeneration = g_cachedRh.id.generation;
        int32_t remaining = 0;
        if (patterns::ReadField(self, patterns::kWeaponAmmoCountOffset, remaining)) {
            if (remaining == 0) ev.intParam = 2;
            else if (remaining == 1) ev.intParam = 1;
            if (g_cachedRh.maxMag > 1 && remaining > 0) {
                ev.param3 = std::clamp(static_cast<float>(remaining) / static_cast<float>(g_cachedRh.maxMag), 0.0f, 1.0f);
            }
        }
    } else {
        g_vigorCastEvents.fetch_add(1, std::memory_order_relaxed);
        ev.type = GameEventType::VigorCast;
        ev.vigor = g_cachedLh.vigorCat;
        uint8_t fm = 0;
        patterns::ReadField(self, patterns::kWeaponFireModeOffset, fm);
        ev.intParam = (fm != 0 || g_hold.Elapsed(now) >= 320) ? 1 : 0;
        if (ev.intParam == 0) g_hold.End();
    }
    PushEvent(ev);
}

// 3. AXWeapon::BeginFire (RVA 0x81FC00, ret 8 -> 2 stack args, returns bool in al)
using BeginFireFn = uint8_t(__fastcall*)(void* self, void* edx, uint32_t fireMode, uint32_t arg2);
BeginFireFn g_origBeginFire = nullptr;

uint8_t __fastcall DetourBeginFire(void* self, void* edx, uint32_t fireMode, uint32_t arg2) {
    CallbackScope callback;
    const Hand hand = EquippedHand(self);
    if (hand == Hand::Unknown) return g_origBeginFire ? g_origBeginFire(self, edx, fireMode, arg2) : 0;

    const auto generation = g_life.generation;
    int32_t before = -1, cost = 1;
    uint32_t flags = 0;
    if (hand == Hand::Gun) {
        if (patterns::ReadField(self, patterns::kWeaponFlagsOffset, flags))
            patterns::ReadField(self, patterns::kWeaponAmmoCountOffset, before);
    } else {
        if (!SafeCallIntGetter(patterns::kWeaponGetRawAmmoCountRva, self, before)) before = -1;
        const uint32_t mode = fireMode & 0xFF;
        if (!capture::ValidFireMode(mode) ||
            !SafeCallIntArgGetter(patterns::kWeaponGetAmmoCostRva, self, mode, cost)) cost = 1;
    }

    capture::FireAttempt attempt{self, g_attempt};
    g_attempt = &attempt;
    const uint8_t ok = g_origBeginFire ? g_origBeginFire(self, edx, fireMode, arg2) : 0;
    g_attempt = attempt.enclosing;
    if (generation != g_life.generation || !IsPlayerWeapon(self) ||
        (hand == Hand::Gun ? g_cachedRh : g_cachedLh).id.object != self) return ok;

    const uint64_t now = GetTickCount64();
    if (g_enableDiagnosticTrace.load(std::memory_order_relaxed) && (now - g_lastTraceFireMs) >= 120) {
        g_lastTraceFireMs = now;
        uint8_t r2 = 0, l2 = 0;
        {
            std::lock_guard lock(g_stateMtx);
            r2 = g_playerInput.right;
            l2 = g_playerInput.left;
        }
        log::Info("Trace: BeginFire hand=%s mode=%u ok=%u rawR2=%u rawL2=%u",
                  hand == Hand::Gun ? "Gun" : "Vigor", fireMode & 0xFFu, static_cast<unsigned>(ok),
                  static_cast<unsigned>(r2), static_cast<unsigned>(l2));
    }
    GameEvent ev{};
    ev.timestampMs = now;
    if (hand == Hand::Gun) {
        uint32_t afterFlags = 0;
        if (!attempt.Empty(before, (flags & 0x4000u) != 0) ||
            !patterns::ReadField(self, patterns::kWeaponFlagsOffset, afterFlags) ||
            (afterFlags & 0x4000u) || now - g_lastDryFireMs < 120) return ok;
        g_lastDryFireMs = now;
        ev.type = GameEventType::WeaponDryFire;
        ev.weapon = g_cachedRh.weaponCat;
        ev.weaponGeneration = g_cachedRh.id.generation;
    } else {
        ev.vigor = g_cachedLh.vigorCat;
        if (attempt.Insufficient(before, cost)) {
            if (now - g_lastNoSaltsMs < 150) return ok;
            g_lastNoSaltsMs = now;
            ev.type = GameEventType::VigorNoSalts;
        } else if (ok && !attempt.consumed && !attempt.ended && g_hold.Begin(now)) {
            ev.type = GameEventType::VigorChargeStart;
        }
    }
    if (ev.type != GameEventType::None) PushEvent(ev);
    return ok;
}

// 4. AXWeapon::EndFire (RVA 0x822030, ret 8 -> 2 stack args)
using EndFireFn = void(__fastcall*)(void* self, void* edx, uint32_t fireMode, uint32_t arg2);
EndFireFn g_origEndFire = nullptr;

void __fastcall DetourEndFire(void* self, void* edx, uint32_t fireMode, uint32_t arg2) {
    CallbackScope callback;
    if (g_origEndFire) g_origEndFire(self, edx, fireMode, arg2);
    if (!OnGameThread()) return;
    if (g_attempt) g_attempt->Ended(self);
    if (EquippedHand(self) != Hand::Vigor || !g_hold.End()) return;
    GameEvent ev{GameEventType::VigorChargeEnd, GetTickCount64()};
    ev.vigor = g_cachedLh.vigorCat;
    PushEvent(ev);
}

// 5. AXWeapon::StartReload / ReloadAmmo / StopReload
VoidThiscallFn g_origStartReload = nullptr;
VoidThiscallFn g_origStopReload = nullptr;
using ReloadAmmoFn = void(__fastcall*)(void* self, void* edx, int32_t amount);
ReloadAmmoFn g_origReloadAmmo = nullptr;

void EmitReload(GameEventType type, int32_t amount = 0) {
    g_reloadEvents.fetch_add(1, std::memory_order_relaxed);
    GameEvent ev{type, GetTickCount64()};
    ev.weapon = g_cachedRh.weaponCat;
    ev.weaponGeneration = g_cachedRh.id.generation;
    ev.intParam = amount;
    PushEvent(ev);
}

void __fastcall DetourStartReload(void* self, void* edx) {
    CallbackScope callback;
    int32_t magBefore = -1;
    patterns::ReadField(self, patterns::kWeaponAmmoCountOffset, magBefore);
    if (g_origStartReload) g_origStartReload(self, edx);
    if (EquippedHand(self) != Hand::Gun) return;
    uint32_t flags = 0;
    const bool isEmpty = (magBefore == 0);
    if (patterns::ReadField(self, patterns::kWeaponFlagsOffset, flags) &&
        (flags & 0x4000u) && g_reload.Start(isEmpty)) EmitReload(GameEventType::ReloadStart, isEmpty ? 1 : 0);
}

void __fastcall DetourReloadAmmo(void* self, void* edx, int32_t amount) {
    CallbackScope callback;
    int32_t before = 0, after = 0;
    const bool known = IsPlayerWeapon(self) && patterns::ReadField(self, patterns::kWeaponAmmoCountOffset, before);
    if (g_origReloadAmmo) g_origReloadAmmo(self, edx, amount);
    if (EquippedHand(self) != Hand::Gun) return;
    const bool compared = known && patterns::ReadField(self, patterns::kWeaponAmmoCountOffset, after);
    if (capture::Reload::Inserted(compared, before, after, amount)) {
        g_reload.OnAmmoInsert();
        EmitReload(GameEventType::ReloadAmmoInsert, g_reload.insertedCount);
    }
}

void __fastcall DetourStopReload(void* self, void* edx) {
    CallbackScope callback;
    if (g_origStopReload) g_origStopReload(self, edx);
    bool completed = true;
    if (EquippedHand(self) == Hand::Gun && g_reload.End(&completed)) {
        EmitReload(GameEventType::ReloadEnd, completed ? 1 : -1);
    }
}

// 6. AXRechargeShield::OnDischarge / OnRecharge (ret 0)
VoidThiscallFn g_origShieldDischarge = nullptr;
VoidThiscallFn g_origShieldRecharge = nullptr;

bool IsPlayerShield(void* shield) {
    if (!OnGameThread()) return false;
    void* pawn = g_latchedPawn.load(std::memory_order_relaxed);
    void* owner = nullptr;
    if (!pawn || !patterns::ReadField(shield, patterns::kShieldOwnerPawnOffset, owner)) return false;
    if (owner == pawn) {
        SelectShield(shield);
        return true;
    }
    return false;
}

void __fastcall DetourShieldDischarge(void* self, void* edx) {
    CallbackScope callback;
    if (g_origShieldDischarge) g_origShieldDischarge(self, edx);
    if (!IsPlayerShield(self)) return;
    g_shield.Discharge();
    g_shieldEvents.fetch_add(1, std::memory_order_relaxed);
    GameEvent ev{};
    ev.type = GameEventType::ShieldBreak;
    ev.timestampMs = GetTickCount64();
    PushEvent(ev);
}

void __fastcall DetourShieldRecharge(void* self, void* edx) {
    CallbackScope callback;
    if (g_origShieldRecharge) g_origShieldRecharge(self, edx);
    if (!IsPlayerShield(self)) return;
    g_shield.Recharge();
    g_shieldEvents.fetch_add(1, std::memory_order_relaxed);
    GameEvent ev{};
    ev.type = GameEventType::ShieldRechargeStart;
    ev.timestampMs = GetTickCount64();
    PushEvent(ev);
}

// 7. AXPlayerController::XPerformDedicatedMeleeExecution (RVA 0x707B00, ret 0)
using UintThiscallFn = uint32_t(__fastcall*)(void* self, void* edx);
UintThiscallFn g_origMeleeExec = nullptr;

uint32_t __fastcall DetourMeleeExec(void* self, void* edx) {
    CallbackScope callback;
    const uint32_t r = g_origMeleeExec ? g_origMeleeExec(self, edx) : 0;
    if (r != 0 && OnGameThread() && g_life.playing && self == g_latchedPc.load(std::memory_order_relaxed)) {
        g_meleeEvents.fetch_add(1, std::memory_order_relaxed);
        GameEvent ev{};
        ev.type = GameEventType::MeleeExecution;
        ev.timestampMs = GetTickCount64();
        PushEvent(ev);
    }
    return r;
}

// 8. Return to Sender shield release (RVA 0x83C9D0, ret 0)
VoidThiscallFn g_origRtsDestroyed = nullptr;

void __fastcall DetourRtsDestroyed(void* self, void* edx) {
    CallbackScope callback;
    if (g_origRtsDestroyed) g_origRtsDestroyed(self, edx);
    if (!IsPlayerWeapon(self)) return;
    if (self == g_cachedLh.id.object) g_hold.End();
    GameEvent ev{};
    ev.type = GameEventType::VigorShieldRelease;
    ev.timestampMs = GetTickCount64();
    ev.vigor = VigorCategory::ReturnToSender;
    PushEvent(ev);
}

// ============================================================================
// Native PlayStation Button Icons Hook (UXInputDeviceMetadataManager)
// ============================================================================
using LoadXboxMetaFn = void(__fastcall*)(void* mgr, void* edx, void** outMetaPtr, void* archNameFString);
using StaticLoadObjectFn = void*(__cdecl*)(void* cls, void* outer, const wchar_t* name,
                                           const wchar_t* filename, uint32_t loadFlags,
                                           void* sandbox, int allowReconciliation);
LoadXboxMetaFn g_origLoadXboxMetadata = nullptr;

struct RawUe3FString {
    const wchar_t* data;
    int32_t num;
    int32_t max;
};

bool ReadUe3FStringSafe(const void* fstrPtr, wchar_t* outBuf, size_t maxChars) {
    if (!outBuf || maxChars == 0) return false;
    outBuf[0] = L'\0';
    RawUe3FString fs{};
    if (!patterns::ReadField(fstrPtr, 0, fs) || !fs.data ||
        fs.num <= 1 || fs.num > fs.max || fs.num > 512) return false;
    const size_t n = std::min<size_t>(static_cast<size_t>(fs.num - 1), maxChars - 1);
    if (!patterns::ReadFieldBytes(fs.data, 0, outBuf, n * sizeof(wchar_t))) {
        outBuf[0] = L'\0';
        return false;
    }
    outBuf[n] = L'\0';
    return n > 0;
}

bool InspectMetadataUiDataSafe(void* metaObj, int32_t* outCount, int32_t* outNonZero, uint32_t outSample[5]) {
    *outCount = 0;
    *outNonZero = 0;
    for (int i = 0; i < 5; ++i) outSample[i] = 0;
    if (!metaObj) return false;
    __try {
        const auto* base = reinterpret_cast<const uint8_t*>(metaObj);
        const auto* data = *reinterpret_cast<const uint8_t* const*>(base + 0x44);
        const int32_t count = *reinterpret_cast<const int32_t*>(base + 0x48);
        if (!data || count <= 0 || count > 256 ||
            !patterns::IsMemoryReadable(data, static_cast<size_t>(count) * 0x2C)) return false;
        *outCount = count;
        int32_t nz = 0;
        for (int32_t i = 0; i < count; ++i) {
            const auto* entry = data + static_cast<size_t>(i) * 0x2C;
            const uint32_t d0 = *reinterpret_cast<const uint32_t*>(entry + 0x04);
            const uint32_t d1 = *reinterpret_cast<const uint32_t*>(entry + 0x08);
            if (d0 != 0 || d1 != 0) ++nz;
            if (i == 0) {
                for (int k = 0; k < 5; ++k) {
                    outSample[k] = *reinterpret_cast<const uint32_t*>(entry + 0x04 + k * 4);
                }
            }
        }
        *outNonZero = nz;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void* LoadPs3GamepadMetaSafe(const wchar_t* ps3ArchName) {
    if (!ps3ArchName || !ps3ArchName[0]) return nullptr;
    const uint8_t* clsPtr = patterns::RvaToPtr(patterns::kPs3GamepadStaticClassPtrRva, sizeof(void*));
    const uint8_t* target = patterns::RvaToPtr(patterns::kStaticLoadObjectRva);
    if (!clsPtr || !target) return nullptr;
    __try {
        void* ps3Cls = *reinterpret_cast<void* const*>(clsPtr);
        if (!ps3Cls) return nullptr;
        auto fn = reinterpret_cast<StaticLoadObjectFn>(const_cast<uint8_t*>(target));
        return fn(ps3Cls, nullptr, ps3ArchName, nullptr, 0, nullptr, 1);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}

bool ReadUObjectNameSafe(void* obj, char* out, size_t outSz) {
    if (!out || outSz == 0) return false;
    out[0] = '\0';
    if (!obj) return false;
    __try {
        const auto* base = reinterpret_cast<const uint8_t*>(obj);
        const int32_t nameIdx = *reinterpret_cast<const int32_t*>(base + 0x18); // verified UObject::Name = +0x18
        return patterns::FNameText(nameIdx, out, outSz);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        out[0] = '\0';
        return false;
    }
}

// Exact 1-to-1 Xbox button ID -> PS3 button ID bijection extracted directly from
// BioShockInfinite.exe (0x00DEC860 UXInputDeviceMetadataPS3Gamepad vs 0x00DECBC0 XboxGamepad).
uint8_t MapXboxButtonIdToPs3(uint8_t xboxId) {
    switch (xboxId) {
        case 1:  return 1;
        case 2:  return 2;
        case 3:  return 3;
        case 4:  return 4;
        case 5:  return 9;
        case 6:  return 10;
        case 7:  return 11;
        case 8:  return 12;
        case 9:  return 15;
        case 10: return 14;
        case 11: return 16;
        case 12: return 13;
        case 13: return 7;
        case 14: return 8;
        case 15: return 5;
        case 16: return 6;
        case 17: return 17;
        case 18: return 18;
        case 19: return 19;
        case 20: return 20;
        case 22: return 25;
        case 23: return 26;
        case 24: return 27;
        case 25: return 28;
        case 26: return 29;
        case 27: return 30;
        case 28: return 31;
        case 29: return 32;
        default: return 0;
    }
}

// Patches XboxGamepad->UIData[0..count-1] in place with matching PlayStation {LargeIcon, SmallIcon}
// atlas entries from PS3Gamepad->UIData. Keeping XboxGamepad as the registered DeviceSet object
// ensures 100% compatibility with PC XboxTypeS_* bindings, DLCs, and InputAlias->XboxKeys lookups,
// while UE3 GC automatically keeps Atlas_PS3Large / Atlas_PS3Small rooted via the UProperty array.
int PatchXboxUiDataWithPs3Safe(void* xboxMeta, void* ps3Meta) {
    if (!xboxMeta || !ps3Meta) return 0;
    __try {
        auto* xBase = reinterpret_cast<uint8_t*>(xboxMeta);
        auto* pBase = reinterpret_cast<const uint8_t*>(ps3Meta);
        auto* xData = *reinterpret_cast<uint8_t**>(xBase + 0x44);
        const int32_t xCount = *reinterpret_cast<const int32_t*>(xBase + 0x48);
        const auto* pData = *reinterpret_cast<const uint8_t* const*>(pBase + 0x44);
        const int32_t pCount = *reinterpret_cast<const int32_t*>(pBase + 0x48);
        if (!xData || !pData || xCount <= 0 || xCount > 128 || pCount <= 0 || pCount > 128 ||
            !patterns::IsMemoryReadable(xData, static_cast<size_t>(xCount) * 0x2C) ||
            !patterns::IsMemoryReadable(pData, static_cast<size_t>(pCount) * 0x2C)) {
            return 0;
        }
        int patched = 0;
        for (int32_t i = 0; i < xCount; ++i) {
            uint8_t* xe = xData + static_cast<size_t>(i) * 0x2C;
            const uint8_t targetPs3Id = MapXboxButtonIdToPs3(xe[0]);
            if (targetPs3Id == 0) continue;
            for (int32_t j = 0; j < pCount; ++j) {
                const uint8_t* pe = pData + static_cast<size_t>(j) * 0x2C;
                if (pe[0] == targetPs3Id) {
                    void* lTex = *reinterpret_cast<void* const*>(pe + 0x04);
                    void* sTex = *reinterpret_cast<void* const*>(pe + 0x18);
                    if (lTex && sTex) {
                        // Copy LargeIcon (0x14 bytes @ +0x04) + SmallIcon (0x14 bytes @ +0x18) = 0x28 bytes
                        std::memcpy(xe + 0x04, pe + 0x04, 0x28);
                        ++patched;
                    }
                    break;
                }
            }
        }
        return patched;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

void InspectTextureResourceSafe(void* texObj, char* outDesc, size_t outSz) {
    if (!outDesc || outSz == 0) return;
    outDesc[0] = '\0';
    if (!texObj) {
        strcpy_s(outDesc, outSz, "null");
        return;
    }
    char name[96] = {};
    ReadUObjectNameSafe(texObj, name, sizeof(name));
    int32_t sizeX = -1, sizeY = -1;
    uint32_t mipsNum = 0;
    // Reflect SizeX / SizeY directly on UTexture2D if reflection is initialized
    uint32_t offSx = 0, offSy = 0, offMips = 0;
    if (reflect::FindPropertyOffset(texObj, "SizeX", "IntProperty", &offSx) &&
        reflect::FindPropertyOffset(texObj, "SizeY", "IntProperty", &offSy)) {
        __try {
            const auto* b = reinterpret_cast<const uint8_t*>(texObj);
            sizeX = *reinterpret_cast<const int32_t*>(b + offSx);
            sizeY = *reinterpret_cast<const int32_t*>(b + offSy);
            if (reflect::FindPropertyOffset(texObj, "Mips", nullptr, &offMips)) {
                mipsNum = *reinterpret_cast<const uint32_t*>(b + offMips + 4); // TArray::Num
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
    }
    snprintf(outDesc, outSz, "%s(%dx%d mips=%u)", name[0] ? name : "?", sizeX, sizeY, mipsNum);
}

void __fastcall DetourLoadXboxMetadata(void* mgr, void* edx, void** outMetaPtr, void* archNameFString) {
    CallbackScope callback;
    if (g_origLoadXboxMetadata) {
        g_origLoadXboxMetadata(mgr, edx, outMetaPtr, archNameFString);
    }
    if (!HooksActive()) return;

    wchar_t xboxArch[256] = {};
    wchar_t ps3Arch[256] = {};
    ReadUe3FStringSafe(archNameFString, xboxArch, 256);

    void* xboxMeta = nullptr;
    patterns::ReadField(outMetaPtr, 0, xboxMeta);

    int32_t xboxCnt = 0, xboxNz = 0;
    uint32_t xboxSample[5] = {};
    InspectMetadataUiDataSafe(xboxMeta, &xboxCnt, &xboxNz, xboxSample);

    if (!g_enablePsButtonIcons.load(std::memory_order_relaxed)) {
        log::Info("InputMetadata[Xbox]: arch='%S' entries=%d (PS icons disabled by config)", xboxArch, xboxCnt);
        return;
    }

    // Check mgr+0x58 for PS3Gamepad archetype name first; otherwise derive from XboxArchName
    RawUe3FString ps3Name{};
    if (patterns::ReadField(mgr, 0x58, ps3Name)) ReadUe3FStringSafe(&ps3Name, ps3Arch, 256);
    if (!ps3Arch[0]) {
        if (xboxArch[0]) {
            std::wstring s(xboxArch);
            const size_t pos = s.find(L"XboxGamepad");
            const size_t pos2 = (pos == std::wstring::npos) ? s.find(L"XBoxGamepad") : pos;
            if (pos2 != std::wstring::npos) {
                s.replace(pos2, 11, L"PS3Gamepad");
                wcsncpy_s(ps3Arch, s.c_str(), _TRUNCATE);
            } else {
                wcscpy_s(ps3Arch, L"Arc_XInput.PS3Gamepad");
            }
        } else {
            wcscpy_s(ps3Arch, L"Arc_XInput.PS3Gamepad");
        }
    }

    void* ps3Meta = LoadPs3GamepadMetaSafe(ps3Arch);
    int32_t ps3Cnt = 0, ps3Nz = 0;
    uint32_t ps3Sample[5] = {};
    InspectMetadataUiDataSafe(ps3Meta, &ps3Cnt, &ps3Nz, ps3Sample);

    if (ps3Meta && xboxMeta && ps3Cnt >= 8 && ps3Nz >= 8) {
        reflect::EnsureDerived(ps3Meta);
        char xboxTexDesc[128] = {};
        char ps3TexDesc[128] = {};
        InspectTextureResourceSafe(reinterpret_cast<void*>(static_cast<uintptr_t>(xboxSample[0])), xboxTexDesc, sizeof(xboxTexDesc));
        InspectTextureResourceSafe(reinterpret_cast<void*>(static_cast<uintptr_t>(ps3Sample[0])), ps3TexDesc, sizeof(ps3TexDesc));

        const int patched = PatchXboxUiDataWithPs3Safe(xboxMeta, ps3Meta);
        if (patched >= 20) {
            g_psButtonIconsActive.store(true, std::memory_order_relaxed);
            log::Info("Native PlayStation Button Icons ACTIVE: patched %d/%d glyphs in '%S' from '%S' (xbox=%s -> ps=%s)",
                      patched, xboxCnt, xboxArch, ps3Arch, xboxTexDesc, ps3TexDesc);
        } else {
            log::Info("Native PlayStation Button Icons partial/skipped (%d/%d matched)", patched, xboxCnt);
        }
    } else {
        log::Debug("InputMetadata: '%S' not yet resident (waiting for Master/DLC package load)", ps3Arch);
    }
}

// ---- Helper to safely install a prologue + ret-arity verified MinHook ----
bool SafeHookRva(const char* name,
                 uint32_t rva,
                 const uint8_t* prologue,
                 const char* mask,
                 size_t prologueLen,
                 uint8_t expectedRetImm,
                 void* detour,
                 void** outOrig,
                 size_t scanBytes = 0x260) {
    const uint8_t* target = patterns::RvaToPtr(rva, std::max<size_t>(prologueLen, 32));
    if (!target) {
        log::Error("Hook REFUSED [%s]: RVA 0x%X unreadable", name, rva);
        ++g_failedCount;
        return false;
    }
    if (!patterns::MatchMaskedPrologue(target, prologue, mask, prologueLen)) {
        log::Error("Hook REFUSED [%s]: prologue mismatch at RVA 0x%X (first bytes %02X %02X %02X %02X)",
                   name, rva, target[0], target[1], target[2], target[3]);
        ++g_failedCount;
        return false;
    }
    if (!patterns::VerifyRetArity(target, expectedRetImm, scanBytes)) {
        log::Error("Hook REFUSED [%s]: ret %u arity check failed at RVA 0x%X", name, expectedRetImm, rva);
        ++g_failedCount;
        return false;
    }
    MH_STATUS st = MH_CreateHook(const_cast<uint8_t*>(target), detour, outOrig);
    if (st != MH_OK) {
        log::Error("Hook FAILED [%s]: MH_CreateHook status=%d", name, static_cast<int>(st));
        ++g_failedCount;
        return false;
    }
    st = MH_EnableHook(const_cast<uint8_t*>(target));
    if (st != MH_OK) {
        log::Error("Hook FAILED [%s]: MH_EnableHook status=%d", name, static_cast<int>(st));
        MH_RemoveHook(const_cast<uint8_t*>(target));
        ++g_failedCount;
        return false;
    }
    ++g_installedCount;
    log::Info("Hook INSTALLED [%s] @ RVA 0x%X (ret %u verified)", name, rva, expectedRetImm);
    return true;
}

// ============================================================================
// XInput Proxy + IAT Wrappers (Zero input modification; smart rumble takeover)
// ============================================================================
using XiGetStateFn = DWORD(WINAPI*)(DWORD, XINPUT_STATE*);
using XiSetStateFn = DWORD(WINAPI*)(DWORD, XINPUT_VIBRATION*);
using PostGetStateHookFn = void(WINAPI*)(DWORD, void*, DWORD*);
using PreSetStateHookFn = BOOL(WINAPI*)(DWORD, void*);
using PostGetCapabilitiesHookFn = void(WINAPI*)(DWORD, DWORD, void*, DWORD*);

XiGetStateFn g_origIatGetState = nullptr;
XiSetStateFn g_origIatSetState = nullptr;
void** g_iatGetSlot = nullptr;
void** g_iatSetSlot = nullptr;
bool g_xinputGetWrapped = false;
bool g_xinputSetWrapped = false;
HMODULE g_registeredProxy = nullptr;

thread_local bool tl_inGetState = false;
thread_local bool tl_inSetState = false;

bool TrySupplyBridgedState(DWORD userIndex, XINPUT_STATE* st, DWORD* result) {
    if (userIndex != 0 || !st || !result || *result != ERROR_DEVICE_NOT_CONNECTED) return false;
    if (!g_inputBridgeEnabled.load(std::memory_order_relaxed)) return false;
    BridgedXInputState bridged{};
    if (!InputBridge().GetState(bridged)) return false;
    st->dwPacketNumber = bridged.dwPacketNumber;
    st->Gamepad.wButtons = bridged.Gamepad.wButtons;
    st->Gamepad.bLeftTrigger = bridged.Gamepad.bLeftTrigger;
    st->Gamepad.bRightTrigger = bridged.Gamepad.bRightTrigger;
    st->Gamepad.sThumbLX = bridged.Gamepad.sThumbLX;
    st->Gamepad.sThumbLY = bridged.Gamepad.sThumbLY;
    st->Gamepad.sThumbRX = bridged.Gamepad.sThumbRX;
    st->Gamepad.sThumbRY = bridged.Gamepad.sThumbRY;
    *result = ERROR_SUCCESS;
    return true;
}

void ObserveGetState(DWORD userIndex, const XINPUT_STATE* st, DWORD result, bool bridged) {
    g_xinputGetCalls.fetch_add(1, std::memory_order_relaxed);
    if (userIndex != 0) return;
    std::lock_guard<std::mutex> lock(g_stateMtx);
    if (result != ERROR_SUCCESS || !st) {
        g_missingReads.fetch_add(1, std::memory_order_relaxed);
        g_lastInputError.store(result, std::memory_order_relaxed);
        g_playerInput.Observe(userIndex, false, 0);
        g_exploration = {};
        g_interactions = {};
        return;
    }
    (bridged ? g_bridgeReads : g_nativeReads).fetch_add(1, std::memory_order_relaxed);
    g_playerInput.Observe(userIndex, true, GetTickCount64(), st->Gamepad.bLeftTrigger,
                          st->Gamepad.bRightTrigger, st->Gamepad.wButtons,
                          bridged ? PadSource::Bridge : PadSource::Native);
    g_exploration.Poll(g_snapshot, g_playerInput, g_nativeSlotIsDualSense.load(std::memory_order_relaxed),
                       st->Gamepad.sThumbLX, st->Gamepad.sThumbLY);
}

// Returns true if vanilla rumble should be suppressed (DualSense actively driven by our mod).
bool ObserveAndFilterSetState(DWORD userIndex, const XINPUT_VIBRATION* vib) {
    g_xinputSetCalls.fetch_add(1, std::memory_order_relaxed);
    if (userIndex != 0 || !vib) return false;
    if (vib->wLeftMotorSpeed || vib->wRightMotorSpeed)
        g_nonzeroRumble.fetch_add(1, std::memory_order_relaxed);

    // The worker can be blocked in I/O, so check the last *completed* sample
    // against the callback clock here too, before translating or swallowing rumble.
    const uint64_t now = GetTickCount64();
    {
        std::lock_guard<std::mutex> lock(g_stateMtx);
        if (!detail::IsFresh(g_playerInput.timestampMs, now) ||
            !detail::OwnsInput(g_playerInput.source, g_nativeSlotIsDualSense.load(std::memory_order_relaxed)))
            return false;
        const auto readyMs = g_outputReadyMs.load(std::memory_order_acquire);
        if (!detail::CanHandleRumble(HooksActive(), readyMs, g_snapshot, now)) {
            if (HooksActive() && detail::IsFresh(readyMs, now) && g_sceneAudioReady.load() &&
                g_translateAmbientRumble.load(std::memory_order_relaxed) &&
                g_sceneRumble.Record(g_snapshot, g_playerInput.source, now, vib->wLeftMotorSpeed, vib->wRightMotorSpeed) &&
                (vib->wLeftMotorSpeed || vib->wRightMotorSpeed))
                g_translatedRumble.fetch_add(1, std::memory_order_relaxed);
            return false; // Never swallow the game's own call outside normal gameplay.
        }
        if (g_translateAmbientRumble.load(std::memory_order_relaxed)) {
            // Store levels, never independent hits. A stop supersedes a waiting
            // level from the same input poll, even before the next worker tick.
            const bool moving = (vib->wLeftMotorSpeed || vib->wRightMotorSpeed);
            if (moving || g_gameMotorActive) {
                GameEvent ev{moving ? GameEventType::VanillaRumbleAmbient : GameEventType::AmbientStop, now};
                ev.param1 = static_cast<float>(vib->wLeftMotorSpeed) / 65535.0f;
                ev.param2 = static_cast<float>(vib->wRightMotorSpeed) / 65535.0f;
                g_eventQueue.Push(ev);
                if (moving) g_translatedRumble.fetch_add(1, std::memory_order_relaxed);
            }
            g_gameMotorActive = moving;
        }
    }

    if (g_suppressVanillaRumble.load(std::memory_order_relaxed)) {
        g_vanillaRumbleSuppressed.fetch_add(1, std::memory_order_relaxed);
        return true;
    }
    return false;
}

DWORD WINAPI WrappedIatGetState(DWORD userIndex, XINPUT_STATE* state) {
    CallbackScope callback;
    if (tl_inGetState || !HooksActive()) {
        return g_origIatGetState ? g_origIatGetState(userIndex, state) : ERROR_DEVICE_NOT_CONNECTED;
    }
    tl_inGetState = true;
    DWORD r = g_origIatGetState ? g_origIatGetState(userIndex, state) : ERROR_DEVICE_NOT_CONNECTED;
    const bool bridged = TrySupplyBridgedState(userIndex, state, &r);
    ObserveGetState(userIndex, state, r, bridged);
    tl_inGetState = false;
    return r;
}

DWORD WINAPI WrappedIatSetState(DWORD userIndex, XINPUT_VIBRATION* vib) {
    CallbackScope callback;
    if (tl_inSetState || !HooksActive()) {
        return g_origIatSetState ? g_origIatSetState(userIndex, vib) : ERROR_DEVICE_NOT_CONNECTED;
    }
    tl_inSetState = true;
    XINPUT_VIBRATION zeroVib{0, 0};
    XINPUT_VIBRATION* toPass = vib;
    const bool suppressed = ObserveAndFilterSetState(userIndex, vib);
    if (suppressed) {
        toPass = &zeroVib;
    }
    DWORD r = g_origIatSetState ? g_origIatSetState(userIndex, toPass) : ERROR_DEVICE_NOT_CONNECTED;
    if (r == ERROR_DEVICE_NOT_CONNECTED && userIndex == 0 &&
        (suppressed || (g_inputBridgeEnabled.load(std::memory_order_relaxed) && InputBridge().IsConnected()))) {
        r = ERROR_SUCCESS;
    }
    tl_inSetState = false;
    return r;
}

void WINAPI ProxyPostGetState(DWORD userIndex, void* state, DWORD* result) {
    CallbackScope callback;
    if (tl_inGetState || !HooksActive()) return;
    if (result) {
        const bool bridged = TrySupplyBridgedState(userIndex, static_cast<XINPUT_STATE*>(state), result);
        ObserveGetState(userIndex, static_cast<const XINPUT_STATE*>(state), *result, bridged);
    }
}

BOOL WINAPI ProxyPreSetState(DWORD userIndex, void* vibration) {
    CallbackScope callback;
    if (tl_inSetState || !HooksActive()) return FALSE;
    return ObserveAndFilterSetState(userIndex, static_cast<const XINPUT_VIBRATION*>(vibration)) ? TRUE : FALSE;
}

void WINAPI ProxyPostGetCapabilities(DWORD userIndex, DWORD /*flags*/, void* capsPtr, DWORD* result) {
    CallbackScope callback;
    if (!HooksActive() || userIndex != 0 || !capsPtr || !result || *result != ERROR_DEVICE_NOT_CONNECTED) return;
    if (!g_inputBridgeEnabled.load(std::memory_order_relaxed) || !InputBridge().IsConnected()) return;
    auto* caps = static_cast<XINPUT_CAPABILITIES*>(capsPtr);
    std::memset(caps, 0, sizeof(XINPUT_CAPABILITIES));
    caps->Type = XINPUT_DEVTYPE_GAMEPAD;
    caps->SubType = XINPUT_DEVSUBTYPE_GAMEPAD;
    caps->Gamepad.wButtons = 0xF3FF;
    caps->Gamepad.bLeftTrigger = 0xFF;
    caps->Gamepad.bRightTrigger = 0xFF;
    caps->Gamepad.sThumbLX = -64;
    caps->Gamepad.sThumbLY = -64;
    caps->Gamepad.sThumbRX = -64;
    caps->Gamepad.sThumbRY = -64;
    caps->Vibration.wLeftMotorSpeed = 0xFFFF;
    caps->Vibration.wRightMotorSpeed = 0xFFFF;
    *result = ERROR_SUCCESS;
}

bool WrapIatSlot(uint32_t iatRva, void* wrapper, void** outSlotPtr, void** outOrigPtr, const char* label) {
    auto** slot = reinterpret_cast<void**>(const_cast<uint8_t*>(patterns::RvaToPtr(iatRva, sizeof(void*))));
    void* current = nullptr;
    if (!patterns::ReadField(slot, 0, current) || current == wrapper) return false;
    HMODULE targetMod = nullptr;
    if (!current ||
        !GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            static_cast<LPCWSTR>(current), &targetMod)) {
        log::Error("IAT wrap REFUSED [%s]: slot 0x%X does not point into a loaded module", label, iatRva);
        return false;
    }
    DWORD oldProt = 0;
    if (!VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &oldProt)) return false;
    *outOrigPtr = current;
    const bool installed = InterlockedCompareExchangePointer(slot, wrapper, current) == current;
    DWORD dummy = 0;
    VirtualProtect(slot, sizeof(void*), oldProt, &dummy);
    if (!installed) {
        log::Info("IAT [%s] changed during installation; leaving existing wrapper intact.", label);
        return false;
    }
    *outSlotPtr = slot;
    log::Info("IAT wrapped [%s] @ RVA 0x%X (passthrough -> %p)", label, iatRva, current);
    return true;
}

void RegisterProxyCallbacks() {
    // Both the proxy and the system XInput DLL have the same basename.
    // Resolve the sibling by path and retain this exact module for unregistration.
    HMODULE self = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCWSTR>(&RegisterProxyCallbacks), &self)) return;
    wchar_t path[32768];
    const DWORD n = GetModuleFileNameW(self, path, ARRAYSIZE(path));
    if (n == 0 || n >= ARRAYSIZE(path)) return;
    std::wstring sibling(path, n);
    const auto slash = sibling.find_last_of(L'\\');
    if (slash == std::wstring::npos) return;
    sibling.replace(slash + 1, std::wstring::npos, L"xinput1_3.dll");
    if (!GetModuleHandleExW(0, sibling.c_str(), &g_registeredProxy)) return;
    const HMODULE hProxy = g_registeredProxy;
    using SetPostGetFn = void(WINAPI*)(PostGetStateHookFn);
    using SetPreSetFn = void(WINAPI*)(PreSetStateHookFn);
    using SetPostCapsFn = void(WINAPI*)(PostGetCapabilitiesHookFn);
    if (auto fn = reinterpret_cast<SetPostGetFn>(GetProcAddress(hProxy, "BSIDS_SetPostGetStateHook"))) {
        fn(&ProxyPostGetState);
        g_xinputGetWrapped = true;
    }
    if (auto fn = reinterpret_cast<SetPreSetFn>(GetProcAddress(hProxy, "BSIDS_SetPreSetStateHook"))) {
        fn(&ProxyPreSetState);
        g_xinputSetWrapped = true;
    }
    if (auto fn = reinterpret_cast<SetPostCapsFn>(GetProcAddress(hProxy, "BSIDS_SetPostGetCapabilitiesHook"))) {
        fn(&ProxyPostGetCapabilities);
    }
}

void UnregisterProxyCallbacks() {
    const HMODULE hProxy = g_registeredProxy;
    if (!hProxy) return;
    using SetPostGetFn = void(WINAPI*)(PostGetStateHookFn);
    using SetPreSetFn = void(WINAPI*)(PreSetStateHookFn);
    using SetPostCapsFn = void(WINAPI*)(PostGetCapabilitiesHookFn);
    if (auto fn = reinterpret_cast<SetPostGetFn>(GetProcAddress(hProxy, "BSIDS_SetPostGetStateHook"))) fn(nullptr);
    if (auto fn = reinterpret_cast<SetPreSetFn>(GetProcAddress(hProxy, "BSIDS_SetPreSetStateHook"))) fn(nullptr);
    if (auto fn = reinterpret_cast<SetPostCapsFn>(GetProcAddress(hProxy, "BSIDS_SetPostGetCapabilitiesHook"))) fn(nullptr);
    g_registeredProxy = nullptr;
    FreeLibrary(hProxy);
}

void KeepPassthroughResident() {
    // A newer overlay may still call our wrapper through its saved original.
    // Never release code that is still reachable outside the DLL.
    HMODULE self = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                            reinterpret_cast<LPCWSTR>(&KeepPassthroughResident), &self)) {
        log::Error("Could not retain passive callback code, error=%lu", GetLastError());
    }
}

} // namespace

bool Install(const ModConfig& cfg) {
    if (HooksActive()) return true;
    if (g_mhInit || !cfg.enabled) return false;
    g_installedCount = 0;
    g_failedCount = 0;
    const bool verified = patterns::Init();
    if (!verified) {
        log::Error("Build gate closed: running in safe passthrough mode without engine hooks.");
        return false;
    }

    if (MH_Initialize() != MH_OK) {
        log::Error("MH_Initialize failed.");
        return false;
    }
    g_mhInit = true;

    // Keep detours passive until both the sampler and real-shot source work.
    bool viewPoint = false;
    bool consumeAmmo = false;
    // 1. GetPlayerViewPoint (RVA 0x3931F0, ret 8)
    {
        static const uint8_t pat[] = {0x55, 0x8B, 0xEC, 0x83, 0xE4, 0xF0, 0x81, 0xEC, 0x98, 0x00, 0x00, 0x00};
        viewPoint = SafeHookRva("GetPlayerViewPoint", patterns::kGetPlayerViewPointRva, pat, "xxxxxxxxxxxx", sizeof(pat), 8,
                    reinterpret_cast<void*>(&DetourGetPlayerViewPoint), reinterpret_cast<void**>(&g_origGetPlayerViewPoint));
    }
    // 2. AXWeapon::ConsumeAmmo (RVA 0x821CE0, ret 0)
    {
        static const uint8_t pat[] = {0x51, 0x56, 0x8B, 0xF1, 0xF7, 0x86, 0xF4, 0x03, 0x00, 0x00};
        consumeAmmo = SafeHookRva("AXWeapon::ConsumeAmmo", patterns::kWeaponConsumeAmmoRva, pat, "xxxxxxxxxx", sizeof(pat), 0,
                    reinterpret_cast<void*>(&DetourConsumeAmmo), reinterpret_cast<void**>(&g_origConsumeAmmo));
    }
    if (!detail::CanCaptureGameplay(verified, viewPoint, consumeAmmo)) {
        log::Error("Required hooks unavailable (view=%d consume=%d); reverting to passthrough.",
                   viewPoint ? 1 : 0, consumeAmmo ? 1 : 0);
        Uninstall();
        g_installedCount = 0;
        return false;
    }
    g_enableDetailedMelee = cfg.enableDetailedMelee;
    g_enablePsButtonIcons.store(cfg.enablePsButtonIcons, std::memory_order_relaxed);
    // 3. AXWeapon::BeginFire (RVA 0x81FC00, ret 8)
    {
        static const uint8_t pat[] = {0x8B, 0x44, 0x24, 0x08, 0x53, 0xC1, 0xE0, 0x03, 0x56, 0x8B, 0xF1};
        SafeHookRva("AXWeapon::BeginFire", patterns::kWeaponBeginFireRva, pat, "xxxxxxxxxxx", sizeof(pat), 8,
                    reinterpret_cast<void*>(&DetourBeginFire), reinterpret_cast<void**>(&g_origBeginFire));
    }
    // 4. AXWeapon::EndFire (RVA 0x822030, ret 8)
    {
        static const uint8_t pat[] = {0x56, 0x8B, 0xF1, 0x8B, 0x8E, 0xF4, 0x03, 0x00, 0x00, 0xF6, 0xC1, 0x14};
        SafeHookRva("AXWeapon::EndFire", patterns::kWeaponEndFireRva, pat, "xxxxxxxxxxxx", sizeof(pat), 8,
                    reinterpret_cast<void*>(&DetourEndFire), reinterpret_cast<void**>(&g_origEndFire));
    }
    // 5. AXWeapon::StartReload (RVA 0x82C550, ret 0)
    {
        static const uint8_t pat[] = {0x51, 0x56, 0x8D, 0x44, 0x24, 0x07, 0x8B, 0xF1, 0x50, 0xE8};
        SafeHookRva("AXWeapon::StartReload", patterns::kWeaponStartReloadRva, pat, "xxxxxxxxxx", sizeof(pat), 0,
                    reinterpret_cast<void*>(&DetourStartReload), reinterpret_cast<void**>(&g_origStartReload));
    }
    // 6. AXWeapon::ReloadAmmo (RVA 0x82ABE0, ret 4)
    {
        static const uint8_t pat[] = {0x51, 0x57, 0x8B, 0xF9, 0x80, 0xBF, 0xE7, 0x03, 0x00, 0x00, 0x00};
        SafeHookRva("AXWeapon::ReloadAmmo", patterns::kWeaponReloadAmmoRva, pat, "xxxxxxxxxxx", sizeof(pat), 4,
                    reinterpret_cast<void*>(&DetourReloadAmmo), reinterpret_cast<void**>(&g_origReloadAmmo));
    }
    // 7. AXWeapon::StopReload (RVA 0x82CAE0, ret 0) - mask ASLR abs32 at bytes [5..8]
    {
        static const uint8_t pat[] = {0x56, 0x6A, 0x00, 0xFF, 0x35, 0x00, 0x00, 0x00, 0x00, 0x8B, 0xF1};
        SafeHookRva("AXWeapon::StopReload", patterns::kWeaponStopReloadRva, pat, "xxxxx????xx", sizeof(pat), 0,
                    reinterpret_cast<void*>(&DetourStopReload), reinterpret_cast<void**>(&g_origStopReload));
    }
    // 8. AXRechargeShield::OnDischarge (RVA 0x718A50, ret 0)
    {
        static const uint8_t pat[] = {0x56, 0x8B, 0xF1, 0x8B, 0x86, 0xC8, 0x02, 0x00, 0x00, 0x83, 0xE0, 0xFE};
        SafeHookRva("AXRechargeShield::OnDischarge", patterns::kShieldOnDischargeRva, pat, "xxxxxxxxxxxx", sizeof(pat), 0,
                    reinterpret_cast<void*>(&DetourShieldDischarge), reinterpret_cast<void**>(&g_origShieldDischarge));
    }
    // 9. AXRechargeShield::OnRecharge (RVA 0x718B20, ret 0)
    {
        static const uint8_t pat[] = {0x56, 0x8B, 0xF1, 0x8B, 0x86, 0xC8, 0x02, 0x00, 0x00, 0x83, 0xE0, 0xFD};
        SafeHookRva("AXRechargeShield::OnRecharge", patterns::kShieldOnRechargeRva, pat, "xxxxxxxxxxxx", sizeof(pat), 0,
                    reinterpret_cast<void*>(&DetourShieldRecharge), reinterpret_cast<void**>(&g_origShieldRecharge));
    }
    // 10. AXPlayerController::XPerformDedicatedMeleeExecution (RVA 0x707B00, ret 0)
    {
        static const uint8_t pat[] = {0x51, 0x56, 0x57, 0x8B, 0xF9, 0x33, 0xF6, 0x8B, 0x0D};
        SafeHookRva("AXPC::XPerformMeleeExec", patterns::kPcMeleeExecRva, pat, "xxxxxxxxx", sizeof(pat), 0,
                    reinterpret_cast<void*>(&DetourMeleeExec), reinterpret_cast<void**>(&g_origMeleeExec));
    }
    // 11. AXWeaponReturnToSender::OnShieldDestroyed (RVA 0x83C9D0, ret 0) - mask ASLR abs32 [5..8]
    {
        static const uint8_t pat[] = {0x56, 0x6A, 0x00, 0xFF, 0x35, 0x00, 0x00, 0x00, 0x00, 0x8B, 0xF1};
        SafeHookRva("AXWeaponRTS::OnShieldDestroyed", patterns::kRtsOnShieldDestroyedRva, pat, "xxxxx????xx", sizeof(pat), 0,
                    reinterpret_cast<void*>(&DetourRtsDestroyed), reinterpret_cast<void**>(&g_origRtsDestroyed));
    }
    // 12. UXInputDeviceMetadataManager::LoadMetadata<XboxGamepad> (RVA 0x9E4340, ret 8) - native PlayStation button icons
    {
        static const uint8_t pat[] = {0x55, 0x8B, 0xEC, 0x6A, 0xFF, 0x68, 0x00, 0x00, 0x00, 0x00, 0x64, 0xA1, 0x00, 0x00, 0x00, 0x00};
        SafeHookRva("UXInputMeta::LoadXboxGamepad", patterns::kLoadXboxMetadataRva, pat, "xxxxxx????xxxxxx", sizeof(pat), 8,
                    reinterpret_cast<void*>(&DetourLoadXboxMetadata), reinterpret_cast<void**>(&g_origLoadXboxMetadata));
    }

    // 13. AXPlayerController::OnPlayerTookDamage (RVA 0x6F18B0, ret 4) - 360-degree directional & typed damage
    {
        static const uint8_t pat[] = {
            0x51, 0x56, 0x8B, 0xF1, 0x57, 0x8B, 0x7C, 0x24, 0x10, 0x8B, 0x8E, 0xFC,
            0x01, 0x00, 0x00, 0xF3, 0x0F, 0x10, 0x47, 0x44, 0xF3, 0x0F, 0x11, 0x44
        };
        SafeHookRva("AXPC::OnPlayerTookDamage", patterns::kPcOnPlayerTookDamageRva, pat,
                    "xxxxxxxxxxxxxxxxxxxxxxxx", sizeof(pat), 4,
                    reinterpret_cast<void*>(&DetourOnPlayerTookDamage),
                    reinterpret_cast<void**>(&g_origOnPlayerTookDamage));
    }
    // 14. AXPlayerController::OnPlayerLeftSkyline (RVA 0x6F17E0, ret 0) - immediate native Sky-Line detach
    {
        static const uint8_t pat[] = {
            0x83, 0xEC, 0x08, 0x53, 0x56, 0x8B, 0xF1, 0x8B, 0x8E, 0xFC, 0x01, 0x00,
            0x00, 0x85, 0xC9, 0x74, 0x26, 0x8B, 0x81, 0xD4, 0x03, 0x00, 0x00, 0x8D
        };
        SafeHookRva("AXPC::OnPlayerLeftSkyline", patterns::kPcOnPlayerLeftSkylineRva, pat,
                    "xxxxxxxxxxxxxxxxxxxxxxxx", sizeof(pat), 0,
                    reinterpret_cast<void*>(&DetourOnPlayerLeftSkyline),
                    reinterpret_cast<void**>(&g_origOnPlayerLeftSkyline));
    }
    // 15. Static startup safe Melee hit/miss hooks (zero runtime SuspendThread!)
    g_staticMeleeReady = false;
    if (g_enableDetailedMelee) {
        static const uint8_t perfPat[] = {
            0x83, 0xEC, 0x3C, 0x56, 0x8B, 0xF1, 0x83, 0xBE, 0x88, 0x0D, 0x00, 0x00,
            0x00, 0x0F, 0x84, 0x80, 0x00, 0x00, 0x00, 0x8D, 0x44, 0x24, 0x20, 0x50
        };
        static const uint8_t missPat[] = {
            0xF3, 0x0F, 0x10, 0x81, 0x20, 0x0F, 0x00, 0x00, 0x6A, 0x00, 0xFF, 0x35,
            0x00, 0x00, 0x00, 0x00, 0xFF, 0x35, 0x00, 0x00, 0x00, 0x00, 0x51, 0xF3
        };
        const bool okMiss = SafeHookRva("AXMelee::SetMeleeMissFireTime", patterns::kMeleeMissRva, missPat,
                                        "xxxxxxxxxxxx????xx????xx", sizeof(missPat), 0,
                                        reinterpret_cast<void*>(&DetourStaticMeleeMiss),
                                        reinterpret_cast<void**>(&g_origStaticMeleeMiss));
        const bool okPerf = okMiss && SafeHookRva("AXMelee::PerformMeleeAtView", patterns::kMeleePerformRva, perfPat,
                                                  "xxxxxxxxxxxxxxxxxxxxxxxx", sizeof(perfPat), 0,
                                                  reinterpret_cast<void*>(&DetourStaticMeleePerform),
                                                  reinterpret_cast<void**>(&g_origStaticMeleePerform));
        g_staticMeleeReady = okMiss && okPerf;
        if (g_staticMeleeReady) log::Info("Static startup melee hit/miss hooks ready (zero mid-frame suspend).");
    }

    // Optional. The displacement estimator stays available if verification fails.
    g_footstepHook = SafeHookRva("AXPawn::PlayFootStepEffects", patterns::kPawnFootstepRva,
        patterns::kPawnFootstepStart, "xxxxxxxxxxxxxxxxxxx", sizeof(patterns::kPawnFootstepStart), 20,
        reinterpret_cast<void*>(&DetourPlayFootStepEffects), reinterpret_cast<void**>(&g_origPlayFootStepEffects),
        patterns::kPawnFootstepBytes);

    auto observe = []<typename Fn>(const points::Point& p, Fn detour, Fn& original) {
        const auto len = std::strlen(p.mask);
        if (len <= sizeof(p.start))
            SafeHookRva(p.name, p.rva, p.start, p.mask, len, p.stackBytes,
                        reinterpret_cast<void*>(detour), reinterpret_cast<void**>(&original), p.scanBytes);
    };
    observe(points::Selection, &DetourSelection, g_origSelection);
    observe(points::Completed, &DetourCompleted, g_origCompleted);
    observe(points::Open, &DetourOpen, g_origOpen);
    observe(points::Grant, &DetourGrant, g_origGrant);
    observe(points::Credit, &DetourCredit, g_origCredit);
    observe(points::Jump, &DetourJump, g_origJump);
    observe(points::Transfer, &DetourRail<Action::Transfer>, g_origTransfer);
    observe(points::Reverse, &DetourRail<Action::Reverse>, g_origReverse);

    // No input bridge, proxy callbacks or import changes on an unsupported build
    // or a partial installation of the required pair.
    RegisterProxyCallbacks();
    if (WrapIatSlot(patterns::kXInputGetStateIatRva, reinterpret_cast<void*>(&WrappedIatGetState),
                    reinterpret_cast<void**>(&g_iatGetSlot), reinterpret_cast<void**>(&g_origIatGetState),
                    "XInputGetState")) {
        g_xinputGetWrapped = true;
    }
    if (WrapIatSlot(patterns::kXInputSetStateIatRva, reinterpret_cast<void*>(&WrappedIatSetState),
                    reinterpret_cast<void**>(&g_iatSetSlot), reinterpret_cast<void**>(&g_origIatSetState),
                    "XInputSetState")) {
        g_xinputSetWrapped = true;
    }
    DeviceBinding pending{};
    pending.ambiguous = true;
    InputBridge().SetBinding(pending);
    g_hooksActive.store(true, std::memory_order_release);
    SetRuntimeFlags(cfg, false);
    log::Info("Hook init complete: %d installed, %d refused/failed, XInputGet=%d XInputSet=%d",
              g_installedCount, g_failedCount, g_xinputGetWrapped ? 1 : 0, g_xinputSetWrapped ? 1 : 0);
    return true;
}

void Uninstall() {
    g_hooksActive.store(false, std::memory_order_release);
    g_outputReadyMs.store(0, std::memory_order_release);
    const bool stopBridge = g_inputBridgeEnabled.exchange(false);
    UnregisterProxyCallbacks();

    auto restoreIat = [](void**& slot, void* wrapper, void* orig) {
        if (slot && orig) {
            DWORD oldProt = 0;
            if (VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &oldProt)) {
                // An overlay may have chained its wrapper on top of ours.
                // Preserve its slot and keep our original pointer for late calls.
                void* current = InterlockedCompareExchangePointer(slot, orig, wrapper);
                DWORD dummy = 0;
                VirtualProtect(slot, sizeof(void*), oldProt, &dummy);
                if (current != wrapper && current != orig) {
                    log::Info("IAT now belongs to another wrapper. Retaining passive forwarding code.");
                    KeepPassthroughResident();
                }
                slot = nullptr;
            } else {
                log::Error("IAT restore failed, error=%lu; wrapper left in passthrough.", GetLastError());
                KeepPassthroughResident();
            }
        }
    };
    restoreIat(g_iatGetSlot, reinterpret_cast<void*>(&WrappedIatGetState), reinterpret_cast<void*>(g_origIatGetState));
    restoreIat(g_iatSetSlot, reinterpret_cast<void*>(&WrappedIatSetState), reinterpret_cast<void*>(g_origIatSetState));

    bool disabled = false;
    if (g_mhInit) {
        std::lock_guard<std::mutex> lock(g_dynamicHookMtx);
        disabled = MH_DisableHook(MH_ALL_HOOKS) == MH_OK;
        if (!disabled) {
            log::Error("Could not disable all hooks. Keeping passive trampolines alive.");
            KeepPassthroughResident();
        }
    }
    while (g_callbacksInFlight.load(std::memory_order_acquire) != 0) Sleep(1);
    if (stopBridge) InputBridge().Stop();
    if (disabled && MH_Uninitialize() == MH_OK) g_mhInit = false;
    g_xinputGetWrapped = false;
    g_xinputSetWrapped = false;
    g_gameTid.store(0);
    g_latchedPc.store(nullptr);
    g_latchedPawn.store(nullptr);
    g_life = {};
    g_sampleGate = {};
    g_pcClass = g_pawnClass = g_meterClass = {};
    g_staticMeleeReady = false;
    g_meleeObject = nullptr;
    ResetPerPawnTransientState();
    {
        std::lock_guard<std::mutex> lock(g_stateMtx);
        g_snapshot = {};
        g_playerInput = {};
        g_exploration = {};
        g_interactions = {};
        g_sceneRumble = {};
        g_eventQueue.Clear();
    }
}

void BindInput(const DeviceBinding& binding) {
    g_outputReadyMs.store(0, std::memory_order_release);
    InputBridge().SetBinding(binding);
    std::lock_guard lock(g_stateMtx);
    g_playerInput = {};
    g_exploration = {};
    g_interactions = {};
    g_sceneRumble = {};
    g_gameMotorActive = false;
    g_snapshot.rawLeftTrigger = g_snapshot.rawRightTrigger = 0;
    g_snapshot.rawButtons = 0;
    g_eventQueue.Clear(); // Old actions cannot follow a device switch.
}

PadSource CurrentInput(uint64_t nowMs) {
    std::lock_guard lock(g_stateMtx);
    return detail::IsFresh(g_playerInput.timestampMs, nowMs) ? g_playerInput.source : PadSource::Missing;
}

void SetRuntimeFlags(const ModConfig& cfg, bool dualSenseActive, bool sceneAudioReady) {
    g_sceneAudioReady.store(sceneAudioReady && cfg.enabled && cfg.enableHaptics && cfg.translateAmbientRumble);
    if (!HooksActive()) return;
    g_nativeSlotIsDualSense.store(cfg.nativeSlotIsDualSense, std::memory_order_relaxed);
    g_suppressVanillaRumble.store(cfg.suppressVanillaRumble, std::memory_order_relaxed);
    g_translateAmbientRumble.store(cfg.translateAmbientRumble, std::memory_order_relaxed);
    g_outputReadyMs.store(cfg.enabled && dualSenseActive ? GetTickCount64() : 0, std::memory_order_release);
    g_enablePsButtonIcons.store(cfg.enablePsButtonIcons, std::memory_order_relaxed);
    g_enableDiagnosticTrace.store(cfg.enableDiagnosticTrace || cfg.logLevel >= 3, std::memory_order_relaxed);

    const bool prevBridge = g_inputBridgeEnabled.exchange(cfg.enableDualSenseXInputBridge, std::memory_order_relaxed);
    if (cfg.enableDualSenseXInputBridge) {
        if (!prevBridge) {
            InputBridge().Start(cfg.touchpadClickAsBack, cfg.stickDeadzone, cfg.touchpadSplitClick);
        } else {
            InputBridge().UpdateOptions(cfg.touchpadClickAsBack, cfg.stickDeadzone, cfg.touchpadSplitClick);
        }
    } else if (prevBridge) {
        InputBridge().Stop();
    }
}

void ConsumeStateAndEvents(GameStateSnapshot& outSnapshot,
                           std::vector<GameEvent>& outEvents,
                           uint64_t nowMs,
                           bool* menuActive) {
    outEvents.clear();
    exploration::Batch extra{};
    {
        std::lock_guard<std::mutex> lock(g_stateMtx);
        outSnapshot = g_snapshot;
        if (!detail::IsFresh(g_playerInput.timestampMs, nowMs)) g_playerInput.Apply(outSnapshot, nowMs);
        g_eventQueue.Drain(outEvents);
        const auto source = detail::IsFresh(g_playerInput.timestampMs, nowMs) ? g_playerInput.source : PadSource::Missing;
        if (detail::OwnsInput(source, g_nativeSlotIsDualSense.load(std::memory_order_relaxed))) {
            for (const auto& e : outEvents) {
                if (HasDiscretePulse(e.type) && EventRank(e.type) >= 2) {
                    g_interactions.Combat(nowMs);
                    break;
                }
            }
            const auto action = g_interactions.Take(nowMs);
            if (action.type != GameEventType::None) outEvents.push_back(action);
        } else g_interactions = {};
        extra = g_exploration.Take(outSnapshot, source, g_nativeSlotIsDualSense.load(std::memory_order_relaxed), nowMs);
        const auto scene = g_sceneRumble.Take(outSnapshot, source, nowMs);
        if (scene.type != GameEventType::None && g_sceneAudioReady.load()) {
            outEvents.clear();
            outEvents.push_back(scene);
        }
    }

    // Watchdog: if GetPlayerViewPoint has been silent > 700ms, the game is paused / alt-tabbed / loading!
    // (700ms avoids false trigger resets during brief UE3 zone-streaming hitches)
    const bool active = HooksActive();
    if (!active || !detail::IsFresh(outSnapshot.timestampMs, nowMs)) {
        outSnapshot = {};
        outSnapshot.paused = true;
        outEvents.clear();
    }
    if (menuActive) *menuActive = active && extra.menuActive;
    if (active && extra.event.type != GameEventType::None) outEvents.push_back(extra.event);
}

HookStats GetStats() {
    HookStats s{};
    {
        std::lock_guard lock(g_stateMtx);
        s.droppedEvents = g_eventQueue.Dropped();
        s.coalescedEvents = g_eventQueue.Coalesced();
    }
    s.buildVerified = patterns::IsBuildVerified();
    s.installedCount = g_installedCount;
    s.failedCount = g_failedCount;
    s.xinputGetWrapped = g_xinputGetWrapped;
    s.xinputSetWrapped = g_xinputSetWrapped;
    s.inputBridgeConnected = g_inputBridgeEnabled.load() && InputBridge().IsConnected();
    s.psButtonIconsActive = g_psButtonIconsActive.load(std::memory_order_relaxed);
    s.viewPointCalls = g_viewPointCalls.load(std::memory_order_relaxed);
    s.samplesPublished = g_samplesPublished.load(std::memory_order_relaxed);
    s.playingSamples = g_playingSamples.load(std::memory_order_relaxed);
    s.playerStepEffects = g_playerStepEffects.load(std::memory_order_relaxed);
    s.sampleStage = g_sampleStage.load(std::memory_order_relaxed);
    s.weaponFireEvents = g_weaponFireEvents.load(std::memory_order_relaxed);
    s.vigorCastEvents = g_vigorCastEvents.load(std::memory_order_relaxed);
    s.reloadEvents = g_reloadEvents.load(std::memory_order_relaxed);
    s.shieldEvents = g_shieldEvents.load(std::memory_order_relaxed);
    s.meleeEvents = g_meleeEvents.load(std::memory_order_relaxed);
    s.skylineEvents = g_skylineEvents.load(std::memory_order_relaxed);
    s.xinputGetCalls = g_xinputGetCalls.load(std::memory_order_relaxed);
    s.xinputSetCalls = g_xinputSetCalls.load(std::memory_order_relaxed);
    s.bridgeReads = g_bridgeReads.load(std::memory_order_relaxed);
    s.nativeReads = g_nativeReads.load(std::memory_order_relaxed);
    s.missingReads = g_missingReads.load(std::memory_order_relaxed);
    s.lastInputError = g_lastInputError.load(std::memory_order_relaxed);
    s.nonzeroRumble = g_nonzeroRumble.load(std::memory_order_relaxed);
    s.translatedRumble = g_translatedRumble.load(std::memory_order_relaxed);
    s.vanillaRumbleSuppressed = g_vanillaRumbleSuppressed.load(std::memory_order_relaxed);
    return s;
}

} // namespace bsi_ds::hooks
