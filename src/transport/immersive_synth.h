#pragma once

#include "common/config.h"
#include "common/game_state.h"
#include "transport/sustain.h"

#include <algorithm>
#include <array>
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
        case JumpTakeoff:
            return cfg.enableFootsteps
                ? level(true, cfg.footstepGain)
                : level(cfg.enableInteractions, cfg.interactionGain);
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
    static constexpr size_t kHaasSize = 256;
    static constexpr size_t kHaasMask = kHaasSize - 1;

    static float Unit(float x) {
        return std::isfinite(x) ? std::clamp(x, 0.0f, 1.0f) : 0.0f;
    }
    static float Wave(float& phase, float hz, float dt) {
        phase += kTau * hz * dt;
        if (phase >= kTau) phase -= kTau;
        return std::sin(phase);
    }
    static float Tone(float& phase, float hz, float dt) {
        phase += kTau*hz*dt;
        if (phase >= kTau) phase -= kTau;
        return Carrier(phase);
    }
    static float Random(uint32_t& seed) {
        seed ^= seed << 13;
        seed ^= seed >> 17;
        seed ^= seed << 5;
        return static_cast<float>(seed >> 8) * (1.0f / 16777216.0f);
    }
    static float SignedRandom(uint32_t& seed) {
        return Random(seed) * 2.0f - 1.0f;
    }
    static void Follow(float& value, float target, float dt, float attack, float release) {
        const float tau = target > value ? attack : release;
        value += (target - value) * (dt / (tau + dt));
        if (target == 0 && std::fabs(value) < 0.0001f) value = 0;
    }

    struct Level {
        float wanted = 0, value = 0, life = 0;
        void Set(float x) {
            wanted = Unit(x);
            life = wanted > 0 ? kTimeout : 0;
        }
        float Next(float dt, float attack = .018f) {
            if (!Active()) return 0;
            if (life > 0) life -= dt;
            if (life <= 0) wanted = 0;
            Follow(value, wanted, dt, attack, 0.008f);
            return value;
        }
        bool Active() const { return value > 0 || wanted > 0; }
    };

    struct DynamicLevel : Level {
        Detail edge;
        void Set(float x) {
            const bool fresh = !Active();
            Level::Set(x);
            if (fresh && wanted>0) edge.Begin();
            edge.Observe(wanted,.055f,.65f);
        }
        float Mix(float dt, float carrier, float& change) {
            change += carrier*edge.Next(dt);
            return carrier;
        }
    };
    struct Grip {
        DynamicLevel motor, bass;
        uint32_t driftSeed, dropSeed;
        float nextDrop;
        float motorPhase = 0, bassPhase = 0, pitch = 0, targetPitch = 0;
        float motorAge = 0, quiet = 0;
        void Rest(float seconds) {
            if (!motorAge) return;
            quiet += seconds;
            if (quiet > .16f) motorAge = std::max(0.f,motorAge-5.f*seconds);
        }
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
                dropPeriod = 0.015f + 0.018f * Random(dropSeed);
                dropHz = 114.0f + 84.0f * Random(dropSeed);
                dropStrength = 0.42f + 0.58f * Random(dropSeed);
                nextDrop = (0.006f + 0.028f * Random(dropSeed)) / (0.4f + level);
            }
            const float window = std::sin(0.5f * kTau * dropAge / dropPeriod);
            const float sample = std::sin(kTau * dropHz * dropAge) * window * window;
            dropAge += dt;
            return level * dropStrength * sample;
        }

        float Motor(float dt, float hz, float& change) {
            const float m = motor.Next(dt);
            if (m <= 0) { Rest(dt); return 0; }
            // Unclassified sustained force feedback can hold for seconds.
            // Preserve its onset, then let a flat bed recede independently
            // of new world detail or recoil. Do not renew on stream writes.
            quiet = 0;
            motorAge = std::min(9.f,motorAge+dt);
            const float x = std::clamp((motorAge-1.15f)/6.4f,0.f,1.f);
            const float settle = 1.f-.96f*x*x*(3.f-2.f*x);
            const float edge = motor.edge.Next(dt);
            pitch += (targetPitch-pitch)*std::min(1.f,dt*90.f);
            const float sample = .26f*m*Tone(motorPhase,hz+8.f*m+pitch,dt);
            change += sample*edge;
            return sample*(settle+(1.f-settle)*edge);
        }
        float Next(float dt, float motorHz, float bassHz, float rain, float& transient, float& change) {
            float tone = Motor(dt,motorHz,change);
            const float m = motor.value;
            const float b = bass.Next(dt);
            if (b > 0) {
                if ((nextDrift -= dt) <= 0) {
                    nextDrift = 0.10f + 0.14f * Random(driftSeed);
                    driftTarget = 4.0f * Random(driftSeed) - 2.0f;
                }
                drift += (driftTarget - drift) * (dt / (0.050f + dt));
                tone += bass.Mix(dt,.18f*b*(1.f-.90f*m)*Tone(bassPhase,bassHz+drift,dt),change);
            }
            // The stronger carrier leaves less headroom for incidental rain.
            if (rain>0 || dropPeriod>0)
                transient += 0.12f * (1.0f - 0.85f * std::max(b, m)) * Rain(dt, rain);
            return tone;
        }
    };

    // Single retained oscillator per cue family with optional second micro-tap.
    struct Cue {
        float duration = 0, age = 0, phase = 0;
        float startHz = 0, endHz = 0, targetL = 0, targetR = 0;
        float left = 0, right = 0, attack = 0.003f, release = 0.004f;

        // Optional Stage 2 tap (coins clink, container lid, rail clamp, shield chime)
        float tap2Delay = 0, tap2Dur = 0, tap2From = 0, tap2To = 0;
        float tap2L = 0, tap2R = 0, tap2Phase = 0;

        void Begin(float period, float from, float to, float l, float r, float attackSeconds,
                   float releaseSeconds = 0.004f,
                   float t2Delay = 0, float t2Dur = 0, float t2From = 0, float t2To = 0,
                   float t2L = 0, float t2R = 0) {
            duration = period;
            age = 0;
            startHz = from;
            endHz = to;
            targetL = l;
            targetR = r;
            release = releaseSeconds;
            attack = attackSeconds;
            tap2Delay = t2Delay;
            tap2Dur = t2Dur;
            tap2From = t2From;
            tap2To = t2To;
            tap2L = t2L;
            tap2R = t2R;
            tap2Phase = 0;
        }
        bool Active() const {
            const float endTime = std::max(duration, tap2Dur > 0 ? (tap2Delay + tap2Dur) : 0.0f);
            return age < endTime || left > 0 || right > 0;
        }
        void Mix(float dt, float& l, float& r) {
            if (!Active()) return;
            const float t = duration > 0 ? std::min(1.0f, age / duration) : 1.0f;
            const float envelope = (age < duration) ? ((1.0f - t) * (1.0f - t)) : 0.0f;
            Follow(left, targetL * envelope, dt, attack, release);
            Follow(right, targetR * envelope, dt, attack, release);
            const float signal = Wave(phase, startHz + (endHz - startHz) * t, dt);
            l += signal * left;
            r += signal * right;

            if (tap2Dur > 0 && age >= tap2Delay && age < tap2Delay + tap2Dur) {
                const float u = (age - tap2Delay) / tap2Dur;
                const float env2 = std::sin(std::min(1.0f, u * 6.0f) * 1.5707963f) * (1.0f - u) * (1.0f - u);
                const float sig2 = Wave(tap2Phase, tap2From + (tap2To - tap2From) * u, dt) * env2;
                l += sig2 * tap2L;
                r += sig2 * tap2R;
            }
            age += dt;
        }
    };

    // Three-layer surface-aware footstep synthesizer:
    //   1) Shoe-sole contact transient (1.4 ms attack, 100-180 Hz)
    //   2) Delayed body-weight settle (+2.5 ms, 42-86 Hz)
    //   3) Surface modal resonance + 300 Hz 2-pole filtered texture grit
    //   + 3.0 ms contralateral Haas conduction delay for authentic left/right feel.
    struct FootstepCue {
        bool active = false;
        bool rightFoot = false;
        float age = 0, totalDur = 0;
        float level = 0, contraRatio = 0.24f;
        float contactDur = 0.014f, contactAttack = 0.0014f, contactHz = 142.0f, contactAmp = 0.58f;
        float weightDelay = 0.0025f, weightDur = 0.076f, weightStartHz = 66.0f, weightEndHz = 40.0f, weightAmp = 0.72f;
        float modalDelay = 0.001f, modalDur = 0.028f, modalHz = 168.0f, modalHz2 = 0.0f, modalAmp = 0.14f;
        float gritDur = 0.032f, gritAmp = 0.06f, gritCutoffHz = 300.0f;

        float contactPhase = 0, weightPhase = 0, modalPhase = 0, modalPhase2 = 0;
        float lp1 = 0, lp2 = 0; // cascaded 2-pole LPF (~300 Hz) for clean surface grit
        uint32_t gritSeed = 0x51A7E29Du;
        uint32_t varySeed = 0x9E3779B9u;
        uint32_t stepCount = 0;

        // 3.0 ms contralateral conduction delay buffer
        std::array<float, kHaasSize> delayBuf{};
        size_t delayIdx = 0;
        size_t delayDrainLeft = 0;

        void Begin(float strength, bool isRight, SurfaceMaterial surface, bool crouched, float scale) {
            const float s = Unit(scale);
            const float st = Unit(strength);
            if (s <= 0.0f || st <= 0.0f) return;

            // Step 0 uses exact 1.0x factors for deterministic left/right mirror symmetry;
            // subsequent steps add subtle organic +-3.5% pitch and +-3% amplitude micro-variation.
            float pitchVar = 1.0f;
            float ampVar = 1.0f;
            if (stepCount > 0) {
                pitchVar = 0.965f + 0.070f * Random(varySeed);
                ampVar = 0.970f + 0.060f * Random(varySeed);
            }
            ++stepCount;
            gritSeed = 0x51A7E29Du ^ (stepCount * 0x9E3779B1u);

            const float crouchGain = crouched ? 0.58f : 1.0f;
            const float crouchPitch = crouched ? 0.86f : 1.0f;

            // Base defaults (Stone / Default)
            float surfGain = 1.00f;
            contactHz = (132.0f + 34.0f * st) * crouchPitch;
            contactDur = 0.013f + 0.003f * st;
            contactAttack = crouched ? 0.0026f : 0.0014f;
            contactAmp = (0.62f + 0.22f * st) * (crouched ? 0.72f : 1.0f);

            weightDelay = 0.0025f;
            weightDur = 0.064f + 0.020f * st;
            weightStartHz = 56.0f + 24.0f * st;
            weightEndHz = 36.0f + 8.0f * st;
            weightAmp = 0.68f + 0.16f * st;

            modalDelay = 0.0010f;
            modalDur = 0.022f;
            modalHz = 168.0f;
            modalHz2 = 0.0f;
            modalAmp = 0.12f;

            gritDur = 0.024f;
            gritAmp = 0.05f;
            gritCutoffHz = 300.0f;

            switch (surface) {
                case SurfaceMaterial::Ceramic:
                    contactHz = (188.f+30.f*st)*crouchPitch;
                    contactDur = .010f;
                    contactAmp *= 1.08f;
                    weightAmp *= .88f;
                    modalDur = .026f;
                    modalHz = 218.f;
                    modalHz2 = 278.f;
                    modalAmp = .20f;
                    gritAmp = .015f;
                    break;
                case SurfaceMaterial::Brick:
                    contactHz = (121.f+34.f*st)*crouchPitch;
                    contactDur = .016f;
                    modalHz = 136.f;
                    modalAmp = .10f;
                    weightDur *= .92f;
                    gritCutoffHz = 242.f;
                    gritDur = .038f;
                    gritAmp = .17f;
                    break;
                case SurfaceMaterial::HollowWood:
                    contactHz = (111.f+26.f*st)*crouchPitch;
                    weightStartHz = 58.f+12.f*st;
                    weightEndHz = 36.f;
                    weightAmp *= .90f;
                    modalDelay = .006f;
                    modalDur = .076f;
                    modalHz = 82.f;
                    modalHz2 = 135.f;
                    modalAmp = .36f;
                    gritAmp = .035f;
                    break;
                case SurfaceMaterial::HollowMetal:
                    contactHz = (165.f+36.f*st)*crouchPitch;
                    modalDelay = .003f;
                    modalDur = .064f;
                    modalHz = 128.f;
                    modalHz2 = 258.f;
                    modalAmp = .40f;
                    weightAmp *= .92f;
                    gritAmp = .04f;
                    break;
                case SurfaceMaterial::Wood:
                    surfGain = 1.04f;
                    contactHz = (118.0f + 28.0f * st) * crouchPitch;
                    weightStartHz = 54.0f + 18.0f * st;
                    weightEndHz = 36.0f + 6.0f * st;
                    modalDur = 0.042f;
                    modalHz = 96.0f;
                    modalHz2 = 148.0f;
                    modalAmp = 0.28f;
                    gritAmp = 0.03f;
                    break;
                case SurfaceMaterial::Metal:
                    surfGain = 1.08f;
                    contactHz = (164.0f + 32.0f * st) * crouchPitch;
                    contactAmp = (0.62f + 0.22f * st) * (crouched ? 0.75f : 1.0f);
                    modalDur = 0.036f;
                    modalHz = 238.0f;
                    modalHz2 = 308.0f;
                    modalAmp = 0.30f;
                    gritAmp = 0.05f;
                    break;
                case SurfaceMaterial::Carpet:
                    surfGain = 0.78f;
                    contactHz = (92.0f + 18.0f * st) * crouchPitch;
                    contactAttack = 0.0032f;
                    contactAmp = 0.28f;
                    weightStartHz = 50.0f + 14.0f * st;
                    weightEndHz = 34.0f;
                    modalAmp = 0.0f;
                    gritAmp = 0.02f;
                    break;
                case SurfaceMaterial::Dirt:
                    surfGain = 0.94f;
                    contactHz = (108.0f + 24.0f * st) * crouchPitch;
                    contactAmp = 0.42f;
                    modalDur = 0.026f;
                    modalHz = 122.0f;
                    modalAmp = 0.08f;
                    gritDur = 0.036f;
                    gritAmp = 0.22f;
                    gritCutoffHz = 270.0f;
                    break;
                case SurfaceMaterial::Grass:
                    surfGain = 0.84f;
                    contactHz = (98.0f + 20.0f * st) * crouchPitch;
                    contactAttack = 0.0024f;
                    contactAmp = 0.32f;
                    modalAmp = 0.04f;
                    gritDur = 0.034f;
                    gritAmp = 0.16f;
                    gritCutoffHz = 290.0f;
                    break;
                case SurfaceMaterial::Gravel:
                    surfGain = 1.02f;
                    contactHz = (144.0f + 28.0f * st) * crouchPitch;
                    modalDur = 0.032f;
                    modalHz = 192.0f;
                    modalHz2 = 258.0f;
                    modalAmp = 0.18f;
                    gritDur = 0.040f;
                    gritAmp = 0.28f;
                    gritCutoffHz = 315.0f;
                    break;
                case SurfaceMaterial::Water:
                    surfGain = 0.96f;
                    contactHz = (116.0f + 24.0f * st) * crouchPitch;
                    contactAmp = 0.38f;
                    weightStartHz = 48.0f + 16.0f * st;
                    weightEndHz = 34.0f;
                    modalDelay = 0.004f;
                    modalDur = 0.048f;
                    modalHz = 88.0f;
                    modalHz2 = 136.0f;
                    modalAmp = 0.24f;
                    gritDur = 0.044f;
                    gritAmp = 0.26f;
                    gritCutoffHz = 305.0f;
                    break;
                case SurfaceMaterial::Stairs:
                    surfGain = 1.06f;
                    contactHz = (152.0f + 30.0f * st) * crouchPitch;
                    weightStartHz = 64.0f + 22.0f * st;
                    weightEndHz = 42.0f;
                    modalDelay = 0.006f;
                    modalDur = 0.022f;
                    modalHz = 188.0f;
                    modalAmp = 0.22f;
                    gritAmp = 0.06f;
                    break;
                case SurfaceMaterial::Stone:
                case SurfaceMaterial::Default:
                default:
                    break;
            }

            contactHz *= pitchVar;
            weightStartHz *= pitchVar;
            modalHz *= pitchVar;
            modalHz2 *= pitchVar;

            // Perceptual dynamic scaling: ~4.6% walk / ~9.4% sprint at default Native Immersion (s~0.49)
            level = (0.024f + 0.166f * st) * s * surfGain * crouchGain * ampVar;
            contraRatio = 0.26f - 0.06f * st;
            rightFoot = isRight;
            age = 0.0f;
            totalDur = std::max(weightDelay + weightDur, std::max(modalDelay + modalDur, gritDur));
            contactPhase = weightPhase = modalPhase = modalPhase2 = 0.0f;
            lp1 = lp2 = 0.0f;
            delayDrainLeft = 160; // ensures 3ms Haas buffer drains cleanly to exact 0
            active = true;
        }

        bool Active() const { return active || delayDrainLeft > 0; }

        void Mix(float dt, float& l, float& r) {
            if (!Active()) return;
            const size_t delaySamples = std::clamp<size_t>(
                static_cast<size_t>(std::lround(0.003f / std::max(dt, 1e-6f))), 1, kHaasSize - 2);

            float sig = 0.0f;
            if (active && age < totalDur) {
                // Layer 1: Crisp shoe-sole contact impact
                if (age < contactDur) {
                    float env = 1.0f;
                    if (age < contactAttack) {
                        env = age / std::max(1e-5f, contactAttack);
                    } else {
                        const float u = (age - contactAttack) / std::max(1e-5f, contactDur - contactAttack);
                        env = (1.0f - u) * (1.0f - u);
                    }
                    sig += Wave(contactPhase, contactHz, dt) * contactAmp * env;
                }

                // Layer 2: Delayed body-weight settle (C0 continuous attack->decay, zero step click!)
                if (age >= weightDelay && age < weightDelay + weightDur) {
                    const float wa = age - weightDelay;
                    const float wu = wa / weightDur;
                    float env = 1.0f;
                    if (wa < 0.0035f) {
                        env = wa / 0.0035f;
                    } else {
                        const float dw = std::clamp((wa - 0.0035f) / std::max(0.001f, weightDur - 0.0035f), 0.0f, 1.0f);
                        env = (1.0f - dw) * (1.0f - dw) * std::exp(-2.2f * dw);
                    }
                    const float wHz = weightStartHz + (weightEndHz - weightStartHz) * wu;
                    sig += Wave(weightPhase, wHz, dt) * weightAmp * env;
                }

                // Layer 3a: Modal surface resonance
                if (modalAmp > 0.0f && age >= modalDelay && age < modalDelay + modalDur) {
                    const float ma = age - modalDelay;
                    const float mu = ma / modalDur;
                    const float env = (ma < 0.002f ? (ma / 0.002f) : 1.0f) * (1.0f - mu) * (1.0f - mu);
                    float mSig = Wave(modalPhase, modalHz, dt);
                    if (modalHz2 > 0.0f) mSig = 0.65f * mSig + 0.35f * Wave(modalPhase2, modalHz2, dt);
                    sig += mSig * modalAmp * env;
                }

                // Layer 3b: 2-pole low-passed surface grit (~270-315 Hz)
                if (gritAmp > 0.0f && age < gritDur) {
                    const float gu = age / gritDur;
                    const float env = (age < 0.002f ? (age / 0.002f) : 1.0f) * (1.0f - gu) * (1.0f - gu);
                    const float a = std::clamp(kTau * gritCutoffHz * dt, 0.005f, 0.25f);
                    lp1 += a * (SignedRandom(gritSeed) - lp1);
                    lp2 += a * (lp1 - lp2);
                    sig += (lp2 * 3.0f) * gritAmp * env;
                }

                age += dt;
                if (age >= totalDur) {
                    active = false;
                    delayDrainLeft = delaySamples + 4;
                }
            } else if (delayDrainLeft > 0) {
                --delayDrainLeft;
            }

            const float primary = sig * level;
            const size_t writeIdx = (delayIdx + delaySamples) & kHaasMask;
            delayBuf[writeIdx] += primary * contraRatio;
            const float delayedContra = delayBuf[delayIdx];
            delayBuf[delayIdx] = 0.0f;
            delayIdx = (delayIdx + 1) & kHaasMask;

            if (rightFoot) {
                r += primary;
                l += delayedContra;
            } else {
                l += primary;
                r += delayedContra;
            }
        }
    };

    Grip left_{0xA4235F91u, 0xB21531CDu, 0.003f};
    Grip right_{0x574C89B1u, 0x2F81AB93u, 0.015f};
    Level rain_;
    struct SceneGrip {
        DynamicLevel air, machine;
        Level contact;
        struct Accent {
            Level gain;
            float phase = 0, hz = 100;
            bool result = false;
            void Set(float level, float frequency, bool isResult) {
                gain.Set(level);
                if (gain.wanted > 0) result = isResult;
                if (std::isfinite(frequency) && frequency > 0) hz = std::clamp(frequency, 30.f, 260.f);
            }
        } accents[4];
        float enginePhase = 0, engineHz = 47;
        float drift = 0, carrier = 0, impulse = 0, hz = 0;
        bool Active() const {
            return air.Active() || contact.Active() || machine.Active() || accents[0].gain.Active() ||
                   accents[1].gain.Active() || accents[2].gain.Active() || accents[3].gain.Active();
        }
        float Next(float dt, float base, float& transient, float& result, float& change) {
            if (!Active()) return 0;
            float sample = 0;
            const float wind = air.Next(dt), impact = contact.Next(dt,.004f);
            if (wind > 0) {
                const float gust = Tone(drift, 1.2f + .01f * base, dt);
                sample = air.Mix(dt,.11f*wind*(.8f+.2f*gust)*Tone(carrier,base+7.f*gust,dt),change);
            }
            if (impact > 0) transient += .34f * impact * Wave(impulse, hz, dt);
            const float motor = machine.Next(dt);
            if (motor > 0) sample += machine.Mix(dt,.20f*motor*Tone(enginePhase,engineHz,dt),change);
            for (auto& a : accents) if (a.gain.Active()) {
                const float env = a.gain.Next(dt, a.result ? .0028f : .012f);
                (a.result ? result : transient) += .46f * env * Wave(a.phase, a.hz, dt);
            }
            return sample;
        }
    } worldL_, worldR_;
    Cue menu_, action_;
    FootstepCue foot_;

    // Per-hand smoothed sidechain ducking envelopes (Bus 55 locomotion vs Bus 20 ambient)
    float locoGainL_ = 1.0f, locoGainR_ = 1.0f;
    float ambGainL_ = 1.0f, ambGainR_ = 1.0f;
    bool busy_ = false;

public:
    bool Busy() const { return busy_; }
    void RestMotors(float seconds) { left_.Rest(seconds); right_.Rest(seconds); }
    void SetScene(const SceneTexture& scene) {
        left_.targetPitch=right_.targetPitch=std::isfinite(scene.nativePitch) ?
            std::clamp(scene.nativePitch,-8.f,22.f) : 0.f;
        worldL_.air.Set(scene.windLeft);
        worldR_.air.Set(scene.windRight);
        worldL_.contact.Set(scene.impactLeft);
        worldR_.contact.Set(scene.impactRight);
        const float pan = std::isfinite(scene.machinePan) ? std::clamp(scene.machinePan,-1.f,1.f) : 0;
        worldL_.machine.Set(scene.machine*(1.f-.34f*std::max(0.f,pan)));
        worldR_.machine.Set(scene.machine*(1.f+.34f*std::min(0.f,pan)));
        worldL_.accents[0].Set(scene.cueLeft,scene.cueHz,scene.cueResult);
        worldR_.accents[0].Set(scene.cueRight,scene.cueHz,scene.cueResult);
        for (unsigned i = 0; i < std::size(scene.additional); ++i) {
            const auto& more = scene.additional[i];
            worldL_.accents[i+1].Set(more.left, more.hz,more.result);
            worldR_.accents[i+1].Set(more.right, more.hz,more.result);
        }
        if (std::isfinite(scene.machineHz) && scene.machineHz > 0)
            worldL_.engineHz = worldR_.engineHz = std::clamp(scene.machineHz, 30.f, 100.f);
        if (std::isfinite(scene.impactHz) && scene.impactHz > 0)
            worldL_.hz = worldR_.hz = std::clamp(scene.impactHz, 30.f, 260.f);
        busy_ = busy_ || worldL_.Active() || worldR_.Active();
    }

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
                // Distinct tactile signatures for all 17 interactions, including 2-stage mechanical taps.
                struct Shape {
                    float ms, from, to, left, right, attackMs;
                    float t2DelayMs, t2DurMs, t2From, t2To, t2L, t2R;
                };
                static constexpr Shape shapes[] = {
                    { 34, 162,  86, .19f,.23f, 1.2f,  0,  0,   0,   0,   0,   0}, // use
                    { 46, 122,  58, .22f,.20f, 2.0f, 24, 34,  94,  52, .16f,.18f}, // container (latch + lid)
                    { 26, 164, 196, .16f,.19f, 1.0f,  0,  0,   0,   0,   0,   0}, // pickup
                    { 18, 232, 178, .13f,.21f,  .7f, 16, 18, 268, 212, .11f,.19f}, // coins (double clink)
                    { 58,  54,  86, .20f,.20f, 8.0f, 44, 58,  66,  98, .18f,.18f}, // health (warm double pulse)
                    { 88,  78, 162, .25f,.06f, 6.0f,  0,  0,   0,   0,   0,   0}, // salts (left grip surge)
                    { 34, 176,  94, .06f,.25f, 1.1f,  0,  0,   0,   0,   0,   0}, // ammunition (right grip snap)
                    { 54, 126,  66, .08f,.26f, 1.8f,  0,  0,   0,   0,   0,   0}, // weapon
                    { 72,  88, 166, .24f,.06f, 4.5f,  0,  0,   0,   0,   0,   0}, // vigor
                    { 17, 186, 222, .04f,.15f,  .8f,  0,  0,   0,   0,   0,   0}, // zoom in
                    { 16, 184, 126, .03f,.12f,  .8f,  0,  0,   0,   0,   0,   0}, // zoom out
                    { 40,  60, 112, .15f,.15f, 3.2f,  0,  0,   0,   0,   0,   0}, // jump
                    { 44,  94,  54, .11f,.11f, 4.5f,  0,  0,   0,   0,   0,   0}, // crouch
                    { 38,  60,  94, .09f,.09f, 3.8f,  0,  0,   0,   0,   0,   0}, // stand
                    { 34, 172,  96, .18f,.20f, 1.4f, 22, 42, 148,  66, .22f,.25f}, // rail transfer (pop + clamp)
                    { 50,  72, 146, .19f,.22f, 1.8f,  0,  0,   0,   0,   0,   0}, // rail reversal
                    { 44, 108, 168, .15f,.15f, 4.0f, 28, 48, 152, 214, .16f,.16f}, // shield full (dual chime)
                };
                static_assert(sizeof(shapes)/sizeof(shapes[0]) == static_cast<int>(InteractionKind::Count));
                if (event.intParam < 0 || event.intParam >= static_cast<int>(InteractionKind::Count)) return;
                const auto& a = shapes[event.intParam];
                action_.Begin(a.ms * .001f, a.from, a.to, a.left*s, a.right*s, a.attackMs * .001f, 0.004f,
                              a.t2DelayMs * .001f, a.t2DurMs * .001f, a.t2From, a.t2To, a.t2L*s, a.t2R*s);
                break;
            }
            case Footstep: {
                foot_.Begin(event.param1, event.intParam == 1, event.surface, event.param3 > 0.5f, s);
                break;
            }
            case JumpTakeoff: {
                // Dedicated upward launch feel that never gets silenced by pickup interactions
                const float j = 0.20f * s * std::clamp(event.param1 > 0.0f ? event.param1 : 1.0f, 0.4f, 1.0f);
                action_.Begin(0.044f, 58.0f, 118.0f, j, j, 0.0025f, 0.004f);
                break;
            }
            default: return;
        }
        busy_ = true;
    }

    // Legacy 2-arg signature preserved for offline feedback-rejection tests.
    void Mix(float dt, float& l, float& r) {
        const float envL = std::fabs(l);
        const float envR = std::fabs(r);
        MixWithBusSidechain(dt, l, r, envL, envR, 0.0f, 0.0f);
    }

    // Per-hand smoothed sidechain ducking:
    //   - Primary/Secondary combat on one grip ducks that grip's locomotion to ~0.30 and ambient to ~0.14,
    //     while leaving the opposite grip's locomotion crisp (~0.80+)!
    //   - Continuous textures (Sky-Line / Vigor hold) gently duck ambient to 0.45, NEVER locomotion.
    void MixWithBusSidechain(float dt, float& l, float& r,
                             float combatEnvL, float combatEnvR,
                             float contEnvL, float contEnvR) {
        float menuL = 0, menuR = 0;
        Background bed{};
        MixSplit(dt, l, r, menuL, menuR, combatEnvL, combatEnvR, contEnvL, contEnvR,bed);
        l += menuL + bed.left;
        r += menuR + bed.right;
    }

    struct Background {
        float left = 0, right = 0, restoreL = 0, restoreR = 0;
    };
    // Evaluated once per audio block. Controls cannot change inside a
    // render call. Only bypass sidechain processing at exactly unity.
    bool MotorsOnly() const {
        return busy_ && !worldL_.Active() && !worldR_.Active() && !left_.bass.Active() &&
               !right_.bass.Active() && !rain_.Active() && !menu_.Active() &&
               !foot_.Active() && !action_.Active() && locoGainL_==1 && locoGainR_==1 &&
               ambGainL_==1 && ambGainR_==1;
    }
    void MixMotors(float dt, Background& bed) {
        if (!busy_) { RestMotors(dt); return; }
        bed.left = left_.Motor(dt,49,bed.restoreL);
        bed.right = right_.Motor(dt,72,bed.restoreR);
        busy_ = left_.motor.Active() || right_.motor.Active();
    }
    // Separate menu mixing helper so main synth can run DC blocker strictly on tactile buses
    // while keeping menu cues crisp and bit-exact silent after their stop window.
    void MixSplit(float dt, float& tactileL, float& tactileR, float& menuL, float& menuR,
                  float combatEnvL, float combatEnvR, float contEnvL, float contEnvR, Background& bed) {
        if (!busy_) { RestMotors(dt); return; }
        const float rain = rain_.Next(dt);
        // Identified world effects have their own envelopes. Battle attenuates
        // each hand below without cutting unrelated sources for 260 ms.
        float transientL = 0, transientR = 0, resultL = 0, resultR = 0;
        bed.left = left_.Next(dt,49,44,rain,transientL,bed.restoreL);
        bed.right = right_.Next(dt,72,51,rain,transientR,bed.restoreR);
        bed.left += worldL_.Next(dt,55.f,transientL,resultL,bed.restoreL);
        bed.right += worldR_.Next(dt,64.f,transientR,resultR,bed.restoreR);

        float locoL = 0.0f, locoR = 0.0f;
        foot_.Mix(dt, locoL, locoR);
        action_.Mix(dt, locoL, locoR);

        const float cL = std::clamp(combatEnvL * 2.2f, 0.0f, 1.0f);
        const float cR = std::clamp(combatEnvR * 2.2f, 0.0f, 1.0f);
        const float kL = std::clamp(contEnvL * 2.5f, 0.0f, 1.0f);
        const float kR = std::clamp(contEnvR * 2.5f, 0.0f, 1.0f);

        const float targetLocoL = 1.0f - 0.70f * cL;
        const float targetLocoR = 1.0f - 0.70f * cR;
        const float targetAmbL = (1.0f - 0.86f * cL) * (1.0f - 0.55f * kL);
        const float targetAmbR = (1.0f - 0.86f * cR) * (1.0f - 0.55f * kR);

        Follow(locoGainL_, targetLocoL, dt, 0.045f, 0.002f);
        Follow(locoGainR_, targetLocoR, dt, 0.045f, 0.002f);
        Follow(ambGainL_, targetAmbL, dt, 0.055f, 0.002f);
        Follow(ambGainR_, targetAmbR, dt, 0.055f, 0.002f);

        bed.left *= ambGainL_;
        bed.right *= ambGainR_;
        bed.restoreL *= ambGainL_;
        bed.restoreR *= ambGainR_;
        // Target, lock and catch results are short, already bounded cues.
        // Preserve most of the confirmation even under a simultaneous shot.
        tactileL += transientL*ambGainL_ + locoL*locoGainL_ + resultL*(.78f+.22f*ambGainL_);
        tactileR += transientR*ambGainR_ + locoR*locoGainR_ + resultR*(.78f+.22f*ambGainR_);

        menu_.Mix(dt, menuL, menuR);

        busy_ = worldL_.Active() || worldR_.Active() || left_.motor.Active() || right_.motor.Active() ||
                left_.bass.Active() || right_.bass.Active() ||
                rain_.Active() || menu_.Active() || foot_.Active() || action_.Active();
        if (!busy_) {
            locoGainL_ = locoGainR_ = 1.0f;
            ambGainL_ = ambGainR_ = 1.0f;
        }
    }
};

} // namespace bsi_ds::audio
