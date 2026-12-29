#pragma once

#include "common/config.h"
#include "common/game_state.h"

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace bsi_ds::audio {

// An individual control may only attenuate its own layer. Leave the combat
// path's intensity range intact, including user-selected multipliers above 1.
inline float EventIntensity(GameEventType type, const ModConfig& cfg) {
    const float scale = cfg.masterIntensity * cfg.hapticsIntensity;
    const auto level = [scale](bool enabled, int gain) {
        return enabled ? std::clamp(scale, 0.0f, 1.0f) *
                         (std::clamp(gain, 0, 100) * 0.01f) : 0.0f;
    };
    using enum GameEventType;
    switch (type) {
        case MenuNavigate: case MenuConfirm: case MenuBack:
            return level(cfg.enableMenuHaptics, cfg.menuHapticsGain);
        case Footstep:
            return level(cfg.enableFootsteps, cfg.footstepGain);
        case Interaction:
            return level(cfg.enableInteractions, cfg.interactionGain);
        case VanillaRumbleAmbient:
            return level(cfg.translateAmbientRumble, cfg.ambientHapticsGain);
        case AmbientStop:
            return 0.0f;
        default:
            return scale;
    }
}

// Audio-thread state only. All sources are synthesized from levels, never from
// incoming audio samples. None consume combat voices or the combat noise seed.
class ImmersiveSynth {
    static constexpr float kTau = 6.28318530718f;
    static constexpr float kTimeout = 0.080f;

    static float Unit(float x) {
        return std::isfinite(x) ? std::clamp(x, 0.0f, 1.0f) : 0.0f;
    }
    static float Wave(float& phase, float hz, float dt) {
        phase += kTau * hz * dt;
        if (phase >= kTau) phase -= kTau;
        return std::sin(phase);
    }
    static float Random(uint32_t& seed) {
        seed ^= seed << 13;
        seed ^= seed >> 17;
        seed ^= seed << 5;
        return static_cast<float>(seed >> 8) * (1.0f / 16777216.0f);
    }
    static void Follow(float& value, float target, float dt, float attack, float release) {
        const float tau = target > value ? attack : release;
        value += (target - value) * (dt / (tau + dt));
        if (target == 0 && value < 0.0001f) value = 0;
    }

    struct Level {
        float wanted = 0, value = 0, life = 0;
        void Set(float x) {
            wanted = Unit(x);
            life = wanted > 0 ? kTimeout : 0;
        }
        float Next(float dt) {
            if (life > 0) life -= dt;
            if (life <= 0) wanted = 0;
            Follow(value, wanted, dt, 0.018f, 0.008f);
            return value;
        }
        bool Active() const { return value > 0 || wanted > 0; }
    };

    struct Grip {
        Level motor, bass;
        uint32_t driftSeed, dropSeed;
        float nextDrop;
        float motorPhase = 0, bassPhase = 0;
        float drift = 0, driftTarget = 0, nextDrift = 0;
        float dropAge = 0, dropPeriod = 0, dropHz = 0, dropStrength = 0;

        Grip(uint32_t driftInit, uint32_t rainInit, float delay)
            : driftSeed(driftInit), dropSeed(rainInit), nextDrop(delay) {}

        // Randomly timed short, windowed resonances, with no broadband noise
        // or direct feed-through from an audio capture stream.
        float Rain(float dt, float level) {
            if (level <= 0) {
                dropPeriod = 0;
                return 0;
            }
            if (dropAge >= dropPeriod) {
                nextDrop -= dt;
                if (nextDrop > 0) return 0;
                dropAge = 0;
                dropPeriod = 0.017f + 0.016f * Random(dropSeed);
                dropHz = 116.0f + 78.0f * Random(dropSeed);
                dropStrength = 0.45f + 0.55f * Random(dropSeed);
                nextDrop = (0.006f + 0.030f * Random(dropSeed)) / (0.4f + level);
            }
            const float window = std::sin(0.5f * kTau * dropAge / dropPeriod);
            const float sample = std::sin(kTau * dropHz * dropAge) * window * window;
            dropAge += dt;
            return level * dropStrength * sample;
        }

        float Next(float dt, float motorHz, float bassHz, float rain) {
            const float m = motor.Next(dt);
            const float b = bass.Next(dt);
            float tone = 0;
            if (m > 0) tone = 0.26f * m * Wave(motorPhase, motorHz + 8.0f * m, dt);
            if (b > 0) {
                if ((nextDrift -= dt) <= 0) {
                    nextDrift = 0.10f + 0.14f * Random(driftSeed);
                    driftTarget = 4.0f * Random(driftSeed) - 2.0f;
                }
                drift += (driftTarget - drift) * (dt / (0.050f + dt));
                tone += 0.18f * b * (1.0f - 0.90f * m) * Wave(bassPhase, bassHz + drift, dt);
            }
            // The stronger carrier leaves less headroom for incidental rain.
            return tone + 0.12f * (1.0f - 0.85f * std::max(b, m)) * Rain(dt, rain);
        }
    };

    // A single retained oscillator per cue family. Even a stuck repeat key
    // merely changes its amplitude target instead of accumulating impulses.
    struct Cue {
        float duration = 0, age = 0, phase = 0;
        float startHz = 0, endHz = 0, targetL = 0, targetR = 0;
        float left = 0, right = 0, attack = 0.003f;
        float release = 0.004f;
        void Begin(float period, float from, float to, float l, float r, float attackSeconds,
                   float releaseSeconds = 0.004f) {
            duration = period;
            age = 0;
            startHz = from;
            endHz = to;
            targetL = l;
            targetR = r;
            release = releaseSeconds;
            attack = attackSeconds;
        }
        bool Active() const { return age < duration || left > 0 || right > 0; }
        void Mix(float dt, float& l, float& r) {
            if (!Active()) return;
            const float t = std::min(1.0f, age / duration);
            const float envelope = (1.0f - t) * (1.0f - t);
            Follow(left, targetL * envelope, dt, attack, release);
            Follow(right, targetR * envelope, dt, attack, release);
            const float signal = Wave(phase, startHz + (endHz - startHz) * t, dt);
            l += signal * left;
            r += signal * right;
            age += dt;
        }
    };

    Grip left_{0xA4235F91u, 0xB21531CDu, 0.003f};
    Grip right_{0x574C89B1u, 0x2F81AB93u, 0.015f};
    Level rain_;
    Cue menu_, foot_, action_;
    float backgroundGain_ = 1.0f;
    bool busy_ = false;

public:
    void SetAmbient(float left, float right) {
        left_.motor.Set(left);
        right_.motor.Set(right);
        busy_ = busy_ || left_.motor.Active() || right_.motor.Active();
    }

    void SetEnvironment(float lowLeft, float lowRight, float rain) {
        left_.bass.Set(lowLeft);
        right_.bass.Set(lowRight);
        rain_.Set(rain);
        busy_ = busy_ || left_.bass.Active() || right_.bass.Active() || rain_.Active();
    }

    void Trigger(const GameEvent& event, float scale) {
        const float s = Unit(scale);
        if (s == 0) return;
        using enum GameEventType;
        switch (event.type) {
            // A single defined edge and a short release, even on confirm.
            case MenuNavigate: menu_.Begin(.019f, 204, 152, .26f*s, .26f*s, .0007f, .0013f); break;
            case MenuConfirm: menu_.Begin(.032f, 158, 218, .26f*s, .30f*s, .0008f, .0016f); break;
            case MenuBack: menu_.Begin(.029f, 174, 98, .27f*s, .21f*s, .0009f, .0016f); break;
            case Interaction: {
                // Each action occupies the same voice. No stacked pickup tones.
                struct Shape { float ms, from, to, left, right, attackMs; };
                static constexpr Shape shapes[] = {
                    { 36, 160,  84, .19f,.23f, 1.3f}, // use
                    { 52, 116,  54, .24f,.22f, 2.5f}, // container
                    { 27, 160, 190, .16f,.19f, 1.1f}, // pickup
                    { 25, 220, 165, .15f,.23f,  .8f}, // coins
                    {110,  54,  88, .22f,.22f,12.0f}, // health
                    { 94,  76, 152, .24f,.07f, 8.0f}, // salts
                    { 37, 174,  92, .07f,.25f, 1.2f}, // ammunition
                    { 57, 124,  65, .08f,.26f, 2.0f}, // weapon
                    { 75,  86, 158, .23f,.06f, 5.0f}, // vigor
                    { 18, 184, 218, .04f,.15f,  .9f}, // zoom in
                    { 17, 182, 127, .03f,.12f,  .9f}, // zoom out
                    { 42,  62, 106, .14f,.14f, 4.0f}, // jump
                    { 46,  92,  55, .11f,.11f, 5.0f}, // crouch
                    { 39,  60,  92, .09f,.09f, 4.0f}, // stand
                    { 61, 144,  68, .24f,.26f, 1.7f}, // rail transfer
                    { 52,  72, 142, .19f,.22f, 2.0f}, // rail reversal
                    { 86, 106, 178, .15f,.15f, 6.0f}, // shield full
                };
                static_assert(sizeof(shapes)/sizeof(shapes[0]) == static_cast<int>(InteractionKind::Count));
                if (event.intParam < 0 || event.intParam >= static_cast<int>(InteractionKind::Count)) return;
                const auto& a = shapes[event.intParam];
                action_.Begin(a.ms * .001f, a.from, a.to, a.left*s, a.right*s, a.attackMs * .001f);
                break;
            }
            case Footstep: {
                const float strength = Unit(event.param1);
                const float level = 0.23f * s * strength;
                if (level == 0) return;
                const bool right = event.intParam == 1;
                const float other = (0.38f - 0.10f * strength) * level;
                foot_.Begin(0.091f, 64 + 20 * strength, 44 + 2 * strength,
                            right ? other : level, right ? level : other,
                            0.011f - 0.007f * strength);
                break;
            }
            default: return;
        }
        busy_ = true;
    }

    void Mix(float dt, float& l, float& r) {
        if (!busy_) return;
        const float rain = rain_.Next(dt);
        float envL = left_.Next(dt, 49, 44, rain);
        float envR = right_.Next(dt, 72, 51, rain);
        foot_.Mix(dt, envL, envR);
        action_.Mix(dt, envL, envR);
        // Only attenuate the added texture under an existing gameplay effect.
        const float target = std::max(std::fabs(l), std::fabs(r)) > 0.02f ? 0.12f : 1.0f;
        Follow(backgroundGain_, target, dt, 0.085f, 0.003f);
        l += envL * backgroundGain_;
        r += envR * backgroundGain_;
        menu_.Mix(dt, l, r);
        busy_ = left_.motor.Active() || right_.motor.Active() ||
                left_.bass.Active() || right_.bass.Active() ||
                rain_.Active() || menu_.Active() || foot_.Active() || action_.Active();
        if (!busy_) backgroundGain_ = 1.0f;
    }
};

} // namespace bsi_ds::audio
