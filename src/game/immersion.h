#pragma once

#include "common/config.h"
#include "common/event_queue.h"
#include "game/feedback_state.h"
#include <cmath>
#include <string_view>

namespace bsi_ds::immersion {

enum class Mode : uint8_t { Silent, Menu, Scripted, Gameplay };

inline Mode ChooseMode(const GameStateSnapshot& s, hooks::PadSource source, bool assigned,
                       bool menu, uint64_t now) {
    if (!assigned || source == hooks::PadSource::Missing || s.inLoading) return Mode::Silent;
    if (menu) return Mode::Menu;
    if (!hooks::detail::IsFresh(s.timestampMs, now) || s.paused || s.inMenu || !s.inGameplay || !s.playerAlive)
        return Mode::Silent;
    if (s.inCinematic || s.inputLocked) return Mode::Scripted;
    return Mode::Gameplay;
}

inline void Filter(std::vector<GameEvent>& events, Mode mode, const ModConfig& c) {
    std::erase_if(events, [&](const GameEvent& e) {
        if (IsNavigation(e.type)) {
            const bool closed = (e.type == GameEventType::MenuBack || e.type == GameEventType::MenuConfirm) &&
                                e.intParam == 1 &&
                                (mode == Mode::Gameplay || mode == Mode::Scripted);
            return (!closed && mode != Mode::Menu) || !c.enableMenuHaptics || c.menuHapticsGain <= 0;
        }
        if (mode == Mode::Silent || mode == Mode::Menu) return true;
        if (AmbientLevel(e.type)) return !c.translateAmbientRumble || c.ambientHapticsGain <= 0;
        if (mode != Mode::Gameplay) return true;
        if (e.type == GameEventType::Interaction) return !c.enableInteractions || c.interactionGain <= 0;
        if (e.type == GameEventType::JumpTakeoff)
            return (!c.enableFootsteps || c.footstepGain <= 0) && (!c.enableInteractions || c.interactionGain <= 0);
        return e.type == GameEventType::Footstep && (!c.enableFootsteps || c.footstepGain <= 0);
    });
}

inline bool LighthousePackage(std::string_view name) {
    return name == "S_Light_P" || name == "S_Light_Boat" || name == "S_Light_Game";
}

// Only the early locked sequence of the verified lighthouse map. A level
// name alone cannot distinguish outside from the dry interior of the tower.
class OpeningRain {
    bool started_ = false;
    bool finished_ = false;
    uint64_t elapsed_ = 0, last_ = 0, landed_ = 0;
public:
    float Update(const GameStateSnapshot& s, Mode mode, uint64_t now) {
        const auto dt = (now > last_ && now-last_ <= 250) ? now-last_ : 0;
        last_ = now;
        if (s.inLoading) { started_ = finished_ = false; elapsed_ = landed_ = 0; }
        if (!s.lighthouse || mode == Mode::Silent || mode == Mode::Menu || finished_) return 0;
        if (mode == Mode::Gameplay && !started_) { finished_ = true; return 0; }
        started_ = true;
        elapsed_ += dt;
        if (mode == Mode::Gameplay || landed_) landed_ += dt;
        if (elapsed_ >= 210000 || landed_ >= 18000) { finished_ = true; return 0; }
        const float fadeIn = std::min(1.f, static_cast<float>(elapsed_) / 2000.f);
        const float fadeOut = std::min(1.f, static_cast<float>(18000 - landed_) / 10000.f);
        return fadeIn * fadeOut;
    }
};

struct Levels { float left = 0, right = 0, rain = 0; };

// Independently limit optional sources. The master gain may boost combat
// effects, but even 100% audio gain cannot override these layer limits.
inline Levels Mix(const ModConfig& c, Mode mode, float opening, float left, float right, float rain,
                  bool foreground) {
    Levels out{};
    if (!c.enabled || !c.enableHaptics || (mode != Mode::Gameplay && mode != Mode::Scripted)) return out;
    const auto unit = [](float v) { return std::isfinite(v) ? std::clamp(v, 0.f, 1.f) : 0.f; };
    const float scale = unit(c.masterIntensity * c.hapticsIntensity);
    const float sensitivity = c.enableAudioHapticsSupplement ? unit(c.audioHapticsGain * .01f) : 0;
    const float bass = foreground ? 0.f : scale * sensitivity * .70f;
    out.left = bass * unit(left);
    out.right = bass * unit(right);
    if (c.enableRainHaptics) {
        out.rain = std::max(unit(opening), sensitivity * unit(rain)) * unit(c.rainHapticsGain * .01f) *
                   scale * (foreground ? .28f : 1.f);
    }
    return out;
}
} // namespace bsi_ds::immersion
