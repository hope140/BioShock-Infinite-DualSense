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

struct Search {
    PropertyRequest request;
    size_t priority = request.names.size();
    const void* match = nullptr;
    uint32_t offset = 0;

    void Consider(const void* field, const char* name) {
        for (size_t i = 0; i < priority; ++i) {
            const auto candidate = request.names.begin()[i];
            if (!candidate || _stricmp(name, candidate) != 0) continue;
            char type[64]{};
            uint32_t value = 0;
            if (!ClassNameOf(field, type, sizeof(type)) ||
                (request.type && std::strcmp(type, request.type) != 0) ||
                !patterns::ReadField(field, 0x48, value) || (!value && !request.allowZero) || value > 0x4000) return;
            match = field;
            offset = value;
            priority = i;
            return;
        }
    }

    bool Commit() const {
        if (!match || !request.offset) return false;
        if (request.bit) {
            uint32_t mask = 0;
            if (!patterns::ReadField(match, 0x58, mask) || !mask || (mask & (mask - 1))) return false;
            *request.bit = mask;
        }
        *request.offset = offset;
        if (request.metadata) *request.metadata = match;
        return true;
    }
};

void WalkProperties(const void* obj, Search& a, Search& b) {
    const int nameOff = g_objNameOff.load(std::memory_order_relaxed);
    if (!obj || (!a.priority && !b.priority) || nameOff < 0) return;
    const void* cls = ObjectClassPtr(obj);
    if (!cls) return;

    const int childOff = FindLinkOffset(cls, nameOff + 0x1C, 0xC0);
    const void* first = nullptr;
    if (childOff < 0 || !patterns::ReadField(cls, childOff, first)) return;
    const int nextOff = FindLinkOffset(first, nameOff + 0x10, nameOff + 0x10);
    if (nextOff < 0) return;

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

    int remaining = 4096;
    const void* walkCls = cls;
    const void* ancestors[12]{};
    for (int level = 0; level < 12 && walkCls && remaining; ++level) {
        for (int i = 0; i < level; ++i) if (ancestors[i] == walkCls) return;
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
                a.Consider(cur, nm);
                b.Consider(cur, nm);
                if (!a.priority && !b.priority) return;
            }
            if (!patterns::ReadField(cur, nextOff, cur)) break;
        }
        if (superOff < 0 || !patterns::ReadField(walkCls, superOff, walkCls)) break;
    }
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
    // FNameText validates the name table and index once for this lookup.
    const int nameOff = g_objNameOff.load(std::memory_order_relaxed);
    int32_t idx = 0;
    if (nameOff < 0 || !patterns::ReadField(obj, nameOff, idx)) return false;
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

unsigned FindPair(const void* obj, PropertyRequest first, PropertyRequest second) {
    Search a{first}, b{second};
    WalkProperties(obj, a, b);
    return (a.Commit() ? 1u : 0u) | (b.Commit() ? 2u : 0u);
}

void PropertyScan::Restart() {
    owner_ = type_;
    field_ = first_ = nullptr;
    depth_ = walked_ = 0;
    child_ = next_ = super_ = -1;
    childCursor_ = superCursor_ = 0;
    complete_ = false;
}

void PropertyScan::Fail(uint64_t now) {
    Restart();
    retry_ = now + (500u << failures_);
    if (failures_ < 5) ++failures_; // transient unreadable metadata can recover
}

unsigned PropertyScan::Advance(const void* obj, const void* type, uint64_t now, LookupBudget& budget,
                               std::initializer_list<PropertyRequest> fields, bool inlineStruct) {
    if (!obj || !type || fields.size() > 8) return 0;
    if (type != type_) { *this = {}; type_ = type; }
    unsigned mask = 0, i = 0;
    for (const auto& q : fields) {
        if (q.offset) {
            mask |= 1u << i;
            if (!(resolved_ & (1u << i))) priority_[i] = unsigned(q.names.size());
            *q.offset = offsets_[i];
            if (q.bit) *q.bit = bits_[i];
            if (q.metadata) *q.metadata = metadata_[i];
        }
        ++i;
    }
    if (mask & ~requested_ & ~preferred_) {
        retry_ = failures_ = 0;
        Restart();
    }
    requested_ = mask;
    if (complete_ || (preferred_ & mask) == mask || now < retry_ || !budget.Available())
        return resolved_ & mask;
    const int nameOff = g_objNameOff.load(std::memory_order_relaxed);
    if (nameOff < 0 || (inlineStruct ? obj != type_ : ObjectClassPtr(obj) != type_)) return 0;
    unsigned steps = 0;
    auto step = [&] { return steps++ < 24 && budget.Take(); };
    if (child_ < 0) {
        if (!childCursor_) childCursor_ = nameOff+0x1C;
        for (; childCursor_<=0xC0; childCursor_+=4) {
            if (!step()) return resolved_ & mask;
            const void* candidate = nullptr;
            if (!patterns::ReadField(type_,childCursor_,candidate)) break;
            if (candidate && FieldLike(candidate)) {
                child_ = childCursor_;
                first_ = candidate;
                break;
            }
        }
        if (child_ < 0) {
            Fail(now);
            return resolved_ & mask;
        }
        field_ = first_;
        chain_[0] = type_;
    } else {
        const void* head = nullptr;
        if (!patterns::ReadField(owner_, child_, head) || first_ != head) {
            Fail(now);
            return resolved_ & mask;
        }
    }
    if (next_ < 0) {
        if (!step()) return resolved_ & mask;
        next_ = inlineStruct ? nameOff + 0x10 : FindLinkOffset(first_, nameOff+0x10, nameOff+0x10);
        if (next_ < 0) { Fail(now); return resolved_ & mask; }
    }
    // Parent lookup is needed only once the local fields are exhausted.
    bool checkedField = false;
    for (;;) {
        if (!field_) {
            if (!inlineStruct && super_ < 0) {
                if (!superCursor_) superCursor_ = nameOff+0x14;
                for (; superCursor_<=0xC0; superCursor_+=4) {
                    if (!step()) return resolved_ & mask;
                    const void* p = nullptr;
                    if (superCursor_ == child_ || !patterns::ReadField(type_,superCursor_,p) ||
                        !p || p == type_) continue;
                    char cls[64]{}, name[64]{};
                    if (ClassNameOf(p,cls,sizeof(cls)) && !std::strcmp(cls,"Class") &&
                        ObjectName(p,name,sizeof(name)) && std::strcmp(name,"Class")) {
                        super_ = superCursor_;
                        break;
                    }
                }
            }
            if (!step()) return resolved_ & mask;
            const void* parent = nullptr;
            if (super_ < 0 || depth_ == 11 || !patterns::ReadField(owner_, super_, parent) || !parent) {
                complete_ = true;
                break;
            }
            for (unsigned k = 0; k <= depth_; ++k) if (parent == chain_[k]) {
                complete_ = true;
                return resolved_ & mask;
            }
            owner_ = chain_[++depth_] = parent;
            if (!patterns::ReadField(owner_, child_, first_)) { Fail(now); break; }
            field_ = first_;
            continue;
        }
        if (!step()) return resolved_ & mask;
        // Adjacent UFields usually share a small set of types. Cache only
        // the type identity. Still validate the field and every read, and
        // fully recheck a matching property's type and offset in Consider.
        const void* cls = nullptr;
        if (++walked_ > 4096 || !patterns::ReadField(field_, patterns::kUObjectClassOffset, cls) || !cls) {
            Fail(now);
            break;
        }
        auto& cached = fieldTypes_[(reinterpret_cast<uintptr_t>(cls) >> 5) & 15u];
        if (cached != cls || !checkedField) {
            if (!FieldLike(field_)) { Fail(now); break; }
            cached = cls;
            checkedField = true;
        }
        char name[64]{};
        if (ObjectName(field_, name, sizeof(name))) {
            i = 0;
            for (const auto& q : fields) {
                if (q.offset && priority_[i]) {
                    Search candidate{q};
                    candidate.priority = priority_[i];
                    candidate.Consider(field_, name);
                    if (candidate.Commit()) {
                        priority_[i] = unsigned(candidate.priority);
                        if (!priority_[i]) preferred_ |= 1u << i;
                        offsets_[i] = *q.offset;
                        if (q.bit) bits_[i] = *q.bit;
                        metadata_[i] = candidate.match;
                        resolved_ |= 1u << i;
                    }
                }
                ++i;
            }
        }
        const void* next = nullptr;
        if (!patterns::ReadField(field_, next_, next) || next == field_) { Fail(now); break; }
        field_ = next;
        if ((preferred_ & mask) == mask) break;
    }
    return resolved_ & mask;
}

bool FindBoolPropertyBit(const void* obj, const char* propName, uint32_t* outByteOff, uint32_t* outMask) {
    return propName && outByteOff && outMask &&
           FindPair(obj, {{propName}, "BoolProperty", outByteOff, outMask}, {}) != 0;
}

bool FindPropertyOffset(const void* obj, const char* propName, const char* expectClass, uint32_t* outByteOff) {
    return propName && FindAnyPropertyOffset(obj, {propName}, expectClass, outByteOff);
}

bool FindAnyPropertyOffset(const void* obj, std::initializer_list<const char*> names,
                           const char* expectClass, uint32_t* outByteOff) {
    return outByteOff && FindPair(obj, {names, expectClass, outByteOff}, {}) != 0;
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
