#pragma once

#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include "common/feedback_clock.h"

namespace bsi_ds::reflect {

// Self-derives UObject::Name offset on the latched PlayerController. Safe to call repeatedly.
bool EnsureDerived(const void* playerController);

// Returns object's own FName index (-1 if unreadable / not derived).
int32_t ObjectNameIndex(const void* obj);

// Reads object's own FName text into out (>= 64 bytes).
bool ObjectName(const void* obj, char* out, size_t outSize);

bool LevelPackage(const void* actor, char* name, size_t capacity);

// Reads archetype name of an XWeapon instance (UObject+0x24 -> FName).
bool ArchetypeName(const void* obj, char* out, size_t outSize);

// Reads UClass name of an arbitrary pointer if it passes the UClass fixpoint gate.
bool ClassNameOf(const void* obj, char* out, size_t outSize);

// Resolve once per class. Alternatives are checked in priority order in one walk.
struct PropertyRequest {
    std::initializer_list<const char*> names;
    const char* type;
    uint32_t* offset;
    uint32_t* bit = nullptr;
    const void** metadata = nullptr;
    bool allowZero = false; // First field of an inline UScriptStruct only.
};
// Bit 0 / bit 1 report which offsets were resolved. Invalid outputs stay untouched.
unsigned FindPair(const void* obj, PropertyRequest first, PropertyRequest second);

// All cursors in one view share a deadline. Only the sampling thread touches
// metadata. Never retain the requesting actor, output pointers or name lists.
struct LookupBudget {
    uint64_t until = FeedbackNowUs() + 240;
    unsigned remaining = 64;
    bool Available() const { return remaining && FeedbackNowUs() < until; }
    bool Take() {
        if (!Available()) return false;
        --remaining;
        return true;
    }
};

class PropertyScan {
    const void *type_ = nullptr, *owner_ = nullptr, *field_ = nullptr, *first_ = nullptr;
    const void* chain_[12]{};
    const void* fieldTypes_[16]{};
    unsigned depth_ = 0, walked_ = 0, requested_ = 0, resolved_ = 0, preferred_ = 0;
    unsigned priority_[8]{};
    uint32_t offsets_[8]{}, bits_[8]{};
    const void* metadata_[8]{};
    int child_ = -1, next_ = -1, super_ = -1;
    int childCursor_ = 0, superCursor_ = 0;
    unsigned failures_ = 0;
    uint64_t retry_ = 0;
    bool complete_ = false;
    void Restart();
    void Fail(uint64_t now);
public:
    // Stable request order per class. A null offset disables an optional slot.
    unsigned Advance(const void* obj, const void* type, uint64_t now, LookupBudget& budget,
                     std::initializer_list<PropertyRequest> fields, bool inlineStruct = false);
};
bool FindBoolPropertyBit(const void* obj, const char* propName, uint32_t* outByteOff, uint32_t* outMask);
bool FindPropertyOffset(const void* obj, const char* propName, const char* expectClass, uint32_t* outByteOff);
bool FindAnyPropertyOffset(const void* obj, std::initializer_list<const char*> names,
                           const char* expectClass, uint32_t* outByteOff);

// Calls a UFunction by cached FName index on `obj` via FindFunction (+0x54) + ProcessEvent (+0x7C),
// SEH-isolated and vtable-RVA gated. Must only be called on the game thread.
bool CallByNameIndex(void* obj, int32_t fnameIndex, void* parms);

} // namespace bsi_ds::reflect
