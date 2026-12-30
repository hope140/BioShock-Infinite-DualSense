#pragma once

#include "transport/device_identity.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>

namespace bsi_ds {

// Binary-compatible mirror of XINPUT_GAMEPAD / XINPUT_STATE (no <Xinput.h> header conflicts).
struct BridgedXInputGamepad {
    uint16_t wButtons = 0;
    uint8_t  bLeftTrigger = 0;
    uint8_t  bRightTrigger = 0;
    int16_t  sThumbLX = 0;
    int16_t  sThumbLY = 0;
    int16_t  sThumbRX = 0;
    int16_t  sThumbRY = 0;
};

struct BridgedXInputState {
    uint32_t dwPacketNumber = 0;
    BridgedXInputGamepad Gamepad{};
};

// A handle can stay open long after reports stop. Only decoded, recent data
// makes a bridge available. Serialize updates with reads in DualSenseInputBridge.
class BridgedInputCache {
public:
    static constexpr uint64_t kMaxAgeMs = 250;
    void Publish(const BridgedXInputGamepad& gamepad, uint64_t nowMs);
    bool Read(BridgedXInputState& out, uint64_t nowMs) const;
    void Invalidate();

private:
    BridgedXInputState state_{};
    uint64_t lastReportMs_ = 0;
    bool valid_ = false;
};

// Pure deterministic DualSense HID input report parser (100% unit-testable).
// Supports:
//   - USB / DSX Virtual USB DualSense 64-byte report (ReportID == 0x01, len >= 11, !isBluetoothDevice)
//   - Bluetooth extended 78-byte report (ReportID == 0x31, len >= 12)
//   - Bluetooth short 10-byte legacy report (ReportID == 0x01, len == 10 OR Windows-padded 78B with isBluetoothDevice)
bool ParseDualSenseInputReport(const uint8_t* report,
                               size_t len,
                               bool touchpadClickAsBack,
                               int stickDeadzone,
                               BridgedXInputGamepad& outGamepad,
                               bool isBluetoothDevice = false,
                               bool touchpadSplitClick = false);

// Read-only DualSense -> XInput input bridge.
// Opens Sony DualSense (including DSX+ Virtual USB DualSense in Wireless Native mode)
// strictly with GENERIC_READ | FILE_SHARE_READ | FILE_SHARE_WRITE so it NEVER contends
// with DSX's output/haptics/triggers channel.
// Activates ONLY when real system XInputGetState(0) returns ERROR_DEVICE_NOT_CONNECTED,
// guaranteeing ZERO double input with real Xbox controllers or Steam Input.
class DualSenseInputBridge {
public:
    DualSenseInputBridge() = default;
    ~DualSenseInputBridge();

    void Start(bool touchpadClickAsBack, int stickDeadzone, bool touchpadSplitClick = false);
    void UpdateOptions(bool touchpadClickAsBack, int stickDeadzone, bool touchpadSplitClick = false);
    void Stop();
    void SetBinding(const DeviceBinding& binding);

    bool IsConnected() const;
    bool GetState(BridgedXInputState& outState) const;
    uint64_t ReportsRead() const { return reportsRead_.load(std::memory_order_relaxed); }

private:
    void ReaderLoop();
    void InvalidateState();
    std::atomic<bool> running_{false};
    std::atomic<bool> touchpadAsBack_{true};
    std::atomic<bool> touchpadSplitClick_{false};
    std::atomic<int> stickDeadzone_{0};
    std::atomic<uint64_t> reportsRead_{0};

    void* stopEvent_ = nullptr; // HANDLE
    void* bindingEvent_ = nullptr;
    std::thread readerThread_;

    mutable std::mutex stateMtx_;
    BridgedInputCache cache_;
    DeviceBinding requested_;
    uint64_t bindingEpoch_ = 0;
};

} // namespace bsi_ds
