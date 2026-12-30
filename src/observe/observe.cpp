// Opt-in Win32 observer for the Steam 26635214 keyboard/mouse validation build.
// Separate from the shipping plugin. No controller backend, input changes or audio capture.
#include <windows.h>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <atomic>
#include "MinHook.h"
#include <share.h>
#include "game/patterns.h"
#include "game/interaction_points.h"

namespace {
namespace p = bsi_ds::patterns;
static_assert(sizeof(void *) == 4);
using U = uint32_t;
using Time = long long;
using F = void *;
const uint8_t *image;
Time freq, start;
Time ticks() {
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return t.QuadPart;
}
Time micros() {
    return (ticks() - start) * 1000000 / freq;
}

// All fields come from this process. Never retain a borrowed UE object on the writer.
template <class T> bool field(const void *obj, U offset, T &value) {
    auto addr = reinterpret_cast<uintptr_t>(obj);
    if (addr < 65536 || !p::ContainsRange(UINTPTR_MAX - addr, offset, sizeof(T)))
        return false;
    auto src = reinterpret_cast<const void *>(addr + offset);
    MEMORY_BASIC_INFORMATION mem{};
    if (!VirtualQuery(src, &mem, sizeof(mem)) || mem.State != MEM_COMMIT ||
        (mem.Protect & (PAGE_GUARD | PAGE_NOACCESS)) ||
        addr + offset + sizeof(T) - uintptr_t(mem.BaseAddress) > mem.RegionSize)
        return false;
    T temp{};
    if (!ReadProcessMemory(GetCurrentProcess(), src, &temp, sizeof(temp), nullptr))
        return false;
    value = temp;
    return true;
}
struct Event {
    Time us;
    const char *type;
    U a, b, c, d;
    float x, y, z;
    char label[80];
};
constexpr U capacity = 8192;
SRWLOCK lock = SRWLOCK_INIT;
Event ring[capacity];
U written, drained;
std::atomic<U> dropped{}, views{}, processCalls{}, positions{}, params{}, xiCalls{}, realSteps{};
void record(const char *type, U a = 0, U b = 0, U c = 0, U d = 0, float x = 0, float y = 0, float z = 0,
            const char *label = nullptr) {
    Event e{micros(), type, a, b, c, d, x, y, z, {}};
    if (label)
        std::strncpy(e.label, label, sizeof(e.label) - 1);
    if (!TryAcquireSRWLockExclusive(&lock)) {
        ++dropped;
        return;
    }
    if (written - drained < capacity)
        ring[written++ % capacity] = e;
    else
        ++dropped;
    ReleaseSRWLockExclusive(&lock);
}
bool nameOf(int idx, char (&out)[80]) {
    int n = 0;
    const void *table = nullptr;
    const void *entry = nullptr;
    U flags = 0;
    if (idx < 0 || !field(image, p::kGNamesNumRva, n) || idx >= n || n > 0x400000 ||
        !field(image, p::kGNamesDataRva, table) || !field(table, 4 * idx, entry) ||
        !field(entry, p::kFNameEntryIndexFlagsOffset, flags) || int(flags >> 1) != idx)
        return false;
    bool wide = flags & 1;
    U step = wide ? 2 : 1;
    for (U i = 0; i < 79; i += 8 / step) {
        struct Block {
            unsigned char c[8];
        } t{};
        if (!field(entry, p::kFNameEntryTextOffset + i * step, t))
            return false;
        for (U k = 0; k < 8; k += step) {
            auto ch = t.c[k];
            if (!ch)
                return i + k / step > 0;
            if (i + k / step >= 79)
                return false;
            out[i + k / step] = (ch >= 32 && ch <= 126 && ch != ',') ? char(ch) : '_';
        }
    }
    return false;
}
void objectLabel(F obj, char (&buf)[80]) {
    int key = 0;
    if (field(obj, p::kUObjectNameIndexOffset, key))
        nameOf(key, buf);
}
// Look up the declared property only on this list class. Exclude unrelated
// controls and refuse ambiguous or unreadable layouts instead of guessing.
int selectedIndex(F list) {
    F cls = nullptr;
    if (!field(list, p::kUObjectClassOffset, cls))
        return -2;
    static std::atomic<U> cached{};
    U offset = cached.load();
    if (!offset) {
        char clsName[80]{};
        objectLabel(cls, clsName);
        if (std::strcmp(clsName, "XClikDataProviderList"))
            return -2;
        for (U startOff = 0x34; startOff <= 0xc0 && !offset; startOff += 4) {
            F cur = nullptr;
            if (!field(cls, startOff, cur))
                break;
            for (int i = 0; cur && i < 64; ++i) {
                F type = nullptr;
                if (!field(cur, p::kUObjectClassOffset, type))
                    break;
                char typeName[80]{}, property[80]{};
                objectLabel(type, typeName);
                if (!std::strstr(typeName, "Property") && std::strcmp(typeName, "Function") &&
                    std::strcmp(typeName, "Enum") && std::strcmp(typeName, "ScriptStruct"))
                    break;
                objectLabel(cur, property);
                if (!std::strcmp(typeName, "IntProperty") && !std::strcmp(property, "CurrentSelectedIndex")) {
                    U candidate = 0;
                    if (field(cur, 0x48, candidate) && candidate >= 0x28 && candidate < 0x4000)
                        offset = candidate;
                    break;
                }
                if (!field(cur, 0x28, cur))
                    break;
            }
        }
        if (!offset)
            offset = UINT32_MAX;
        cached.store(offset);
        record("indexAvailable", offset != UINT32_MAX);
    }
    int value = -2;
    return offset != UINT32_MAX && field(list, offset, value) && value >= -1 && value < 65536 ? value : -2;
}
struct Vec {
    float x, y, z;
};
std::atomic<F> pawn{};
std::atomic<DWORD> gameThread{};
using View = void(__fastcall *)(F, F, F, F);
View view;
void __fastcall viewObs(F pc, F edx, F loc, F rot) {
    view(pc, edx, loc, rot);
    ++views;
    DWORD tid = GetCurrentThreadId(), empty = 0;
    if (!gameThread.compare_exchange_strong(empty, tid) && empty != tid)
        return;
    static Time next = 0;
    Time now = micros();
    if (now < next)
        return;
    next = now + 100000;
    F current = nullptr, mat = nullptr;
    Vec at{};
    uint8_t physics = 0;
    char name[80]{};
    bool valid = field(pc, p::kPcPawnOffset, current) && field(current, p::kActorLocationOffset, at) &&
                 field(current, p::kActorPhysicsOffset, physics);
    pawn = valid ? current : nullptr;
    if (valid && field(current, p::kPawnFloorPhysMatOffset, mat))
        objectLabel(mat, name);
    if (valid && !name[0])
        objectLabel(current, name);
    record("view", valid, physics, U(micros() - now), 0, at.x, at.y, at.z, name);
    Vec camera{};
    if (field(loc, 0, camera))
        record("camera", 0, 0, 0, 0, camera.x, camera.y, camera.z);
}
using Step = void(__fastcall *)(F, F, U, U, U, U, U);
Step step;
void __fastcall stepObs(F self, F edx, U kind, U key, U seq, U comp, U landing) {
    step(self, edx, kind, key, seq, comp, landing);
    if (!self || self != pawn.load() || GetCurrentThreadId() != gameThread.load())
        return;
    ++realSteps;
    char foot[80]{}, mat[80]{};
    F floor = nullptr;
    nameOf(key, foot);
    if (field(self, p::kPawnFloorPhysMatOffset, floor))
        objectLabel(floor, mat);
    record("foot", kind, key, seq, landing & 1, 0, 0, 0, foot);
    record("floor", 0, 0, 0, 0, 0, 0, 0, mat);
}
using Simple = void(__fastcall *)(F, F);
Simple selection, completed;
void __fastcall selected(F self, F edx) {
    selection(self, edx);
    uint8_t mode = 0;
    field(self, 0xe8, mode);
    char name[80]{};
    objectLabel(self, name);
    const int index = !std::strcmp(name, "XClikDataProviderList") ? selectedIndex(self) : -2;
    record("selection", mode, 0, 0, 0, float(index), 0, 0, name);
}
void __fastcall used(F self, F edx) {
    completed(self, edx);
    record("use");
}

// Filter named notifications only. Don't log arbitrary function arguments or user text.
constexpr const char *watch[] = {"OnListChangedCallbackFromFlash",
                                 "OnSelectedIndexChanged",
                                 "OnTabSelectionChanged",
                                 "OnListItemSelectionChanged",
                                 "OnSliderChanged",
                                 "OnFlashSliderChanged",
                                 "OnCheckboxChanged",
                                 "OnModalClosed",
                                 "OnInputContextChanged",
                                 "PlayForceFeedbackWaveform",
                                 "StopForceFeedbackWaveform",
                                 "ClientPlayForceFeedbackWaveform",
                                 "ClientStopForceFeedbackWaveform",
                                 "OnActorEnteredWeatherVolume",
                                 "OnActorLeftWeatherVolume",
                                 "OnControlWeatherVolumeWindGust",
                                 "OnSoundEffectFinished",
                                 "PlayAmbientSound",
                                 "StopAmbientSound",
                                 "OnSoundFinishedForActor",
                                 "OnDetachFromSkyline",
                                 "OnPlayerLeftSkyline",
                                 "OnReloadEffectivelyCompleted",
                                 "OnPostPreloadCompleted",
                                 "CompletedButtonUse",
                                 "OnPreloadSucceeded",
                                 "OnTrapBoltArmed",
                                 "OnWindowFocusChanged",
                                 "OnFlashListChanged",
                                 "PlayFootStepEffects",
                                 "OnFloatingSectionDrift",
                                 "OnMenuItemClickedOn",
                                 "BackOrCancel",
                                 "OnCheckboxStateChanged",
                                 "OnButtonPressed",
                                 "OnListItemClicked",
                                 "OnFlashButtonPress",
                                 "OnMenuClosed",
                                 "OnSelectionListItemClicked",
                                 "OnActionScriptInitialized",
                                 "OnAnimationFinishedFlashCallback",
                                 "OnListSelectionChanged",
                                 "OnButtonClicked",
                                 "OnClicked",
                                 "PlayCameraShake",
                                 "ClientPlayCameraShake",
                                 "OnFlashWidgetLoaded",
                                 "OnFlashWidgetUnloaded",
                                 "OnMovieClosed",
                                 "OnMovieLoaded",
                                 "OnMovieBecameActive"};
static_assert(sizeof(watch) / sizeof(*watch) <= 254);
using PE = void(__fastcall *)(F, F, F, F, F);
PE processEvent;
void __fastcall processObs(F self, F edx, F function, F args, F result) {
    ++processCalls;
    // The engine supplies a live UFunction. Cache comparisons by FName within this process.
    if (function && self) {
        int key = 0;
        std::memcpy(&key, static_cast<const uint8_t *>(function) + p::kUObjectNameIndexOffset, 4);
        static std::atomic<uint8_t> codes[262144]{};
        if (key > 0 && key < 262144) {
            auto code = codes[key].load(std::memory_order_relaxed);
            if (!code) {
                char fn[80]{};
                if (nameOf(key, fn)) {
                    code = 1;
                    for (U i = 0; i < sizeof(watch) / sizeof(*watch); ++i)
                        if (!std::strcmp(fn, watch[i])) {
                            code = uint8_t(i + 2);
                            break;
                        }
                    codes[key].store(code, std::memory_order_relaxed);
                }
            }
            if (code >= 2) {
                const char *tag = watch[code - 2];
                U index = 0;
                char owner[80]{};
                F cls = nullptr;
                if (field(self, p::kUObjectClassOffset, cls))
                    objectLabel(cls, owner);
                if (!std::strcmp(tag, "PlayForceFeedbackWaveform") ||
                    !std::strcmp(tag, "StopForceFeedbackWaveform")) {
                    if (field(self, p::kUObjectNameIndexOffset, index))
                        objectLabel(self, owner);
                }
                if (!std::strcmp(tag, "OnListChangedCallbackFromFlash") &&
                    !std::strcmp(owner, "XClikDataProviderList")) {
                    // The engine owns the callback's list during dispatch.
                    const auto before = selectedIndex(self);
                    processEvent(self, edx, function, args, result);
                    record(tag, 0, 0, 0, 0, float(before), float(selectedIndex(self)), 0, owner);
                    return;
                }
                record(tag, index, 0, 0, 0, 0, 0, 0, owner);
            }
        }
    }
    processEvent(self, edx, function, args, result);
}

// Numeric AK exports of this build. Pass the original arguments and results through unchanged.
using Post = U(__cdecl *)(U, U, U, F, F, U, F, U);
Post post;
U __cdecl onPost(U id, U obj, U flags, F cb, F cookie, U count, F ext, U playing) {
    U play = post(id, obj, flags, cb, cookie, count, ext, playing);
    record("post", id, obj, play, flags);
    return play;
}
using Act = U(__cdecl *)(U, U, U, U, U, U);
Act action;
U __cdecl onAct(U id, U op, U obj, U delay, U curve, U playing) {
    U ok = action(id, op, obj, delay, curve, playing);
    record("action", id, obj, playing, op, float(delay), float(ok));
    return ok;
}
using Stop = void(__cdecl *)(U, U, U);
Stop stop;
void __cdecl onStop(U id, U fade, U curve) {
    stop(id, fade, curve);
    record("stop", id, fade, curve);
}
using StopAll = void(__cdecl *)(U);
StopAll stopAll;
void __cdecl onStopAll(U obj) {
    stopAll(obj);
    record("stopAll", obj);
}
using Switch = U(__cdecl *)(U, U, U);
Switch change;
U __cdecl onSwitch(U group, U value, U obj) {
    U r = change(group, value, obj);
    record("switch", group, value, obj, r);
    return r;
}
using State = U(__cdecl *)(U, U);
State state;
U __cdecl onState(U group, U value) {
    U r = state(group, value);
    record("state", group, value, r);
    return r;
}
using RTPC = U(__cdecl *)(U, float, U, U, U);
RTPC parameter;
U __cdecl onParameter(U id, float value, U obj, U ms, U curve) {
    U r = parameter(id, value, obj, ms, curve);
    // Keep each parameter independently rate-limited, including flat idle signals.
    static std::atomic<U> last[1024]{};
    ++params;
    U slot = (id ^ (id >> 16) ^ obj) % 1024, tick = U(micros() / 100000) + 1;
    if (last[slot].exchange(tick) != tick)
        record("rtpc", id, obj, r, ms, value);
    return r;
}
using Position = U(__cdecl *)(U, const Vec *, U);
Position position;
U __cdecl onPosition(U obj, const Vec *v, U mask) {
    U r = position(obj, v, mask);
    static std::atomic<U> last[512]{};
    ++positions;
    U tick = U(micros() / 250000) + 1;
    if (v && last[(obj ^ (obj >> 10)) % 512].exchange(tick) != tick)
        record("pos", obj, mask, r, 0, v->x, v->y, v->z);
    return r;
}
using Listener = U(__cdecl *)(const Vec *, U);
Listener listener;
U __cdecl onListener(const Vec *v, U i) {
    U r = listener(v, i);
    static std::atomic<U> last{};
    U tick = U(micros() / 100000) + 1;
    if (v && last.exchange(tick) != tick) {
        record("listener", i, r, 0, 0, v->x, v->y, v->z);
        Vec third{};
        if (field(v, 2 * sizeof(Vec), third))
            record("listener3", i, r, 0, 0, third.x, third.y, third.z);
    }
    return r;
}
using Occlusion = U(__cdecl *)(U, U, float, float);
Occlusion occlusion;
U __cdecl onOcclusion(U o, U i, float obstruction, float occl) {
    U r = occlusion(o, i, obstruction, occl);
    static std::atomic<U> last[512]{};
    U t = U(micros() / 250000) + 1;
    if (last[(o ^ (o >> 10)) % 512].exchange(t) != t)
        record("occ", o, i, r, 0, obstruction, occl);
    return r;
}
BOOL WINAPI observeRumble(DWORD user, void *motors) {
    ++xiCalls;
    if (!user && motors) {
        auto m = static_cast<uint16_t *>(motors);
        if (m[0] || m[1])
            record("rumble", m[0], m[1]);
    }
    return FALSE;
}

template <class T> void attach(const char *tag, F address, T cb, T &old) {
    auto s = address ? MH_CreateHook(address, reinterpret_cast<F>(cb), reinterpret_cast<F *>(&old))
                     : MH_ERROR_FUNCTION_NOT_FOUND;
    record("attach", s, 0, 0, 0, 0, 0, 0, tag);
}
F ak(const char *name) {
    return reinterpret_cast<F>(GetProcAddress(GetModuleHandleW(nullptr), name));
}
F point(const bsi_ds::hooks::points::Point &p) {
    auto ptr = image + p.rva;
    for (U i = 0; p.mask[i]; ++i)
        if (p.mask[i] == 'x' && p.start[i] != ptr[i])
            return nullptr;
    return const_cast<uint8_t *>(ptr);
}
void setup() {
    using namespace bsi_ds::hooks::points;
    attach("selection", point(Selection), selected, selection);
    attach("use", point(Completed), used, completed);
    const uint8_t viewStart[] = {0x55, 0x8b, 0xec, 0x83, 0xe4, 0xf0, 0x81, 0xec, 0x98, 0, 0, 0};
    auto verified = [](U rva, const uint8_t *pat, size_t len) -> F {
        auto ptr = image + rva;
        return std::memcmp(ptr, pat, len) ? nullptr : const_cast<uint8_t *>(ptr);
    };
    attach("view", verified(p::kGetPlayerViewPointRva, viewStart, sizeof(viewStart)), viewObs, view);
    attach("foot", verified(p::kPawnFootstepRva, p::kPawnFootstepStart, sizeof(p::kPawnFootstepStart)),
           stepObs, step);
    const uint8_t eventStart[] = {0x55, 0x8b, 0xec, 0x6a, 0xff, 0x68};
    attach("ue", verified(p::kProcessEventRva, eventStart, sizeof(eventStart)), processObs, processEvent);
    attach("post",
           ak("?PostEvent@SoundEngine@AK@@YAKKIKP6AXW4AkCallbackType@@PAUAkCallbackInfo@@@"
              "ZPAXKPAUAkExternalSourceInfo@@K@Z"),
           onPost, post);
    attach("action",
           ak("?ExecuteActionOnEvent@SoundEngine@AK@@YA?AW4AKRESULT@@KW4AkActionOnEventType@12@"
              "IJW4AkCurveInterpolation@@K@Z"),
           onAct, action);
    attach("stop", ak("?StopPlayingID@SoundEngine@AK@@YAXKJW4AkCurveInterpolation@@@Z"), onStop, stop);
    attach("stopAll", ak("?StopAll@SoundEngine@AK@@YAXI@Z"), onStopAll, stopAll);
    attach("switch", ak("?SetSwitch@SoundEngine@AK@@YA?AW4AKRESULT@@KKI@Z"), onSwitch, change);
    attach("state", ak("?SetState@SoundEngine@AK@@YA?AW4AKRESULT@@KK@Z"), onState, state);
    attach("rtpc", ak("?SetRTPCValue@SoundEngine@AK@@YA?AW4AKRESULT@@KMIJW4AkCurveInterpolation@@@Z"),
           onParameter, parameter);
    attach("pos", ak("?SetPosition@SoundEngine@AK@@YA?AW4AKRESULT@@IABUAkSoundPosition@@K@Z"), onPosition,
           position);
    attach("listener", ak("?SetListenerPosition@SoundEngine@AK@@YA?AW4AKRESULT@@ABUAkListenerPosition@@K@Z"),
           onListener, listener);
    attach("occ", ak("?SetObjectObstructionAndOcclusion@SoundEngine@AK@@YA?AW4AKRESULT@@IKMM@Z"), onOcclusion,
           occlusion);
    using SetPre = void(WINAPI *)(decltype(&observeRumble));
    auto setter = reinterpret_cast<SetPre>(
        GetProcAddress(GetModuleHandleW(L"xinput1_3.dll"), "BSIDS_SetPreSetStateHook"));
    if (setter)
        setter(observeRumble);
    auto status = MH_EnableHook(MH_ALL_HOOKS);
    record("ready", status, setter != nullptr);
}
DWORD WINAPI observe(void *) {
    const auto id = bsi_ds::QueryHostFingerprint();
    if (!p::IsSupportedBuild(id))
        return 1;
    image = id.imageBase;
    LARGE_INTEGER hz;
    QueryPerformanceFrequency(&hz);
    freq = hz.QuadPart;
    start = ticks();
    // The parent process opts in per launch. Never load a saved configuration or touch a pad.
    wchar_t path[MAX_PATH]{};
    auto len = GetEnvironmentVariableW(L"BSI_OBSERVE_DIR", path, MAX_PATH);
    if (!len || len > MAX_PATH - 40)
        return 2;
    swprintf(path + len, 40, L"\\trace-%lu.csv", GetCurrentProcessId());
    if (GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES)
        return 3;
    FILE *output = _wfsopen(path, L"wb", _SH_DENYWR);
    if (!output)
        return 4;
    char buffer[65536];
    setvbuf(output, buffer, _IOFBF, sizeof(buffer));
    fprintf(output, "us,event,a,b,c,d,x,y,z,label\n");
    if (MH_Initialize() != MH_OK) {
        fclose(output);
        return 5;
    }
    setup();
    Time last = 0;
    for (;;) {
        Event batch[64];
        U n = 0;
        AcquireSRWLockExclusive(&lock);
        while (drained != written && n < 64)
            batch[n++] = ring[drained++ % capacity];
        ReleaseSRWLockExclusive(&lock);
        for (U i = 0; i < n; i++) {
            const auto &e = batch[i];
            fprintf(output, "%lld,%s,%u,%u,%u,%u,%.4f,%.4f,%.4f,%s\n", e.us, e.type, e.a, e.b, e.c, e.d, e.x,
                    e.y, e.z, e.label);
        }
        auto now = micros();
        if (!last || now - last >= 1000000) {
            record("counts", views.exchange(0), processCalls.exchange(0), dropped.load(), xiCalls.exchange(0),
                   float(positions.exchange(0)), float(params.exchange(0)), float(realSteps.load()));
            fflush(output);
            last = now;
        }
        if (n < 64)
            Sleep(12);
    }
}
} // namespace

BOOL WINAPI DllMain(HINSTANCE mod, DWORD reason, void *) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(mod);
        HANDLE worker = CreateThread(nullptr, 0, observe, nullptr, 0, nullptr);
        if (worker)
            CloseHandle(worker);
    }
    return TRUE;
}
