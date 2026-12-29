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

// Pure deterministic polyphonic voice-coil DSP synthesizer (48 kHz stereo Left/Right grip).
// Zero Win32/WASAPI coupling so every waveform, envelope, stereo separation, and polyphonic mix
// is 100% unit-testable offline.
struct HapticSynthVoice {
    bool active = false;
    float elapsedSec = 0.0f;
    float durationSec = 0.08f;
    float attackSec = 0.004f;
    float decayExp = 3.5f;

    float freqStartHz = 120.0f;
    float freqEndHz = 60.0f;
    float phase = 0.0f;

    // Optional secondary harmonic / transient click layer (e.g. firing pin snap, shield glass crack)
    float clickFreqHz = 0.0f;
    float clickDurationSec = 0.0f;
    float clickAmp = 0.0f;
    float clickPhase = 0.0f;

    // Optional filtered noise layer (muzzle blast, flames, ice crackle, explosion, Sky-Line grit)
    float noiseAmp = 0.0f;
    float noiseLpState = 0.0f;
    float noiseLpAlpha = 0.25f;

    // Independent Left / Right DualSense grip gains (0.0 .. 1.0)
    float leftGain = 0.0f;
    float rightGain = 0.0f;
};

class DualSenseHapticSynth {
public:
    static constexpr int kMaxVoices = 16;

    void Reset();

    // Adds a single synthesized voice (evicts quietest/oldest if all 16 slots are full).
    void AddVoice(const HapticSynthVoice& voice);

    // Translates a rich gameplay event into bespoke multi-layer Left/Right grip HD voice(s).
    void TriggerEvent(const GameEvent& ev, float intensityScale);

    // Updates continuous background textures (Sky-Line rail roll, active vigor hold buzz, low-HP heartbeat).
    void UpdateContinuous(const GameStateSnapshot& st, float intensityScale, uint64_t nowMs);

    // Pre-scaled, normalized envelopes from the game process only. No audio samples enter this API.
    void SetEnvironment(float lowLeft, float lowRight, float rain);

    // Renders `frameCount` stereo grip samples into interleaved 4-channel float buffer:
    //   ch0 = 0.0f (Speaker L - always silent)
    //   ch1 = 0.0f (Speaker R - always silent)
    //   ch2 = Left Grip HD Voice-Coil (-1.0 .. +1.0)
    //   ch3 = Right Grip HD Voice-Coil (-1.0 .. +1.0)
    // Returns peak amplitude rendered (0.0 when completely silent).
    float Render4Ch(float* outInterleaved4Ch, size_t frameCount, float sampleRateHz);

    int ActiveVoiceCount() const;

private:
    float NextNoise();
    audio::ImmersiveSynth immersive_;

    std::array<HapticSynthVoice, kMaxVoices> voices_{};
    uint32_t rngState_ = 0x13579BDFu;

    // Continuous Sky-Line & Vigor-hold phase/filter state
    bool skylineActive_ = false;
    float skylineSpeedNorm_ = 0.0f;
    float skylinePhase1_ = 0.0f;
    float skylinePhase2_ = 0.0f;
    float skylineClickTimer_ = 0.0f;
    float skylineGain_ = 0.0f;
    float skylineEnvGain_ = 0.0f;

    bool vigorHoldActive_ = false;
    VigorCategory vigorHoldCat_ = VigorCategory::None;
    float vigorHoldCharge_ = 0.0f;
    float vigorHoldPhase_ = 0.0f;
    float vigorHoldGain_ = 0.0f;
    float vigorEnvGain_ = 0.0f;

    uint64_t lastHeartbeatMs_ = 0;
    uint64_t lastGameEventMs_ = 0;
};

// Native Windows WASAPI 4-channel DualSense HD Haptics engine.
// Automatically locates the physical USB DualSense 4-channel audio endpoint (VID_054C & PID_0CE6/0DF2),
// opens it in WASAPI SHARED mode (coexists cleanly with DSX & never alters user's default audio output),
// and streams 48 kHz polyphonic voice-coil waveforms exclusively to Channels 2 & 3 (Left/Right grips).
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
    std::string EndpointName() const;
    LatencySummary EventToBuffer() const;

    // Thread-safe event & continuous state submission from the 125 Hz worker loop.
    // False requests DSX/HID fallback for this batch.
    bool SubmitEventsAndState(const GameStateSnapshot& st,
                              const std::vector<GameEvent>& events,
                              const ModConfig& cfg,
                              uint64_t nowMs,
                              float lowLeft = 0, float lowRight = 0, float rain = 0);
    void SilenceAll();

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
    DeviceBinding binding_{};
    bool matchedContainer_ = false; // protected by synthMtx_

    void* wakeEvent_ = nullptr; // HANDLE
    std::thread audioThread_;

    mutable std::mutex synthMtx_;
    DualSenseHapticSynth synth_;
    audio::AudioBatchLatency batchLatency_;

    std::string endpointName_;
};

} // namespace bsi_ds
