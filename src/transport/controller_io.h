#pragma once

#include "common/latency_stats.h"
#include "transport/transport_manager.h"
#include <chrono>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <thread>

namespace bsi_ds {

// A snapshot never exposes the backend's handles. epoch identifies the route for
// which an incremental frame was computed, not just connected/disconnected state.
struct IoStatus {
    BackendCapabilities caps{};
    uint64_t epoch = 1; // command fence, includes pause/reset
    uint64_t route = 1; // actual endpoint or connection change only
    uint64_t heartbeatMs = 0;
    uint64_t lastPulseMs = 0;
    uint32_t failedWrites = 0;
    uint32_t expiredPulses = 0;
    // Successful deliveries on this route only. Ack is SendFrame's return,
    // before watchdog bookkeeping, not a physical trigger or motor response.
    LatencySummary queueToAck{};
    LatencySummary backendWrite{};
    LatencySummary eventToAck{};
    bool confirmed = false;
    ControllerOutputFrame applied{};

    bool Connected() const { return caps.controllerConnected && caps.compatibleDevice; }
    bool Responsive(uint64_t now) const {
        return heartbeatMs && (now <= heartbeatMs || now - heartbeatMs < 700);
    }
};

// The producer never waits for a probe, device write or DSX reply. The consumer
// owns the transport for its whole lifetime. At most one unsent delta is retained.
class ControllerIo {
public:
    using TargetObserver = std::function<void(bool, const ResetTarget&)>;
    explicit ControllerIo(const ModConfig& cfg, TargetObserver observer = {},
                          std::unique_ptr<TransportManager> manager = {});
    ~ControllerIo();

    IoStatus Snapshot() const;
    void UpdateConfig(const ModConfig& cfg);
    bool Submit(const ControllerOutputFrame& frame, uint64_t epoch);
    // Game only. The editor has an independent preview timeout.
    void RenewControl(uint64_t epoch, uint64_t now);
    // Reset has priority over pending output. Only explicit UI operations wait for it.
    bool Reset(bool wait = false);
    void Shutdown(bool reset = true);

private:
    void Run();
    void AdvanceLocked();
    void ClearLatencyLocked();
    void PublishLocked(bool sync, uint64_t now);
    uint64_t RequestResetLocked();

    mutable std::mutex mutex_;
    std::condition_variable wake_;
    std::condition_variable resetDone_;
    ModConfig cfg_;
    TargetObserver observer_;
    std::unique_ptr<TransportManager> manager_;
    IoStatus status_;
    LatencyWindow queueLatency_, writeLatency_, eventLatency_;
    std::chrono::steady_clock::time_point enqueuedAt_{};
    ControllerOutputFrame pending_{};
    uint64_t controlUntil_ = 0;
    uint64_t pendingSince_ = 0;
    uint64_t pulseSince_ = 0;
    uint64_t resetRequested_ = 0;
    uint64_t resetCompleted_ = 0;
    bool resetOk_ = true;
    bool stopping_ = false;
    bool detach_ = false;
    bool reconfigure_ = false;
    bool hasPending_ = false;
    bool writing_ = false;
    bool needsReset_ = false;
    bool awaitingSync_ = false;
    std::thread thread_;
};

} // namespace bsi_ds
