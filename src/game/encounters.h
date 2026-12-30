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
    Rain, NativeLoop, Lift, Engine, Deck,
    Water, Glass, Metal, Blast,
    DoorOpen, DoorClose, LiftStart, Collapse, Explosion, Rumble, Lightning, Bell,
    Catch, Tear, Pin, Unlock, BrokenPick, Hit, Head, Kill, HeadKill
};
enum class Origin : uint8_t { Direct, Wave, Clock };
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
};
constexpr uint32_t globalObject = UINT32_MAX;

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

constexpr Kind WaveKind(std::string_view name) {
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
    {Kind::Deck, 854160999u, 326235889u}
};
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
        case 3677572263u: case 4205186049u: case 4206208823u: return {Kind::Explosion, object, instance};
        case 412900215u: case 412900208u: return {Kind::Rumble, object, instance};
        case 233074526u: case 233074525u: case 677560666u: return {Kind::Lightning, object, instance};
        case 4217394774u: return {Kind::Bell, object, instance};
        case 1588708027u: return {Kind::Pin, object, instance};
        case 866732954u: case 3465931315u: return {Kind::Unlock, object, instance};
        case 2053599149u: return {Kind::BrokenPick, object, instance};
        default: return {};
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

class Encounters {
    std::array<Signal, 8> running_{};
    Signal rain_{}, native_{};
    std::array<Signal,3> cues_{};
    uint64_t nativeCueMs_ = 0, confirmedKill_ = 0;
    unsigned nativeLength_ = 0;
    static unsigned Group(Kind k) {
        return k >= Kind::Hit ? 0 : k >= Kind::Catch ? 1 : 2;
    }
    std::array<uint64_t, unsigned(Kind::HeadKill)+1> last_{};
    static bool Stops(const Signal& s, const Signal& active) {
        if (!active.ms || !active.instance) return false;
        if (s.kind == Kind::StopInstance) return s.instance == active.instance;
        if (s.object != globalObject && s.object != active.object) return false;
        return s.kind == Kind::StopObject || (s.kind == active.kind && s.source == active.source &&
               (!s.instance || s.instance == active.instance));
    }
    static unsigned Limit(Kind k) { return k == Kind::Lift ? 45000 : 90000; }
public:
    void SilenceTransient() {
        rain_ = native_ = {};
        cues_ = {};
        nativeCueMs_ = confirmedKill_ = 0;
        last_ = {};
    }
    void StopLoops() { running_ = {}; native_ = {}; }

    void Accept(Signal s, float attenuation = 1.f) {
        if (s.kind == Kind::Rain) { rain_ = s; return; }
        if (s.kind == Kind::NativeLoop) { native_ = s; return; }
        if (s.stop || s.kind == Kind::StopObject || s.kind == Kind::StopInstance) {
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
            Signal* slot = nullptr;
            for (auto& r : running_) {
                if (r.source == s.source && r.object == s.object) { slot = &r; break; }
                if (!slot && !Fresh(s.ms, r.ms, Limit(r.kind))) slot = &r;
            }
            if (slot) *slot = s;
            return;
        }
        if (!std::isfinite(attenuation) || attenuation <= 0) return;
        s.x = std::min(1.f, attenuation);
        const auto shape = Texture(s.kind);
        if (!shape.length) return;
        if (s.origin == Origin::Wave) {
            nativeCueMs_ = s.ms;
            nativeLength_ = shape.length;
        }
        if (s.kind == Kind::Kill || s.kind == Kind::HeadKill) {
            if (s.origin == Origin::Clock && Fresh(s.ms,confirmedKill_,250)) return;
            if (s.origin != Origin::Clock) confirmedKill_ = s.ms;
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
                return;
            }
        }
        if (Fresh(s.ms, last_[unsigned(s.kind)], shape.repeat)) return;
        if (Group(slot->kind) == Group(s.kind) && old.priority > shape.priority &&
            Fresh(s.ms, slot->ms, std::min(90u,old.length))) return;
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
            if (!Fresh(now, r.ms, Limit(r.kind))) { r = {}; continue; }
            const bool lift = r.kind == Kind::Lift;
            const float level = gain*spatialGain(r)*(lift ? .42f : r.kind == Kind::Engine ? .34f : .16f);
            if (level <= result.machine) continue;
            result.machine = level;
            result.machineHz = lift ? 47.f : 65.f;
        }
        for (size_t i = 0; i < cues_.size(); ++i) {
            const auto& cue = cues_[i];
            const auto shape = Texture(cue.kind);
            if (!shape.length || !Fresh(now, cue.ms, shape.length)) continue;
            const float t = float(now - std::min(now, cue.ms)) / float(shape.length);
            float env = gain * cue.x * (1-t);
            if (cue.kind == Kind::Collapse || cue.kind == Kind::Unlock ||
                cue.kind == Kind::Catch || cue.kind == Kind::HeadKill)
                env *= .70f + .30f*std::cos(12.56637f*t);
            float hz = shape.hz;
            if (cue.kind == Kind::Tear) hz += 76.f*t;
            if (cue.kind == Kind::HeadKill && t > .36f) hz = 83.f;
            if (i) result.additional[i-1] = {shape.left*env,shape.right*env,hz};
            else {
                result.cueLeft = shape.left*env;
                result.cueRight = shape.right*env;
                result.cueHz = hz;
            }
        }
    }
};

} // namespace bsi_ds::scene
