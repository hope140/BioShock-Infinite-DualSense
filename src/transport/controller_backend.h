#pragma once

#include "transport/reset_target.h"
#include "transport/device_identity.h"

#include <array>
#include <cstdint>
#include <string>

namespace bsi_ds {

enum class TriggerSide : uint8_t {
    Left = 1,
    Right = 2,
};

// Mirrors DSX v3 TriggerMode numeric IDs directly, and also maps cleanly to Direct HID.
enum class TriggerEffectMode : uint8_t {
    Off = 20,
    Feedback = 21,                  // params: [startPos 0..9, strength 1..8]
    Weapon = 22,                    // params: [startPos 2..7, endPos 3..8, strength 1..8]
    Vibration = 23,                 // params: [startPos 0..9, amplitude 1..8, frequency 1..40]
    SlopeFeedback = 24,             // params: [startPos 1..8, endPos 2..9, startStr 1..8, endStr 1..8]
    MultiplePositionFeedback = 25,  // params: 10 zones [0..8]
    MultiplePositionVibration = 26, // params: [freq 1..40, 10 zones 0..8]
    Bow = 14,                       // params: [start 0..7, end s+1..8, force 1..8, snapForce 1..8]
    Machine = 17,                   // params: [start 1..8, end s+1..9, ampA 1..7, ampB 1..7, freq 1..40, period 0..7]
};

struct TriggerCommand {
    TriggerEffectMode mode = TriggerEffectMode::Off;
    uint8_t paramCount = 0;
    std::array<int, 11> params{};

    bool operator==(const TriggerCommand& o) const {
        if (mode != o.mode || paramCount != o.paramCount) return false;
        for (uint8_t i = 0; i < paramCount; ++i) {
            if (params[i] != o.params[i]) return false;
        }
        return true;
    }
    bool operator!=(const TriggerCommand& o) const { return !(*this == o); }

    static TriggerCommand MakeOff() {
        TriggerCommand c;
        c.mode = TriggerEffectMode::Off;
        c.paramCount = 0;
        return c;
    }
    static TriggerCommand MakeFeedback(int startPos, int strength) {
        if (strength <= 0) return MakeOff();
        TriggerCommand c;
        c.mode = TriggerEffectMode::Feedback;
        c.paramCount = 2;
        c.params[0] = Clamp(startPos, 0, 9);
        c.params[1] = Clamp(strength, 1, 8);
        return c;
    }
    static TriggerCommand MakeWeapon(int startPos, int endPos, int strength) {
        if (strength <= 0) return MakeOff();
        TriggerCommand c;
        c.mode = TriggerEffectMode::Weapon;
        c.paramCount = 3;
        int s = Clamp(startPos, 2, 7);
        int e = Clamp(endPos, s + 1, 8);
        c.params[0] = s;
        c.params[1] = e;
        c.params[2] = Clamp(strength, 1, 8);
        return c;
    }
    static TriggerCommand MakeVibration(int startPos, int amplitude, int freqHz) {
        if (amplitude <= 0) return MakeOff();
        TriggerCommand c;
        c.mode = TriggerEffectMode::Vibration;
        c.paramCount = 3;
        c.params[0] = Clamp(startPos, 0, 9);
        c.params[1] = Clamp(amplitude, 1, 8);
        c.params[2] = Clamp(freqHz, 1, 40);
        return c;
    }
    static TriggerCommand MakeSlopeFeedback(int startPos, int endPos, int startStr, int endStr) {
        if (startStr <= 0 && endStr <= 0) return MakeOff();
        TriggerCommand c;
        c.mode = TriggerEffectMode::SlopeFeedback;
        c.paramCount = 4;
        int s = Clamp(startPos, 1, 8);
        int e = Clamp(endPos, s + 1, 9);
        c.params[0] = s;
        c.params[1] = e;
        c.params[2] = Clamp(startStr, 1, 8);
        c.params[3] = Clamp(endStr, 1, 8);
        return c;
    }
    static TriggerCommand MakeMultiPosFeedback(const std::array<int, 10>& zones) {
        bool any = false;
        TriggerCommand c;
        c.mode = TriggerEffectMode::MultiplePositionFeedback;
        c.paramCount = 10;
        for (int i = 0; i < 10; ++i) {
            c.params[i] = Clamp(zones[i], 0, 8);
            if (c.params[i] > 0) any = true;
        }
        return any ? c : MakeOff();
    }
    static TriggerCommand MakeMultiPosVibration(int freqHz, const std::array<int, 10>& zones) {
        bool any = false;
        TriggerCommand c;
        c.mode = TriggerEffectMode::MultiplePositionVibration;
        c.paramCount = 11;
        c.params[0] = Clamp(freqHz, 1, 40);
        for (int i = 0; i < 10; ++i) {
            c.params[1 + i] = Clamp(zones[i], 0, 8);
            if (c.params[1 + i] > 0) any = true;
        }
        return any ? c : MakeOff();
    }
    static TriggerCommand MakeBow(int startPos, int endPos, int force, int snapForce) {
        if (force <= 0 && snapForce <= 0) return MakeOff();
        TriggerCommand c;
        c.mode = TriggerEffectMode::Bow;
        c.paramCount = 4;
        const int s = Clamp(startPos, 0, 7);
        const int e = Clamp(endPos, s + 1, 8);
        c.params[0] = s;
        c.params[1] = e;
        c.params[2] = Clamp(force, 1, 8);
        c.params[3] = Clamp(snapForce, 1, 8);
        return c;
    }
    static TriggerCommand MakeMachine(int startPos, int endPos, int ampA, int ampB, int freqHz, int period = 1) {
        if (ampA <= 0 && ampB <= 0) return MakeOff();
        TriggerCommand c;
        c.mode = TriggerEffectMode::Machine;
        c.paramCount = 6;
        const int s = Clamp(startPos, 1, 8);
        const int e = Clamp(endPos, s + 1, 9);
        c.params[0] = s;
        c.params[1] = e;
        c.params[2] = Clamp(ampA, 1, 7);
        c.params[3] = Clamp(ampB, 1, 7);
        c.params[4] = Clamp(freqHz, 1, 40);
        c.params[5] = Clamp(period, 0, 7);
        return c;
    }

private:
    static int Clamp(int v, int lo, int hi) {
        return v < lo ? lo : (v > hi ? hi : v);
    }
};

enum class HapticWaveform : uint8_t {
    Sine = 0,
    Square = 1,
    Triangle = 2,
    Sawtooth = 3,
    WhiteNoise = 4,
    PinkNoise = 5,
};

struct HapticPulseCommand {
    bool useHdPreset = true; // true = DSX Type 10 HD preset (when supported), false = Type 9 asymmetric rumble
    HapticWaveform waveform = HapticWaveform::Sine;
    int frequencyHz = 120;      // 20..500 Hz
    int hdIntensity = 0;        // 0..255
    int largeMotorLeft = 0;     // 0..255 (fallback / asymmetric rumble)
    int smallMotorRight = 0;    // 0..255 (fallback / asymmetric rumble)
    int durationMs = 100;       // 1..5000 ms
    int priority = 0;           // higher wins during overlap
};

struct LightbarCommand {
    uint8_t r = 0;
    uint8_t g = 140;
    uint8_t b = 255;
    uint8_t brightness = 165;

    bool operator==(const LightbarCommand& o) const {
        return r == o.r && g == o.g && b == o.b && brightness == o.brightness;
    }
    bool operator!=(const LightbarCommand& o) const { return !(*this == o); }
};

struct ControllerOutputFrame {
    bool resetToUserProfile = false;

    bool hasLeftTrigger = false;
    TriggerCommand leftTrigger;

    bool hasRightTrigger = false;
    TriggerCommand rightTrigger;

    bool hasLightbar = false;
    LightbarCommand lightbar;

    bool hasPlayerLed = false;
    int playerLedMode = 5; // 0=One .. 4=Five, 5=AllOff

    bool hasHapticPulse = false;
    HapticPulseCommand haptic;

    bool stopHaptics = false;

    bool hasAudioRouting = false;
    int audioRoutingGain = 0; // 1..100
    int audioRoutingBand = 1; // 0=Full, 1=Low, 2=High

    // Local diagnostics only. Zero for continuous output with no discrete source.
    uint64_t hapticEventMs = 0;
};

enum class ConnectionKind : uint8_t {
    Disconnected = 0,
    Usb = 1,
    Bluetooth = 2,
    Dongle = 3,
};

struct BackendCapabilities {
    bool serverReachable = false;
    bool controllerConnected = false;
    ConnectionKind connection = ConnectionKind::Disconnected;
    int batteryLevel = 0;
    bool supportsAdaptiveTriggers = false;
    bool supportsLightbar = false;
    bool supportsRumble = false;
    bool supportsHdHaptics = false;
    bool usesDirectAudioHaptics = false; // True when USB 4-ch WASAPI voice-coil mixer owns HD haptics
    std::string backendName;
    std::string deviceType;
    std::string lastDiagnostic;
    DeviceBinding binding{};
    unsigned dsxConnectedCount = 0;
    int dsxIndex = -1;
    std::string dsxMac;
    // An explicit non-DualSense device must never take over vanilla XInput rumble.
    bool compatibleDevice = true;
};

class IControllerBackend {
public:
    virtual ~IControllerBackend() = default;
    virtual const char* Name() const = 0;
    virtual bool ProbeStatus(BackendCapabilities& outCaps) = 0;
    virtual void SetBinding(const DeviceBinding&) {}
    virtual bool ApplyFrame(const ControllerOutputFrame& frame, BackendCapabilities& outCaps) = 0;
    virtual bool ResetToDefault() = 0;
    virtual void Shutdown() = 0;
    virtual ResetTarget OutputTarget(const BackendCapabilities&) const { return {}; }
    virtual bool ProbeResetTarget(const ResetTarget&, BackendCapabilities& caps) { return ProbeStatus(caps); }

    // Optional per-tick timer pump (used by Direct HID to expire timed rumble promptly).
    virtual void TickTimers(uint64_t /*nowMs*/) {}
    // Releases OS handles/sockets without emitting a reset packet (safe when yielding to another owner).
    virtual void DetachWithoutReset() { Shutdown(); }
};

// Both normal shutdown and the out-of-process watchdog must confirm the
// previously written endpoint. A failed check never authorizes a fallback.
inline bool ResetMatchingTarget(IControllerBackend& backend, const ResetTarget& target) {
    BackendCapabilities current{};
    return target.backend != ResetBackend::None && backend.ProbeResetTarget(target, current) &&
           current.controllerConnected && current.compatibleDevice &&
           backend.OutputTarget(current) == target && backend.ResetToDefault();
}

} // namespace bsi_ds
