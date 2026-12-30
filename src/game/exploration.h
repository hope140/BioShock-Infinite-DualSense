#pragma once

#include "common/footsteps.h"
#include "game/event_capture.h"
#include "game/game_hooks.h"

#include <algorithm>
#include <cmath>
#include <cstdint>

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

class Navigation {
    // XInput d-pad and A/B. Back (the view/map button) is not Cancel.
    static constexpr uint16_t kDpad = 0x000F;
    static constexpr uint16_t kConfirm = 0x1000, kCancel = 0x2000;
    Menu menu_ = Menu::None;
    uint32_t generation_ = 0;
    uint64_t entered_ = 0, lastPulse_ = 0, lastAction_ = 0, repeatAt_ = 0;
    uint64_t verticalAt_ = 0;
    bool stickCentered_ = false;
    uint16_t direction_ = 0;
    unsigned repeats_ = 0;
    bool armed_ = false;
    GameEvent pending_{};

    // Only physical d-pad directions can repeat on the input clock.
    uint16_t Direction(uint16_t buttons) const {
        const uint16_t pad = buttons & kDpad;
        if ((pad & 3) == 3 || (pad & 12) == 12) return 0;
        if (pad & direction_) return direction_;
        return (pad & 3) ? (pad & 3) : (pad & 12);
    }

public:
    void Sync(const GameStateSnapshot& s) {
        if (menu_ != Menu::None && (menu_ != MenuFor(s) || generation_ != s.playerGeneration))
            *this = {};
    }

    void Poll(const GameStateSnapshot& s, uint64_t now, uint16_t buttons, int lx, int ly) {
        Sync(s);
        if (menu_ == Menu::None) {
            const auto menu = MenuFor(s);
            if (menu == Menu::None || !detail::IsFresh(s.timestampMs, now)) return;
            menu_ = menu;
            generation_ = s.playerGeneration;
            entered_ = now;
        }
        const uint16_t dir = Direction(buttons);
        const uint16_t action = buttons & (kConfirm | kCancel);
        // Movement is only evidence of intent. A menu must report a change.
        const int ax = std::abs(lx), ay = std::abs(ly);
        if (ax < 11000 && ay < 11000) stickCentered_ = true;
        if (action || (buttons & kDpad) || ax > ay + 3500) verticalAt_ = 0;
        else if (stickCentered_ && ay >= 16000 && ay > ax + 3500) verticalAt_ = now;
        if (!armed_) {
            // Held gameplay controls must be released before the first UI pulse.
            if (!action && !(buttons & kDpad)) armed_ = true;
            return;
        }
        if (action) {
            armed_ = false; // A/B never auto-repeat, including across submenus.
            direction_ = 0;
            repeatAt_ = 0;
            if (now - entered_ >= 80 && (!lastAction_ || now - lastAction_ >= 75) &&
                (action == kConfirm || action == kCancel)) {
                pending_ = {action == kConfirm ? GameEventType::MenuConfirm : GameEventType::MenuBack, now};
                lastPulse_ = lastAction_ = now;
            }
            return;
        }
        const bool changed = dir != direction_;
        direction_ = dir;
        if (!dir) {
            repeatAt_ = 0;
            return;
        }
        if (now - entered_ < 80) {
            armed_ = false;
            direction_ = 0;
            return;
        }
        if (changed) repeats_ = 0;
        else if (!repeatAt_ || now < repeatAt_ || repeats_ >= 10) return;
        else ++repeats_;
        repeatAt_ = now + (changed ? 420 : 170);
        if (lastPulse_ && now - lastPulse_ < 75) return;
        lastPulse_ = now;
        pending_ = {GameEventType::MenuNavigate, now};
    }

    void SelectionChanged(uint64_t now) {
        if (!armed_ || !verticalAt_ || now < verticalAt_ || now - verticalAt_ > 60 ||
            now < entered_ || now - entered_ < 80 || direction_ ||
            (lastPulse_ && now - lastPulse_ < 75) || (lastAction_ && now - lastAction_ < 160)) return;
        lastPulse_ = now;
        pending_ = {GameEventType::MenuNavigate, now};
        pending_.param2 = 1; // Index change with vertical stick intent.
    }

    Batch Take(uint64_t now) {
        const auto event = TakeRecent(pending_, now);
        const bool stable = menu_ != Menu::None && now >= entered_ && now - entered_ >= 80;
        return {stable || event.type != GameEventType::None, event};
    }
};

// The pawn effect supplies timing only. Ground displacement still determines
// eligibility and strength. Never mix a second metronome into a live sequence.
class Footsteps {
    capture::Position previous_{};
    uint32_t generation_ = 0;
    uint64_t sample_ = 0, movingSince_ = 0, lastMotion_ = 0, lastStep_ = 0;
    uint64_t lastEffect_ = 0, earlyEffect_ = 0, airborneSince_ = 0;
    float phase_ = 0, speed_ = 0;
    SurfaceMaterial surface_ = SurfaceMaterial::Default;
    bool crouched_ = false;
    int side_ = 0;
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

    void SyncEffect(uint64_t now) {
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
        Emit(now, true);
    }

public:
    void PlayerEffect(uint64_t now) {
        if (!sample_ || now < sample_ || now - sample_ > 90) return;
        // Accept stopping-step notifications arriving up to 130 ms after deceleration.
        if (lastMotion_ && now - lastMotion_ <= 130) SyncEffect(now);
        else earlyEffect_ = now; // Notification can precede the first moving view by one frame.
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
            if (now >= at && now - at <= 50) SyncEffect(at);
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

    void SelectionChanged(const GameStateSnapshot& s, uint64_t now) {
        navigation_.Sync(s);
        if (Recent(now) && MenuFor(s) != Menu::None) navigation_.SelectionChanged(now);
    }

    void PlayerEffect(const void* actor, const void* player, uint64_t now) {
        if (actor && actor == player && Recent(now)) steps_.PlayerEffect(now);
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
        if (!batch.menuActive && detail::IsFresh(s.timestampMs, now))
            batch.event = steps_.Take(now);
        return batch;
    }
};

} // namespace bsi_ds::hooks::exploration
