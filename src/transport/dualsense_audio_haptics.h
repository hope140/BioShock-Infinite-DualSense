#pragma once

#include "common/config.h"
#include "common/game_state.h"
#include "transport/audio_health.h"
#include "transport/audio_latency.h"
#include "transport/immersive_synth.h"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace bsi_ds {

// Relative mixing priorities, independent of the physical output channels.
enum class HapticBus : uint8_t {
    Ambient = 20,
    Continuous = 40,
    Locomotion = 55,
    Mechanical = 70,
    SecondaryCombat = 85,
    PrimaryCombat = 90,
    Critical = 100,
};

// Pure deterministic polyphonic voice-coil DSP synthesizer (48 kHz stereo Left/Right grip
// + optional opt-in ch0/ch1 controller speaker accents).
// Zero Win32/WASAPI coupling so every waveform, envelope, stereo separation, biquad filter,
// and 8-bus polyphonic mix is 100% unit-testable offline.
struct HapticSynthVoice {
    bool active = false;
    HapticBus bus = HapticBus::PrimaryCombat;
    bool isWeaponVoice = false;

    float elapsedSec = 0.0f;
    float durationSec = 0.08f;
    float attackSec = 0.004f;
    float decayExp = 3.5f;

    float freqStartHz = 120.0f;
    float freqEndHz = 60.0f;
    float phase = 0.0f;

    // Optional secondary harmonic / transient click layer (e.g. firing pin snap, shield crack)
    float clickFreqHz = 0.0f;
    float clickDurationSec = 0.0f;
    float clickAmp = 0.0f;
    float clickPhase = 0.0f;

    // Optional Stage 2 delayed mechanical/aftershock layer (slide return, rocket thrust, rear double-beat)
    float stage2DelaySec = 0.0f;
    float stage2DurationSec = 0.0f;
    float stage2FreqStartHz = 0.0f;
    float stage2FreqEndHz = 0.0f;
    float stage2Amp = 0.0f;
    float stage2Phase = 0.0f;

    // Optional 2nd-order Butterworth LPF filtered noise layer (strictly band-limited <= 340 Hz)
    float noiseAmp = 0.0f;
    float noiseCutoffHz = 320.0f;
    float noiseLpAlpha = 0.25f; // legacy field retained for struct compatibility
    float noiseLpState = 0.0f;
    float bqX1 = 0.0f, bqX2 = 0.0f, bqY1 = 0.0f, bqY2 = 0.0f;
    float bqB0 = 0.0f, bqB1 = 0.0f, bqB2 = 0.0f, bqA1 = 0.0f, bqA2 = 0.0f;
    float bqSampleRate = 0.0f;

    // Independent Left / Right DualSense grip gains (0.0 .. 1.0)
    float leftGain = 0.0f;
    float rightGain = 0.0f;

    // Optional Haas cross-grip propagation delay (0..8 ms) applied to the weaker grip
    float contraDelayMs = 0.0f;
    bool delayLeftGrip = false;

    // Optional smooth voice fade-out (3 ms stealing / 10 ms weapon-switch clear)
    float fadeOutSec = 0.0f;
    float fadeOutElapsed = 0.0f;
};

struct SpeakerAccentVoice {
    bool active = false;
    float elapsedSec = 0.0f;
    float durationSec = 0.0f;
    float freqStartHz = 0.0f;
    float freqEndHz = 0.0f;
    float amp = 0.0f;
    float phase = 0.0f;
};

class DualSenseHapticSynth {
public:
    static constexpr int kMaxVoices = 24;
    static constexpr int kMaxSpeakerVoices = 4;

    void Reset();

    // Smooth 12 ms fade-out before resetting (zero pop on pause / mode change).
    void BeginSoftSilence();

    // Smoothly fades active weapon recoil tails (~10 ms) when switching guns.
    void FadeWeaponVoices();

    // Opt-in DualSense built-in USB speaker accents (ch0/ch1). Strictly 0.0f when disabled.
    void SetSpeakerOptions(bool enabled, int gainPercent);

    // Adds a single synthesized voice (smart bus-priority voice stealing when full).
    void AddVoice(const HapticSynthVoice& voice);

    // Translates a rich gameplay event into bespoke multi-layer Left/Right grip HD voice(s).
    void TriggerEvent(const GameEvent& ev, float intensityScale);

    // Updates continuous background textures (Sky-Line rail roll, active vigor hold buzz, low-HP heartbeat).
    void UpdateContinuous(const GameStateSnapshot& st, float intensityScale, uint64_t nowMs);

    // Pre-scaled, normalized envelopes from the game process only. No audio samples enter this API.
    void SetEnvironment(float lowLeft, float lowRight, float rain);

    // Renders `frameCount` stereo grip samples into interleaved 4-channel float buffer:
    //   ch0 = Speaker L (strictly 0.0f unless opt-in controller speaker enabled)
    //   ch1 = Speaker R (strictly 0.0f unless opt-in controller speaker enabled)
    //   ch2 = Left Grip HD Voice-Coil (-1.0 .. +1.0)
    //   ch3 = Right Grip HD Voice-Coil (-1.0 .. +1.0)
    // Returns peak amplitude rendered (0.0 when completely silent).
    float Render4Ch(float* outInterleaved4Ch, size_t frameCount, float sampleRateHz);

    int ActiveVoiceCount() const;

private:
    static constexpr size_t kHaasSize = 512;
    static constexpr size_t kHaasMask = kHaasSize - 1;

    void StartFreshLayer();
    void SelectWeapon(WeaponCategory weapon, uint32_t generation);
    float NextNoise();
    void AddSpeakerAccent(float f0, float f1, float durSec, float amp);

    audio::ImmersiveSynth immersive_;

    std::array<HapticSynthVoice, kMaxVoices> voices_{};
    static_assert(kMaxVoices <= 32);
    uint32_t activeVoices_ = 0;
    size_t delayDrain_ = 0;
    std::array<SpeakerAccentVoice, kMaxSpeakerVoices> speakerVoices_{};
    uint32_t rngState_ = 0x13579BDFu;

    bool speakerEnabled_ = false;
    float speakerGain_ = 0.0f;

    // Cross-grip Haas propagation ring buffer (0..10 ms at 48 kHz)
    std::array<float, kHaasSize> haasL_{};
    std::array<float, kHaasSize> haasR_{};
    size_t haasIdx_ = 0;

    // Smoothed combat/continuous envelopes for per-hand sidechain ducking
    float combatEnvL_ = 0.0f;
    float combatEnvR_ = 0.0f;
    float contEnvL_ = 0.0f;
    float contEnvR_ = 0.0f;

    // Audio-thread-only sliding power windows. No heap or locks in Render4Ch.
    audio::Sustain leftBed_, rightBed_;
    audio::Detail speedChange_, brakeChange_, loadChange_, chargeChange_;

    // 20 Hz DC blocker states (applied strictly to tactile buses)
    float dcPrevInL_ = 0.0f, dcPrevOutL_ = 0.0f;
    float dcPrevInR_ = 0.0f, dcPrevOutR_ = 0.0f;

    // 12 ms soft-silence fade state
    bool softFadeActive_ = false;
    float softFadeGain_ = 1.0f;
    // On an interrupted fade only the last sample crosses the boundary.
    std::array<float, 3> lastSample_{}, bridgeSample_{};
    float bridgeRemaining_ = 0.0f;

    // Continuous Sky-Line & Vigor-hold phase/filter state
    float controlLease_ = 0;
    bool skylineActive_ = false;
    float skylineSpeedNorm_ = 0.0f;
    float skylineBrakeNorm_ = 0.0f;
    float railTurn_ = 0, railSlope_ = 0, railElectric_ = 0, railPan_ = 0;
    float skylinePhase1_ = 0.0f;
    float skylinePhase2_ = 0.0f;
    float skylineClickTimer_ = 0.0f;
    float skylineDistance_ = 0, travelSpeed_ = 0;
    unsigned jointIndex_ = 0;
    float skylineGain_ = 0.0f;
    float skylineEnvGain_ = 0.0f;

    bool vigorHoldActive_ = false;
    VigorCategory vigorHoldCat_ = VigorCategory::None;
    float vigorHoldCharge_ = 0.0f;
    float vigorHoldPhase_ = 0.0f;
    float vigorHoldModPhase_ = 0.0f;
    float vigorHoldGain_ = 0.0f;
    float vigorEnvGain_ = 0.0f;

    uint64_t lastHeartbeatMs_ = 0;
    uint64_t lowHealthSince_ = 0;
    uint64_t lastGameEventMs_ = 0;
    WeaponCategory lastSubmittedWeapon_ = WeaponCategory::None;
    uint32_t lastWeaponGeneration_ = 0;
};

namespace audio {
// Exchange a bounded set of events and the latest continuous state. The audio
// thread owns the synth. Never hold the producer lock while rendering samples.
class RenderCommands {
    GameEventQueue events_;
    GameStateSnapshot state_{};
    uint64_t timeMs_ = 0;
    float scale_ = 0, left_ = 0, right_ = 0, rain_ = 0;
    std::array<float, static_cast<size_t>(GameEventType::VigorTrapArmed) + 1> gains_{};
    int speakerGain_ = 0;
    bool speaker_ = false, update_ = false, reset_ = false, fade_ = false;

public:
    void Silence(bool fade) {
        events_.Clear();
        update_ = false;
        // A later mode change must not soften a pending device reset.
        fade_ = fade && (!reset_ || fade_);
        reset_ = true;
    }

    void Submit(const GameStateSnapshot& state, const std::vector<GameEvent>& events,
                const ModConfig& cfg, uint64_t now, float left, float right, float rain) {
        update_ = true;
        state_ = state;
        timeMs_ = now;
        scale_ = cfg.masterIntensity * cfg.hapticsIntensity;
        speaker_ = cfg.enableControllerSpeaker;
        speakerGain_ = cfg.controllerSpeakerGain;
        left_ = left;
        right_ = right;
        rain_ = rain;
        for (const auto& e : events) {
            const auto i = static_cast<size_t>(e.type);
            if (i >= gains_.size()) continue;
            gains_[i] = EventIntensity(e.type, cfg);
            auto event=e;
            event.submitMs=now;
            events_.Push(event);
        }
        if (!cfg.translateAmbientRumble || cfg.ambientHapticsGain <= 0 || scale_ <= 0)
            events_.Push({GameEventType::AmbientStop});
    }

    void Apply(DualSenseHapticSynth& synth, std::vector<GameEvent>& scratch, uint64_t renderMs = 0,
               AudioBatchLatency::Batch* admitted = nullptr) {
        if (reset_) {
            if (fade_) synth.BeginSoftSilence();
            else synth.Reset();
            reset_ = false;
        }
        if (!update_) return;
        update_ = false;
        synth.SetSpeakerOptions(speaker_, speakerGain_);
        events_.Drain(scratch);
        const auto now = renderMs ? renderMs : timeMs_;
        if (now > timeMs_ && now - timeMs_ > 120) {
            synth.BeginSoftSilence();
            return;
        }
        std::erase_if(scratch,[&](const GameEvent& e) { return !LiveEvent(e,state_,now); });
        // Multiple worker batches may have been merged into this block.
        NormalizeEventBatchForAudio(scratch);
        synth.UpdateContinuous(state_, scale_, timeMs_);
        for (const auto& e : scratch) {
            if (state_.scene.ownsRumble && e.type == GameEventType::VanillaRumbleAmbient) continue;
            if (state_.scene.caughtItem && e.type == GameEventType::Interaction &&
                e.intParam >= int(InteractionKind::Pickup) && e.intParam <= int(InteractionKind::Ammo)) continue;
            const float intensity=gains_[static_cast<size_t>(e.type)];
            if (admitted && intensity>.01f) admitted->Observe(e,e.submitMs);
            synth.TriggerEvent(e,intensity);
        }
        synth.SetEnvironment(left_, right_, rain_);
    }
};
} // namespace audio

// Native Windows WASAPI 4-channel DualSense HD Haptics engine.
// Automatically locates the physical USB DualSense 4-channel audio endpoint (VID_054C & PID_0CE6/0DF2),
// opens it in WASAPI SHARED mode (coexists cleanly with DSX & never alters user's default audio output),
// preferring low-latency IAudioClient3 + MMCSS Pro Audio when available, and streams 48 kHz polyphonic
// voice-coil waveforms to Channels 2 & 3 (Left/Right grips) and opt-in accents to Channels 0 & 1.
class DualSenseAudioHaptics {
public:
    DualSenseAudioHaptics() = default;
    ~DualSenseAudioHaptics();

    void Start(UsbAudioHapticsMode mode);
    void UpdateMode(UsbAudioHapticsMode mode);
    void Stop();

    // The owner may bind before Start. A change withdraws old output immediately.
    void SetBinding(const DeviceBinding& binding);

    bool IsActive() const;
    bool IsPhysicalUsbEndpoint() const { return isPhysicalUsb_.load(std::memory_order_acquire); }
    bool IsMutedOrSilent() const { return mutedOrSilent_.load(std::memory_order_acquire); }
    uint8_t EndpointVolumePercent() const { return endpointVolumePercent_.load(std::memory_order_acquire); }
    std::string EndpointName() const;
    LatencySummary EventToBuffer() const;
    audio::RenderReport RenderStats() const;

    // Thread-safe event & continuous state submission from the worker loop.
    // False requests DSX/HID fallback for this batch.
    bool SubmitEventsAndState(const GameStateSnapshot& st,
                              const std::vector<GameEvent>& events,
                              const ModConfig& cfg,
                              uint64_t nowMs,
                              float lowLeft = 0, float lowRight = 0, float rain = 0);
    void SilenceAll(bool softFade = false);

private:
    void AudioLoop();
    void RunStream(const DeviceBinding& binding, uint64_t generation);
    void ClearStream();
    void ClearStreamLocked();

    std::atomic<bool> running_{false};
    std::atomic<uint64_t> lastReadyMs_{0};
    std::atomic<uint64_t> generation_{0};
    std::atomic<bool> isPhysicalUsb_{false};
    std::atomic<bool> mutedOrSilent_{false};
    std::atomic<uint8_t> endpointVolumePercent_{255};
    DeviceBinding binding_{};
    bool matchedContainer_ = false; // protected by synthMtx_

    void* wakeEvent_ = nullptr; // HANDLE
    std::thread audioThread_;

    mutable std::mutex synthMtx_;
    std::array<audio::RenderCommands, 2> commands_;
    unsigned pending_ = 0;
    audio::AudioBatchLatency batchLatency_;
    std::atomic<bool> measureRender_{false};

    std::string endpointName_;
};

} // namespace bsi_ds
