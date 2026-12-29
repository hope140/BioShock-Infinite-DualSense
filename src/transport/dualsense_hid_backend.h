#pragma once

#include "transport/controller_backend.h"
#include "transport/device_identity.h"

#include <array>
#include <cstdint>
#include <string>

namespace bsi_ds {

// Pure packet-encoding helpers exposed for unit testing.
uint32_t DualSenseCrc32(const uint8_t* data, size_t len, uint8_t seedHeaderByte = 0xA2);
void EncodeDualSenseTriggerBlock(const TriggerCommand& cmd, uint8_t outBlock[11]);
void BuildDualSenseUsbReport(const TriggerCommand& left,
                             const TriggerCommand& right,
                             const LightbarCommand& lightbar,
                             bool updateLightbar,
                             uint8_t leftMotor,
                             uint8_t rightMotor,
                             uint8_t outReport[48],
                             int playerLedMode = -1,
                             bool includeRumbleFlags = true);
void BuildDualSenseBtReport(const TriggerCommand& left,
                            const TriggerCommand& right,
                            const LightbarCommand& lightbar,
                            bool updateLightbar,
                            uint8_t leftMotor,
                            uint8_t rightMotor,
                            uint8_t outReport[78],
                            int playerLedMode = -1,
                            bool includeRumbleFlags = true);

// The watchdog must revalidate the original identity before opening a reused path.
ResetTarget MakeHidResetTarget(const DeviceBinding& binding);

// Handles direct USB/Bluetooth output and DSX virtual USB passthrough.
class DualSenseHidBackend final : public IControllerBackend {
public:
    DualSenseHidBackend() = default;
    ~DualSenseHidBackend() override;

    void SetBinding(const DeviceBinding& binding) override;
    const DeviceBinding& Binding() const { return selected_; }

    const char* Name() const override { return "Direct-HID"; }
    bool ProbeStatus(BackendCapabilities& outCaps) override;
    bool ProbeResetTarget(const ResetTarget& target, BackendCapabilities& outCaps) override;
    bool ApplyFrame(const ControllerOutputFrame& frame, BackendCapabilities& outCaps) override;
    bool ResetToDefault() override;
    ResetTarget OutputTarget(const BackendCapabilities& caps) const override;
    void Shutdown() override;
    void TickTimers(uint64_t nowMs) override;
    void DetachWithoutReset() override;

private:
    bool EnsureDeviceOpen(const ResetTarget* reset = nullptr);
    void DescribeDevice(BackendCapabilities& outCaps) const;
    void CloseDevice();
    bool SendCurrentState(bool includeRumbleFlags);

    void* hidHandle_ = nullptr;
    DeviceBinding requested_;
    DeviceBinding selected_;

    TriggerCommand curLeft_ = TriggerCommand::MakeOff();
    TriggerCommand curRight_ = TriggerCommand::MakeOff();
    LightbarCommand curLightbar_{};
    bool hasLightbar_ = false;
    int curPlayerLedMode_ = -1;
    uint8_t curLeftMotor_ = 0;
    uint8_t curRightMotor_ = 0;
    bool rumbleWasActive_ = false;
    bool hasWrittenOutput_ = false;
    uint64_t motorStopAtMs_ = 0;
};

} // namespace bsi_ds
