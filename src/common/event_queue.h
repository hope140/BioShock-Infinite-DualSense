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

constexpr bool IsNavigation(GameEventType type) {
    using enum GameEventType;
    return type == MenuNavigate || type == MenuConfirm || type == MenuBack;
}

// Polyphonic 4-channel normalization: preserves footsteps, jumps, interactions and
// combat shots together so the 8-bus per-hand mixer handles spatial separation instead
// of deleting locomotion events. Still coalesces ambient levels and deduplicates same-swing
// melee / Return-to-Sender double events.
inline uint32_t NormalizeEventBatchForAudio(std::vector<GameEvent>& events) {
    if (events.empty()) return 0;
    using enum GameEventType;
    const auto original = events.size();
    uint32_t present = 0;
    const auto bit = [](GameEventType type) {
        const auto index = static_cast<unsigned>(type);
        return index < 32 ? (1u << index) : 0u;
    };
    static_assert(static_cast<unsigned>(VigorTrapArmed) < 32);
    size_t ambient = original;
    bool foreground = false;
    for (size_t i = 0; i < original; ++i) {
        const auto& e = events[i];
        if (AmbientLevel(e.type)) ambient = i;
        else if (e.type != None) {
            present |= bit(e.type);
            // The game may submit its motor copy before or after the same hit.
            // Keep independent footfalls and pickups, but never layer the copy.
            if (HasDiscretePulse(e.type) && EventRank(e.type) >= 2 &&
                e.type != Interaction && !IsNavigation(e.type)) foreground = true;
        }
    }
    const bool hasRtsRelease = (present & bit(VigorShieldRelease)) != 0;
    size_t used = 0;
    for (size_t i = 0; i < original; ++i) {
        const auto& e = events[i];
        if (e.type == None) continue;
        if (AmbientLevel(e.type) && (i != ambient || (foreground && e.type != AmbientStop))) continue;
        if (e.type == MeleeSwing && (present & (bit(MeleeMiss) | bit(MeleeHit) | bit(MeleeExecution)))) continue;
        if (e.type == MeleeHit && (present & bit(MeleeMiss))) continue;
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
    uint32_t present = 0;
    const auto bit = [](GameEventType type) {
        const auto index = static_cast<unsigned>(type);
        return index < 32 ? (1u << index) : 0u;
    };
    static_assert(static_cast<unsigned>(VigorTrapArmed) < 32);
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
            present |= bit(e.type);
        }
    }
    const bool hasRtsRelease = (present & bit(VigorShieldRelease)) != 0;
    size_t used = 0;
    for (size_t i = 0; i < original; ++i) {
        const auto& e = events[i];
        if (e.type == None) continue;
        if (AmbientLevel(e.type) && (i != ambient || (explicitPulse && e.type != AmbientStop))) continue;
        if (e.type == Interaction && (explicitPulse || i != interaction)) continue;
        if (e.type == Footstep && (explicitPulse || interaction != original)) continue;
        if (e.type == MeleeSwing && (present & (bit(MeleeMiss) | bit(MeleeHit) | bit(MeleeExecution)))) continue;
        // A miss marker is direct evidence. A hit inferred from the same swing
        // must not be rendered as a second independent voice.
        if (e.type == MeleeHit && (present & bit(MeleeMiss))) continue;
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
        if (AmbientLevel(event.type) && ambient_ < size_) {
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
        if (AmbientLevel(event.type)) ambient_ = size_;
        data_[size_++] = event;
    }

    void Drain(std::vector<GameEvent>& out) {
        out.assign(data_.begin(), data_.begin() + size_);
        Clear();
    }
    void Clear() {
        size_ = 0;
        ambient_ = kCapacity;
    }
    uint32_t Dropped() const { return dropped_; }
    uint32_t Coalesced() const { return coalesced_; }

private:
    std::array<GameEvent, kCapacity> data_{};
    size_t size_ = 0;
    size_t ambient_ = kCapacity;
    uint32_t dropped_ = 0;
    uint32_t coalesced_ = 0;
};

} // namespace bsi_ds
