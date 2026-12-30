// Silent crash recovery. New game sessions publish only successful writes.
#include "transport/dsx_pipe_backend.h"
#include "transport/dsx_udp_backend.h"
#include "transport/dualsense_hid_backend.h"
#include "watchdog/session.h"

#include <windows.h>
#include <shellapi.h>

#include <cwchar>

namespace {

bool RecoverSession(const bsi_ds::ResetTarget& target) {
    using namespace bsi_ds;
    if (target.controllerIndex < -1 || target.controllerIndex > 7) return false;
    switch (target.backend) {
        case ResetBackend::None:
            return true; // No output or already reset by the game.
        case ResetBackend::DsxPipe: {
            if (!target.serverPid) return false;
            DsxPipeBackend pipe(target.controllerIndex);
            return ResetMatchingTarget(pipe, target);
        }
        case ResetBackend::DsxUdp: {
            if (!target.udpPort) return false;
            DsxUdpBackend udp(target.controllerIndex, target.udpPort);
            return ResetMatchingTarget(udp, target);
        }
        case ResetBackend::Hid: {
            DualSenseHidBackend hid;
            return ResetMatchingTarget(hid, target);
        }
        default:
            return false;
    }
}

// Compatibility for manual recovery and the existing PID / index / port API.
// An explicitly selected endpoint must never fall through to another controller.
bool LegacyReset(int controllerIdx, uint16_t udpPort) {
    using namespace bsi_ds;
    BackendCapabilities caps{};
    if (!udpPort) {
        DsxPipeBackend pipe(controllerIdx);
        if (pipe.ProbeStatus(caps)) {
            return caps.controllerConnected && caps.compatibleDevice && pipe.ResetToDefault();
        }
        if (caps.serverReachable) return false;
    }
    DsxUdpBackend udp(controllerIdx, udpPort);
    if (udp.ProbeStatus(caps)) {
        return caps.controllerConnected && caps.compatibleDevice && udp.ResetToDefault();
    }
    if (udpPort || controllerIdx != -1 || caps.serverReachable) return false;
    DualSenseHidBackend hid;
    return hid.ProbeStatus(caps) && caps.controllerConnected && hid.ResetToDefault();
}

bool ReadUnsigned(const wchar_t* arg, unsigned long long maximum, unsigned long long& out) {
    if (!*arg || std::wcsspn(arg, L"0123456789") != std::wcslen(arg)) return false;
    out = std::wcstoull(arg, nullptr, 10);
    return out <= maximum;
}

int RunWatchdog(int argc, LPWSTR* argv) {
    using namespace bsi_ds;
    if (argc > 1 && std::wcscmp(argv[1], kSessionArgument) == 0) {
        ResetTarget target{};
        if (argc != 4 || !WaitForResetTarget(argv[2], argv[3], target)) return 2;
        if (RecoverSession(target)) return 0;
        // Three bounded retries on the same endpoint after a transient HID/DSX busy state.
        static constexpr DWORD kRetryDelaysMs[] = {40, 80, 150};
        for (DWORD delayMs : kRetryDelaysMs) {
            Sleep(delayMs);
            if (RecoverSession(target)) return 0;
        }
        return 1;
    }

    unsigned long long pid = 0, index = 0, port = 0;
    const bool automatic = argc < 3 || std::wcscmp(argv[2], L"-1") == 0;
    if (argc > 4 || (argc >= 2 && !ReadUnsigned(argv[1], MAXDWORD, pid)) ||
        (!automatic && !ReadUnsigned(argv[2], 7, index)) ||
        (argc == 4 && !ReadUnsigned(argv[3], 65535, port))) return 2;

    if (pid) {
        if (pid == GetCurrentProcessId()) return 2;
        HANDLE process = OpenProcess(SYNCHRONIZE, FALSE, static_cast<DWORD>(pid));
        if (!process) return 2;
        const DWORD wait = WaitForSingleObject(process, INFINITE);
        CloseHandle(process);
        if (wait != WAIT_OBJECT_0) return 2;
    }
    return LegacyReset(automatic ? -1 : static_cast<int>(index), static_cast<uint16_t>(port)) ? 0 : 1;
}

} // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv) return 2;
    const int result = RunWatchdog(argc, argv);
    LocalFree(argv);
    return result;
}
