#pragma once

#include "common/game_state.h"

#include <cstdint>

namespace bsi_ds::hooks::exploration {

// Negative readings are unknown. A failed read must never look like a refill
// on the next frame. All observations belong to the local pawn.
struct Readings {
    float health = -1, shield = -1;
    int ammo = -1, salts = -1, crouched = -1;
    bool gun = false, vigor = false;
};

class Interactions {
    using K = InteractionKind;
    struct Equipment {
        uint32_t current = 0, candidate = 0;
        uint64_t since = 0, seen = 0;
        bool Update(uint32_t id, uint64_t now) {
            if (!id) {
                candidate = 0;
                if (now - seen > 300) current = 0;
                return false;
            }
            seen = now;
            if (!current) current = id;
            if (id == current) {
                candidate = 0;
                return false;
            }
            if (candidate != id) {
                candidate = id;
                since = now;
            }
            if (now - since < 50) return false;
            current = id;
            candidate = 0;
            return true;
        }
    } weapon_, vigor_;
    Readings prev_{};
    uint32_t player_ = 0, prevGun_ = 0, prevVigor_ = 0;
    uint64_t sample_ = 0, started_ = 0, lastBusy_ = 0, lastLoot_ = 0, lastSent_ = 0;
    uint64_t first_ = 0, combatUntil_ = 0, lastKind_[static_cast<int>(K::Count)]{};
    bool zoomed_ = false, shieldLow_ = false, rail_ = false;
    K best_ = K::Use;

    static int Priority(K k) {
        switch (k) {
            case K::Health: case K::Salts: case K::Ammo: return 6;
            case K::Coins: return 5;
            case K::Pickup: case K::Weapon: case K::Vigor: return 4;
            case K::Container: case K::Jump: case K::Transfer: case K::Reverse: return 3;
            case K::Use: return 2;
            default: return 1;
        }
    }

public:
    void Combat(uint64_t now) {
        first_ = 0;
        combatUntil_ = now + 120;
    }

    void Notify(K kind, uint64_t now) {
        if (!sample_ || now < sample_ || now < combatUntil_ || now - sample_ > 150 || now - started_ < 160 ||
            kind < K::Use || kind >= K::Count) return;
        if ((kind == K::Transfer || kind == K::Reverse) && !rail_) return;
        if (first_ && now - first_ > 90) first_ = 0;
        // A single button use may also open a container, grant multiple
        // items and increment several meters across consecutive frames.
        if (kind <= K::Ammo) {
            const bool group = lastLoot_ && now - lastLoot_ < 160;
            lastLoot_ = now;
            if (group && !first_) return;
        }
        auto& last = lastKind_[static_cast<int>(kind)];
        const uint64_t cooldown = (kind == K::Health || kind == K::Salts || kind == K::Ammo) ? 450 : 140;
        if (last && now - last < cooldown) return;
        if (lastSent_ && now - lastSent_ < 115) return;
        if (!first_ || Priority(kind) > Priority(best_)) best_ = kind;
        if (!first_) first_ = now;
    }

    void Sample(const GameStateSnapshot& s, const Readings& r) {
        const auto now = s.timestampMs;
        if (!now || !s.inGameplay || !s.playerAlive || s.paused || s.inMenu || s.inLoading ||
            s.inCinematic || s.inputLocked) {
            *this = {};
            return;
        }
        if (player_ != s.playerGeneration || !sample_ || now < sample_ || now - sample_ > 150) {
            *this = {};
            player_ = s.playerGeneration;
            started_ = now;
        }
        sample_ = now;
        rail_ = s.onSkyline;
        const uint32_t gun = r.gun ? s.weaponGeneration : 0;
        const uint32_t vigor = r.vigor ? s.vigorGeneration : 0;
        // A transient empty hand can change the object generation even when
        // the exact same weapon returns. Only announce a stable category change.
        const uint32_t gunType = gun && s.weapon != WeaponCategory::GenericGun ?
            static_cast<uint32_t>(s.weapon) : 0;
        const uint32_t vigorType = vigor && s.vigor != VigorCategory::GenericVigor ?
            static_cast<uint32_t>(s.vigor) : 0;
        if (weapon_.Update(gunType, now)) Notify(K::Weapon, now);
        if (vigor_.Update(vigorType, now)) Notify(K::Vigor, now);
        if (s.weaponFiring || s.weaponReloading) lastBusy_ = now;
        if (gun && gun == prevGun_ && gunType == weapon_.current && (!lastBusy_ || now - lastBusy_ >= 160)) {
            if (s.weaponZoomed != zoomed_) Notify(s.weaponZoomed ? K::ZoomIn : K::ZoomOut, now);
            if (prev_.ammo >= 0 && r.ammo > prev_.ammo) Notify(K::Ammo, now);
        }
        if (vigor && vigor == prevVigor_ && vigorType == vigor_.current &&
            prev_.salts >= 0 && r.salts > prev_.salts) Notify(K::Salts, now);
        if (prev_.health > 0 && r.health >= prev_.health + 0.5f) Notify(K::Health, now);
        if (prev_.crouched >= 0 && r.crouched >= 0 && r.crouched != prev_.crouched &&
            !s.isFalling && !s.onSkyline) Notify(r.crouched ? K::Crouch : K::Stand, now);

        if (!(r.shield >= 0 && r.shield <= 1)) shieldLow_ = false;
        else if (r.shield < .96f) shieldLow_ = true;
        else if (r.shield >= 1 && shieldLow_) {
            shieldLow_ = false;
            if (prev_.shield >= 0 && prev_.shield < 1) Notify(K::ShieldFull, now);
        }
        prev_ = r;
        prevGun_ = gun;
        prevVigor_ = vigor;
        zoomed_ = s.weaponZoomed;
    }

    GameEvent Take(uint64_t now, bool waitingForCatch = false) {
        if (!first_ || now < first_) return {};
        // Give higher-specificity effects a short window to replace generic
        // UI feedback. No queue of delayed pickup clicks is ever replayed.
        if (best_ <= K::Pickup && now - first_ < 40) return {};
        // A resource delta can arrive one sample before the catch enters
        // perform. Hold only that family, and release on cancellation.
        if (waitingForCatch && best_ >= K::Pickup && best_ <= K::Ammo && now-first_ < 60) return {};
        const auto at = first_;
        first_ = 0;
        if (now - at > 90) return {};
        lastKind_[static_cast<int>(best_)] = lastSent_ = now;
        GameEvent e{GameEventType::Interaction, at};
        e.intParam = static_cast<int32_t>(best_);
        return e;
    }
};

} // namespace bsi_ds::hooks::exploration
