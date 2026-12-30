#pragma once

#include "common/footsteps.h"
#include "game/event_capture.h"
#include "game/game_hooks.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string_view>

namespace bsi_ds::hooks::exploration {

// A paused view can stop updating. Only retain a menu we actually observed
// while input was live. Silence after a gameplay view is never menu evidence.
enum class Menu { None, FrontEnd, Pause };

constexpr Menu MenuFor(const GameStateSnapshot& s) {
    if (!s.timestampMs || s.inLoading) return Menu::None;
    // The pause screen may overlay a scripted sequence with input still locked.
    if (s.paused) return Menu::Pause;
    return s.inMenu && !s.inGameplay && !s.inputLocked && !s.inCinematic ? Menu::FrontEnd : Menu::None;
}

struct Batch {
    bool menuActive = false;
    GameEvent event{};
};

// Short-lived input edges are independent of gameplay's event queue, which
// is cleared on every suspended sample. Never replay a backlog on recovery.
inline GameEvent TakeRecent(GameEvent& pending, uint64_t now) {
    const auto event = pending;
    pending = {};
    if (now > event.timestampMs && now - event.timestampMs > 90) return {};
    return event;
}

// Native selection is acknowledged after the list writes its new index.
// The other notifications are successful numeric Wwise posts seen locally.
// Never infer a menu operation just from a button, a clock or a generic sound.
enum class MenuResult { None, Row, Value, Confirm, Back };

constexpr MenuResult PostedMenuResult(uint32_t id) {
    switch (id) {
        case 2972300756u: return MenuResult::Value;
        case 3958124314u: case 1820361693u: return MenuResult::Confirm;
        case 3168673696u: return MenuResult::Back;
        default: return MenuResult::None;
    }
}

constexpr bool CommittedRow(int before, int requested, int after) {
    return before >= 0 && requested >= 0 && after == requested && before != after;
}

class Navigation {
    static constexpr uint16_t kDpad = 0x000F;
    static constexpr uint16_t kConfirm = 0x1000, kCancel = 0x2000;
    Menu menu_ = Menu::None;
    uint32_t generation_ = 0;
    uint64_t entered_ = 0, lastPulse_ = 0, lastAction_ = 0, intentAt_ = 0;
    bool stickCentered_ = false, armed_ = false, stick_ = false;
    uintptr_t heldList_ = 0;
    uint64_t valueSound_ = 0, observedAt_ = 0;
    uint32_t world_ = 0;
    int horizontalSign_ = 0, observedSign_ = 0;
    MenuResult intent_ = MenuResult::None;
    GameEvent pending_{};

public:
    void Sync(const GameStateSnapshot& s) {
        if (menu_ != Menu::None && (menu_ != MenuFor(s) || generation_ != s.playerGeneration)) {
            const auto committed = pending_;
            const bool returning = menu_ == Menu::Pause && MenuFor(s) == Menu::None &&
                !s.inLoading && s.inGameplay && s.playerAlive && world_ == s.worldEpoch &&
                committed.type == GameEventType::MenuBack;
            *this = {};
            if (returning) {
                pending_ = committed;
                pending_.intParam = 1;
                world_ = s.worldEpoch;
            }
        }
        if (pending_.type == GameEventType::MenuBack && pending_.intParam == 1 &&
            (s.inLoading || world_ != s.worldEpoch || !s.playerAlive || s.inMenu)) pending_ = {};
    }

    void Poll(const GameStateSnapshot& s, uint64_t now, uint16_t buttons, int lx, int ly) {
        Sync(s);
        if (menu_ == Menu::None) {
            const auto menu = MenuFor(s);
            if (menu == Menu::None || !detail::IsFresh(s.timestampMs, now)) return;
            menu_ = menu;
            generation_ = s.playerGeneration;
            world_ = s.worldEpoch;
            entered_ = now;
        }
        const auto pad = buttons & kDpad;
        const auto action = buttons & (kConfirm | kCancel);
        const int ax = std::abs(lx), ay = std::abs(ly);
        if (ax < 11000 && ay < 11000) stickCentered_ = true;
        if (action || (!pad && ax < 11000 && ay < 11000)) heldList_ = 0;
        if (!armed_) {
            if (!action && !pad) armed_ = true;
            return;
        }
        if (now < entered_ + 80) {
            if (action || pad) armed_ = false;
            return;
        }
        if (action) {
            valueSound_ = 0;
            armed_ = false;
            intent_ = action == kConfirm ? MenuResult::Confirm :
                      action == kCancel ? MenuResult::Back : MenuResult::None;
            intentAt_ = lastAction_ = now;
            stick_ = false;
            return;
        }
        // Consume a held direction only on a real result. A short release can
        // precede a delayed Flash callback, so don't erase its recent edge.
        if (pad && (pad & (pad - 1))) { intent_ = MenuResult::None; return; }
        const bool vertical = (pad & 3) || (!pad && stickCentered_ && ay >= 16000 && ay > ax + 3500);
        const bool horizontal = (pad & 12) || (!pad && stickCentered_ && ax >= 16000 && ax > ay + 3500);
        if (!vertical && !horizontal) return;
        const int direction = horizontal ? (pad ? ((pad & 8) ? 1 : -1) : (lx > 0 ? 1 : -1)) : 0;
        if (direction != horizontalSign_) valueSound_ = 0;
        horizontalSign_ = direction;
        intent_ = vertical ? MenuResult::Row : MenuResult::Value;
        intentAt_ = now;
        stick_ = !pad;
    }

    void ValueSample(int sign, uint64_t now) {
        observedSign_ = sign;
        observedAt_ = now;
    }

    bool Result(MenuResult result, uint64_t now, uintptr_t list = 0) {
        const bool action = result == MenuResult::Confirm || result == MenuResult::Back;
        if (result == MenuResult::None || intent_ != result || !intentAt_ || now < intentAt_ ||
            now - intentAt_ > (action ? 180u : 60u) || now < entered_ + 80 ||
            (!action && lastAction_ && now < lastAction_ + 160)) return false;
        if (!action && heldList_ && list && heldList_ != list) return false;
        if (result == MenuResult::Value) {
            if (!list) { valueSound_ = now; return false; }
            // A sound alone isn't a committed value. Require the same row
            // to refresh. A measured slider must also move in that direction.
            if (!valueSound_ || now < valueSound_ || now-valueSound_ > 35) return false;
            valueSound_ = 0;
            if (observedAt_ && now >= observedAt_ && now-observedAt_ <= 60 &&
                observedSign_ != horizontalSign_) return false;
        }
        if (!action && list) heldList_ = list;
        intent_ = MenuResult::None;
        if (lastPulse_ && now < lastPulse_ + 40) return false;
        lastPulse_ = now;
        pending_ = {result == MenuResult::Confirm ? GameEventType::MenuConfirm :
                    result == MenuResult::Back ? GameEventType::MenuBack : GameEventType::MenuNavigate, now};
        pending_.param2 = stick_ && result == MenuResult::Row ? 1.f : 0.f;
        return true;
    }

    Batch Take(uint64_t now) {
        const auto event = TakeRecent(pending_, now);
        const bool stable = menu_ != Menu::None && now >= entered_ && now - entered_ >= 80;
        return {stable || (event.type != GameEventType::None && event.intParam != 1), event};
    }
};

// XCore.EFootStepType on build 26635214. Jump and landing have dedicated
// observers, including the muffled variants. Unknown kinds stay silent.
constexpr bool IsGroundStep(uint8_t kind) {
    return kind == 0 || (kind >= 3 && kind <= 8);
}

// Only complete socket names. A material or animation name containing a
// single letter must not bias the player to one side.
constexpr int FootSide(std::string_view socket) {
    for (auto name : {"LFoot", "L_Foot", "LeftFoot", "GenericHumanLFoot", "Bip01_L_Foot", "g_l_foot"})
        if (socket == name) return 0;
    for (auto name : {"RFoot", "R_Foot", "RightFoot", "Rightfoot", "GenericHumanRFoot", "Bip01_R_Foot", "g_r_foot"})
        if (socket == name) return 1;
    return -1;
}

// The pawn effect supplies timing and sometimes a side. Ground displacement determines
// eligibility and strength. Never mix a second metronome into a live sequence.
class Footsteps {
    capture::Position previous_{};
    uint32_t generation_ = 0;
    uint64_t sample_ = 0, movingSince_ = 0, lastMotion_ = 0, lastStep_ = 0;
    uint64_t lastEffect_ = 0, earlyEffect_ = 0, airborneSince_ = 0;
    float phase_ = 0, speed_ = 0;
    SurfaceMaterial surface_ = SurfaceMaterial::Default;
    bool crouched_ = false;
    int side_ = 0, earlySide_ = -1;
    GameEvent pending_{};

    void Emit(uint64_t now, bool effect) {
        lastStep_ = now;
        pending_ = {GameEventType::Footstep, now};
        pending_.param1 = FootstepAtSpeed(speed_).strength;
        pending_.param2 = effect ? 1.0f : 0.0f;
        pending_.param3 = crouched_ ? 1.0f : 0.0f;
        pending_.surface = surface_;
        pending_.intParam = side_;
        side_ ^= 1;
    }

    void SyncEffect(uint64_t now, int side) {
        // A single contact can dispatch several effects. A real contact
        // supersedes an unsent estimate without consuming a second side.
        if (lastEffect_ && (now <= lastEffect_ || now - lastEffect_ < 125)) return;
        lastEffect_ = now;
        phase_ = 0;
        if (pending_.type == GameEventType::Footstep && pending_.param2 == 0) {
            side_ = pending_.intParam;
        } else if (lastStep_ && (now <= lastStep_ || now - lastStep_ < 125)) {
            return;
        }
        if (side == 0 || side == 1) side_ = side;
        Emit(now, true);
    }

public:
    void PlayerEffect(uint64_t now, int side = -1) {
        if (!sample_ || now < sample_ || now - sample_ > 90) return;
        // Accept stopping-step notifications arriving up to 130 ms after deceleration.
        if (lastMotion_ && now - lastMotion_ <= 130) SyncEffect(now, side);
        else { earlyEffect_ = now; earlySide_ = side; }
    }

    void Sample(const GameStateSnapshot& s, uint8_t physics, const capture::Position* pos,
                bool expectEffects = false) {
        const auto now = s.timestampMs;
        if (!now || !s.inGameplay || !s.playerAlive || s.paused || s.inMenu || s.inLoading ||
            s.inCinematic || s.inputLocked || s.onSkyline || !pos ||
            !std::isfinite(pos->x) || !std::isfinite(pos->y) || !std::isfinite(pos->z)) {
            *this = {};
            return;
        }
        // Tolerate brief (< 100 ms) downward stairs micro-drops without resetting cadence,
        // while clearing pending steps immediately so no footsteps fire mid-air.
        if (physics != 1 || s.isFalling) {
            pending_ = {};
            const float dz = sample_ ? (pos->z - previous_.z) : 0.0f;
            if (physics == 2 && sample_ && dz <= 2.0f && dz >= -28.0f) {
                if (!airborneSince_) airborneSince_ = now;
                if (now >= airborneSince_ && (now - airborneSince_) < 100) {
                    previous_ = *pos;
                    sample_ = now;
                    return;
                }
            }
            *this = {};
            return;
        }
        airborneSince_ = 0;
        surface_ = (s.isOnStairs && s.groundSurface == SurfaceMaterial::Default)
            ? SurfaceMaterial::Stairs
            : s.groundSurface;
        crouched_ = s.isCrouched;
        if (generation_ != s.playerGeneration || !sample_ || now < sample_ || now - sample_ > 150) {
            *this = {};
            generation_ = s.playerGeneration;
            sample_ = now;
            previous_ = *pos;
            return;
        }
        if (now == sample_) return;
        const float dx = pos->x - previous_.x, dy = pos->y - previous_.y, dz = pos->z - previous_.z;
        const float dt = static_cast<float>(now - sample_) * 0.001f;
        const float travel = std::sqrt(dx * dx + dy * dy);
        const float speed = travel / dt;
        if (!std::isfinite(speed) || speed > 1100.0f || std::fabs(dz) > 48.0f + 650.0f * dt) {
            *this = {}; // Discontinuity or teleport. Never make up skipped steps.
            return;
        }
        previous_ = *pos;
        sample_ = now;
        if (speed < 22.0f) {
            if (now - lastMotion_ >= 130) {
                // Keep the cooldown across short stops and direction changes.
                phase_ = speed_ = 0;
                movingSince_ = lastEffect_ = 0;
            }
            return;
        }
        if (!movingSince_) {
            movingSince_ = now;
            speed_ = speed;
            phase_ = 0.40f;
        }
        lastMotion_ = now;
        speed_ += (speed - speed_) * (dt / (0.10f + dt));
        if (earlyEffect_) {
            const auto at = earlyEffect_;
            earlyEffect_ = 0;
            if (now >= at && now - at <= 50) SyncEffect(at, earlySide_);
        }
        // A moving platform can carry a stationary pawn. Suppress estimates
        // only, leaving actual animation contacts eligible.
        if (s.stationaryVelocity) {
            phase_ = 0;
            if (pending_.type == GameEventType::Footstep && !pending_.param2) pending_ = {};
            return;
        }
        // Give the first notification a chance to arrive. If this scene
        // stops issuing them, resume the old cadence without a catch-up burst.
        const auto step = FootstepAtSpeed(speed_);
        // Require actual travel even at a slow creep. At speed, integrate
        // a bounded cadence instead of producing a tap every few metres.
        phase_ += std::min(travel / 120.0f, dt * step.pulsesPerSecond);
        if (lastEffect_ && (now <= lastEffect_ || now - lastEffect_ < 1250)) {
            phase_ = std::min(phase_, 1.0f);
            return;
        }
        const auto interval = static_cast<uint64_t>(std::ceil(1000.0f / step.pulsesPerSecond));
        const uint64_t startDelay = expectEffects && !lastEffect_ ? 520 : 220;
        if (phase_ < 1.0f || now - movingSince_ < startDelay ||
            (lastStep_ && now - lastStep_ < interval)) return;
        phase_ = std::min(phase_ - 1.0f, 0.15f);
        Emit(now, false);
    }

    GameEvent Take(uint64_t now) { return TakeRecent(pending_, now); }
};

// All calls are serialized by the existing state lock. No extra game reads,
// controller polling, allocation or background work.
class Capture {
    PadSource source_ = PadSource::Missing;
    uint64_t lastRead_ = 0;
    Navigation navigation_{};
    Footsteps steps_{};

    bool Recent(uint64_t now) const {
        return lastRead_ && (now <= lastRead_ || now - lastRead_ <= 250);
    }

public:
    void Poll(const GameStateSnapshot& s, const detail::PlayerInput& input,
              bool nativeAssigned, int16_t lx = 0, int16_t ly = 0) {
        const auto now = input.timestampMs;
        if (!now || !detail::OwnsInput(input.source, nativeAssigned)) {
            *this = {};
            return;
        }
        if (input.source != source_ || !Recent(now)) *this = {};
        source_ = input.source;
        lastRead_ = now;
        navigation_.Poll(s, now, input.buttons, lx, ly);
    }

    void ValueSample(int sign, uint64_t now) { navigation_.ValueSample(sign, now); }

    bool MenuChanged(const GameStateSnapshot& s, MenuResult result, uint64_t now, uintptr_t list = 0) {
        navigation_.Sync(s);
        return Recent(now) && MenuFor(s) != Menu::None && navigation_.Result(result, now, list);
    }

    void PlayerEffect(const void* actor, const void* player, uint64_t now, int side = -1) {
        if (actor && actor == player && Recent(now)) steps_.PlayerEffect(now, side);
    }

    void Sample(const GameStateSnapshot& s, uint8_t physics, const capture::Position* pos,
                bool expectEffects = false) {
        navigation_.Sync(s);
        if (Recent(s.timestampMs)) steps_.Sample(s, physics, pos, expectEffects);
        else steps_ = {};
    }

    Batch Take(const GameStateSnapshot& s, PadSource source, bool nativeAssigned, uint64_t now) {
        if (!Recent(now) || source_ != source || !detail::OwnsInput(source, nativeAssigned)) {
            *this = {};
            return {};
        }
        navigation_.Sync(s);
        auto batch = navigation_.Take(now);
        if (!batch.menuActive && batch.event.type == GameEventType::None && detail::IsFresh(s.timestampMs, now))
            batch.event = steps_.Take(now);
        return batch;
    }
};

} // namespace bsi_ds::hooks::exploration
