#include "transport/dualsense_hid_backend.h"
#include "common/feedback_clock.h"

#include <windows.h>
#include <hidsdi.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <cwchar>
#include <iterator>
#include <utility>

namespace bsi_ds {
namespace {

constexpr uint16_t kSonyVid = 0x054C;
constexpr uint16_t kDualSenseEdgePid = 0x0DF2;

// Packs 10 DualSense trigger zones (0 = off, 1..8 = strength 0..7) into Sony firmware format:
//   outBlock[0]    = opcode (0x21 Feedback / 0x26 Vibration)
//   outBlock[1..2] = 10-bit active zone mask (LE)
//   outBlock[3..6] = ten 3-bit force/amplitude fields packed LSB-first (30 bits)
bool PackSony10ZoneEffect(uint8_t opcode, const int zones[10], uint8_t outBlock[11]) {
    uint16_t mask = 0;
    uint32_t forces = 0;
    for (int i = 0; i < 10; ++i) {
        if (zones[i] > 0) {
            mask |= static_cast<uint16_t>(1u << i);
            const uint32_t f3 = static_cast<uint32_t>(std::clamp(zones[i], 1, 8) - 1);
            forces |= (f3 << (3 * i));
        }
    }
    if (mask == 0) {
        outBlock[0] = 0x05; // Off
        return false;
    }
    outBlock[0] = opcode;
    outBlock[1] = static_cast<uint8_t>(mask & 0xFFu);
    outBlock[2] = static_cast<uint8_t>((mask >> 8) & 0xFFu);
    outBlock[3] = static_cast<uint8_t>(forces & 0xFFu);
    outBlock[4] = static_cast<uint8_t>((forces >> 8) & 0xFFu);
    outBlock[5] = static_cast<uint8_t>((forces >> 16) & 0xFFu);
    outBlock[6] = static_cast<uint8_t>((forces >> 24) & 0xFFu);
    return true;
}

} // namespace

uint32_t DualSenseCrc32(const uint8_t* data, size_t len, uint8_t seedHeaderByte) {
    uint32_t crc = 0xFFFFFFFFu;
    auto feed = [&](uint8_t b) {
        crc ^= b;
        for (int i = 0; i < 8; ++i) {
            const uint32_t mask = static_cast<uint32_t>(-(static_cast<int32_t>(crc & 1u)));
            crc = (crc >> 1) ^ (0xEDB88320u & mask);
        }
    };
    feed(seedHeaderByte);
    for (size_t i = 0; i < len; ++i) feed(data[i]);
    return ~crc;
}

// Encodes TriggerCommand into authentic Sony DualSense PS5 firmware opcodes:
//   0x05 = Off
//   0x21 = 10-zone Feedback / SlopeFeedback / MultiplePositionFeedback
//   0x22 = Bow
//   0x25 = Weapon (crisp section break snap)
//   0x26 = 10-zone Vibration / MultiplePositionVibration
//   0x27 = Machine (pulsed dual-amplitude mechanical resistance)
void EncodeDualSenseTriggerBlock(const TriggerCommand& cmd, uint8_t outBlock[11]) {
    std::memset(outBlock, 0, 11);
    switch (cmd.mode) {
        case TriggerEffectMode::Off:
            outBlock[0] = 0x05;
            break;

        case TriggerEffectMode::Feedback: {
            int zones[10] = {};
            const int start = std::clamp(cmd.params[0], 0, 9);
            const int str = std::clamp(cmd.params[1], 1, 8);
            for (int i = start; i < 10; ++i) zones[i] = str;
            PackSony10ZoneEffect(0x21, zones, outBlock);
            break;
        }

        case TriggerEffectMode::Weapon: {
            const int s = std::clamp(cmd.params[0], 2, 7);
            const int e = std::clamp(cmd.params[1], s + 1, 8);
            const uint16_t mask = static_cast<uint16_t>((1u << s) | (1u << e));
            const uint8_t force = static_cast<uint8_t>(std::clamp(cmd.params[2], 1, 8) - 1);
            outBlock[0] = 0x25;
            outBlock[1] = static_cast<uint8_t>(mask & 0xFFu);
            outBlock[2] = static_cast<uint8_t>((mask >> 8) & 0xFFu);
            outBlock[3] = force;
            break;
        }

        case TriggerEffectMode::Vibration: {
            int zones[10] = {};
            const int start = std::clamp(cmd.params[0], 0, 9);
            const int amp = std::clamp(cmd.params[1], 1, 8);
            for (int i = start; i < 10; ++i) zones[i] = amp;
            if (PackSony10ZoneEffect(0x26, zones, outBlock)) {
                outBlock[9] = static_cast<uint8_t>(std::clamp(cmd.params[2], 1, 40));
            }
            break;
        }

        case TriggerEffectMode::SlopeFeedback: {
            int zones[10] = {};
            const int s = std::clamp(cmd.params[0], 0, 8);
            const int e = std::clamp(cmd.params[1], s + 1, 9);
            const int fStart = std::clamp(cmd.params[2], 1, 8);
            const int fEnd = std::clamp(cmd.params[3], 1, 8);
            const float span = static_cast<float>(e - s);
            for (int i = s; i < 10; ++i) {
                const float t = (i >= e) ? 1.0f : (static_cast<float>(i - s) / span);
                zones[i] = std::clamp(static_cast<int>(std::lround(fStart + (fEnd - fStart) * t)), 1, 8);
            }
            PackSony10ZoneEffect(0x21, zones, outBlock);
            break;
        }

        case TriggerEffectMode::MultiplePositionFeedback: {
            int zones[10] = {};
            for (int i = 0; i < 10; ++i) zones[i] = std::clamp(cmd.params[i], 0, 8);
            PackSony10ZoneEffect(0x21, zones, outBlock);
            break;
        }

        case TriggerEffectMode::MultiplePositionVibration: {
            int zones[10] = {};
            for (int i = 0; i < 10; ++i) zones[i] = std::clamp(cmd.params[1 + i], 0, 8);
            if (PackSony10ZoneEffect(0x26, zones, outBlock)) {
                outBlock[9] = static_cast<uint8_t>(std::clamp(cmd.params[0], 1, 40));
            }
            break;
        }

        case TriggerEffectMode::Bow: {
            const int s = std::clamp(cmd.params[0], 0, 7);
            const int e = std::clamp(cmd.params[1], s + 1, 8);
            const uint16_t mask = static_cast<uint16_t>((1u << s) | (1u << e));
            const uint8_t f = static_cast<uint8_t>(std::clamp(cmd.params[2], 1, 8) - 1);
            const uint8_t snap = static_cast<uint8_t>(std::clamp(cmd.params[3], 1, 8) - 1);
            outBlock[0] = 0x22;
            outBlock[1] = static_cast<uint8_t>(mask & 0xFFu);
            outBlock[2] = static_cast<uint8_t>((mask >> 8) & 0xFFu);
            outBlock[3] = static_cast<uint8_t>(f | (snap << 3));
            break;
        }

        case TriggerEffectMode::Machine: {
            const int s = std::clamp(cmd.params[0], 1, 8);
            const int e = std::clamp(cmd.params[1], s + 1, 9);
            const uint16_t mask = static_cast<uint16_t>((1u << s) | (1u << e));
            const uint8_t ampA = static_cast<uint8_t>(std::clamp(cmd.params[2], 0, 7));
            const uint8_t ampB = static_cast<uint8_t>(std::clamp(cmd.params[3], 0, 7));
            const uint8_t freq = static_cast<uint8_t>(std::clamp(cmd.params[4], 1, 40));
            const uint8_t period = static_cast<uint8_t>(std::clamp(cmd.params[5], 0, 7));
            outBlock[0] = 0x27;
            outBlock[1] = static_cast<uint8_t>(mask & 0xFFu);
            outBlock[2] = static_cast<uint8_t>((mask >> 8) & 0xFFu);
            outBlock[3] = static_cast<uint8_t>((ampA & 0x07u) | ((ampB & 0x07u) << 3));
            outBlock[4] = freq;
            outBlock[5] = period;
            break;
        }

        default:
            outBlock[0] = 0x05;
            break;
    }
}

namespace {

uint8_t EncodePlayerLedMask(int playerLedMode) {
    switch (playerLedMode) {
        case 0: return 0x04; // 1 LED (center)
        case 1: return 0x0A; // 2 LEDs
        case 2: return 0x15; // 3 LEDs
        case 3: return 0x1B; // 4 LEDs
        case 4: return 0x1F; // 5 LEDs
        case 5:
        default: return 0x00; // AllOff
    }
}

void FillCommonPayload(uint8_t* payload47,
                       const TriggerCommand& left,
                       const TriggerCommand& right,
                       const LightbarCommand& lightbar,
                       bool updateLightbar,
                       uint8_t leftMotor,
                       uint8_t rightMotor,
                       int playerLedMode,
                       bool includeRumbleFlags) {
    std::memset(payload47, 0, 47);
    // valid_flag0: bit0=compat_vib, bit1=haptics_select, bit2=right_trigger, bit3=left_trigger.
    // Omit bit0|bit1 when NOT driving compat rumble so 48kHz USB / DSX+ Virtual DualSense
    // voice-coil audio haptics are never muted or overridden by zeroed rumble registers!
    const bool wantRumble = includeRumbleFlags || (leftMotor > 0) || (rightMotor > 0);
    payload47[0] = static_cast<uint8_t>((wantRumble ? (0x01 | 0x02) : 0x00) | 0x04 | 0x08);
    // valid_flag1: bit2=lightbar_control_enable, bit4=player_led_enable
    payload47[1] = static_cast<uint8_t>((updateLightbar ? 0x04 : 0x00) | (playerLedMode >= 0 ? 0x10 : 0x00));

    payload47[2] = rightMotor;
    payload47[3] = leftMotor;

    // Right trigger block at payload47[10..20] (USB byte 11..21)
    EncodeDualSenseTriggerBlock(right, &payload47[10]);
    // Left trigger block at payload47[21..31] (USB byte 22..32)
    EncodeDualSenseTriggerBlock(left, &payload47[21]);

    if (playerLedMode >= 0) {
        payload47[43] = EncodePlayerLedMask(playerLedMode);
    }

    if (updateLightbar) {
        const float bScale = static_cast<float>(lightbar.brightness) / 255.0f;
        payload47[44] = static_cast<uint8_t>(std::clamp(static_cast<int>(std::lround(lightbar.r * bScale)), 0, 255));
        payload47[45] = static_cast<uint8_t>(std::clamp(static_cast<int>(std::lround(lightbar.g * bScale)), 0, 255));
        payload47[46] = static_cast<uint8_t>(std::clamp(static_cast<int>(std::lround(lightbar.b * bScale)), 0, 255));
    }
}

} // namespace

void BuildDualSenseUsbReport(const TriggerCommand& left,
                             const TriggerCommand& right,
                             const LightbarCommand& lightbar,
                             bool updateLightbar,
                             uint8_t leftMotor,
                             uint8_t rightMotor,
                             uint8_t outReport[48],
                             int playerLedMode,
                             bool includeRumbleFlags) {
    std::memset(outReport, 0, 48);
    outReport[0] = 0x02;
    FillCommonPayload(&outReport[1], left, right, lightbar, updateLightbar, leftMotor, rightMotor, playerLedMode, includeRumbleFlags);
}

void BuildDualSenseBtReport(const TriggerCommand& left,
                            const TriggerCommand& right,
                            const LightbarCommand& lightbar,
                            bool updateLightbar,
                            uint8_t leftMotor,
                            uint8_t rightMotor,
                            uint8_t outReport[78],
                            int playerLedMode,
                            bool includeRumbleFlags) {
    std::memset(outReport, 0, 78);
    outReport[0] = 0x31; // Bluetooth extended output report
    outReport[1] = 0x02; // HID tag
    FillCommonPayload(&outReport[2], left, right, lightbar, updateLightbar, leftMotor, rightMotor, playerLedMode, includeRumbleFlags);

    const uint32_t crc = DualSenseCrc32(outReport, 74, 0xA2);
    outReport[74] = static_cast<uint8_t>(crc & 0xFF);
    outReport[75] = static_cast<uint8_t>((crc >> 8) & 0xFF);
    outReport[76] = static_cast<uint8_t>((crc >> 16) & 0xFF);
    outReport[77] = static_cast<uint8_t>((crc >> 24) & 0xFF);
}

DualSenseHidBackend::~DualSenseHidBackend() {
    Shutdown();
}

void DualSenseHidBackend::SetBinding(const DeviceBinding& binding) {
    // The transport manager retires the previous owner's feedback before
    // changing endpoints. Never carry cached effects to a new device.
    if (requested_ == binding) return;
    if (hidHandle_ && (binding.ambiguous ||
        _wcsicmp(binding.hidPath.c_str(), selected_.hidPath.c_str()) != 0 ||
        _wcsicmp(binding.containerId.c_str(), selected_.containerId.c_str()) != 0 ||
        binding.mac != selected_.mac || binding.productId != selected_.productId ||
        binding.virtualHid != selected_.virtualHid || binding.bluetooth != selected_.bluetooth ||
        binding.inputLength != selected_.inputLength || binding.outputLength != selected_.outputLength)) CloseDevice();
    requested_ = binding;
    if (hidHandle_) {
        selected_.dsxIndex = binding.dsxIndex;
        selected_.multiple = binding.multiple;
    }
}

void DualSenseHidBackend::CloseDevice() {
    if (hidHandle_ && hidHandle_ != INVALID_HANDLE_VALUE) {
        CloseHandle(static_cast<HANDLE>(hidHandle_));
    }
    hidHandle_ = nullptr;
    selected_ = {};
    curLeft_ = curRight_ = TriggerCommand::MakeOff();
    hasLightbar_ = false;
    curPlayerLedMode_ = -1;
    curLeftMotor_ = curRightMotor_ = 0;
    motorStopAtMs_ = 0;
    rumbleWasActive_ = false;
    hasWrittenOutput_ = false;
}

bool DualSenseHidBackend::EnsureDeviceOpen(const ResetTarget* reset) {
    if (requested_.ambiguous) return false;
    if (hidHandle_) return !reset || MakeHidResetTarget(selected_) == *reset;

    DeviceBinding request = requested_;
    if (reset) {
        if (!request.hidPath.empty() && request.hidPath != reset->hidPath) return false;
        request.hidPath = reset->hidPath;
    }
    auto matched = SelectDualSense(EnumerateDualSenseDevices(), request);
    const auto target = MakeHidResetTarget(matched);
    if (target.backend != ResetBackend::Hid || (reset && *reset != target)) return false;
    HANDLE h = OpenBoundDualSense(matched, true);
    if (!h) return false;
    hidHandle_ = h;
    selected_ = std::move(matched);

    // On direct Bluetooth connections, reading Feature Report 0x05 (calibration) nudges
    // Sony firmware into full extended report mode (0x31) if it booted in legacy 10B mode.
    if (selected_.bluetooth) {
        uint8_t feat[41] = {};
        feat[0] = 0x05;
        HidD_GetFeature(h, feat, sizeof(feat));
    }
    return true;
}

bool DualSenseHidBackend::SendCurrentState(bool includeRumbleFlags) {
    // Never discover a new controller from a timer, reset or failed write.
    if (!hidHandle_ || hidHandle_ == INVALID_HANDLE_VALUE) return false;
    HANDLE h = static_cast<HANDLE>(hidHandle_);

    DWORD written = 0;
    BOOL ok = FALSE;
    if (selected_.bluetooth) {
        uint8_t report[78];
        BuildDualSenseBtReport(curLeft_, curRight_, curLightbar_, hasLightbar_,
                               curLeftMotor_, curRightMotor_, report, curPlayerLedMode_, includeRumbleFlags);
        ok = WriteFile(h, report, sizeof(report), &written, nullptr);
    } else {
        uint8_t report[48];
        BuildDualSenseUsbReport(curLeft_, curRight_, curLightbar_, hasLightbar_,
                                curLeftMotor_, curRightMotor_, report, curPlayerLedMode_, includeRumbleFlags);
        ok = WriteFile(h, report, sizeof(report), &written, nullptr);
    }
    if (!ok || written != (selected_.bluetooth ? 78u : 48u)) {
        CloseDevice();
        return false;
    }
    hasWrittenOutput_ = true;
    return true;
}

void DualSenseHidBackend::TickTimers(uint64_t /*nowMs*/) {
    if (motorStopAtMs_ != 0 && bsi_ds::FeedbackNowMs() >= motorStopAtMs_) {
        curLeftMotor_ = 0;
        curRightMotor_ = 0;
        motorStopAtMs_ = 0;
        rumbleWasActive_ = false;
        if (hidHandle_ && hidHandle_ != INVALID_HANDLE_VALUE) {
            SendCurrentState(true);
        }
    }
}

void DualSenseHidBackend::DetachWithoutReset() {
    CloseDevice();
}

bool DualSenseHidBackend::ProbeStatus(BackendCapabilities& outCaps) {
    outCaps = BackendCapabilities{};
    outCaps.backendName = Name();
    if (hidHandle_ && hidHandle_ != INVALID_HANDLE_VALUE) {
        HIDD_ATTRIBUTES attrs{};
        attrs.Size = sizeof(attrs);
        if (!HidD_GetAttributes(static_cast<HANDLE>(hidHandle_), &attrs) ||
            attrs.VendorID != kSonyVid || attrs.ProductID != selected_.productId) {
            CloseDevice();
            return false;
        }
    }
    if (!EnsureDeviceOpen()) return false;
    DescribeDevice(outCaps);
    return true;
}

bool DualSenseHidBackend::ProbeResetTarget(const ResetTarget& target, BackendCapabilities& outCaps) {
    // A failed stop closes the old handle. A retry may reopen only that same HID.
    if (target.backend != ResetBackend::Hid || !target.hidPath[0] ||
        target.hidPath[std::size(target.hidPath) - 1] || !EnsureDeviceOpen(&target)) return false;
    DescribeDevice(outCaps);
    return true;
}

ResetTarget MakeHidResetTarget(const DeviceBinding& binding) {
    ResetTarget result{};
    if (binding.ambiguous || binding.hidPath.empty() || binding.hidPath.size() >= std::size(result.hidPath) ||
        binding.containerId.size() >= std::size(result.hidContainer) || binding.mac.size() >= std::size(result.hidMac)) {
        return result;
    }
    result.backend = ResetBackend::Hid;
    std::copy(binding.hidPath.begin(), binding.hidPath.end(), result.hidPath);
    std::copy(binding.containerId.begin(), binding.containerId.end(), result.hidContainer);
    std::copy(binding.mac.begin(), binding.mac.end(), result.hidMac);
    return result;
}

ResetTarget DualSenseHidBackend::OutputTarget(const BackendCapabilities&) const {
    return MakeHidResetTarget(selected_);
}

void DualSenseHidBackend::DescribeDevice(BackendCapabilities& outCaps) const {
    outCaps = {};
    outCaps.backendName = Name();
    outCaps.binding = selected_;
    outCaps.serverReachable = true;
    outCaps.controllerConnected = true;
    outCaps.connection = selected_.bluetooth ? ConnectionKind::Bluetooth : ConnectionKind::Usb;
    outCaps.supportsAdaptiveTriggers = true;
    outCaps.supportsLightbar = true;
    outCaps.supportsRumble = true;
    outCaps.supportsHdHaptics = false; // Direct HID uses DualSense haptic-emulated dual motors
    outCaps.deviceType = (selected_.productId == kDualSenseEdgePid) ? "DUALSENSE_EDGE" : "DUALSENSE";
}

bool DualSenseHidBackend::ApplyFrame(const ControllerOutputFrame& frame, BackendCapabilities& outCaps) {
    const uint64_t now = bsi_ds::FeedbackNowMs();
    bool includeRumble = false;
    if (frame.resetToUserProfile) {
        curLeft_ = TriggerCommand::MakeOff();
        curRight_ = TriggerCommand::MakeOff();
        curLeftMotor_ = 0;
        curRightMotor_ = 0;
        motorStopAtMs_ = 0;
        // Recovery has no in-process motor history, so explicitly send zero.
        // An ordinary pause must not select legacy rumble over USB audio.
        includeRumble = rumbleWasActive_ || !hasWrittenOutput_;
        rumbleWasActive_ = false;
        curLightbar_ = {0, 0, 255, 90};
        hasLightbar_ = true;
        curPlayerLedMode_ = 5;
    } else {
        if (frame.hasLeftTrigger) curLeft_ = frame.leftTrigger;
        if (frame.hasRightTrigger) curRight_ = frame.rightTrigger;
        if (frame.hasLightbar) {
            curLightbar_ = frame.lightbar;
            hasLightbar_ = true;
        }
        if (frame.hasPlayerLed) {
            curPlayerLedMode_ = std::clamp(frame.playerLedMode, 0, 5);
        }
        if (frame.stopHaptics) {
            curLeftMotor_ = 0;
            curRightMotor_ = 0;
            motorStopAtMs_ = 0;
            includeRumble = rumbleWasActive_;
            rumbleWasActive_ = false;
        } else if (frame.hasHapticPulse) {
            curLeftMotor_ = static_cast<uint8_t>(std::clamp(frame.haptic.largeMotorLeft, 0, 255));
            curRightMotor_ = static_cast<uint8_t>(std::clamp(frame.haptic.smallMotorRight, 0, 255));
            motorStopAtMs_ = now + static_cast<uint64_t>(std::clamp(frame.haptic.durationMs, 20, 5000));
            includeRumble = (curLeftMotor_ > 0 || curRightMotor_ > 0 || rumbleWasActive_);
            rumbleWasActive_ = (curLeftMotor_ > 0 || curRightMotor_ > 0);
        } else if (motorStopAtMs_ != 0 && now >= motorStopAtMs_) {
            curLeftMotor_ = 0;
            curRightMotor_ = 0;
            motorStopAtMs_ = 0;
            includeRumble = rumbleWasActive_;
            rumbleWasActive_ = false;
        }
    }

    if (!SendCurrentState(includeRumble)) {
        outCaps = BackendCapabilities{};
        outCaps.backendName = Name();
        outCaps.controllerConnected = false;
        return false;
    }
    DescribeDevice(outCaps);
    return true;
}

bool DualSenseHidBackend::ResetToDefault() {
    ControllerOutputFrame f;
    f.resetToUserProfile = true;
    BackendCapabilities caps;
    return ApplyFrame(f, caps);
}

void DualSenseHidBackend::Shutdown() {
    // Only the caller knows whether this handle was ever selected for output.
    CloseDevice();
}

} // namespace bsi_ds
