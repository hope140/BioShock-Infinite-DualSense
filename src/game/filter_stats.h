#pragma once
#include <atomic>

namespace bsi_ds::hooks {
// Cumulative rejection counters. Producers live on the game/input threads,
// consumption is also possible on the worker. Never format under state locks.
struct FilterStats {
    std::atomic_uint landingEcho{}, landingCooldown{}, stepRepeat{}, stepStale{}, stepMotion{}, stepAir{}, stepContact{};
    std::atomic_uint interactionGate{}, interactionGroup{}, interactionCooldown{}, interactionLate{}, interactionCombat{};
    std::atomic_uint menuMerged{}, menuResume{}, menuTab{};
};
inline FilterStats filters;
} // namespace bsi_ds::hooks
