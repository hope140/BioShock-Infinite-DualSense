#pragma once

#include "transport/controller_backend.h"

#include <cstdint>
#include <string>

namespace bsi_ds {

class DsxUdpBackend final : public IControllerBackend {
public:
    explicit DsxUdpBackend(int controllerIndex = -1,
                           uint16_t portOverride = 0,
                           const std::string& host = "127.0.0.1");
    ~DsxUdpBackend() override;

    const char* Name() const override { return "DSX-UDP"; }
    bool ProbeStatus(BackendCapabilities& outCaps) override;
    bool ApplyFrame(const ControllerOutputFrame& frame, BackendCapabilities& outCaps) override;
    bool ResetToDefault() override;
    ResetTarget OutputTarget(const BackendCapabilities& caps) const override;
    void Shutdown() override;
    void DetachWithoutReset() override;

    uint16_t ResolvedPort() const { return port_; }
    void SetTimeoutMs(int ms) { timeoutMs_ = ms; }

private:
    bool EnsureSocket();
    bool ExchangeJson(const std::string& reqJson, BackendCapabilities& outCaps, bool refreshPort);

    int controllerIndex_ = -1;
    int resolvedIndex_ = -1;
    std::string resolvedMac_;
    uint16_t portOverride_ = 0;
    uint16_t port_ = 6969;
    std::string host_;
    int timeoutMs_ = 60;
    uintptr_t sock_ = ~static_cast<uintptr_t>(0);
    bool wsaInit_ = false;
};

} // namespace bsi_ds
