#pragma once

#include "common/game_state.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <vector>

namespace bsi_ds {

// Admission order only when the capture queue is full. The actual pulse strengths,
// durations and arbitration weights remain those defined by the feedback engine.
constexpr int EventRank(GameEventType type) {
    using enum GameEventType;
    switch (type) {
        case None: return 0;
        case Footstep: case VanillaRumbleAmbient: case AmbientStop: return 1;
        case Interaction: case JumpTakeoff: case SaltsReady: case VigorTrapArmed: return 2;
        case VigorChargeStart: case VigorChargeEnd: case MeleeSwing: return 2;
        case WeaponFired: case VigorCast: case VigorShieldRelease:
        case DamageTaken: case MeleeHit: return 4;
        case ShieldBreak: case MeleeExecution: return 5;
        default: return 3;
    }
}

constexpr bool HasDiscretePulse(GameEventType type) {
    using enum GameEventType;
    return type != None && type != VigorChargeStart && type != VigorChargeEnd &&
           type != VanillaRumbleAmbient && type != AmbientStop;
}

constexpr bool AmbientLevel(GameEventType type) {
    return type == GameEventType::VanillaRumbleAmbient || type == GameEventType::AmbientStop;
}

constexpr bool IsVigorEvent(GameEventType type) {
    using enum GameEventType;
    return (type >= VigorCast && type <= VigorShieldRelease) || type == SaltsReady || type == VigorTrapArmed;
}

constexpr bool IsNavigation(GameEventType type) {
    using enum GameEventType;
    return type == MenuNavigate || type == MenuConfirm || type == MenuBack;
}

constexpr uint64_t EventLifetime(GameEventType type) {
    using enum GameEventType;
    if (type == VanillaRumbleAmbient) return 60;
    if (IsNavigation(type) || type == Footstep || type == Interaction) return 90;
    return 100;
}

constexpr bool LiveEvent(const GameEvent& e, const GameStateSnapshot& s, uint64_t now) {
    if (e.type == GameEventType::AmbientStop) return true;
    if (e.timestampMs && now > e.timestampMs && now - e.timestampMs > EventLifetime(e.type)) return false;
    if ((e.worldEpoch && e.worldEpoch != s.worldEpoch) ||
        (e.playerGeneration && e.playerGeneration != s.playerGeneration)) return false;
    // A new-hand callback may precede its first view. Never apply an older hand.
    return (!e.weaponGeneration || e.weaponGeneration >= s.weaponGeneration) &&
           (!e.vigorGeneration || e.vigorGeneration >= s.vigorGeneration);
}

constexpr int MeleeRank(GameEventType t) {
    using enum GameEventType;
    return t == MeleeExecution ? 4 : t == MeleeHit ? 3 : t == MeleeMiss ? 2 : t == MeleeSwing ? 1 : 0;
}

// A nested execution and its swing share an action. Independent swings must
// survive even when the worker drains them together. Anonymous preview events
// use the batch as their action for backwards compatibility.
inline bool Superseded(const std::vector<GameEvent>& events, size_t index) {
    const auto& e = events[index];
    const int rank = MeleeRank(e.type);
    for (size_t i = 0; i < events.size(); ++i) {
        const auto& other = events[i];
        if (other.action != e.action || other.playerGeneration != e.playerGeneration) continue;
        const int priority = MeleeRank(other.type);
        if (priority > rank || (priority == rank && i < index)) return true;
    }
    return false;
}

// Polyphonic 4-channel normalization: preserves footsteps, jumps, interactions and
// combat shots together so the 8-bus per-hand mixer handles spatial separation instead
// of deleting locomotion events. Still coalesces ambient levels and deduplicates same-swing
// melee / Return-to-Sender double events.
inline uint32_t NormalizeEventBatchForAudio(std::vector<GameEvent>& events) {
    if (events.empty()) return 0;
    using enum GameEventType;
    const auto original = events.size();
    bool hasRtsRelease = false;
    size_t ambient = original;
    bool foreground = false;
    for (size_t i = 0; i < original; ++i) {
        const auto& e = events[i];
        if (AmbientLevel(e.type)) ambient = i;
        else if (e.type != None) {
            hasRtsRelease |= e.type == VigorShieldRelease;
            // The game may submit its motor copy before or after the same hit.
            // Keep independent footfalls and pickups, but never layer the copy.
            if (HasDiscretePulse(e.type) && EventRank(e.type) >= 2 &&
                e.type != Interaction && !IsNavigation(e.type)) foreground = true;
        }
    }
    size_t used = 0;
    for (size_t i = 0; i < original; ++i) {
        const auto& e = events[i];
        if (e.type == None) continue;
        if (AmbientLevel(e.type) && (i != ambient || (foreground && e.type != AmbientStop))) continue;
        if (MeleeRank(e.type) && Superseded(events,i)) continue;
        if (hasRtsRelease && e.type == VigorCast && e.vigor == VigorCategory::ReturnToSender) continue;
        if (used != i) events[used] = e;
        ++used;
    }
    events.resize(used);
    return static_cast<uint32_t>(original - used);
}

// Single-motor / DSX arbitration path. Preserves genuine burst shots while suppressing
// competing low-priority cues that a single motor cannot layer cleanly.
inline uint32_t NormalizeEventBatch(std::vector<GameEvent>& events) {
    if (events.empty()) return 0;
    using enum GameEventType;
    const auto original = events.size();
    bool hasRtsRelease = false;
    bool explicitPulse = false;
    size_t interaction = original;
    size_t ambient = original;
    for (size_t i = 0; i < original; ++i) {
        const auto& e = events[i];
        if (AmbientLevel(e.type)) {
            ambient = i; // State, not independent peaks. New zero cancels any pending level.
        } else if (e.type == Interaction) {
            interaction = i;
        } else if (HasDiscretePulse(e.type) && e.type != Footstep && !IsNavigation(e.type)) {
            explicitPulse = true;
            hasRtsRelease |= e.type == VigorShieldRelease;
        }
    }
    size_t used = 0;
    for (size_t i = 0; i < original; ++i) {
        const auto& e = events[i];
        if (e.type == None) continue;
        if (AmbientLevel(e.type) && (i != ambient || (explicitPulse && e.type != AmbientStop))) continue;
        if (e.type == Interaction && (explicitPulse || i != interaction)) continue;
        if (e.type == Footstep && (explicitPulse || interaction != original)) continue;
        if (MeleeRank(e.type) && Superseded(events,i)) continue;
        if (hasRtsRelease && e.type == VigorCast && e.vigor == VigorCategory::ReturnToSender) continue;
        if (used != i) events[used] = e;
        ++used;
    }
    events.resize(used);
    return static_cast<uint32_t>(original - used);
}

// Protected by the caller's snapshot lock. No heap allocation on the game thread.
// Never displace a real shot with an ambient motor update during a producer burst.
class GameEventQueue {
public:
    static constexpr size_t kCapacity = 128;

    void Push(const GameEvent& event) {
        if (event.type == GameEventType::None) return;
        // A stop cannot be evicted by a full burst of shots. Keep a single
        // out-of-band cancellation, superseded by the next motor level.
        if (event.type == GameEventType::AmbientStop) {
            if (stop_.type != GameEventType::None || ambient_ < size_) ++coalesced_;
            stop_ = event;
            if (ambient_ < size_) {
                std::move(data_.begin()+ambient_+1,data_.begin()+size_,data_.begin()+ambient_);
                --size_;
                ambient_ = kCapacity;
            }
            return;
        }
        if (event.type == GameEventType::VanillaRumbleAmbient && ambient_ < size_) {
            data_[ambient_] = event;
            ++coalesced_;
            return;
        }
        if (size_ == kCapacity) {
            ++dropped_;
            size_t victim = size_;
            int lowest = EventRank(event.type);
            for (size_t i = 0; i < size_; ++i) {
                const auto rank = EventRank(data_[i].type);
                if (rank < lowest) {
                    lowest = rank;
                    victim = i;
                    if (rank == 1) break;
                }
            }
            if (victim == size_) return;
            if (victim == ambient_) ambient_ = kCapacity;
            else if (victim < ambient_ && ambient_ < size_) --ambient_;
            std::move(data_.begin() + victim + 1, data_.end(), data_.begin() + victim);
            --size_;
        }
        if (AmbientLevel(event.type)) {
            stop_ = {};
            ambient_ = size_;
        }
        data_[size_++] = event;
    }

    void Drain(std::vector<GameEvent>& out) {
        out.assign(data_.begin(), data_.begin() + size_);
        if (stop_.type != GameEventType::None) out.push_back(stop_);
        Clear();
    }
    void Clear() {
        size_ = 0;
        stop_ = {};
        ambient_ = kCapacity;
    }
    uint32_t Dropped() const { return dropped_; }
    uint32_t Coalesced() const { return coalesced_; }

private:
    std::array<GameEvent, kCapacity> data_{};
    GameEvent stop_{};
    size_t size_ = 0;
    size_t ambient_ = kCapacity;
    uint32_t dropped_ = 0;
    uint32_t coalesced_ = 0;
};

} // namespace bsi_ds
