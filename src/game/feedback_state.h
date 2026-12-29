#pragma once

#include "game/game_hooks.h"
#include <algorithm>

namespace bsi_ds::hooks::detail {

// A connected backend and a valid input sample are separate facts. Keep
// these reasons independent in logs so even a simultaneous failure is visible.
inline const char* InputName(PadSource s) {
    if (s == PadSource::Bridge) return "bridge";
    if (s == PadSource::Native) return "native";
    return "missing";
}
inline const char* SampleName(const GameStateSnapshot& s) {
    if (!s.timestampMs) return "no-fresh-view";
    if (s.inLoading) return "loading";
    if (s.paused) return "paused";
    if (!s.inGameplay || s.inMenu) return "no-player";
    if (!s.playerAlive) return "dead";
    if (s.inCinematic) return "cinematic";
    if (s.inputLocked) return "input-locked";
    return "playing";
}

// A bridged controller has no native XInput motor to play the game's own
// vibration during a scripted scene. Allow only the game's actual requests,
// never weapon effects or simulated input. The worker rechecks this at drain.
inline bool ScriptedScene(const GameStateSnapshot& s, PadSource source, uint64_t now) {
    return source == PadSource::Bridge && IsFresh(s.timestampMs, now) &&
           s.inGameplay && !s.inMenu && !s.inLoading && !s.paused && s.playerAlive &&
           (s.inputLocked || s.inCinematic);
}

// Preserve left/right correspondence. A zero report must cancel even a pending
// impulse. Muted frames do not build a backlog or count as new impulses.
struct SceneRumble {
    GameEvent pending{};
    uint32_t generation = 0;
    bool active = false;

    bool Record(const GameStateSnapshot& s, PadSource source, uint64_t now, uint16_t left, uint16_t right) {
        if (!ScriptedScene(s, source, now)) return false;
        if (generation != s.playerGeneration) *this = {};
        generation = s.playerGeneration;
        if (left == 0 && right == 0) {
            if (!active) return false;
            pending = {GameEventType::AmbientStop, now};
            active = false;
            return true;
        }
        active = true;
        pending = {GameEventType::VanillaRumbleAmbient, now};
        pending.param1 = left / 65535.0f;
        pending.param2 = right / 65535.0f;
        return true;
    }
    GameEvent Take(const GameStateSnapshot& s, PadSource source, uint64_t now) {
        if (!ScriptedScene(s, source, now) || s.playerGeneration != generation) {
            *this = {};
            return {};
        }
        auto result = pending;
        pending = {};
        if (now > result.timestampMs && now - result.timestampMs > 60) return {};
        return result;
    }
};

} // namespace bsi_ds::hooks::detail
