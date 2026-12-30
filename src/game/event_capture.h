#pragma once
#include "game/filter_stats.h"

#include "common/game_state.h"

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace bsi_ds::hooks::capture {

// Game-thread-only state. The worker sees generation numbers, never UE object pointers.
struct Equipment {
    const void* object = nullptr;
    const void* archetype = nullptr;
    uint32_t generation = 0;

    bool Observe(const void* current, const void* currentArchetype) {
        const bool changed = object != current ||
            (archetype && currentArchetype && archetype != currentArchetype);
        if (changed) {
            ++generation;
            object = current;
            archetype = nullptr;
        }
        if (current && currentArchetype) archetype = currentArchetype;
        return changed;
    }
};

// Require two adjacent, valid samples of the same cast cost. A missing
// getter result or switching fire modes must never synthesize a recovery.
struct SaltsThreshold {
    int lastCost = 0;
    bool enough = false;

    bool Observe(bool valid, int salts, int cost) {
        if (!valid || salts < 0 || cost <= 0) {
            // Preserve the last known trigger state, but break edge detection.
            lastCost = 0;
            return false;
        }
        const bool ready = lastCost == cost && !enough && salts >= cost;
        lastCost = cost;
        enough = salts >= cost;
        return ready;
    }
};

struct PlayerLife {
    const void* controller = nullptr;
    const void* pawn = nullptr;
    const void* pawnClass = nullptr;
    bool playing = false;
    uint32_t generation = 0;

    bool Observe(const void* pc, const void* player, const void* cls, bool active, bool gap) {
        const bool changed = gap || pc != controller || player != pawn || active != playing ||
                             (pawnClass && cls && cls != pawnClass);
        if (changed) ++generation;
        controller = pc;
        pawn = player;
        if (changed || cls) pawnClass = cls;
        playing = active;
        return changed;
    }
};

// Index zero is the dedicated melee slot. A known empty slot must not be
// mistaken for a transient read failure and resurrect the previously held item.
constexpr bool IsHandIndex(uint32_t index, uint32_t maxIndex) {
    return index > 0 && index <= maxIndex;
}

struct HandSlot {
    void* item = nullptr;
    bool known = false;

    bool Matches(const void* source, const void* cached) const {
        return source && source == (known ? item : cached);
    }
};

enum class Hand { Unknown, Gun, Vigor };

constexpr bool ValidHand(const void* item, const void* melee, const void* opposite,
                         const void* pawn, const void* owner, Hand actual, Hand expected) {
    return item && item != melee && item != opposite && pawn && owner == pawn &&
           actual != Hand::Unknown && actual == expected;
}

constexpr bool CanInspectMelee(bool optedIn, bool gunReady, bool vigorReady,
                               const void* melee, const void* pawn, const void* owner) {
    return optedIn && (gunReady || vigorReady) && melee && pawn && owner == pawn;
}

constexpr bool ValidFireMode(uint32_t mode) {
    return mode <= 1; // Primary or secondary. Never use an uninitialized mode as a table index.
}

// UE calls from the sampler may themselves ask for a viewpoint. A slow sample
// must not start another traversal recursively, even after the next tick.
struct SampleGate {
    bool busy = false;
    uint64_t last = 0;

    bool Begin(uint64_t now, bool tracking = true) {
        if (busy || (last && now - last < (tracking ? 10u : 100u))) return false;
        busy = true;
        last = now;
        return true;
    }

    void Finish() { busy = false; }
};

// Property offsets belong to a class. Respawning or a pause must not restart
// failed reflection walks every time the very same class becomes active.
struct ClassKey {
    const void* current = nullptr;
    bool Changed(const void* cls) {
        if (!cls || cls == current) return false;
        current = cls;
        return true;
    }
};

// Use the resource balance on entry to BeginFire. The original call may invoke
// ConsumeAmmo synchronously, including multiple shots for the same action.
struct FireAttempt {
    const void* object = nullptr;
    FireAttempt* enclosing = nullptr;
    bool consumed = false;
    bool ended = false;

    void Consumed(const void* weapon) {
        for (auto* p = this; p; p = p->enclosing)
            if (p->object == weapon) p->consumed = true;
    }
    void Ended(const void* weapon) {
        for (auto* p = this; p; p = p->enclosing)
            if (p->object == weapon) p->ended = true;
    }
    bool Empty(int32_t before, bool reloading) const {
        return !consumed && !reloading && before == 0;
    }
    bool Insufficient(int32_t before, int32_t cost) const {
        return !consumed && before >= 0 && before < std::max(1, cost);
    }
};

struct VigorHold {
    uint64_t since = 0;
    bool pending = false;
    bool waitForIdle = false;
    bool trackedInput = false;

    bool Begin(uint64_t now) {
        if (pending) return false;
        pending = true;
        trackedInput = false;
        waitForIdle = false;
        if (!since) since = now;
        return true;
    }

    bool End() {
        const bool active = pending || since;
        pending = false;
        trackedInput = false;
        since = 0;
        waitForIdle = true;
        return active;
    }

    uint64_t Elapsed(uint64_t now) const { return since && now >= since ? now - since : 0; }

    bool Update(uint64_t now, bool firing, bool validInput, uint8_t leftTrigger) {
        // A disconnected pad cannot emit EndFire. An action that never used
        // the pad still follows the engine state (keyboard/mouse).
        if ((trackedInput && !validInput) || (validInput && leftTrigger < 20 && Elapsed(now) > 250)) End();
        if (!firing) waitForIdle = false;
        const bool held = pending || (firing && !waitForIdle);
        if (!held) since = 0;
        else if (!since) since = now;
        trackedInput = held && validInput;
        return held;
    }
};

struct Reload {
    bool active = false;
    bool started = false;
    bool wasEmpty = false;
    int insertedCount = 0;
    uint8_t inactiveGrace = 0;

    bool Start(bool empty = false) {
        if (started) return false;
        active = started = true;
        wasEmpty = empty;
        insertedCount = 0;
        inactiveGrace = 0;
        return true;
    }
    void OnAmmoInsert() {
        ++insertedCount;
    }
    void Sample(bool running) {
        if (running) {
            active = true;
            inactiveGrace = 0;
        } else if (started && inactiveGrace < 2) {
            // Brief 1-2 frame grace so a Sample(false) right before StopReload doesn't swallow ReloadEnd.
            ++inactiveGrace;
        } else {
            *this = {};
        }
    }
    bool End(bool* outCompleted = nullptr) {
        const bool wasActive = active;
        if (outCompleted) *outCompleted = (insertedCount > 0 || !started);
        *this = {};
        return wasActive;
    }
    static bool Inserted(bool known, int32_t before, int32_t after, int32_t requested) {
        return known ? after > before : requested > 0;
    }
};

struct Shield {
    bool justBroken = false;
    bool justRecharged = false;
    float previous = -1;
    float maximum = 0;

    void Discharge() { justBroken = true; justRecharged = false; }
    void Recharge() { justBroken = false; justRecharged = true; }

    // One sample bridges the gap between a callback and its live flags. Never
    // retain a callback bit indefinitely when an exact meter is unavailable.
    bool Update(GameStateSnapshot& st, uint32_t flags, float current, float max, float& absorbed) {
        st.hasShield = true;
        st.shieldBroken = justBroken || (!justRecharged && (flags & 2u));
        st.shieldRecharging = !st.shieldBroken && (justRecharged || (flags & 4u));
        justBroken = justRecharged = false;
        st.shieldFraction = st.shieldBroken ? 0.0f : 1.0f;
        if (!std::isfinite(current) || !std::isfinite(max) || max <= 1.0f || current < 0.0f) {
            previous = -1;
            return false;
        }
        st.shieldFraction = std::clamp(current / max, 0.0f, 1.0f);
        st.shieldBroken = current <= 0.1f;
        if (current >= max) st.shieldRecharging = false;
        const bool hit = maximum == max && current < previous - 0.5f && current > 0.1f;
        if (hit) absorbed = std::clamp((previous - current) / max, 0.1f, 1.0f);
        previous = current;
        maximum = max;
        return hit;
    }
};

struct Retry {
    unsigned attempts = 0;
    uint64_t retryAt = 0;
    bool Try(uint64_t now) {
        if (attempts >= 4 || now < retryAt) return false;
        retryAt = now + (500u << attempts);
        ++attempts;
        return true;
    }
};

constexpr int PreloadLevel(uint8_t state, int level) {
    return level > 0 ? level : state == 5 ? 1 : 0;
}

constexpr bool SecondaryCast(uint8_t mode, bool armed) {
    return mode == 1 || armed;
}

// One arming edge per preload. Sampling may still see the old charge for a
// view after ConsumeAmmo. A later successful preload is authoritative.
struct TrapState {
    bool armed = false, spent = false;
    bool Ready() {
        if (armed) return false;
        spent = false;
        armed = true;
        return true;
    }
    bool Sample(bool ready) {
        if (!ready) { *this = {}; return false; }
        return !spent && Ready();
    }
    bool Consume(uint8_t mode) {
        const bool secondary = SecondaryCast(mode, armed);
        spent |= armed;
        armed = false;
        return secondary;
    }
};

struct MeleeSwing {
    const void* weapon = nullptr;
    bool missed = false, confirmed = false;
    bool Hit(const void* source, uint8_t model) {
        // Engine.EWeaponAttackModel: Trace, Radial, Direct, Melee.
        if (!weapon || source != weapon || model != 3) return false;
        confirmed = true;
        return true;
    }
    bool Miss(const void* source) {
        if (!weapon || weapon != source || missed || confirmed) return false;
        missed = true;
        return true;
    }
    GameEventType Result(bool pairEnabled) const {
        if (!weapon || !pairEnabled) return GameEventType::None;
        if (confirmed) return GameEventType::MeleeHit;
        return missed ? GameEventType::MeleeMiss : GameEventType::MeleeSwing;
    }
};

struct Position {
    float x, y, z;
};

struct Movement {
    Position last{};
    bool hasPosition = false;
    uint8_t previous = 0;
    uint64_t speedSampleMs = 0, lastLandingMs = 0;
    float maxDownwardSpeed = 0.0f;
    uint8_t stairStepStreak = 0;
    bool contactClosed = false, grounded = false, newFlight = false;
    float fallDistance = 0;
    bool strongFlight = false;

    void ClearDescent() {
        speedSampleMs = 0;
        maxDownwardSpeed = 0;
    }

    // The local pawn's PlayFootStepEffects is the sole landing trigger.
    // EFootStepType 2 = landing, 10 = crouched landing. Either may arrive
    // just before or after the view sample that first sees the ground.
    GameEvent LandingEffect(uint32_t kind, uint64_t now) {
        if ((kind != 2 && kind != 10) || !now) return {};
        const bool recent = speedSampleMs && now >= speedSampleMs && now - speedSampleMs <= 120;
        if (lastLandingMs && (now <= lastLandingMs || now-lastLandingMs < 125)) {
            ++filters.landingCooldown;
            return {};
        }
        // A second callback is not a new contact. Require ground followed
        // by a new drop. A 140 ms stair bob below the old floor stays quiet.
        if (contactClosed && (!newFlight || (now-lastLandingMs <= 360 &&
            fallDistance < 32.f && !strongFlight))) {
            ++filters.landingEcho;
            return {};
        }
        lastLandingMs = now;
        contactClosed = true;
        grounded = previous == 1;
        newFlight = false;
        fallDistance = 0;
        GameEvent event{GameEventType::GroundLanding, now};
        event.param2 = recent ? maxDownwardSpeed : 0.f;
        event.param1 = std::clamp((event.param2 - 280.f) / 1100.f, .18f, 1.f);
        ClearDescent();
        return event;
    }

    // Motion samples only emit rail transitions. Vertical speed shapes
    // the next confirmed landing without triggering one.
    GameEvent Update(GameStateSnapshot& st, uint8_t physics, const Position* pos, float dtSec) {
        GameEvent event{};
        const auto now = st.timestampMs;
        event.timestampMs = now;
        st.isFalling = physics == 2 || physics == 4;
        st.onSkyline = physics == 0x11;
        st.velocityX = st.velocityY = 0;
        st.horizontalSpeedUu = 0;
        st.verticalSpeedUu = 0;
        st.isOnStairs = false;
        if (!pos || !std::isfinite(pos->x) || !std::isfinite(pos->y) || !std::isfinite(pos->z) ||
            !std::isfinite(dtSec) || dtSec <= 0.0f) {
            // Discard motion history without losing callback de-duplication.
            hasPosition = false;
            previous = stairStepStreak = 0;
            grounded = newFlight = false;
            fallDistance = 0;
            ClearDescent();
            return event;
        }
        const bool wasFalling = previous == 2 || previous == 4;
        if (speedSampleMs && ((st.isFalling && !wasFalling) || (!st.isFalling && physics != 1) ||
            now < speedSampleMs || now - speedSampleMs > 150 || dtSec > .15f)) ClearDescent();
        if (hasPosition) {
            const float dx = pos->x - last.x, dy = pos->y - last.y, dz = pos->z - last.z;
            const float xy = dx * dx + dy * dy;
            const float limit = std::max(1200.0f, 7000.0f * dtSec);
            if (xy + dz * dz > limit * limit) {
                previous = 0;
                grounded = newFlight = false;
                fallDistance = 0;
                ClearDescent();
                stairStepStreak = 0;
            } else {
                if (st.isFalling && !wasFalling) {
                    newFlight = grounded;
                    strongFlight = false;
                    grounded = false;
                    fallDistance = 0;
                }
                if (newFlight && (st.isFalling || (wasFalling && physics == 1)))
                    fallDistance += std::max(0.f,-dz);
                if (xy <= (3500.f*dtSec)*(3500.f*dtSec)) {
                    st.velocityX = dx/dtSec;
                    st.velocityY = dy/dtSec;
                }
                st.horizontalSpeedUu = std::clamp(std::sqrt(xy) / dtSec, 0.0f, 3500.0f);
                st.verticalSpeedUu = std::clamp(dz / dtSec, -4000.0f, 4000.0f);
                // Include the last descent interval. A later walk down
                // stairs must not refresh the peak from a previous fall.
                if (dtSec <= .15f && (st.isFalling || (wasFalling && physics == 1))) {
                    speedSampleMs = now;
                    maxDownwardSpeed = std::max(maxDownwardSpeed, -st.verticalSpeedUu);
                    if (newFlight && maxDownwardSpeed >= 410.f) strongFlight = true;
                }
                if (physics == 1 && st.horizontalSpeedUu > 40.0f &&
                    std::fabs(dz) >= 1.2f && std::fabs(dz) <= 28.0f &&
                    std::fabs(st.verticalSpeedUu) >= 55.0f && std::fabs(st.verticalSpeedUu) <= 450.0f) {
                    if (stairStepStreak < 12) ++stairStepStreak;
                } else if (stairStepStreak > 0) {
                    --stairStepStreak;
                }
                st.isOnStairs = (stairStepStreak >= 3);
            }
        }
        if (physics == 1) grounded = true;
        if (st.onSkyline) {
            grounded = newFlight = false;
            contactClosed = false;
        }
        hasPosition = true;
        last = *pos;
        if (previous != 0 && previous != physics) {
            if (st.onSkyline) event.type = GameEventType::SkylineAttach;
            else if (previous == 0x11) event.type = GameEventType::SkylineDetach;
        }
        previous = physics;
        return event;
    }
};

} // namespace bsi_ds::hooks::capture
