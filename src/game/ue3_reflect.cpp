#include "game/ue3_reflect.h"
#include "common/logger.h"
#include "game/patterns.h"

#include <windows.h>

#include <atomic>
#include <cstring>

namespace bsi_ds::reflect {
namespace {

// Metadata and the first player view can arrive on different threads.
std::atomic<int> g_objNameOff{-1};

const void* ObjectClassPtr(const void* obj) {
    const void* cls = nullptr;
    if (!patterns::ReadField(obj, patterns::kUObjectClassOffset, cls) ||
        !patterns::IsMemoryReadable(cls, 0x50)) return nullptr;
    return cls;
}

uint32_t RvaOf(const void* p) {
    const uintptr_t base = reinterpret_cast<uintptr_t>(patterns::ImageBase());
    const uintptr_t address = reinterpret_cast<uintptr_t>(p);
    if (!base || address < base || address - base >= patterns::ImageSize()) return 0;
    return static_cast<uint32_t>(address - base);
}

bool FieldLike(const void* p) {
    char cls[64] = {};
    if (!ClassNameOf(p, cls, sizeof(cls)) || !cls[0]) return false;
    const size_t n = std::strlen(cls);
    if (std::strcmp(cls, "Function") == 0 || std::strcmp(cls, "ScriptStruct") == 0 ||
        std::strcmp(cls, "Struct") == 0 || std::strcmp(cls, "Enum") == 0 ||
        std::strcmp(cls, "Const") == 0 || std::strcmp(cls, "State") == 0) {
        return true;
    }
    return n >= 8 && std::strcmp(cls + n - 8, "Property") == 0;
}

int FindLinkOffset(const void* obj, int lo, int hi) {
    for (int off = lo; off <= hi; off += 4) {
        const void* p = nullptr;
        if (!patterns::ReadField(obj, off, p)) return -1;
        if (p && FieldLike(p)) return off;
    }
    return -1;
}

const void* FindPropertyObject(const void* obj, std::initializer_list<const char*> names,
                               const char* expectClass, uint32_t& outOffset) {
    const int nameOff = g_objNameOff.load(std::memory_order_relaxed);
    if (!obj || !names.size() || nameOff < 0) return nullptr;
    const void* cls = ObjectClassPtr(obj);
    if (!cls) return nullptr;

    const int childOff = FindLinkOffset(cls, nameOff + 0x1C, 0xC0);
    const void* first = nullptr;
    if (childOff < 0 || !patterns::ReadField(cls, childOff, first)) return nullptr;
    const int nextOff = FindLinkOffset(first, nameOff + 0x10, nameOff + 0x10);
    if (nextOff < 0) return nullptr;

    int superOff = -1;
    for (int off = nameOff + 0x14; off <= 0xC0 && superOff < 0; off += 4) {
        if (off == childOff) continue;
        const void* p = nullptr;
        if (!patterns::ReadField(cls, off, p)) break;
        if (!p || p == cls) continue;
        char c2[64] = {};
        if (!ClassNameOf(p, c2, sizeof(c2)) || std::strcmp(c2, "Class") != 0) continue;
        char n2[64] = {};
        if (ObjectName(p, n2, sizeof(n2)) && std::strcmp(n2, "Class") == 0) continue;
        superOff = off;
    }

    const void* best = nullptr;
    size_t priority = names.size();
    int remaining = 4096;
    const void* walkCls = cls;
    const void* ancestors[12]{};
    for (int level = 0; level < 12 && walkCls && remaining; ++level) {
        for (int i = 0; i < level; ++i) if (ancestors[i] == walkCls) return best;
        ancestors[level] = walkCls;
        const void* cur = nullptr;
        if (!patterns::ReadField(walkCls, childOff, cur)) break;
        const void* checkpoint = nullptr;
        unsigned step = 0;
        while (cur && remaining && cur != checkpoint && FieldLike(cur)) {
            // Checkpoints at powers of two bound cycles without a second pointer walk.
            --remaining;
            ++step;
            if ((step & (step - 1)) == 0) checkpoint = cur;
            char nm[64] = {};
            if (ObjectName(cur, nm, sizeof(nm))) {
                for (size_t i = 0; i < priority; ++i) {
                    const char* name = names.begin()[i];
                    if (!name || _stricmp(nm, name) != 0) continue;
                    char type[64]{};
                    uint32_t offset = 0;
                    if (!ClassNameOf(cur, type, sizeof(type)) ||
                        (expectClass && std::strcmp(type, expectClass) != 0) ||
                        !patterns::ReadField(cur, 0x48, offset) || !offset || offset > 0x4000) break;
                    best = cur;
                    outOffset = offset;
                    priority = i;
                    if (!priority) return best;
                    break;
                }
            }
            if (!patterns::ReadField(cur, nextOff, cur)) break;
        }
        if (superOff < 0 || !patterns::ReadField(walkCls, superOff, walkCls)) break;
    }
    return best;
}

using FindFunctionFn = void* (__fastcall*)(void* self, void* edx, int32_t nameIndex, int32_t nameNumber, int32_t global);
using ProcessEventFn = void(__fastcall*)(void* self, void* edx, void* func, void* parms, void* result);

int CallByNameSeh(void* obj, FindFunctionFn findFn, ProcessEventFn pe, int32_t nameIndex, void* parms) {
    __try {
        void* fn = findFn(obj, nullptr, nameIndex, 0, 0);
        if (!fn) return 1;
        pe(obj, nullptr, fn, parms, nullptr);
        return 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 2;
    }
}

} // namespace

bool EnsureDerived(const void* playerController) {
    if (g_objNameOff >= 0) return true;
    if (!playerController || patterns::FNameCount() <= 0) return false;
    const void* cls = ObjectClassPtr(playerController);
    if (!cls) return false;

    const int32_t num = patterns::FNameCount();
    for (int cand = 0x0C; cand <= 0x48; cand += 4) {
        int32_t idx = 0;
        if (!patterns::ReadField(cls, cand, idx)) return false;
        if (idx <= 0 || idx >= num) continue;
        char txt[128] = {};
        if (!patterns::FNameText(idx, txt, sizeof(txt))) continue;
        if (std::strstr(txt, "PlayerController") != nullptr ||
            std::strstr(txt, "XInputDeviceMetadata") != nullptr) {
            int unknown = -1;
            if (!g_objNameOff.compare_exchange_strong(unknown, cand)) return unknown == cand;
            log::Info("UE3 reflect: UObject::Name derived at +0x%X (class '%s', GNames=%d)", cand, txt, num);
            return true;
        }
    }
    return false;
}

int32_t ObjectNameIndex(const void* obj) {
    const int nameOff = g_objNameOff.load(std::memory_order_relaxed);
    int32_t idx = 0;
    if (nameOff < 0 || !patterns::ReadField(obj, nameOff, idx)) return -1;
    return (idx > 0 && idx < patterns::FNameCount()) ? idx : -1;
}

bool ObjectName(const void* obj, char* out, size_t outSize) {
    if (!out || outSize < patterns::kFNameTextBufMin) return false;
    out[0] = '\0';
    const int32_t idx = ObjectNameIndex(obj);
    if (idx <= 0) return false;
    return patterns::FNameText(idx, out, outSize);
}

// On the supported 32-bit build the owner pointer precedes the derived
// FName. Accept only a bounded chain of level/world objects ending in a
// package. Do not search the global names table: it includes inactive maps.
bool LevelPackage(const void* actor, char* name, size_t capacity) {
    const int offset = g_objNameOff.load(std::memory_order_relaxed);
    if (offset != 0x18 || !actor || !patterns::IsBuildVerified()) return false;
    const void* object = actor;
    for (unsigned i = 0; i < 4; ++i) {
        const void* outer = nullptr;
        if (!patterns::ReadField(object, offset - sizeof(void*), outer) ||
            !outer || outer == object || outer == actor) return false;
        char cls[64]{};
        if (!ClassNameOf(outer, cls, sizeof(cls))) return false;
        if (std::strcmp(cls, "Package") == 0)
            return i > 0 && ObjectName(outer, name, capacity);
        if (std::strcmp(cls, "World") != 0 && std::strcmp(cls, "Level") != 0 &&
            std::strcmp(cls, "PersistentLevel") != 0) return false;
        object = outer;
    }
    return false;
}

bool ArchetypeName(const void* obj, char* out, size_t outSize) {
    if (!out || outSize < patterns::kFNameTextBufMin) return false;
    out[0] = '\0';
    const void* arch = nullptr;
    if (!patterns::ReadField(obj, patterns::kUObjectArchetypeOffset, arch)) return false;
    return ObjectName(arch, out, outSize);
}

bool ClassNameOf(const void* obj, char* out, size_t outSize) {
    if (!out || outSize < patterns::kFNameTextBufMin) return false;
    out[0] = '\0';
    if (g_objNameOff < 0) return false;
    const void* cls = ObjectClassPtr(obj);
    if (!cls) return false;
    const void* meta = ObjectClassPtr(cls);
    if (!meta) return false;
    char metaName[64] = {};
    if (!ObjectName(meta, metaName, sizeof(metaName)) || std::strcmp(metaName, "Class") != 0) {
        return false;
    }
    return ObjectName(cls, out, outSize);
}

bool FindBoolPropertyBit(const void* obj, const char* propName, uint32_t* outByteOff, uint32_t* outMask) {
    if (!outByteOff || !outMask || !propName) return false;
    uint32_t off = 0, mask = 0;
    const void* p = FindPropertyObject(obj, {propName}, "BoolProperty", off);
    if (!p || !patterns::ReadField(p, 0x58, mask)) return false;
    if (mask == 0 || (mask & (mask - 1)) != 0) return false;
    *outByteOff = off;
    *outMask = mask;
    return true;
}

bool FindPropertyOffset(const void* obj, const char* propName, const char* expectClass, uint32_t* outByteOff) {
    return propName && FindAnyPropertyOffset(obj, {propName}, expectClass, outByteOff);
}

bool FindAnyPropertyOffset(const void* obj, std::initializer_list<const char*> names,
                           const char* expectClass, uint32_t* outByteOff) {
    return outByteOff && FindPropertyObject(obj, names, expectClass, *outByteOff) != nullptr;
}

bool CallByNameIndex(void* obj, int32_t fnameIndex, void* parms) {
    if (!patterns::IsBuildVerified() || !obj || !parms || fnameIndex <= 0) return false;
    const void* vt = nullptr;
    void* findFn = nullptr;
    void* pe = nullptr;
    if (!patterns::ReadField(obj, 0, vt) ||
        !patterns::ReadField(vt, patterns::kFindFunctionVtableOffset, findFn) ||
        !patterns::ReadField(vt, patterns::kProcessEventVtableOffset, pe)) return false;

    const uint32_t ffRva = RvaOf(findFn);
    const uint32_t peRva = RvaOf(pe);
    if (ffRva != patterns::kFindFunctionRva ||
        (peRva != patterns::kActorProcessEventRva && peRva != patterns::kProcessEventRva)) {
        return false;
    }
    return CallByNameSeh(obj, reinterpret_cast<FindFunctionFn>(findFn),
                         reinterpret_cast<ProcessEventFn>(pe), fnameIndex, parms) == 0;
}

} // namespace bsi_ds::reflect
