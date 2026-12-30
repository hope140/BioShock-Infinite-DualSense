#include "transport/dualsense_input_bridge.h"
#include "common/feedback_clock.h"

#include "common/logger.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

namespace bsi_ds {

namespace {

// Standard XINPUT_GAMEPAD_* bitmasks
constexpr uint16_t kXiDpadUp        = 0x0001;
constexpr uint16_t kXiDpadDown      = 0x0002;
constexpr uint16_t kXiDpadLeft      = 0x0004;
constexpr uint16_t kXiDpadRight     = 0x0008;
constexpr uint16_t kXiStart         = 0x0010;
constexpr uint16_t kXiBack          = 0x0020;
constexpr uint16_t kXiLeftThumb     = 0x0040;
constexpr uint16_t kXiRightThumb    = 0x0080;
constexpr uint16_t kXiLeftShoulder  = 0x0100;
constexpr uint16_t kXiRightShoulder = 0x0200;
constexpr uint16_t kXiA             = 0x1000;
constexpr uint16_t kXiB             = 0x2000;
constexpr uint16_t kXiX             = 0x4000;
constexpr uint16_t kXiY             = 0x8000;

int16_t RawByteToAxis(uint8_t raw, bool invertY) {
    // Map 0..255 (center 128) -> -32768..+32767
    int centered = static_cast<int>(raw) - 128;
    int val = (centered >= 0)
                  ? (centered * 32767) / 127
                  : (centered * 32768) / 128;
    if (invertY) {
        val = (val == -32768) ? 32767 : -val;
    }
    return static_cast<int16_t>(std::clamp(val, -32768, 32767));
}

// Smooth circular (radial) deadzone with linear rescaling so diagonal aiming never snaps to axes.
void MapStickPair(uint8_t rawX, uint8_t rawY, int deadzone, int16_t& outX, int16_t& outY) {
    const int16_t x = RawByteToAxis(rawX, false);
    const int16_t y = RawByteToAxis(rawY, true);
    if (deadzone <= 0) {
        outX = x;
        outY = y;
        return;
    }
    const double dx = static_cast<double>(x);
    const double dy = static_cast<double>(y);
    const double mag = std::sqrt(dx * dx + dy * dy);
    const double dz = static_cast<double>(std::clamp(deadzone, 0, 12000));
    if (mag < dz) {
        outX = 0;
        outY = 0;
        return;
    }
    const double clampedMag = std::min(mag, 32767.0);
    const double scaled = ((clampedMag - dz) / std::max(1.0, 32767.0 - dz)) * 32767.0;
    const double ratio = scaled / mag;
    outX = static_cast<int16_t>(std::clamp(static_cast<int>(std::lround(dx * ratio)), -32768, 32767));
    outY = static_cast<int16_t>(std::clamp(static_cast<int>(std::lround(dy * ratio)), -32768, 32767));
}

uint16_t HatToDpadMask(uint8_t hat) {
    switch (hat & 0x0F) {
        case 0: return kXiDpadUp;
        case 1: return kXiDpadUp | kXiDpadRight;
        case 2: return kXiDpadRight;
        case 3: return kXiDpadDown | kXiDpadRight;
        case 4: return kXiDpadDown;
        case 5: return kXiDpadDown | kXiDpadLeft;
        case 6: return kXiDpadLeft;
        case 7: return kXiDpadUp | kXiDpadLeft;
        default: return 0; // 8 = neutral
    }
}

bool SameGamepad(const BridgedXInputGamepad& a, const BridgedXInputGamepad& b) {
    return a.wButtons == b.wButtons &&
           a.bLeftTrigger == b.bLeftTrigger &&
           a.bRightTrigger == b.bRightTrigger &&
           a.sThumbLX == b.sThumbLX &&
           a.sThumbLY == b.sThumbLY &&
           a.sThumbRX == b.sThumbRX &&
           a.sThumbRY == b.sThumbRY;
}

} // namespace

bool ParseDualSenseInputReport(const uint8_t* report,
                               size_t len,
                               bool touchpadClickAsBack,
                               int stickDeadzone,
                               BridgedXInputGamepad& outGamepad,
                               bool isBluetoothDevice,
                               bool touchpadSplitClick) {
    if (!report || len < 10) return false;

    const uint8_t reportId = report[0];
    uint8_t lx = 128, ly = 128, rx = 128, ry = 128;
    uint8_t l2 = 0, r2 = 0;
    uint8_t b0 = 0x08, b1 = 0, b2 = 0;
    bool hasTouch0 = false;
    uint16_t touch0X = 0;

    if (reportId == 0x31 && len >= 12) {
        // Bluetooth extended 78-byte report (report[1] is BT header, payload shifted by +1)
        lx = report[2];
        ly = report[3];
        rx = report[4];
        ry = report[5];
        l2 = report[6];
        r2 = report[7];
        b0 = report[9];
        b1 = report[10];
        b2 = report[11];
        if (len >= 38 && (report[34] & 0x80u) == 0u) {
            hasTouch0 = true;
            touch0X = static_cast<uint16_t>(report[35]) |
                      static_cast<uint16_t>((report[36] & 0x0Fu) << 8);
        }
    } else if (reportId == 0x01 && (len == 10 || isBluetoothDevice)) {
        // Bluetooth legacy short 10-byte report (Windows HID pads ReadFile buffer to 78B on BT!)
        lx = report[1];
        ly = report[2];
        rx = report[3];
        ry = report[4];
        b0 = report[5];
        b1 = report[6];
        b2 = report[7];
        l2 = report[8];
        r2 = report[9];
    } else if (reportId == 0x01 && len >= 11) {
        // USB 64-byte report (and DSX Virtual USB DualSense!)
        lx = report[1];
        ly = report[2];
        rx = report[3];
        ry = report[4];
        l2 = report[5];
        r2 = report[6];
        // report[7] = sequence counter
        b0 = report[8];
        b1 = report[9];
        b2 = report[10];
        if (len >= 37 && (report[33] & 0x80u) == 0u) {
            hasTouch0 = true;
            touch0X = static_cast<uint16_t>(report[34]) |
                      static_cast<uint16_t>((report[35] & 0x0Fu) << 8);
        }
    } else {
        return false;
    }

    uint16_t buttons = HatToDpadMask(b0 & 0x0F);
    if (b0 & 0x10) buttons |= kXiX;             // Square   -> X
    if (b0 & 0x20) buttons |= kXiA;             // Cross    -> A
    if (b0 & 0x40) buttons |= kXiB;             // Circle   -> B
    if (b0 & 0x80) buttons |= kXiY;             // Triangle -> Y

    if (b1 & 0x01) buttons |= kXiLeftShoulder;  // L1       -> LB
    if (b1 & 0x02) buttons |= kXiRightShoulder; // R1       -> RB
    if (b1 & 0x10) buttons |= kXiBack;          // Create   -> Back
    if (b1 & 0x20) buttons |= kXiStart;         // Options  -> Start
    if (b1 & 0x40) buttons |= kXiLeftThumb;     // L3       -> LS
    if (b1 & 0x80) buttons |= kXiRightThumb;    // R3       -> RS

    if (b2 & 0x02) {
        if (touchpadSplitClick) {
            // DualSense touchpad X spans 0..1919; left half -> Back, right half -> Start.
            if (hasTouch0 && touch0X >= 960u) buttons |= kXiStart;
            else buttons |= kXiBack;
        } else if (touchpadClickAsBack) {
            buttons |= kXiBack;                 // Touchpad Click -> Back (Map / Gear)
        }
    }

    outGamepad.wButtons = buttons;
    outGamepad.bLeftTrigger = l2;
    outGamepad.bRightTrigger = r2;
    MapStickPair(lx, ly, stickDeadzone, outGamepad.sThumbLX, outGamepad.sThumbLY);
    MapStickPair(rx, ry, stickDeadzone, outGamepad.sThumbRX, outGamepad.sThumbRY);
    return true;
}

void BridgedInputCache::Publish(const BridgedXInputGamepad& gamepad, uint64_t nowMs) {
    if (!valid_ || nowMs - lastReportMs_ >= kMaxAgeMs || !SameGamepad(state_.Gamepad, gamepad)) {
        state_.Gamepad = gamepad;
        ++state_.dwPacketNumber;
    }
    valid_ = true;
    lastReportMs_ = nowMs;
}

bool BridgedInputCache::Read(BridgedXInputState& out, uint64_t nowMs) const {
    if (!valid_ || nowMs - lastReportMs_ >= kMaxAgeMs) {
        out = {};
        return false;
    }
    out = state_;
    return true;
}

void BridgedInputCache::Invalidate() {
    state_.Gamepad = {};
    valid_ = false;
    lastReportMs_ = 0;
}

DualSenseInputBridge::~DualSenseInputBridge() {
    Stop();
}

void DualSenseInputBridge::Start(bool touchpadClickAsBack, int stickDeadzone, bool touchpadSplitClick) {
    if (running_.exchange(true)) return;
    touchpadAsBack_.store(touchpadClickAsBack, std::memory_order_relaxed);
    touchpadSplitClick_.store(touchpadSplitClick, std::memory_order_relaxed);
    stickDeadzone_.store(std::clamp(stickDeadzone, 0, 12000), std::memory_order_relaxed);

    std::lock_guard<std::mutex> lock(stateMtx_);
    stopEvent_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    bindingEvent_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!stopEvent_ || !bindingEvent_) {
        if (stopEvent_) CloseHandle(stopEvent_);
        if (bindingEvent_) CloseHandle(bindingEvent_);
        stopEvent_ = bindingEvent_ = nullptr;
        running_.store(false);
        return;
    }
    readerThread_ = std::thread(&DualSenseInputBridge::ReaderLoop, this);
}

void DualSenseInputBridge::UpdateOptions(bool touchpadClickAsBack, int stickDeadzone, bool touchpadSplitClick) {
    touchpadAsBack_.store(touchpadClickAsBack, std::memory_order_relaxed);
    touchpadSplitClick_.store(touchpadSplitClick, std::memory_order_relaxed);
    stickDeadzone_.store(std::clamp(stickDeadzone, 0, 12000), std::memory_order_relaxed);
}

void DualSenseInputBridge::Stop() {
    if (!running_.exchange(false)) return;
    if (stopEvent_) {
        SetEvent(static_cast<HANDLE>(stopEvent_));
    }
    if (readerThread_.joinable()) {
        readerThread_.join();
    }
    std::lock_guard<std::mutex> lock(stateMtx_);
    if (stopEvent_) CloseHandle(stopEvent_);
    if (bindingEvent_) CloseHandle(bindingEvent_);
    stopEvent_ = bindingEvent_ = nullptr;
    cache_.Invalidate();
}

void DualSenseInputBridge::SetBinding(const DeviceBinding& binding) {
    std::lock_guard<std::mutex> lock(stateMtx_);
    // A second device appearing must not interrupt a still-valid input stream.
    requested_.multiple = binding.multiple;
    if (requested_ == binding) return;
    requested_ = binding;
    ++bindingEpoch_;
    cache_.Invalidate();
    if (bindingEvent_) SetEvent(bindingEvent_);
}

void DualSenseInputBridge::InvalidateState() {
    std::lock_guard<std::mutex> lk(stateMtx_);
    cache_.Invalidate();
}

bool DualSenseInputBridge::IsConnected() const {
    BridgedXInputState state{};
    return GetState(state);
}

bool DualSenseInputBridge::GetState(BridgedXInputState& outState) const {
    std::lock_guard<std::mutex> lk(stateMtx_);
    return cache_.Read(outState, bsi_ds::FeedbackNowMs());
}

void DualSenseInputBridge::ReaderLoop() {
    HANDLE ioEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!ioEvent) return;

    std::vector<uint8_t> reportBuf(128);
    HANDLE waitHandles[] = { stopEvent_, bindingEvent_, ioEvent };
    while (running_.load(std::memory_order_relaxed)) {
        DeviceBinding request;
        uint64_t epoch = 0;
        {
            std::lock_guard<std::mutex> lock(stateMtx_);
            request = requested_;
            epoch = bindingEpoch_;
            ResetEvent(bindingEvent_);
        }
        // An explicit route is authoritative, including an unavailable/ambiguous
        // result. A silent selected handle must never leak input from another pad.
        const auto selected = request.ambiguous ? request :
                              SelectDualSense(EnumerateDualSenseDevices(), request);
        HANDLE hDev = OpenBoundDualSense(selected, false);
        if (!hDev) {
            if (WaitForMultipleObjects(2, waitHandles, FALSE, 750) == WAIT_OBJECT_0) break;
            continue;
        }

        const bool isBtDevice = selected.bluetooth;
        const auto inputLen = selected.inputLength;
        log::Info("DualSense Input Bridge opened (read-only HID: PID=0x%04X, reportLen=%u, bt=%d, virtual=%d)",
                  static_cast<unsigned>(selected.productId), static_cast<unsigned>(inputLen),
                  isBtDevice ? 1 : 0, selected.virtualHid ? 1 : 0);
        InvalidateState();
        bool gotAnyReport = false;
        uint64_t lastValidMs = bsi_ds::FeedbackNowMs();

        while (running_.load(std::memory_order_relaxed)) {
            if (WaitForSingleObject(bindingEvent_, 0) == WAIT_OBJECT_0 ||
                bsi_ds::FeedbackNowMs() - lastValidMs >= (gotAnyReport ? 6000u : 4000u)) break;
            ResetEvent(ioEvent);
            OVERLAPPED ov{};
            ov.hEvent = ioEvent;
            DWORD bytesRead = 0;

            BOOL ok = ReadFile(hDev, reportBuf.data(), inputLen, &bytesRead, &ov);
            if (!ok) {
                DWORD err = GetLastError();
                if (err == ERROR_IO_PENDING) {
                    const DWORD w = WaitForMultipleObjects(3, waitHandles, FALSE, 2000);
                    if (w != WAIT_OBJECT_0 + 2) {
                        // Drain the overlapped request before releasing its stack storage,
                        // even when the I/O raced a stop or route-change notification.
                        CancelIoEx(hDev, &ov);
                        GetOverlappedResult(hDev, &ov, &bytesRead, TRUE);
                        if (w == WAIT_TIMEOUT) continue;
                        break;
                    }
                    if (!GetOverlappedResult(hDev, &ov, &bytesRead, FALSE)) {
                        break; // Device unplugged / error
                    }
                } else {
                    break; // Device unplugged / error
                }
            }

            if (bytesRead >= 10) {
                BridgedXInputGamepad parsed{};
                if (ParseDualSenseInputReport(reportBuf.data(), bytesRead,
                                              touchpadAsBack_.load(std::memory_order_relaxed),
                                              stickDeadzone_.load(std::memory_order_relaxed),
                                              parsed,
                                              isBtDevice,
                                              touchpadSplitClick_.load(std::memory_order_relaxed))) {
                    gotAnyReport = true;
                    lastValidMs = bsi_ds::FeedbackNowMs();
                    std::lock_guard<std::mutex> lk(stateMtx_);
                    if (epoch != bindingEpoch_ || !running_.load(std::memory_order_relaxed)) break;
                    reportsRead_.fetch_add(1, std::memory_order_relaxed);
                    cache_.Publish(parsed, lastValidMs);
                }
            }
        }

        InvalidateState();
        CloseHandle(hDev);
        if (running_.load(std::memory_order_relaxed)) {
            log::Info("DualSense Input Bridge disconnected/re-scanning...");
            WaitForMultipleObjects(2, waitHandles, FALSE, 350);
        }
    }

    CloseHandle(ioEvent);
}

} // namespace bsi_ds
