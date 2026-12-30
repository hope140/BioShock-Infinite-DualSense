#pragma once

#include "common/config.h"
#include "transport/controller_backend.h"
#include "transport/dsx_pipe_backend.h"
#include "transport/dsx_udp_backend.h"
#include "transport/dualsense_hid_backend.h"

#include <future>
#include <memory>
#include <vector>

namespace bsi_ds {

// Coordinates DSX pipe / UDP, DSX virtual USB passthrough and direct HID output.
class TransportManager {
public:
    explicit TransportManager(const ModConfig& cfg);
    ~TransportManager();

    // With injected backends neither HID enumeration nor DSX profile discovery touches the host.
    TransportManager(const ModConfig& cfg,
                     std::unique_ptr<IControllerBackend> primaryOverride,
                     std::unique_ptr<IControllerBackend> fallbackOverride = nullptr,
                     std::vector<DeviceBinding> simulatedDevices = {});

    void UpdateConfig(const ModConfig& cfg);

    // Also request a full sync when the backend or device changed without a disconnect.
    bool PollConnection(uint64_t nowMs);
    bool NeedsSync() const { return syncPending_ && IsDualSenseActive(); }

    // Sends a frame through the active backend; handles disconnect gracefully.
    bool SendFrame(const ControllerOutputFrame& frame, uint64_t nowMs);

    // Resets controller to neutral/user profile on pause or shutdown.
    bool ResetController();
    void Shutdown();
    // Drops all handles/sockets without emitting any reset packet (safe when yielding to game).
    void DetachWithoutReset();

    const BackendCapabilities& Capabilities() const { return caps_; }
    bool IsDualSenseActive() const { return caps_.controllerConnected && caps_.compatibleDevice; }
    // Expose the selected endpoint just before a write, including the first one.
    ResetTarget SelectedTarget() const {
        return active_ && IsDualSenseActive() ? active_->OutputTarget(caps_) : ResetTarget{};
    }
    const ResetTarget& CurrentResetTarget() const { return resetTarget_; }

private:
    struct RetiredOutput {
        ResetTarget target{};
        IControllerBackend* simulated = nullptr; // Injected backends live until manager destruction.
        unsigned retries = 0;
    };
    void RetireOwner();
    void RetryRetired(bool closing);
    struct Discovery {
        std::vector<DeviceBinding> devices;
        bool checkDsx = true;
        uint64_t generation = 0;
    };
    std::future<Discovery> discovery_;
    uint64_t generation_ = 0;
    IControllerBackend* SelectActiveBackend(uint64_t nowMs, const Discovery* survey = nullptr);
    bool ProbeHid(const DeviceBinding& binding, BackendCapabilities& out);
    void BindDsx(BackendCapabilities& probe, const std::vector<DeviceBinding>& devices, uint64_t nowMs);
    void LogTransition(const BackendCapabilities& prev, const BackendCapabilities& cur);

    ModConfig cfg_;
    bool usingTestOverrides_ = false;
    std::vector<DeviceBinding> simulatedDevices_;
    bool detached_ = false;
    bool usingDsxVirtualHid_ = false;
    std::unique_ptr<IControllerBackend> pipeBackend_;
    std::unique_ptr<IControllerBackend> udpBackend_;
    std::unique_ptr<IControllerBackend> hidBackend_;
    IControllerBackend* active_ = nullptr;
    IControllerBackend* owner_ = nullptr;
    ResetTarget resetTarget_{};
    std::vector<RetiredOutput> retired_;

    BackendCapabilities caps_{};
    uint64_t lastProbeMs_ = 0;
    uint64_t lastDsxCheckMs_ = 0;
    uint64_t retryVirtualAfterMs_ = 0;
    bool syncPending_ = false;
    std::string lastLoggedDiag_;
};

} // namespace bsi_ds
