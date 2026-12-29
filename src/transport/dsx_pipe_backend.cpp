#include "transport/dsx_pipe_backend.h"
#include "transport/dsx_protocol.h"

#include <windows.h>
#include <softpub.h>
#include <wintrust.h>

#include <vector>

namespace bsi_ds {
namespace {

constexpr uint32_t kMaxPipePayload = 65507;
constexpr DWORD kPipeIoTimeoutMs = 60;

bool WriteAll(HANDLE h, const void* data, size_t len) {
    HANDLE ev = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!ev) return false;
    const uint8_t* p = static_cast<const uint8_t*>(data);
    size_t done = 0;
    bool okAll = true;
    while (done < len) {
        ResetEvent(ev);
        OVERLAPPED ov{};
        ov.hEvent = ev;
        DWORD w = 0;
        BOOL ok = WriteFile(h, p + done, static_cast<DWORD>(len - done), &w, &ov);
        if (!ok) {
            if (GetLastError() != ERROR_IO_PENDING) {
                okAll = false;
                break;
            }
            const DWORD wr = WaitForSingleObject(ev, kPipeIoTimeoutMs);
            if (wr != WAIT_OBJECT_0) {
                CancelIoEx(h, &ov);
                GetOverlappedResult(h, &ov, &w, TRUE);
                okAll = false;
                break;
            }
            if (!GetOverlappedResult(h, &ov, &w, FALSE)) {
                okAll = false;
                break;
            }
        }
        if (w == 0) {
            okAll = false;
            break;
        }
        done += w;
    }
    CloseHandle(ev);
    return okAll;
}

bool ReadAll(HANDLE h, void* data, size_t len) {
    HANDLE ev = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!ev) return false;
    uint8_t* p = static_cast<uint8_t*>(data);
    size_t done = 0;
    bool okAll = true;
    while (done < len) {
        ResetEvent(ev);
        OVERLAPPED ov{};
        ov.hEvent = ev;
        DWORD r = 0;
        BOOL ok = ReadFile(h, p + done, static_cast<DWORD>(len - done), &r, &ov);
        if (!ok) {
            if (GetLastError() != ERROR_IO_PENDING) {
                okAll = false;
                break;
            }
            const DWORD wr = WaitForSingleObject(ev, kPipeIoTimeoutMs);
            if (wr != WAIT_OBJECT_0) {
                CancelIoEx(h, &ov);
                GetOverlappedResult(h, &ov, &r, TRUE);
                okAll = false;
                break;
            }
            if (!GetOverlappedResult(h, &ov, &r, FALSE)) {
                okAll = false;
                break;
            }
        }
        if (r == 0) {
            okAll = false;
            break;
        }
        done += r;
    }
    CloseHandle(ev);
    return okAll;
}

} // namespace

DsxPipeBackend::DsxPipeBackend(int controllerIndex, const std::wstring& pipeName)
    : controllerIndex_(controllerIndex), pipeName_(pipeName) {}

DsxPipeBackend::~DsxPipeBackend() {
    Shutdown();
}

void DsxPipeBackend::ClosePipe() {
    if (pipeHandle_ && pipeHandle_ != INVALID_HANDLE_VALUE) {
        CloseHandle(static_cast<HANDLE>(pipeHandle_));
    }
    pipeHandle_ = nullptr;
    serverPid_ = 0;
}

bool DsxPipeBackend::VerifyPipeServer() {
    HANDLE h = static_cast<HANDLE>(pipeHandle_);
    ULONG pid = 0;
    if (!GetNamedPipeServerProcessId(h, &pid) || pid == 0) return false;

    HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!proc) return false;

    wchar_t imgPath[MAX_PATH * 2] = {};
    DWORD pathLen = static_cast<DWORD>(_countof(imgPath));
    bool ok = QueryFullProcessImageNameW(proc, 0, imgPath, &pathLen) != FALSE;
    CloseHandle(proc);
    if (!ok) return false;

    // Require signed DSX executable via offline WinVerifyTrust (matching Paliverse SDK security discipline)
    WINTRUST_FILE_INFO fileInfo{};
    fileInfo.cbStruct = sizeof(fileInfo);
    fileInfo.pcwszFilePath = imgPath;

    GUID policyGuid = WINTRUST_ACTION_GENERIC_VERIFY_V2;
    WINTRUST_DATA wt{};
    wt.cbStruct = sizeof(wt);
    wt.dwUIChoice = WTD_UI_NONE;
    wt.fdwRevocationChecks = WTD_REVOKE_NONE;
    wt.dwUnionChoice = WTD_CHOICE_FILE;
    wt.pFile = &fileInfo;
    wt.dwStateAction = WTD_STATEACTION_VERIFY;
    wt.dwProvFlags = WTD_CACHE_ONLY_URL_RETRIEVAL;

    LONG status = WinVerifyTrust(nullptr, &policyGuid, &wt);
    wt.dwStateAction = WTD_STATEACTION_CLOSE;
    WinVerifyTrust(nullptr, &policyGuid, &wt);

    if (status != ERROR_SUCCESS) return false;

    // Also require DSX in the image path
    std::wstring lowerPath(imgPath);
    for (wchar_t& ch : lowerPath) {
        if (ch >= L'A' && ch <= L'Z') ch = static_cast<wchar_t>(ch - L'A' + L'a');
    }
    if (lowerPath.find(L"dsx") == std::wstring::npos) return false;

    serverPid_ = pid;
    return true;
}

bool DsxPipeBackend::EnsureConnected() {
    if (pipeHandle_ && pipeHandle_ != INVALID_HANDLE_VALUE) {
        ULONG pid = 0;
        if (GetNamedPipeServerProcessId(static_cast<HANDLE>(pipeHandle_), &pid) && pid == serverPid_) {
            return true;
        }
        ClosePipe();
    }

    if (!WaitNamedPipeW(pipeName_.c_str(), 15)) {
        return false;
    }

    // Identification impersonation level only (never grant server client impersonation privileges)
    HANDLE h = CreateFileW(pipeName_.c_str(),
                           GENERIC_READ | GENERIC_WRITE,
                           0,
                           nullptr,
                           OPEN_EXISTING,
                           FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION,
                           nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;

    DWORD mode = PIPE_READMODE_BYTE;
    SetNamedPipeHandleState(h, &mode, nullptr, nullptr);
    pipeHandle_ = h;

    if (!VerifyPipeServer()) {
        ClosePipe();
        return false;
    }
    return true;
}

bool DsxPipeBackend::ExchangeJson(const std::string& reqJson, BackendCapabilities& outCaps, int index) {
    outCaps = {};
    outCaps.backendName = Name();
    if (reqJson.empty() || reqJson.size() > kMaxPipePayload) return false;
    const auto previousPid = serverPid_;
    if (!EnsureConnected() || (previousPid && previousPid != serverPid_)) {
        outCaps.serverReachable = false;
        return false;
    }

    HANDLE h = static_cast<HANDLE>(pipeHandle_);
    uint32_t len = static_cast<uint32_t>(reqJson.size());
    uint8_t prefix[4] = {
        static_cast<uint8_t>(len & 0xFF),
        static_cast<uint8_t>((len >> 8) & 0xFF),
        static_cast<uint8_t>((len >> 16) & 0xFF),
        static_cast<uint8_t>((len >> 24) & 0xFF),
    };

    if (!WriteAll(h, prefix, 4) || !WriteAll(h, reqJson.data(), reqJson.size())) {
        ClosePipe();
        outCaps.serverReachable = false;
        return false;
    }

    uint8_t respPrefix[4] = {};
    if (!ReadAll(h, respPrefix, 4)) {
        ClosePipe();
        outCaps.serverReachable = false;
        return false;
    }
    uint32_t respLen = static_cast<uint32_t>(respPrefix[0]) |
                       (static_cast<uint32_t>(respPrefix[1]) << 8) |
                       (static_cast<uint32_t>(respPrefix[2]) << 16) |
                       (static_cast<uint32_t>(respPrefix[3]) << 24);
    if (respLen == 0 || respLen > kMaxPipePayload) {
        ClosePipe();
        outCaps.serverReachable = false;
        return false;
    }

    std::string resp(respLen, '\0');
    if (!ReadAll(h, resp.data(), respLen)) {
        ClosePipe();
        outCaps.serverReachable = false;
        return false;
    }

    const bool ok = ParseDsxResponseJson(resp, index, outCaps, resolvedIndex_, resolvedMac_);
    outCaps.serverReachable = true;
    if (!ok) outCaps.controllerConnected = false;
    return ok;
}

bool DsxPipeBackend::ProbeStatus(BackendCapabilities& outCaps) {
    const bool ok = ExchangeJson(BuildDsxStatusJson(), outCaps, controllerIndex_);
    if (ok && outCaps.controllerConnected) {
        resolvedIndex_ = outCaps.dsxIndex;
        resolvedMac_ = outCaps.dsxMac;
    }
    return ok;
}

bool DsxPipeBackend::ApplyFrame(const ControllerOutputFrame& frame, BackendCapabilities& outCaps) {
    const int index = resolvedIndex_ < 0 ? controllerIndex_ : resolvedIndex_;
    return ExchangeJson(BuildDsxPacketJson(frame, index), outCaps, index) &&
           outCaps.controllerConnected && outCaps.compatibleDevice;
}

ResetTarget DsxPipeBackend::OutputTarget(const BackendCapabilities& caps) const {
    return DsxOutputTarget(caps, ResetBackend::DsxPipe, serverPid_, 0);
}

bool DsxPipeBackend::ResetToDefault() {
    ControllerOutputFrame frame;
    frame.resetToUserProfile = true;
    BackendCapabilities caps;
    return ApplyFrame(frame, caps);
}

void DsxPipeBackend::Shutdown() {
    ClosePipe();
}

void DsxPipeBackend::DetachWithoutReset() {
    ClosePipe();
}

} // namespace bsi_ds
