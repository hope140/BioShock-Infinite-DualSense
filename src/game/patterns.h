#pragma once

#include "game/module_id.h"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <type_traits>

namespace bsi_ds::patterns {

// Target build: Steam BioShock Infinite: Legacy Edition (2026-12 update, Build ID 26635214).
// Base fingerprint and reflection constants verified against local binary and
// NachCTE/bioshock-vr-reborn (MIT License).
inline constexpr uint32_t kExpectedTimeDateStamp = 0x6AF67D46;
inline constexpr uint32_t kExpectedSizeOfImage   = 0x014BB000;
inline constexpr uint64_t kExpectedFileBytes     = 20787480;
inline constexpr uint32_t kExpectedCheckSum      = 0x013D6FA7;

// A missing on-disk size is not proof of a known build.
constexpr bool IsSupportedBuild(const HostFingerprint& fp) {
    return fp.valid && fp.imageBase && fp.timeDateStamp == kExpectedTimeDateStamp &&
           fp.sizeOfImage == kExpectedSizeOfImage && fp.fileBytes == kExpectedFileBytes &&
           fp.checkSum == kExpectedCheckSum;
}

constexpr bool ContainsRange(size_t size, size_t offset, size_t bytes) {
    return bytes != 0 && offset < size && bytes <= size - offset;
}

// ---- XInput IAT slots (ordinal #3 = XInputSetState, ordinal #2 = XInputGetState) ----
inline constexpr uint32_t kXInputSetStateIatRva = 0xED1628;
inline constexpr uint32_t kXInputGetStateIatRva = 0xED162C;

// ---- GNames / UE3 Reflection ----
inline constexpr uint32_t kGNamesDataRva = 0x13001B0;
inline constexpr uint32_t kGNamesNumRva  = 0x13001B4;
inline constexpr uint32_t kGNamesMaxRva  = 0x13001B8;
inline constexpr uint32_t kFNameEntryIndexFlagsOffset = 0x08;
inline constexpr uint32_t kFNameEntryTextOffset       = 0x10;
inline constexpr uint32_t kFNameEntryWideBit          = 0x01;
inline constexpr size_t   kFNameMaxChars              = 1024;
inline constexpr size_t   kFNameTextBufMin            = 64;

inline constexpr uint32_t kUObjectNameIndexOffset      = 0x18;
inline constexpr uint32_t kUObjectClassOffset          = 0x20;
inline constexpr uint32_t kUObjectArchetypeOffset      = 0x24;
inline constexpr uint32_t kFindFunctionVtableOffset    = 0x54;
inline constexpr uint32_t kProcessEventVtableOffset    = 0x7C;
inline constexpr uint32_t kFindFunctionRva             = 0x256A70;
inline constexpr uint32_t kProcessEventRva             = 0x27A920;
inline constexpr uint32_t kActorProcessEventRva        = 0x368240;

// ---- APlayerController / AXPawn / AXInventoryManager / AXWeapon / AXRechargeShield offsets ----
inline constexpr uint32_t kPcPawnOffset              = 0x1FC;
inline constexpr uint32_t kPcTBarStickYOffset        = 0x860; // float TBarProcessedYStick in [-1.0, +1.0]
inline constexpr uint32_t kActorLocationOffset       = 0x044;
inline constexpr uint32_t kActorPhysicsOffset        = 0x084; // 1=Walking, 2=Falling, 4=Flying, 0x11=Skyline/TBar
inline constexpr uint32_t kPawnHealthOffset          = 0x2AC; // float (APawn::GetPawnHealth)
inline constexpr uint32_t kPawnInventoryMgrOffset    = 0x314; // AXInventoryManager*
inline constexpr uint32_t kPawnDeadFlagsOffset       = 0x824; // bit 0 = bIsDead (AXPawn::IsAlive)
inline constexpr uint32_t kPawnFloorPhysMatOffset    = 0x15F0; // UPhysicalMaterial* updated by UpdateFloorTrace
inline constexpr uint32_t kPawnTBarDynSpeedOffset    = 0x50A0; // float DynamicSpeedOffset on Sky-Line

inline constexpr uint32_t kMgrMeleeSlotOffset        = 0x1FC; // AXWeaponDedicatedMelee*
inline constexpr uint32_t kMgrRhIndexOffset          = 0x2A0; // uint32 index into +0x1FC[]
inline constexpr uint32_t kMgrLhIndexOffset          = 0x2A8; // uint32 index into +0x1FC[]
inline constexpr uint32_t kMgrMaxSlotIndex           = 0x23;

inline constexpr uint32_t kWeaponFireModeOffset      = 0x3E0; // uint8 current fire mode (0=tap, 1=alt/trap)
inline constexpr uint32_t kWeaponPreloadStateOffset  = 0x3E3; // uint8 == 5 while vigor preloading trap
inline constexpr uint32_t kWeaponUsesOwnAmmoOffset   = 0x3E7; // uint8 !=0 for gun, ==0 for vigor (uses pawn Salts)
inline constexpr uint32_t kWeaponFlagsOffset         = 0x3F4; // bit 0x4/0x10 firing, 0x4000 reloading, 0x400000 zoomed
inline constexpr uint32_t kWeaponPreloadLevelOffset  = 0x74C; // int32 ChargeUpLevel (>= 1 when trap armed)
inline constexpr uint32_t kWeaponAmmoCountOffset     = 0x7C4; // int32 mag rounds (when UsesOwnAmmo != 0)
inline constexpr uint32_t kWeaponSpareAmmoOffset     = 0x7EC; // int32 reserve rounds
inline constexpr uint32_t kWeaponMaxChargeOffset     = 0xC60; // float max heat/spin
inline constexpr uint32_t kWeaponCurChargeOffset     = 0xC6C; // float current heat/spin
inline constexpr uint32_t kWeaponOwnerPawnOffset     = 0xD88; // AXPawn*

// FXDamageInfo layout passed to AXPlayerController::OnPlayerTookDamage (0x6F18B0, ret 4)
inline constexpr uint32_t kDmgInfoTypeOffset         = 0x00; // UXDamageType*
inline constexpr uint32_t kDmgInfoCauserOffset       = 0x08; // AActor*
inline constexpr uint32_t kDmgInfoOriginOffset       = 0x0C; // FVector DamageOrigin
inline constexpr uint32_t kDmgInfoHitLocOffset       = 0x1C; // FVector HitLocation
inline constexpr uint32_t kDmgInfoAmountOffset       = 0x44; // float DamageAmount

inline constexpr uint32_t kShieldOwnerPawnOffset     = 0x1FC; // AXPawn* on AXRechargeShield
inline constexpr uint32_t kShieldStateFlagsOffset    = 0x2C8; // bit 0x2 discharged, 0x4 recharging

// AXWeaponDedicatedMelee virtual slots (from exec thunks)
inline constexpr uint32_t kMeleeExecuteVtblOffset    = 0x3E4;
inline constexpr uint32_t kMeleePerformVtblOffset    = 0x3F0;
inline constexpr uint32_t kMeleeMissVtblOffset       = 0x3F4;

// ---- Verified Legacy Edition (26635214) C++ implementation RVAs ----
inline constexpr uint32_t kGetPlayerViewPointRva          = 0x3931F0; // ret 8 (2 stack args)
// AXPawnexecPlayFootStepEffects dispatches slot +0x2F4. The implementation
// ends with ret 0x14; the final instruction is beyond the default scan window.
inline constexpr uint32_t kPawnFootstepRva = 0x6BEDE0;
inline constexpr size_t kPawnFootstepBytes = 0x3E4;
inline constexpr uint8_t kPawnFootstepStart[] = {
    0x81, 0xEC, 0xAC, 0x00, 0x00, 0x00, 0x53, 0x55, 0x56, 0x57, 0x8B, 0xF9, 0x83, 0xBF, 0xD4, 0x23, 0, 0, 0
};
inline constexpr uint32_t kWeaponConsumeAmmoRva           = 0x821CE0; // ret 0
inline constexpr uint32_t kWeaponBeginFireRva             = 0x81FC00; // ret 8
inline constexpr uint32_t kWeaponEndFireRva               = 0x822030; // ret 8
inline constexpr uint32_t kWeaponStartReloadRva           = 0x82C550; // ret 0
inline constexpr uint32_t kWeaponStopReloadRva            = 0x82CAE0; // ret 0
inline constexpr uint32_t kWeaponReloadAmmoRva            = 0x82ABE0; // ret 4
inline constexpr uint32_t kWeaponGetRawAmmoCountRva       = 0x823760; // ret 0 (int)
inline constexpr uint32_t kWeaponGetRawMaxAmmoCountRva    = 0x8237A0; // ret 0 (int)
inline constexpr uint32_t kWeaponGetAmmoCostRva           = 0x823880; // ret 4 (int, uint8 fireMode)
inline constexpr uint32_t kShieldOnDischargeRva           = 0x718A50; // ret 0
inline constexpr uint32_t kShieldOnRechargeRva            = 0x718B20; // ret 0
inline constexpr uint32_t kPcMeleeExecRva                 = 0x707B00; // ret 0
inline constexpr uint32_t kPcGroundToTBarRva              = 0x707BA0; // ret 0
inline constexpr uint32_t kPcTBarToGroundRva              = 0x707E30; // ret 0
inline constexpr uint32_t kPcOnPlayerLeftSkylineRva       = 0x6F17E0; // ret 0
inline constexpr uint32_t kPcOnPlayerTookDamageRva        = 0x6F18B0; // ret 4 (AXPlayerController::OnPlayerTookDamage)
inline constexpr uint32_t kMeleePerformRva                = 0x833480; // ret 0 (AXWeaponDedicatedMelee::PerformMeleeAtView)
inline constexpr uint32_t kMeleeMissRva                   = 0x834890; // ret 0 (AXWeaponDedicatedMelee::SetMeleeMissFireTime)
inline constexpr uint32_t kPcIsInPauseScreenFlowRva       = 0x6EF100; // ret 0
inline constexpr uint32_t kPcIsLoadingMovieShowingRva     = 0x6EF150; // ret 0
inline constexpr uint32_t kRtsOnShieldDestroyedRva        = 0x83C9D0; // ret 0
inline constexpr uint32_t kStaticLoadObjectRva            = 0x29AAF0; // cdecl (7 args)
inline constexpr uint32_t kLoadXboxMetadataRva            = 0x9E4340; // ret 8 (UXInputDeviceMetadataManager::LoadMetadata<XboxGamepad>)
inline constexpr uint32_t kPs3GamepadStaticClassPtrRva    = 0x136D444; // UClass* UXInputDeviceMetadataPS3Gamepad::PrivateStaticClass

// ---- Runtime initialization & memory guards ----
bool Init();
bool IsBuildVerified();
const HostFingerprint& HostId();
const uint8_t* ImageBase();
size_t ImageSize();
const uint8_t* RvaToPtr(uint32_t rva, size_t needBytes = 16);

bool IsMemoryReadable(const void* ptr, size_t bytes);
bool ReadFieldBytes(const void* base, size_t offset, void* out, size_t bytes);

// For UE3 object chains, validate the actual field and guard the copy itself
// in case the object is released between VirtualQuery and the read.
template <typename T>
bool ReadField(const void* base, size_t offset, T& out) {
    static_assert(std::is_trivially_copyable_v<T>);
    T value{};
    if (!ReadFieldBytes(base, offset, &value, sizeof(T))) return false;
    out = value;
    return true;
}

// A single short-lived copy of adjacent fields. ReadFieldBytes still checks
// every page and guards the copy on each invocation. Never cache a page verdict.
template<size_t Begin, size_t End>
class FieldBlock {
    static_assert(End > Begin && End - Begin <= 0x900);
    uint8_t data_[End - Begin];
    bool valid_;
public:
    explicit FieldBlock(const void* object)
        : valid_(ReadFieldBytes(object, Begin, data_, sizeof(data_))) {}
    explicit operator bool() const { return valid_; }

    template<class T>
    bool GetAt(size_t offset, T& out) const {
        static_assert(std::is_trivially_copyable_v<T>);
        if (!valid_ || offset < Begin || offset >= End || sizeof(T) > End - offset) return false;
        std::memcpy(&out, data_ + (offset - Begin), sizeof(T));
        return true;
    }

    template<size_t Offset, class T>
    bool Get(T& out) const {
        static_assert(std::is_trivially_copyable_v<T> && Offset >= Begin && Offset < End &&
                      sizeof(T) <= End - Offset);
        if (!valid_) return false;
        std::memcpy(&out, data_ + (Offset - Begin), sizeof(T));
        return true;
    }
};

// Compares bytes at `addr` against `pattern` where `mask[i] == 'x'` must match and '?' is wildcard (for ASLR relocations).
bool MatchMaskedPrologue(const uint8_t* addr, const uint8_t* pattern, const char* mask, size_t len);

bool MatchesReturn(const uint8_t* code, size_t length, uint8_t retImm);
// Scans the first `scanBytes` at `addr` for a matching x86 return instruction (retImm==0 -> 0xC3, else 0xC2 lo hi).
bool VerifyRetArity(const uint8_t* addr, uint8_t retImm, size_t scanBytes = 0x260);

// ---- GNames accessors ----
#if defined(BSI_NAME_FIXTURE)
void SetTestNames(const uint8_t* const* entries, int32_t count);
#endif
int32_t FNameCount();
bool FNameText(int32_t index, char* out, size_t outSize);
int32_t FNameFind(const char* text);
bool FindInputNames(int32_t& move, int32_t& look, int32_t& cursor, uint64_t until);

} // namespace bsi_ds::patterns
