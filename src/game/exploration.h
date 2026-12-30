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

// A page identity is scoped to one controller and world. No UE pointer is
// dereferenced by the worker. An invalid reading is never a value of zero.
struct MenuView {
    uintptr_t page = 0, list = 0;
    int depth = 0, tab = -1, row = -1, option = -1, value = -1;
    bool enabled = false;
    uintptr_t tabIdentity = 0; // validated foreground tab, independent of row/value reads
    bool operator==(const MenuView&) const = default;
    bool SamePage(const MenuView& other) const {
        return page && page == other.page && depth == other.depth && tab == other.tab;
    }
    bool Selected() const { return page && list && row >= 0 && enabled; }
};

enum class MenuDecision { Idle, Missing, Unchanged, Unstable, Commit, Throttled, Expired };
inline const char* DecisionName(MenuDecision decision) {
    switch (decision) {
        case MenuDecision::Missing: return "missing";
        case MenuDecision::Unchanged: return "unchanged";
        case MenuDecision::Unstable: return "pending";
        case MenuDecision::Commit: return "accepted";
        case MenuDecision::Throttled: return "throttled";
        case MenuDecision::Expired: return "expired";
        default: return "idle";
    }
}

class Navigation {
    enum class Intent { None, Row, Value, Confirm, Back, Tab };
    uint32_t action_ = 0;
    void NextAction() { if (!++action_) ++action_; }
    Menu menu_ = Menu::None;
    uint32_t generation_ = 0, world_ = 0;
    uint64_t entered_ = 0, lastPulse_ = 0, intentAt_ = 0, readAt_ = 0, changedAt_ = 0;
    bool armed_ = false, centered_ = false, stick_ = false;
    int sign_ = 0;
    Intent intent_ = Intent::None;
    MenuView current_{}, start_{}, candidate_{};
    GameEvent pending_{};

    void Cancel() {
        intent_ = Intent::None;
        changedAt_ = intentAt_ = 0;
    }
    bool Action() const { return intent_ == Intent::Confirm || intent_ == Intent::Back; }
    bool Live(uint64_t now) const {
        return intentAt_ && now >= intentAt_ && now-intentAt_ <= (Action() ? 350u : 80u);
    }
    bool Commit(GameEventType type, uint64_t now) {
        Cancel();
        if (lastPulse_ && now < lastPulse_ + 40) return false;
        lastPulse_ = now;
        pending_ = {type, now};
        pending_.action = action_;
        pending_.param2 = type == GameEventType::MenuNavigate && stick_ ? 1.f : 0.f;
        return true;
    }

public:
    uint32_t ActionId() const { return action_; }
    void Sync(const GameStateSnapshot& s) {
        if (menu_ != Menu::None && (menu_ != MenuFor(s) || generation_ != s.playerGeneration ||
                                   world_ != s.worldEpoch)) {
            // A closed pause flow is itself a result, including a resume
            // selected with A. A missing view, death or load cannot confirm it.
            const bool close = menu_ == Menu::Pause && !s.paused && !s.inMenu && s.inGameplay &&
                s.playerAlive && !s.inLoading && world_ && world_ == s.worldEpoch;
            const bool resumed = close && Live(s.timestampMs) && Action() && start_.page;
            const auto type = intent_ == Intent::Back ? GameEventType::MenuBack : GameEventType::MenuConfirm;
            const auto serial = action_;
            const auto previous = lastPulse_;
            // Preserve an undrained page result across the close edge. A
            // second disposition from the same transition cannot pulse again.
            const bool withinCooldown = previous && s.timestampMs >= previous && s.timestampMs-previous < 40;
            const auto queued = pending_;
            *this = {};
            action_ = serial;
            if (close && withinCooldown && (resumed || queued.action)) ++filters.menuMerged;
            if (close && withinCooldown && (queued.type == GameEventType::MenuConfirm ||
                                  queued.type == GameEventType::MenuBack)) {
                pending_ = queued;
            } else if (resumed && !withinCooldown) {
                pending_ = {type, s.timestampMs};
                pending_.action = serial;
                ++filters.menuResume;
            }
            if (pending_.action) {
                pending_.intParam = 1;
                world_ = s.worldEpoch;
            }
        }
        if (pending_.intParam == 1 && (s.inLoading || world_ != s.worldEpoch ||
            !s.playerAlive || s.inMenu || s.paused)) pending_ = {};
    }

    // Called with successive observations from the game thread. A second
    // stable observation rejects nested setters, redraws and reverted values.
    bool Observe(const MenuView& view, uint64_t now, MenuDecision* decision = nullptr) {
        if (decision) *decision = MenuDecision::Idle;
        if (menu_ == Menu::None || now < readAt_) return false;
        if (!view.page || view.depth <= 0) {
            if (decision) *decision = MenuDecision::Missing;
            if (current_.page) armed_ = false;
            current_ = {};
            changedAt_ = 0;
            if (!Action()) Cancel();
            return false;
        }
        readAt_ = now;
        const bool moved = current_.page && !current_.SamePage(view);
        current_ = view;
        if (moved) {
            armed_ = false;
            if (!Action()) pending_ = {};
        }
        if (!Live(now)) {
            if (decision && intentAt_) *decision = MenuDecision::Expired;
            Cancel();
            return false;
        }
        if (decision) *decision = MenuDecision::Unchanged;
        auto type = GameEventType::MenuNavigate;
        bool changed = false;
        if (intent_ == Intent::Tab) {
            // Only an explicit shoulder edge plus two stable readings of
            // a validated foreground Options tab. No inferred tab from -1.
            changed = view.page == start_.page && view.depth == start_.depth &&
                      view.tab >= 0 && view.tab != start_.tab &&
                      view.tabIdentity && view.tabIdentity != start_.tabIdentity;
        } else if (!start_.SamePage(view)) {
            if (!Action()) { Cancel(); return false; }
            // Only an actual foreground movie/stack transition is evidence.
            // Another movie may have closed *behind* the same page.
            changed = start_.page && start_.page != view.page &&
                (intent_ == Intent::Back ? view.depth <= start_.depth : view.depth >= start_.depth);
            type = intent_ == Intent::Back ? GameEventType::MenuBack : GameEventType::MenuConfirm;
        } else if (start_.Selected() && view.Selected() && start_.list == view.list) {
            if (intent_ == Intent::Row) {
                changed = view.row != start_.row; // wrap and skipped rows are legal
            } else if (intent_ == Intent::Value || intent_ == Intent::Confirm) {
                changed = view.row == start_.row && start_.option >= 0 && view.option == start_.option &&
                    start_.value >= 0 && view.value >= 0 && view.value != start_.value &&
                    (Action() || (view.value > start_.value ? 1 : -1) == sign_);
                if (Action()) type = GameEventType::MenuConfirm;
            }
        } else if (!Action()) {
            if (start_.list != view.list) armed_ = false;
            Cancel();
            return false;
        }
        if (!changed) {
            if (!Action() && (view.option != start_.option || view.row != start_.row ||
                view.value != start_.value)) Cancel();
            changedAt_ = 0;
            return false;
        }
        if (decision) *decision = MenuDecision::Unstable;
        if (!changedAt_ || !(candidate_ == view)) {
            candidate_ = view;
            changedAt_ = now;
            return false;
        }
        if (now < changedAt_ + 6) return false;
        const bool tab = intent_ == Intent::Tab;
        const bool committed = Commit(type, now);
        if (committed && tab) ++filters.menuTab;
        if (decision) *decision = committed ? MenuDecision::Commit : MenuDecision::Throttled;
        return committed;
    }

    void Poll(const GameStateSnapshot& s, uint64_t now, uint16_t buttons, int lx, int ly) {
        Sync(s);
        if (menu_ == Menu::None) {
            if (MenuFor(s) == Menu::None || !detail::IsFresh(s.timestampMs, now)) return;
            menu_ = MenuFor(s);
            generation_ = s.playerGeneration;
            world_ = s.worldEpoch;
            entered_ = now;
        }
        const int pad = buttons & 15, action = buttons & 0x3000, tab = buttons & 0x300;
        const int ax = std::abs(lx), ay = std::abs(ly);
        if (ax < 11000 && ay < 11000) centered_ = true;
        const bool neutral = !pad && !action && !tab && ax < 11000 && ay < 11000;
        if (tab == 0x300 || (tab && (action || pad)) || action == 0x3000 || (pad && (pad & (pad-1))) || (pad && action)) {
            armed_ = false;
            Cancel();
            return;
        }
        if (!armed_ || now < entered_ + 80) {
            if (neutral) armed_ = true;
            else if (action || pad || tab) armed_ = false;
            return;
        }
        if (!readAt_ || now < readAt_ || now - readAt_ > 80 || !current_.page) {
            if (action || tab) armed_ = false;
            if (!Action()) Cancel();
            return;
        }
        if (action || tab) {
            armed_ = false;
            Cancel();
            if (action == 0x1000 && current_.list && !current_.Selected()) return;
            if (tab && (current_.tab < 0 || !current_.tabIdentity)) return;
            NextAction();
            intent_ = tab ? Intent::Tab : action == 0x1000 ? Intent::Confirm : Intent::Back;
            start_ = current_;
            intentAt_ = now;
            stick_ = false;
            return;
        }
        if (neutral) {
            if (!Action() && intent_ != Intent::Tab && !changedAt_) Cancel();
            return;
        }
        if (!current_.Selected()) { Cancel(); return; }
        const bool vertical = (pad & 3) || (!pad && centered_ && ay >= 16000 && ay > ax + 3500);
        const bool horizontal = (pad & 12) || (!pad && centered_ && ax >= 16000 && ax > ay + 3500);
        if (!vertical && !horizontal) { Cancel(); return; }
        const auto kind = vertical ? Intent::Row : Intent::Value;
        const int sign = pad ? ((pad & 10) ? 1 : -1) : (vertical ? (ly < 0 ? 1 : -1) : (lx > 0 ? 1 : -1));
        if (intent_ != kind || sign_ != sign || !Live(now)) {
            Cancel();
            NextAction();
            intent_ = kind;
            sign_ = sign;
            start_ = current_;
            stick_ = !pad;
        }
        intentAt_ = now;
    }

    Batch Take(uint64_t now) {
        auto event = TakeRecent(pending_, now);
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
    uint64_t sample_ = 0, lastMotion_ = 0, lastStep_ = 0;
    uint64_t earlyEffect_ = 0, airborneSince_ = 0;
    float speed_ = 0;
    SurfaceMaterial surface_ = SurfaceMaterial::Default;
    bool crouched_ = false;
    int side_ = 0, earlySide_ = -1;
    GameEvent pending_{};

    void SyncEffect(uint64_t now, int side) {
        // A single contact can dispatch several effects. Only a confirmed
        // player notification may create a step or advance the side.
        if (lastStep_ && (now <= lastStep_ || now - lastStep_ < 125)) { ++filters.stepRepeat; return; }
        if (side == 0 || side == 1) side_ = side;
        lastStep_ = now;
        pending_ = {GameEventType::Footstep, now};
        pending_.param1 = FootstepAtSpeed(speed_).strength;
        pending_.param2 = 1.0f;
        pending_.param3 = crouched_ ? 1.0f : 0.0f;
        pending_.surface = surface_;
        pending_.intParam = side_;
        side_ ^= 1;
    }

public:
    void Landed(uint64_t now) {
        if (pending_.timestampMs && now >= pending_.timestampMs && now-pending_.timestampMs <= 50) {
            pending_ = {};
            ++filters.stepContact;
        }
        if (earlyEffect_) { earlyEffect_ = 0; ++filters.stepContact; }
    }

    void PlayerEffect(uint64_t now, int side = -1) {
        if (!sample_ || now < sample_ || now - sample_ > 90) { ++filters.stepStale; return; }
        // Accept stopping-step notifications arriving up to 130 ms after deceleration.
        if (lastMotion_ && now - lastMotion_ <= 130) SyncEffect(now, side);
        else {
            if (earlyEffect_) ++filters.stepMotion;
            earlyEffect_ = now; earlySide_ = side;
        }
    }

    void Sample(const GameStateSnapshot& s, uint8_t physics, const capture::Position* pos) {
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
            if (pending_.timestampMs) ++filters.stepAir;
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
        if (earlyEffect_ && now >= earlyEffect_ && now-earlyEffect_ > 50) {
            ++filters.stepMotion;
            earlyEffect_ = 0;
        }
        if (speed < 22.0f) {
            if (now - lastMotion_ >= 130) {
                // Keep the cooldown across short stops and direction changes.
                speed_ = 0;
            }
            return;
        }
        if (!speed_) speed_ = speed;
        lastMotion_ = now;
        speed_ += (speed - speed_) * (dt / (0.10f + dt));
        if (earlyEffect_) {
            const auto at = earlyEffect_;
            earlyEffect_ = 0;
            if (now >= at && now - at <= 50) SyncEffect(at, earlySide_);
        }
    }

    GameEvent Take(uint64_t now) { return TakeRecent(pending_, now); }
};

// All calls are serialized by the existing state lock. No extra game reads,
// controller polling, allocation or background work.
class Capture {
    PadSource source_ = PadSource::Missing;
    uint64_t lastRead_ = 0, contactAt_ = 0;
    Navigation navigation_{};
    Footsteps steps_{};

    bool Recent(uint64_t now) const {
        return detail::LiveControl(lastRead_,now);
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

    bool ObserveMenu(const GameStateSnapshot& s, const MenuView& view, uint64_t now,
                     MenuDecision* decision = nullptr) {
        navigation_.Sync(s);
        return Recent(now) && navigation_.Observe(view, now, decision);
    }

    uint32_t MenuAction() const { return navigation_.ActionId(); }
    void Landed(uint64_t now) { contactAt_ = now; steps_.Landed(now); }

    void PlayerEffect(const void* actor, const void* player, uint64_t now, int side = -1) {
        if (!actor || actor != player || !Recent(now)) return;
        if (contactAt_ && now >= contactAt_ && now-contactAt_<=50) { ++filters.stepContact; return; }
        steps_.PlayerEffect(now, side);
    }

    void Sample(const GameStateSnapshot& s, uint8_t physics, const capture::Position* pos) {
        navigation_.Sync(s);
        if (Recent(s.timestampMs)) steps_.Sample(s, physics, pos);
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
