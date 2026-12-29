#pragma once

#include <algorithm>

namespace bsi_ds {

// The game exposes position, not foot contacts or a reliable sprint flag.
// Use the same smooth speed curve for gameplay and the two single-step previews.
struct FootstepProfile {
    float pulsesPerSecond;
    float strength;
};

inline FootstepProfile FootstepAtSpeed(float speedUu) {
    const float t = std::clamp((speedUu - 340.0f) / 260.0f, 0.0f, 1.0f);
    const float run = t * t * (3.0f - 2.0f * t);
    const float walk = std::clamp(speedUu / 340.0f, 0.0f, 1.0f);
    return {1.55f + 0.80f * run, 0.08f + 0.14f * walk + 0.64f * run};
}

} // namespace bsi_ds
