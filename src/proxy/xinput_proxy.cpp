// xinput1_3.dll proxy shim for BioShock Infinite: Legacy Edition.
// Adapted from NachCTE/bioshock-vr-reborn (MIT License).
//
// Forwards all XInput exports to the real system xinput1_3.dll in SysWOW64
// and loads BSIDualSense.dll from the same folder. Leaves dinput8.dll completely
// untouched for full compatibility with PlayStation button prompt mods.

#include <windows.h>

#include <mutex>
#include <shared_mutex>
#include <string>

namespace {

struct RawVibration {
    WORD wLeftMotorSpeed;
    WORD wRightMotorSpeed;
};

using GetStateFn        = DWORD(WINAPI*)(DWORD, void*);
using SetStateFn        = DWORD(WINAPI*)(DWORD, void*);
using GetCapabilitiesFn = DWORD(WINAPI*)(DWORD, DWORD, void*);
using EnableFn          = void(WINAPI*)(BOOL);
using GetDSoundGuidsFn  = DWORD(WINAPI*)(DWORD, GUID*, GUID*);
using GetBatteryInfoFn  = DWORD(WINAPI*)(DWORD, BYTE, void*);
using GetKeystrokeFn    = DWORD(WINAPI*)(DWORD, DWORD, void*);

using PostGetStateHook        = void(WINAPI*)(DWORD userIndex, void* state, DWORD* result);
using PreSetStateHook         = BOOL(WINAPI*)(DWORD userIndex, void* vibration);
using PostGetCapabilitiesHook = void(WINAPI*)(DWORD userIndex, DWORD flags, void* caps, DWORD* result);

struct RealXInput {
    HMODULE module = nullptr;
    GetStateFn GetState = nullptr;
    GetStateFn GetStateEx = nullptr;
    SetStateFn SetState = nullptr;
    GetCapabilitiesFn GetCapabilities = nullptr;
    EnableFn Enable = nullptr;
    GetDSoundGuidsFn GetDSoundGuids = nullptr;
    GetBatteryInfoFn GetBatteryInfo = nullptr;
    GetKeystrokeFn GetKeystroke = nullptr;
};

RealXInput g_real{};
std::once_flag g_initOnce;
// Unregistering must also drain callers which fetched an old callback but have
// not entered the DLL yet. Never hold this lock while forwarding to system XInput.
std::shared_mutex g_callbackLock;
PostGetStateHook g_postGetState = nullptr;
PreSetStateHook g_preSetState = nullptr;
PostGetCapabilitiesHook g_postGetCapabilities = nullptr;

void LoadReal() {
    wchar_t path[MAX_PATH] = {};
    UINT len = GetSystemDirectoryW(path, MAX_PATH);
    if (len == 0 || len >= MAX_PATH - 16) return;
    lstrcatW(path, L"\\xinput1_3.dll");

    g_real.module = LoadLibraryW(path);
    if (!g_real.module) return;

    g_real.GetState        = reinterpret_cast<GetStateFn>(GetProcAddress(g_real.module, "XInputGetState"));
    g_real.GetStateEx      = reinterpret_cast<GetStateFn>(GetProcAddress(g_real.module, MAKEINTRESOURCEA(100)));
    g_real.SetState        = reinterpret_cast<SetStateFn>(GetProcAddress(g_real.module, "XInputSetState"));
    g_real.GetCapabilities = reinterpret_cast<GetCapabilitiesFn>(GetProcAddress(g_real.module, "XInputGetCapabilities"));
    g_real.Enable          = reinterpret_cast<EnableFn>(GetProcAddress(g_real.module, "XInputEnable"));
    g_real.GetDSoundGuids  = reinterpret_cast<GetDSoundGuidsFn>(GetProcAddress(g_real.module, "XInputGetDSoundAudioDeviceGuids"));
    g_real.GetBatteryInfo  = reinterpret_cast<GetBatteryInfoFn>(GetProcAddress(g_real.module, "XInputGetBatteryInformation"));
    g_real.GetKeystroke    = reinterpret_cast<GetKeystrokeFn>(GetProcAddress(g_real.module, "XInputGetKeystroke"));
}

void LoadMod() {
    HMODULE self = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCWSTR>(&LoadMod), &self)) return;
    std::wstring path(32768, L'\0');
    const DWORD len = GetModuleFileNameW(self, path.data(), static_cast<DWORD>(path.size()));
    if (!len || len >= path.size()) return;
    path.resize(len);
    const size_t slash = path.find_last_of(L"\\/");
    if (slash == std::wstring::npos) return;
    path.replace(slash + 1, std::wstring::npos, L"BSIDualSense.dll");
    LoadLibraryW(path.c_str());
}

void EnsureInit() {
    std::call_once(g_initOnce, [] {
        LoadReal();
        LoadMod();
    });
}

DWORD WINAPI InitThread(LPVOID) {
    EnsureInit();
    return 0;
}

} // namespace

extern "C" {

DWORD WINAPI XInputGetState(DWORD userIndex, void* state) {
    EnsureInit();
    DWORD res = g_real.GetState ? g_real.GetState(userIndex, state) : ERROR_DEVICE_NOT_CONNECTED;
    std::shared_lock lock(g_callbackLock);
    if (g_postGetState) g_postGetState(userIndex, state, &res);
    return res;
}

DWORD WINAPI XInputGetStateEx(DWORD userIndex, void* state) {
    EnsureInit();
    DWORD res = g_real.GetStateEx ? g_real.GetStateEx(userIndex, state) : ERROR_DEVICE_NOT_CONNECTED;
    std::shared_lock lock(g_callbackLock);
    if (g_postGetState) g_postGetState(userIndex, state, &res);
    return res;
}

DWORD WINAPI XInputSetState(DWORD userIndex, void* vibration) {
    EnsureInit();
    RawVibration zeroVib{0, 0};
    void* target = vibration;
    BOOL intercepted = FALSE;
    {
        std::shared_lock lock(g_callbackLock);
        if (g_preSetState && g_preSetState(userIndex, vibration)) {
            target = &zeroVib;
            intercepted = TRUE;
        }
    }
    DWORD res = g_real.SetState ? g_real.SetState(userIndex, target) : ERROR_DEVICE_NOT_CONNECTED;
    if (intercepted && res == ERROR_DEVICE_NOT_CONNECTED) {
        return ERROR_SUCCESS;
    }
    return res;
}

DWORD WINAPI XInputGetCapabilities(DWORD userIndex, DWORD flags, void* caps) {
    EnsureInit();
    DWORD res = g_real.GetCapabilities ? g_real.GetCapabilities(userIndex, flags, caps) : ERROR_DEVICE_NOT_CONNECTED;
    std::shared_lock lock(g_callbackLock);
    if (g_postGetCapabilities) g_postGetCapabilities(userIndex, flags, caps, &res);
    return res;
}

void WINAPI XInputEnable(BOOL enable) {
    EnsureInit();
    if (g_real.Enable) g_real.Enable(enable);
}

DWORD WINAPI XInputGetDSoundAudioDeviceGuids(DWORD userIndex, GUID* render, GUID* capture) {
    EnsureInit();
    return g_real.GetDSoundGuids ? g_real.GetDSoundGuids(userIndex, render, capture) : ERROR_DEVICE_NOT_CONNECTED;
}

DWORD WINAPI XInputGetBatteryInformation(DWORD userIndex, BYTE devType, void* battery) {
    EnsureInit();
    return g_real.GetBatteryInfo ? g_real.GetBatteryInfo(userIndex, devType, battery) : ERROR_DEVICE_NOT_CONNECTED;
}

DWORD WINAPI XInputGetKeystroke(DWORD userIndex, DWORD reserved, void* keystroke) {
    EnsureInit();
    return g_real.GetKeystroke ? g_real.GetKeystroke(userIndex, reserved, keystroke) : ERROR_DEVICE_NOT_CONNECTED;
}

void WINAPI BSIDS_SetPostGetStateHook(PostGetStateHook hook) {
    std::unique_lock lock(g_callbackLock);
    g_postGetState = hook;
}

void WINAPI BSIDS_SetPreSetStateHook(PreSetStateHook hook) {
    std::unique_lock lock(g_callbackLock);
    g_preSetState = hook;
}

void WINAPI BSIDS_SetPostGetCapabilitiesHook(PostGetCapabilitiesHook hook) {
    std::unique_lock lock(g_callbackLock);
    g_postGetCapabilities = hook;
}

} // extern "C"

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(instance);
        // The game imports this proxy for its entire lifetime. Keep its callback
        // slots valid even if another module releases a transient reference.
        HMODULE retained = nullptr;
        if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                                reinterpret_cast<LPCWSTR>(instance), &retained)) return FALSE;
        HANDLE th = CreateThread(nullptr, 0, InitThread, nullptr, 0, nullptr);
        if (th) CloseHandle(th);
    }
    return TRUE;
}
