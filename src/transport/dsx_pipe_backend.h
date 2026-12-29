#pragma once

#include "transport/controller_backend.h"

#include <string>

namespace bsi_ds {

// Connects to DSX v3.1+ authenticated named pipe \\.\pipe\DSX.Mod.v1 (when user enables use_mod_pipe).
// Verifies server Authenticode signature before sending any protocol bytes.
class DsxPipeBackend final : public IControllerBackend {
public:
    explicit DsxPipeBackend(int controllerIndex = -1,
                            const std::wstring& pipeName = L"\\\\.\\pipe\\DSX.Mod.v1");
    ~DsxPipeBackend() override;

    const char* Name() const override { return "DSX-Pipe-v1"; }
    bool ProbeStatus(BackendCapabilities& outCaps) override;
    bool ApplyFrame(const ControllerOutputFrame& frame, BackendCapabilities& outCaps) override;
    bool ResetToDefault() override;
    ResetTarget OutputTarget(const BackendCapabilities& caps) const override;
    void Shutdown() override;
    void DetachWithoutReset() override;

private:
    bool EnsureConnected();
    bool VerifyPipeServer();
    bool ExchangeJson(const std::string& reqJson, BackendCapabilities& outCaps, int index);
    void ClosePipe();

    int controllerIndex_ = -1;
    int resolvedIndex_ = -1;
    std::string resolvedMac_;
    std::wstring pipeName_;
    void* pipeHandle_ = nullptr; // INVALID_HANDLE_VALUE / nullptr when closed
    unsigned long serverPid_ = 0;
};

} // namespace bsi_ds
