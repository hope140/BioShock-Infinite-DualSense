#pragma once

#include "common/game_state.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <string_view>

namespace bsi_ds::scene {

enum class Kind : uint8_t {
    None, Position, Obstruction, StopObject, StopInstance,
    WindIntensity, WindVolume, WindSide, WindFront, WindBlock, Throttle,
    Traverse, Accelerate, Brake, Uphill, Downhill, Air, Electric,
    Rain, NativeLoop, Lift, Engine, Transit, Hoist, Pressure, Bridge, Deck,
    Water, Glass, Metal, Blast,
    DoorOpen, DoorClose, LiftStart, Collapse, Explosion, Rumble, Lightning, Bell,
    Depart, Move, Approach, Teeth, DockPrep, Latch, Docked, BridgeSeat,
    Arrival, MotorStart, GateDrive, Lever, Launch, Slam, Shatter, Surge,
    Catch, Tear, Pin, Unlock, BrokenPick, Hit, Head, Kill, HeadKill
};
enum class Origin : uint8_t { Direct, Wave, Clock, Particle };
struct Signal {
    Kind kind = Kind::None;
    uint32_t object = 0, instance = 0;
    uint64_t ms = 0;
    float x = 0, y = 0, z = 0;
    bool stop = false;
    uint32_t source = 0;
    Origin origin = Origin::Direct;
    bool located = false; // Worker only. A lost spatial source must not become global.
    uint32_t sequence = 0; // Resolve repeated parameter writes within a millisecond.
    uint32_t world = 0;
    uint32_t target = 0, action = 0; // session-local identifiers, never pointers
};
constexpr uint32_t globalObject = UINT32_MAX;

// sequence is issued by the shared mailbox, including on the wrap boundary.
inline bool Older(const Signal& a, const Signal& b) {
    return a.ms != b.ms ? a.ms < b.ms : int32_t(a.sequence - b.sequence) < 0;
}

inline bool Fresh(uint64_t now, uint64_t stamp, uint64_t limit) {
    return stamp && (now >= stamp ? now - stamp <= limit : stamp - now <= 1);
}

// XCore.CurrentActiveCatchItemMode: request/pending can be cancelled. Require
// an observed transition to perform AND a spawned item in the same cycle.
struct CatchCycle {
    bool sampled = false, seenItem = false, performing = false, emitted = false;
    bool Observe(uint8_t mode, bool item) {
        if (mode > 3) { *this = {}; return false; }
        if (!mode || (performing && mode != 3)) seenItem = emitted = false;
        if (mode && item) seenItem = true;
        if (!sampled && mode == 3) emitted = true; // attaching mid-catch
        sampled = true;
        performing = mode == 3;
        if (!performing || !seenItem || emitted) return false;
        emitted = true;
        return true;
    }
};

struct KillClock {
    bool valid = false;
    float last = 0;
    bool Observe(float time) {
        const bool increased = valid && std::isfinite(time) && time > 0 && time > last;
        valid = std::isfinite(time);
        last = time;
        return increased;
    }
};

constexpr Kind HitResult(bool feedback, bool localKill, uint8_t region) {
    // XSkeletalRegion 1 = head. Heart, gears, generic critical damage and
    // an uncorrelated kill are never promoted to a headshot.
    const bool head = feedback && region == 1;
    if (localKill) return head ? Kind::HeadKill : Kind::Kill;
    return head ? Kind::Head : feedback ? Kind::Hit : Kind::None;
}

constexpr Kind PickResult(uint8_t result) {
    return result == 1 ? Kind::Unlock : result == 2 ? Kind::BrokenPick : Kind::None;
}

constexpr float PlayerRain(std::string_view particle) {
    if (particle == "LighthouseDrizzlePlayer_par") return .72f;
    if (particle == "RainDripCam_par") return .48f;
    return 0;
}

// Actual template names found in the cooked main/DLC packages. A name
// is only a candidate; the reader must prove attachment or a valid matrix.
constexpr float AttachedRain(std::string_view name) {
    if (const auto direct = PlayerRain(name)) return direct;
    if (name == "ColumbiaRain_par") return .60f;
    if (name == "LighthouseDrizzle_par" || name == "LighthouseDrizzleLocalized_par" ||
        name == "NurseryDrizzle_par") return .36f;
    if (name == "TearRainDrip_Par") return .22f;
    return 0;
}
constexpr Kind ParticleKind(std::string_view name) {
    if (name == "GlassShatter_par" || name == "FX_Shatter_Glass_par" ||
        name == "CageGlassShatter_par" || name == "DLCC_Mirror_Shatter_Glass_par") return Kind::Glass;
    if (name == "RockSplash_par" || name == "BridgeRisingSplash_par" ||
        name == "BridgeRisingSplash2_par" || name == "DLCC_Final_Bathy_Breach_Splashes_par")
        return Kind::Water;
    if (name == "BuildingCollapseDust_PAR") return Kind::Collapse;
    if (name == "HandyMan_grenade_Explosion_par" || name == "ArtilleryPieceExplosion_par" ||
        name == "BridgeExplosion_par" || name == "WallExplosion_par" ||
        name == "Turret_RocketBargeExplosion_par" || name == "DLCC_UnderwaterExplosion_par" ||
        name == "DLCC_UnderwaterExplosion_Cylinder_par" || name == "SmallExplosion_par" ||
        name == "FlakExplosion_Par" || name == "FreightOil_Explosion2_par" ||
        name == "RiotExplosion_Par") return Kind::Blast;
    return Kind::None;
}

constexpr Kind WaveKind(std::string_view name) {
    if (name == "LightningRumble") return Kind::Lightning;
    if (name == "ShakeRumbleRandom" || name == "Container_Rumble") return Kind::Rumble;
    if (name == "Tears_Standard") return Kind::Tear;
    if (name == "LP_Rumble_HookOverPin_Light") return Kind::Pin;
    if (name == "LP_Rumble_Completion_Heavy") return Kind::Unlock;
    if (name == "StumbleRumble" || name == "ShakeRumble") return Kind::Rumble;
    if (name == "Lighthouse_EngineStartLoop" || name == "Lighthouse_RocketRideLoop" ||
        name == "LizChaseTearRumbleLoop") return Kind::NativeLoop;
    return Kind::None;
}

struct LoopID { Kind kind; uint32_t play, stop; };
// Map sequence RemoteEvent -> PlaySound -> XEffectSound -> Wwise IDs.
// Keep distinct sound pairs even when several elevators share one texture.
inline constexpr LoopID machines[] = {
    {Kind::Lift, 1156542184u, 4031883114u},
    {Kind::Lift, 816293747u, 3074965045u},
    {Kind::Lift, 754139986u, 1547790032u},
    {Kind::Lift, 1190097283u, 3998327769u},
    {Kind::Engine, 4026106978u, 1876853972u},
    {Kind::Deck, 854160999u, 326235889u},
    // Motion only. Several stop events also play an end sound. Don't
    // synthesize a collision on a stop (it may be cleanup during streaming).
    {Kind::Bridge, 2206383228u, 1696348094u},  // Welcome Center bridge
    {Kind::Bridge, 2744427364u, 1520690154u}, // Lottery bridge connection
    {Kind::Transit, 2620142259u, 322332914u}, // Emporia gondola, both directions
    {Kind::Transit, 1021540968u, 409051326u}, // Battleship Bay funicular
    {Kind::Transit, 2245264091u, 620989505u}, // Bathysphere ascent
    {Kind::Hoist, 3953105580u, 1687118170u},  // Finkton hub elevator
    {Kind::Hoist, 1494933442u, 3806246868u},  // Service area bathysphere crane
    {Kind::Pressure, 3299388767u, 1932166857u}, // Tram airlock
    {Kind::Pressure, 1760687187u, 2042939961u} // Welcome Center capsule
};

// Only numeric events linked to specific level actions. Check for an actual
// play action in the sound bank: some "elevator" events only change the mix.
constexpr Kind StructureEvent(uint32_t id) {
    switch (id) {
        // Floating city. The gate and final clunk also occur independently
        // of a building. Only a recent preparation can promote the clunk.
        case 1206218482u: return Kind::Depart;
        case 4040531153u: return Kind::Move;
        case 3690824147u: return Kind::Approach;
        case 2117082481u: return Kind::Teeth;
        case 1462399051u: return Kind::DockPrep;
        case 1428200943u: return Kind::Latch;
        case 2105348656u: return Kind::BridgeSeat;
        case 2346608933u: return Kind::Approach; // DCOM dock start, no proven latch

        // Lifts, cable cars, launches and underwater transports
        case 2664811755u: case 1885153880u: case 3125491751u:
        case 218114522u: return Kind::LiftStart;
        case 2064271615u: case 959320522u: case 3975243370u: case 1713129930u:
        case 1234054749u: case 2713374080u: case 1134771069u: return Kind::Arrival;
        case 1002653029u: case 421145413u: case 1346588447u: return Kind::Launch;
        case 3073608568u: return Kind::Surge;
        case 3779467961u: case 3879217215u: case 2545395839u: return Kind::MotorStart;

        // Vault, retracting gates, shutters, levers and tram/capsule doors
        case 1524099773u: case 3758803378u: case 1277965729u: case 77239004u:
        case 2665008638u: case 3022511521u: case 3614313842u: return Kind::GateDrive;
        case 1654467610u: case 906490121u: case 1931684258u: case 910651036u: return Kind::Lever;
        case 986773988u: case 2481362793u: case 277746198u: return Kind::DoorOpen;
        case 3069447787u: case 447918569u: case 1937272046u: return Kind::DoorClose;

        // Simultaneous layers of a single collapse use the same repeat gate.
        case 4205172318u: case 1309183480u: case 682502621u: case 3069326824u:
        case 2807725916u: return Kind::Collapse;
        case 312263475u: case 2197001986u: case 2228838182u: case 271436109u: return Kind::Explosion;
        case 2446119241u: case 2491819369u: case 4254489469u: return Kind::Shatter;
        case 3606403134u: case 2064409079u: case 3898709683u: case 521431814u:
        case 2378269503u: return Kind::Slam;
        case 412900214u: return Kind::Rumble;
        case 1374525413u: case 1528594618u: case 1309111980u: return Kind::Lightning;
        default: return Kind::None;
    }
}

constexpr Signal EncounterPosted(uint32_t id, uint32_t object, uint32_t instance) {
    for (const auto& m : machines) {
        if (id == m.play || id == m.stop) {
            const bool end = id == m.stop;
            Signal s{m.kind, object, end ? 0u : instance};
            s.stop = end;
            s.source = m.play;
            return s;
        }
    }
    switch (id) {
        case 3156369236u: case 3804407487u: case 607147023u: return {Kind::DoorOpen, object, instance};
        case 3196330416u: case 3298013082u: return {Kind::DoorClose, object, instance};
        case 1341059470u: return {Kind::LiftStart, object, instance};
        case 210281861u: case 210281862u: case 3453409611u: return {Kind::Collapse, object, instance};
        // ZepCoreExplodeSFX in two DLC arenas. Exclude IDs shared with
        // dialogue, music and wave transitions. Require a spatial source.
        case 2903486338u: return {Kind::Blast, object, instance};
        case 33122608u: return {Kind::Collapse, object, instance};
        case 3677572263u: case 4205186049u: case 4206208823u: return {Kind::Explosion, object, instance};
        case 412900215u: case 412900208u: return {Kind::Rumble, object, instance};
        case 233074526u: case 233074525u: case 677560666u: return {Kind::Lightning, object, instance};
        case 4217394774u: return {Kind::Bell, object, instance};
        case 1588708027u: return {Kind::Pin, object, instance};
        case 866732954u: case 3465931315u: return {Kind::Unlock, object, instance};
        case 2053599149u: return {Kind::BrokenPick, object, instance};
        default: {
            Signal s{StructureEvent(id), object, instance};
            if (s.kind != Kind::None) s.source = id;
            return s;
        }
    }
}

// Frequencies, strengths and releases are authored tactile parameters.
// Only the triggering edges come from the game.
struct Shape {
    float hz, left, right;
    unsigned length, repeat, priority;
};
constexpr Shape Texture(Kind k) {
    switch (k) {
        case Kind::DoorOpen:   return {116, .21f,.21f,110, 90,1};
        case Kind::DoorClose:  return { 73, .34f,.34f,145, 90,1};
        case Kind::LiftStart:  return { 61, .38f,.38f,180,160,1};
        case Kind::Collapse:   return { 38, .73f,.73f,530,220,2};
        case Kind::Explosion:  return { 45, .80f,.80f,320,135,2};
        case Kind::Rumble:     return { 53, .34f,.34f,250,160,1};
        case Kind::Lightning:  return { 41, .64f,.64f,430,240,2};
        case Kind::Bell:       return {185, .28f,.28f,210,120,1};
        case Kind::Depart:     return { 44, .26f,.26f,1450,450,1};
        case Kind::Move:       return { 48, .30f,.30f,2100,650,1};
        case Kind::Approach:   return { 51, .33f,.33f,1550,450,1};
        case Kind::Teeth:      return {104, .34f,.34f, 780,320,1};
        case Kind::DockPrep:   return { 53, .43f,.43f,1850,350,2};
        case Kind::Latch:      return { 79, .32f,.32f, 150,150,1};
        case Kind::Docked:     return { 42, .94f,.94f, 590,400,3};
        case Kind::BridgeSeat: return { 49, .70f,.70f, 425,310,2};
        case Kind::Arrival:    return { 60, .52f,.52f, 260,190,2};
        case Kind::MotorStart: return { 40, .30f,.30f, 810,410,1};
        case Kind::GateDrive:  return { 86, .30f,.30f, 510,180,1};
        case Kind::Lever:      return {123, .26f,.31f, 100, 95,1};
        case Kind::Launch:     return { 36, .66f,.66f, 740,370,2};
        case Kind::Slam:       return { 54, .64f,.64f, 290,150,2};
        case Kind::Shatter:    return {154, .43f,.46f, 205,115,2};
        case Kind::Surge:      return { 61, .48f,.48f, 535,255,2};
        case Kind::Catch:      return {103, .35f,.46f,130,220,3};
        case Kind::Tear:       return {158, .49f,.36f,310,280,3};
        case Kind::Pin:        return {228, .16f,.25f, 56, 55,2};
        case Kind::Unlock:     return {112, .36f,.43f,170,260,4};
        case Kind::BrokenPick: return { 65, .44f,.26f,190,260,4};
        case Kind::Hit:        return {162, .09f,.20f, 55, 45,3};
        case Kind::Head:       return {215, .22f,.34f, 85, 55,4};
        case Kind::Kill:       return { 85, .35f,.36f,130, 80,5};
        case Kind::HeadKill:   return {198, .39f,.48f,155, 85,6};
        default: return {};
    }
}

// The output thread smooths these control-rate levels. Short handles,
// gear teeth and a load settling onto its stops have different envelopes.
inline SceneTexture::Accent SceneAccent(Kind kind, float t, float gain) {
    const auto shape = Texture(kind);
    float env = gain * (1-t), hz = shape.hz, pan = 0;
    constexpr float tau = 6.2831853f;
    switch (kind) {
        case Kind::Depart: case Kind::Move: case Kind::Approach: case Kind::MotorStart:
            env *= (.18f + 1.95f*t) * (.88f + .12f*std::cos(tau*5*t));
            hz += (kind == Kind::Approach ? -11.f : 16.f)*t;
            break;
        case Kind::Teeth: case Kind::GateDrive: {
            const float cycles = kind == Kind::Teeth ? 3.f : 2.f;
            pan = .46f * std::cos(tau*cycles*t);
            env *= .64f + .36f*std::cos(tau*cycles*2*t);
            hz -= 26.f*t;
            break;
        }
        case Kind::DockPrep:
            // Build load up to the nominal 1.63 s contact. If the latch
            // never arrives, release quietly instead of inventing a hit.
            env = gain * (.22f+.78f*t) * std::min(1.f,(1-t)*7.f);
            env *= .89f + .11f*std::cos(tau*10*t);
            hz -= 15.f*t;
            break;
        case Kind::Docked: case Kind::BridgeSeat: case Kind::Slam:
            // Crisp engagement, second smaller knock, low structural decay.
            hz += 45.f*std::max(0.f,1-9*t) - 8.f*t;
            env *= .46f + .54f*std::max(0.f,1-7*t)
                        + .26f*std::max(0.f,1-std::abs(t-.21f)*13);
            break;
        case Kind::Launch: hz += 54.f*t; env *= .72f + .28f*std::sin(tau*2*t); break;
        case Kind::Arrival: hz += 24.f*(1-t); env *= .75f + .25f*std::cos(tau*2*t); break;
        case Kind::Shatter: hz += 82.f*t; env *= .61f + .39f*std::cos(tau*4*t); break;
        case Kind::Surge: pan = .42f*std::sin(tau*t); hz -= 24.f*t; break;
        case Kind::Collapse: case Kind::Unlock: case Kind::Catch: case Kind::HeadKill:
            env *= .70f + .30f*std::cos(12.56637f*t);
            if (kind == Kind::HeadKill && t > .36f) hz = 83.f;
            break;
        case Kind::Tear: hz += 76.f*t; break;
        default: break;
    }
    return {shape.left*env*(1-pan), shape.right*env*(1+pan), hz, kind >= Kind::Catch};
}

class Encounters {
    // Preserve the real start for stop ordering. Only the envelope clock
    // freezes. A stop delivered in the first resume batch may predate resume.
    struct Machine : Signal {
        uint64_t paused = 0;
        uint64_t Start() const { return ms + paused; }
    };
    std::array<Machine, 8> running_{};
    Signal rain_{}, native_{};
    std::array<Signal,3> cues_{};
    Signal secondary_{}; // one bounded independent victim, no queued replays
    struct Decisions { unsigned accepted = 0, promoted = 0, duplicate = 0, clock = 0; };
    Decisions decisions_{};
    Signal preparing_{};
    uint64_t nativeCueMs_ = 0, confirmedKill_ = 0;
    unsigned nativeLength_ = 0;
    struct Result { uint32_t target = 0; uint64_t ms = 0; };
    std::array<Result,32> killed_{};
    unsigned nextKill_ = 0;
    static unsigned Group(Kind k) {
        return k >= Kind::Hit ? 0 : k >= Kind::Catch ? 1 : 2;
    }
    std::array<uint64_t, unsigned(Kind::HeadKill)+1> last_{};
    static bool Stops(const Signal& s, const Signal& active) {
        if (!active.ms || !active.instance || Older(s,active)) return false;
        if (s.kind == Kind::StopInstance) return s.instance == active.instance;
        if (s.object != globalObject && s.object != active.object) return false;
        const bool same = s.kind == active.kind || (s.kind == Kind::Latch && active.kind == Kind::Docked);
        return s.kind == Kind::StopObject || (same && s.source == active.source &&
               (!s.instance || s.instance == active.instance));
    }
    static unsigned Limit(Kind k) {
        switch (k) {
            case Kind::Bridge: return 4000;
            case Kind::Pressure: return 7500;
            case Kind::Hoist: return 16000;
            case Kind::Transit: return 24000;
            case Kind::Lift: return 45000;
            default: return 90000;
        }
    }
public:
    // Worker only. Return the last admitted environment cue, not the
    // number of times its envelope was sampled by the mixer.
    Signal StructureCue(uint64_t now) const {
        for (const auto& s : cues_)
            if (s.source && s.kind >= Kind::DoorOpen && s.kind < Kind::Catch &&
                Fresh(now,s.ms,Texture(s.kind).length)) return s;
        return {};
    }
    const auto& Results() const { return decisions_; }
    void RestoreResults(const Decisions& totals) { decisions_ = totals; }
    bool RetireExplosion(uint64_t ms) {
        for (auto& cue : cues_) if (cue.kind==Kind::Explosion && Fresh(ms,cue.ms,100)) {
            cue = {};
            return true;
        }
        return false;
    }
    void SilenceTransient() {
        secondary_ = {};
        rain_ = native_ = preparing_ = {};
        cues_ = {};
        nativeCueMs_ = confirmedKill_ = 0;
        killed_ = {};
        last_ = {};
    }
    void StopLoops() {
        running_ = {};
        native_ = preparing_ = {};
        for (auto& cue : cues_) if (cue.instance && cue.kind < Kind::Catch) cue = {};
    }
    bool Running(uint32_t object) const {
        for (const auto& loop : running_) if (loop.ms && loop.object == object) return true;
        return false;
    }
    void Resume(uint64_t pausedMs) {
        for (auto& loop : running_) if (loop.ms) loop.paused += pausedMs;
    }

    void Accept(Signal s, float attenuation = 1.f) {
        if (s.kind == Kind::Rain) { rain_ = s; return; }
        if (s.kind == Kind::NativeLoop) { native_ = s; return; }
        if (s.stop || s.kind == Kind::StopObject || s.kind == Kind::StopInstance) {
            if (Stops(s, preparing_)) preparing_ = {};
            for (auto& r : running_) if (Stops(s, r)) r = {};
            for (auto& cue : cues_) if (Stops(s, cue)) {
                // Short local results are latched independently of the sound
                // instance. Stopping a tumbler sound cannot cancel a success.
                if (cue.kind < Kind::Catch || s.kind == Kind::StopObject) cue = {};
            }
            return;
        }
        if (s.kind >= Kind::Lift && s.kind <= Kind::Deck) {
            if (!s.instance || !s.source) return;
            Machine* slot = nullptr;
            for (auto& r : running_) {
                if (r.source == s.source && r.object == s.object) { slot = &r; break; }
                if (!slot && !Fresh(s.ms, r.Start(), Limit(r.kind))) slot = &r;
            }
            if (slot && (!slot->ms || (!Older(s,*slot) &&
                (slot->instance != s.instance || slot->object != s.object || slot->source != s.source))))
                *slot = Machine{s};
            return;
        }
        if (s.kind == Kind::Latch) {
            // Same emitter, different playing IDs. Never identify it by a
            // fixed object number. Consume the marker even when inaudible.
            if (preparing_.ms && preparing_.object == s.object && s.ms >= preparing_.ms) {
                if (s.ms-preparing_.ms >= 180 && Fresh(s.ms,preparing_.ms,2600))
                    s.kind = Kind::Docked;
                preparing_ = {};
            }
            if (Fresh(s.ms,last_[unsigned(Kind::Docked)],400)) return;
        }
        if (!std::isfinite(attenuation) || attenuation <= 0) return;
        if (s.kind == Kind::DockPrep && s.instance && s.object && s.object != globalObject &&
            s.ms >= preparing_.ms)
            preparing_ = s;
        s.x = std::min(1.f, attenuation);
        const auto shape = Texture(s.kind);
        if (!shape.length) return;
        if (s.origin == Origin::Wave) {
            nativeCueMs_ = s.ms;
            nativeLength_ = shape.length;
        }
        if (s.kind >= Kind::Hit) {
            const bool fatal = s.kind >= Kind::Kill;
            if (s.origin == Origin::Clock) {
                ++decisions_.clock;
                if (Fresh(s.ms,confirmedKill_,250)) { ++decisions_.duplicate; return; }
            } else if (fatal) confirmedKill_ = s.ms;
            Signal* upgrade = nullptr;
            auto consider = [&](Signal& prior) {
                if (prior.kind < Kind::Hit || !Fresh(s.ms,prior.ms,Texture(prior.kind).length)) return;
                const bool same = s.target && prior.target == s.target;
                const bool action = same && s.action && s.action == prior.action;
                // An unscoped XKilledBy can complete a recent hit, but never
                // infer a head region from timing or a different victim.
                const bool delayed = same && fatal && !s.action && Fresh(s.ms,prior.ms,45);
                const bool fallback = fatal && s.origin == Origin::Direct && prior.origin == Origin::Clock;
                if (action || delayed || fallback || (same && fatal && prior.kind >= Kind::Kill))
                    upgrade = &prior;
            };
            consider(secondary_);
            for (auto& cue : cues_) consider(cue);
            if (fatal && s.target) {
                bool repeated = false;
                for (const auto& k : killed_)
                    if (k.target == s.target && Fresh(s.ms,k.ms,250)) { repeated = true; break; }
                if (!repeated) killed_[nextKill_++ % killed_.size()] = {s.target,s.ms};
                else if (!upgrade) { ++decisions_.duplicate; return; }
            }
            if (upgrade) {
                const bool fallback = upgrade->origin == Origin::Clock && s.origin == Origin::Direct;
                if (shape.priority > Texture(upgrade->kind).priority || fallback) {
                    const auto onset = upgrade->ms;
                    const auto action = upgrade->action;
                    *upgrade = s;
                    upgrade->ms = onset;
                    if (!upgrade->action) upgrade->action = action;
                    last_[unsigned(s.kind)] = onset;
                    ++decisions_.promoted;
                } else ++decisions_.duplicate;
                return;
            }
        }
        Signal* slot = nullptr;
        for (auto& cue : cues_) {
            if (!Fresh(s.ms, cue.ms, Texture(cue.kind).length)) {
                if (!slot) slot = &cue;
                continue;
            }
            if (Group(cue.kind) == Group(s.kind)) { slot = &cue; break; }
        }
        if (!slot) return;
        const auto old = Texture(slot->kind);
        if (slot->kind == s.kind && !s.instance && s.origin == Origin::Direct &&
            Fresh(s.ms,slot->ms,shape.length)) {
            // Promote a matching fallback without restarting its envelope.
            if (slot->instance || slot->origin != Origin::Direct) {
                slot->origin = Origin::Direct;
                slot->instance = 0;
                slot->target = s.target;
                slot->action = s.action;
                return;
            }
        }
        const bool independent = s.target && slot->target && s.target != slot->target;
        if (s.target && slot->target == s.target && s.action && slot->action == s.action &&
            Fresh(s.ms,slot->ms,old.length)) {
            if (shape.priority > old.priority) {
                // Upgrade the same attack in place, retaining the onset.
                slot->kind = s.kind;
                last_[unsigned(s.kind)] = slot->ms;
            }
            return;
        }
        if (!independent && Fresh(s.ms, last_[unsigned(s.kind)], shape.repeat)) return;
        if (independent && s.kind >= Kind::Hit && Fresh(s.ms,slot->ms,old.length)) {
            // Keep the older contact on its own envelope, even for a
            // multi-target shot. Don't stack all pellets into one hand.
            secondary_ = *slot;
        }
        if (!independent && Group(slot->kind) == Group(s.kind) && old.priority > shape.priority &&
            Fresh(s.ms, slot->ms, std::min(90u,old.length))) return;
        if (s.kind >= Kind::Hit) ++decisions_.accepted;
        last_[unsigned(s.kind)] = s.ms;
        *slot = s;
    }

    template<class SpatialGain>
    void Mix(SceneTexture& result, uint64_t now, float gain, SpatialGain spatialGain) {
        if (Fresh(now, rain_.ms, 230) && std::isfinite(rain_.x))
            result.rain = std::clamp(rain_.x, 0.f, 1.f);
        result.caughtItem = Fresh(now, last_[unsigned(Kind::Catch)], 240);
        result.ownsRumble = Fresh(now, nativeCueMs_, nativeLength_);
        if (Fresh(now, native_.ms, 160) && native_.x > 0) {
            result.ownsRumble = true;
            result.machine = .36f * gain;
            result.machineHz = 51.f;
        }
        for (auto& r : running_) {
            if (!Fresh(now, r.Start(), Limit(r.kind))) { r = {}; continue; }
            const bool lift = r.kind == Kind::Lift;
            // Do not let a location recycled many seconds later resurrect
            // a machine that never had a usable emitter.
            if (!r.located && !Fresh(now,r.Start(),1500)) { r = {}; continue; }
            float strength = lift ? .42f : r.kind == Kind::Engine ? .34f : .16f;
            float hz = lift ? 47.f : 65.f;
            if (r.kind >= Kind::Transit && r.kind <= Kind::Bridge) {
                const float age = float(now - std::min(now,r.Start()))*.001f;
                const float end = float(Limit(r.kind))*.001f;
                const float ramp = std::min(1.f,.24f+age*3.f) * std::min(1.f,(end-age)*3.f);
                const float load = .84f+.16f*std::cos(age*(r.kind == Kind::Hoist ? 32.f : 13.f));
                // Back off over a long ride rather than holding full power.
                strength = ramp*load*(.34f-.15f*std::min(1.f,age*.32f));
                hz = r.kind == Kind::Bridge ? 43.f : r.kind == Kind::Transit ? 50.f :
                     r.kind == Kind::Hoist ? 68.f : 58.f;
                hz += 6.f*load;
            }
            float pan = 0;
            const float spatial = spatialGain(r,pan);
            // An unlocated start can mark the onset, never a prolonged ride.
            const float elapsed = float(now - std::min(now,r.Start()));
            if (!r.located) strength *= std::clamp((800.f-elapsed)/500.f,0.f,1.f);
            else if (lift || r.kind == Kind::Engine || r.kind == Kind::Deck)
                strength *= 1.f - .55f*std::clamp((elapsed-600.f)/3000.f,0.f,1.f);
            const float level = gain*spatial*strength;
            if (level <= result.machine) continue;
            result.machine = level;
            result.machineHz = hz;
            result.machinePan = pan;
        }
        for (size_t i = 0; i < cues_.size(); ++i) {
            auto& cue = cues_[i];
            const auto shape = Texture(cue.kind);
            if (!shape.length || !Fresh(now, cue.ms, shape.length)) continue;
            const float t = float(now - std::min(now, cue.ms)) / float(shape.length);
            // Wwise may publish its first position after PostEvent. Latch
            // identity, not the first attenuation, and follow the listener.
            float pan = cue.origin==Origin::Particle ? cue.y : 0;
            if (cue.instance && cue.kind < Kind::Catch) {
                cue.x = spatialGain(cue,pan);
                cue.y = pan;
            }
            if (cue.x <= 0) continue;
            auto accent = SceneAccent(cue.kind,t,gain*cue.x);
            accent.left *= 1.f-.68f*std::max(0.f,pan);
            accent.right *= 1.f+.68f*std::min(0.f,pan);
            if (i) result.additional[i-1] = accent;
            else {
                result.cueLeft = accent.left;
                result.cueRight = accent.right;
                result.cueHz = accent.hz;
                result.cueResult = accent.result;
            }
        }
        const auto len = Texture(secondary_.kind).length;
        if (len && Fresh(now,secondary_.ms,len)) {
            const float t = float(now-std::min(now,secondary_.ms))/len;
            result.additional[2] = SceneAccent(secondary_.kind,t,.62f*gain*secondary_.x);
        }
    }
};

} // namespace bsi_ds::scene
