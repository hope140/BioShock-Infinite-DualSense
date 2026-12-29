#pragma once

#include <cstddef>
#include <cstdint>
#include <initializer_list>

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
bool FindBoolPropertyBit(const void* obj, const char* propName, uint32_t* outByteOff, uint32_t* outMask);
bool FindPropertyOffset(const void* obj, const char* propName, const char* expectClass, uint32_t* outByteOff);
bool FindAnyPropertyOffset(const void* obj, std::initializer_list<const char*> names,
                           const char* expectClass, uint32_t* outByteOff);

// Calls a UFunction by cached FName index on `obj` via FindFunction (+0x54) + ProcessEvent (+0x7C),
// SEH-isolated and vtable-RVA gated. Must only be called on the game thread.
bool CallByNameIndex(void* obj, int32_t fnameIndex, void* parms);

} // namespace bsi_ds::reflect
