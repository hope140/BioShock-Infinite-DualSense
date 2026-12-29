#pragma once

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

    bool Begin(uint64_t now) {
        if (busy || (last && now - last < 10)) return false;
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

    bool Start() {
        if (started) return false;
        active = started = true;
        return true;
    }
    void Sample(bool running) {
        if (running) active = true;
        else *this = {};
    }
    bool End() {
        const bool wasActive = active;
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

struct MeleeSwing {
    const void* weapon = nullptr;
    bool missed = false;
    bool Miss(const void* source) {
        if (!weapon || weapon != source || missed) return false;
        missed = true;
        return true;
    }
    GameEventType Result(bool pairEnabled) const {
        if (!weapon || !pairEnabled) return GameEventType::None;
        return missed ? GameEventType::MeleeMiss : GameEventType::MeleeHit;
    }
};

struct Position {
    float x, y, z;
};

struct Movement {
    Position last{};
    bool hasPosition = false;
    uint8_t previous = 0;
    uint64_t fallStart = 0;

    // Returns at most one transition per sample. Discontinuous position data
    // establishes a fresh baseline rather than a fake high-speed ride or landing.
    GameEvent Update(GameStateSnapshot& st, uint8_t physics, const Position* pos, float dtSec) {
        GameEvent event{};
        const auto now = st.timestampMs;
        event.timestampMs = now;
        st.isFalling = physics == 2 || physics == 4;
        st.onSkyline = physics == 0x11;
        st.horizontalSpeedUu = 0;
        if (!pos || !std::isfinite(pos->x) || !std::isfinite(pos->y) || !std::isfinite(pos->z) ||
            !std::isfinite(dtSec) || dtSec <= 0.0f) {
            *this = {};
            return event;
        }
        if (hasPosition) {
            const float dx = pos->x - last.x, dy = pos->y - last.y, dz = pos->z - last.z;
            const float xy = dx * dx + dy * dy;
            const float limit = std::max(1200.0f, 7000.0f * dtSec);
            if (xy + dz * dz > limit * limit) {
                previous = 0;
                fallStart = 0;
            } else {
                st.horizontalSpeedUu = std::clamp(std::sqrt(xy) / dtSec, 0.0f, 3500.0f);
            }
        }
        hasPosition = true;
        last = *pos;
        if (previous != 0 && previous != physics) {
            if (st.onSkyline) event.type = GameEventType::SkylineAttach;
            else if (previous == 0x11) event.type = GameEventType::SkylineDetach;
            const bool wasFalling = previous == 2 || previous == 4;
            if (st.isFalling && !wasFalling) fallStart = now;
            if (physics == 1 && wasFalling && fallStart && now >= fallStart && now - fallStart >= 260) {
                event.type = GameEventType::GroundLanding;
                event.param1 = std::clamp(static_cast<float>(now - fallStart - 200) / 900.0f, 0.18f, 1.0f);
            }
        }
        if (!st.isFalling) fallStart = 0;
        previous = physics;
        return event;
    }
};

} // namespace bsi_ds::hooks::capture
