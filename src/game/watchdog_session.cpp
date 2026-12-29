#include "game/watchdog_session.h"

#include <algorithm>
#include <new>
#include <vector>

namespace bsi_ds {
namespace {

struct Handle {
    HANDLE value = nullptr;
    ~Handle() { if (value && value != INVALID_HANDLE_VALUE) CloseHandle(value); }
};

// Legacy watchdogs interpret a non-numeric argument as a manual global reset.
// Refuse mixed installations before starting the child.
bool SupportsSession(const std::wstring& path) {
    Handle exe{CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr)};
    if (exe.value == INVALID_HANDLE_VALUE) return false;
    const DWORD size = GetFileSize(exe.value, nullptr);
    if (!size || size > 16 * 1024 * 1024) return false;
    std::vector<unsigned char> image(size);
    DWORD read = 0;
    if (!ReadFile(exe.value, image.data(), size, &read, nullptr) || read != size) return false;
    const auto* tag = reinterpret_cast<const unsigned char*>(kSessionArgument);
    return std::search(image.begin(), image.end(), tag, tag + sizeof(kSessionArgument)) != image.end();
}

} // namespace

WatchdogSession::~WatchdogSession() {
    if (state_) UnmapViewOfFile(state_);
    if (child_) CloseHandle(child_);
}

bool WatchdogSession::Start(HMODULE module, HANDLE host) {
    if (child_) {
        if (WaitForSingleObject(child_, 0) == WAIT_TIMEOUT) return true;
        CloseHandle(child_);
        child_ = nullptr;
        if (state_) UnmapViewOfFile(state_);
        state_ = nullptr;
    }
    std::wstring path(32768, L'\0');
    const DWORD count = GetModuleFileNameW(module, path.data(), static_cast<DWORD>(path.size()));
    if (!count || count >= path.size()) return false;
    path.resize(count);
    const size_t slash = path.find_last_of(L"\\/");
    if (slash == std::wstring::npos) return false;
    path.replace(slash + 1, std::wstring::npos, L"BSIDualSenseWatchdog.exe");
    if (!SupportsSession(path)) return false;

    Handle mapping{CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0,
                                      sizeof(WatchdogState), nullptr)};
    if (!mapping.value) return false;
    Handle readOnly, process;
    const HANDLE self = GetCurrentProcess();
    if (!DuplicateHandle(self, mapping.value, self, &readOnly.value, FILE_MAP_READ, TRUE, 0) ||
        !DuplicateHandle(self, host, self, &process.value, SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION,
                         TRUE, 0)) return false;

    // Explicitly inherit just the two restricted handles, even in a host with other inheritable handles.
    HANDLE handles[] = {readOnly.value, process.value};
    SIZE_T bytes = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &bytes);
    if (!bytes) return false;
    std::vector<BYTE> storage(bytes);
    STARTUPINFOEXW info{};
    info.StartupInfo.cb = sizeof(info);
    info.StartupInfo.dwFlags = STARTF_USESHOWWINDOW;
    info.StartupInfo.wShowWindow = SW_HIDE;
    info.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
    std::wstring cmd = L"\"" + path + L"\" " + kSessionArgument + L" " +
                       std::to_wstring(reinterpret_cast<uintptr_t>(readOnly.value)) + L" " +
                       std::to_wstring(reinterpret_cast<uintptr_t>(process.value));
    if (!InitializeProcThreadAttributeList(info.lpAttributeList, 1, 0, &bytes)) return false;
    PROCESS_INFORMATION pi{};
    void* view = MapViewOfFile(mapping.value, FILE_MAP_WRITE, 0, 0, sizeof(WatchdogState));
    if (view) {
        auto* state = new (view) WatchdogState{};
        state->hostPid = GetProcessId(process.value);
        if (state->hostPid &&
            UpdateProcThreadAttribute(info.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                                      handles, sizeof(handles), nullptr, nullptr) &&
            CreateProcessW(path.c_str(), cmd.data(), nullptr, nullptr, TRUE,
                           CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT, nullptr, nullptr,
                           &info.StartupInfo, &pi)) {
            CloseHandle(pi.hThread);
            child_ = pi.hProcess;
            state_ = state;
        } else {
            UnmapViewOfFile(view);
        }
    }
    DeleteProcThreadAttributeList(info.lpAttributeList);
    return child_ != nullptr;
}

} // namespace bsi_ds
