#pragma once

#include "transport/reset_target.h"

#include <windows.h>
#include <cstdint>
#include <cwchar>

namespace bsi_ds {

inline constexpr wchar_t kSessionArgument[] = L"BSIDS_SESSION_V2";

// Single writer. The watchdog reads only after the process handle is signalled.
// If the host dies during a copy the previously published slot is still intact.
struct WatchdogState {
    static constexpr DWORD kMagic = 0x32495342;
    DWORD magic = kMagic;
    DWORD hostPid = 0;
    volatile LONG published = 0;
    ResetTarget slots[2]{};

    void Publish(const ResetTarget& target) {
        const LONG current = published;
        if (slots[current] == target) return;
        slots[1 - current] = target;
        InterlockedExchange(&published, 1 - current);
    }
};

inline HANDLE DecodeSessionHandle(const wchar_t* arg) {
    if (!arg || !*arg || std::wcsspn(arg, L"0123456789") != std::wcslen(arg)) return nullptr;
    const auto value = std::wcstoull(arg, nullptr, 10);
    if (!value || value >= UINTPTR_MAX) return nullptr;
    return reinterpret_cast<HANDLE>(static_cast<uintptr_t>(value));
}

inline bool WaitForResetTarget(const wchar_t* mappingArg, const wchar_t* processArg, ResetTarget& out) {
    out = {};
    const HANDLE mapping = DecodeSessionHandle(mappingArg);
    const HANDLE host = DecodeSessionHandle(processArg);
    const DWORD pid = host ? GetProcessId(host) : 0;
    if (!mapping || !pid || pid == GetCurrentProcessId()) return false;
    const auto* state = static_cast<const WatchdogState*>(
        MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, sizeof(WatchdogState)));
    if (!state) return false;
    bool ok = state->magic == WatchdogState::kMagic && state->hostPid == pid &&
              WaitForSingleObject(host, INFINITE) == WAIT_OBJECT_0;
    if (ok) {
        const LONG slot = state->published;
        if (slot == 0 || slot == 1) out = state->slots[slot];
        else ok = false;
    }
    UnmapViewOfFile(state);
    CloseHandle(mapping);
    CloseHandle(host);
    return ok;
}

} // namespace bsi_ds
