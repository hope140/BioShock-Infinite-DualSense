#include "game/patterns.h"
#include "common/logger.h"
#include "common/feedback_clock.h"

#include <windows.h>

#include <cstring>
#include <algorithm>
#include "hde/hde32.h"

namespace bsi_ds::patterns {
#if defined(BSI_NAME_FIXTURE)
// Compiled solely into the offline test executable. Never alter the host
// fingerprint or supply a game image, executable target or hooked function.
static const uint8_t* const* testNames = nullptr;
static int32_t testNameCount = 0;
void SetTestNames(const uint8_t* const* entries, int32_t count) {
    testNames = entries;
    testNameCount = count;
}
#endif
namespace {

HostFingerprint g_fp{};
bool g_verified = false;

bool ReadGNames(const uint8_t* const** dataOut, int32_t* numOut) {
#if defined(BSI_NAME_FIXTURE)
    if (testNames) {
        if (dataOut) *dataOut = testNames;
        if (numOut) *numOut = testNameCount;
        return testNameCount > 0;
    }
#endif
    const uint8_t* p = RvaToPtr(kGNamesDataRva, 12);
    if (!p) return false;
    const uint8_t* const* data = *reinterpret_cast<const uint8_t* const* const*>(p);
    const int32_t num = *reinterpret_cast<const int32_t*>(p + 4);
    const int32_t capacity = *reinterpret_cast<const int32_t*>(p + 8);
    if (!data || num <= 0 || num > capacity || num > 0x400000) return false;
    if (!IsMemoryReadable(data, sizeof(void*))) return false;
    if (dataOut) *dataOut = data;
    if (numOut) *numOut = num;
    return true;
}

const uint8_t* ReadFNameEntry(int32_t index, bool* wideOut) {
    const uint8_t* const* data = nullptr;
    int32_t num = 0;
    if (!ReadGNames(&data, &num)) return nullptr;
    if (index < 0 || index >= num) return nullptr;
    const uint8_t* entry = nullptr;
    uint32_t packed = 0;
    if (!ReadField(data, static_cast<size_t>(index) * sizeof(void*), entry) ||
        !ReadField(entry, kFNameEntryIndexFlagsOffset, packed) ||
        !IsMemoryReadable(entry, kFNameEntryTextOffset + 2)) return nullptr;
    if (static_cast<int32_t>(packed >> 1) != index) return nullptr;
    if (wideOut) *wideOut = (packed & kFNameEntryWideBit) != 0;
    return entry;
}

char PrintableAscii(uint32_t ch) {
    return (ch >= 0x20 && ch <= 0x7E) ? static_cast<char>(ch) : '?';
}

} // namespace

bool Init() {
    g_fp = QueryHostFingerprint();
    g_verified = IsSupportedBuild(g_fp);
    if (g_verified) {
        log::Info("Host build VERIFIED: BioShock Infinite Legacy Edition (ts=0x%08X size=0x%08X csum=0x%08X bytes=%llu base=%p)",
                  g_fp.timeDateStamp, g_fp.sizeOfImage, g_fp.checkSum,
                  static_cast<unsigned long long>(g_fp.fileBytes), g_fp.imageBase);
    } else {
        log::Error("HOST BUILD MISMATCH: running ts=0x%08X size=0x%08X csum=0x%08X bytes=%llu "
                   "vs expected ts=0x%08X size=0x%08X csum=0x%08X bytes=%llu. "
                   "All RVA-dependent hooks will remain safely DISABLED.",
                   g_fp.timeDateStamp, g_fp.sizeOfImage, g_fp.checkSum, static_cast<unsigned long long>(g_fp.fileBytes),
                   kExpectedTimeDateStamp, kExpectedSizeOfImage, kExpectedCheckSum,
                   static_cast<unsigned long long>(kExpectedFileBytes));
    }
    return g_verified;
}

bool IsBuildVerified() { return g_verified; }
const HostFingerprint& HostId() { return g_fp; }
const uint8_t* ImageBase() { return g_fp.imageBase; }
size_t ImageSize() { return g_fp.sizeOfImage; }

bool IsMemoryReadable(const void* ptr, size_t bytes) {
    if (!ptr || bytes == 0) return false;
    const uintptr_t start = reinterpret_cast<uintptr_t>(ptr);
    if (start < 0x10000 || !ContainsRange(UINTPTR_MAX, start, bytes)) return false;
    const uintptr_t end = start + bytes;
    // Page protection can change within a single tick. Never reuse a previous
    // readable verdict, since even a caught access can consume PAGE_GUARD.
    uintptr_t cur = start;
    while (cur < end) {
        MEMORY_BASIC_INFORMATION mbi{};
        if (VirtualQuery(reinterpret_cast<const void*>(cur), &mbi, sizeof(mbi)) == 0) return false;
        if (mbi.State != MEM_COMMIT) return false;
        const DWORD prot = mbi.Protect & 0xFF;
        if (prot == PAGE_NOACCESS || (mbi.Protect & PAGE_GUARD)) return false;
        const bool readable = (prot == PAGE_READONLY || prot == PAGE_READWRITE ||
                               prot == PAGE_WRITECOPY || prot == PAGE_EXECUTE_READ ||
                               prot == PAGE_EXECUTE_READWRITE || prot == PAGE_EXECUTE_WRITECOPY);
        if (!readable) return false;
        const uintptr_t regionBase = reinterpret_cast<uintptr_t>(mbi.BaseAddress);
        const uintptr_t regionEnd = regionBase + mbi.RegionSize;
        if (regionEnd <= cur) return false;
        cur = regionEnd;
    }
    return true;
}

bool ReadFieldBytes(const void* base, size_t offset, void* out, size_t bytes) {
    const uintptr_t start = reinterpret_cast<uintptr_t>(base);
    if (start < 0x10000 || !out || !ContainsRange(UINTPTR_MAX - start, offset, bytes)) return false;
    const void* field = reinterpret_cast<const void*>(start + offset);
    if (!IsMemoryReadable(field, bytes)) return false;
    __try {
        std::memcpy(out, field, bytes);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

const uint8_t* RvaToPtr(uint32_t rva, size_t needBytes) {
    if (!g_verified || !g_fp.imageBase) return nullptr;
    if (!ContainsRange(g_fp.sizeOfImage, rva, needBytes)) return nullptr;
    const uint8_t* p = g_fp.imageBase + rva;
    return IsMemoryReadable(p, needBytes) ? p : nullptr;
}

bool MatchMaskedPrologue(const uint8_t* addr, const uint8_t* pattern, const char* mask, size_t len) {
    if (!addr || !pattern || !mask || len == 0) return false;
    if (!IsMemoryReadable(addr, len)) return false;
    for (size_t i = 0; i < len; ++i) {
        if (mask[i] == 'x' && addr[i] != pattern[i]) return false;
    }
    return true;
}

// Decode to the first near return or padding boundary. A byte inside a
// displacement, constant or following function is not evidence of the calling convention.
bool MatchesReturn(const uint8_t* code, size_t length, uint8_t retImm) {
    if (!code || !length) return false;
    for (size_t pos = 0; pos < length;) {
        // HDE reads ahead. Never let it read outside the checked region.
        uint8_t instruction[32]{};
        std::memcpy(instruction, code + pos, std::min<size_t>(15, length - pos));
        hde32s decoded{};
        const size_t n = hde32_disasm(instruction, &decoded);
        if (!n || n > length - pos || (decoded.flags & F_ERROR)) return false;
        if (decoded.opcode == 0xCC || decoded.opcode == 0xCB || decoded.opcode == 0xCA) return false;
        if (decoded.opcode == 0xC3) return retImm == 0;
        if (decoded.opcode == 0xC2) return decoded.imm.imm16 == retImm;
        pos += n;
    }
    return false;
}

bool VerifyRetArity(const uint8_t* addr, uint8_t retImm, size_t scanBytes) {
    const uintptr_t start = reinterpret_cast<uintptr_t>(addr);
    const uintptr_t base = reinterpret_cast<uintptr_t>(ImageBase());
    uint8_t code[0x17C0]{}; // Longest observer is XPawn's damage path, checked once at install.
    return IsBuildVerified() && start >= base && scanBytes <= sizeof(code) &&
           ContainsRange(ImageSize(), start - base, scanBytes) &&
           ReadFieldBytes(addr, 0, code, scanBytes) && MatchesReturn(code, scanBytes, retImm);
}

int32_t FNameCount() {
    int32_t num = 0;
    return ReadGNames(nullptr, &num) ? num : 0;
}

bool ReadFNameTextSeh(const uint8_t* entry, bool wide, char* out, size_t outSize) {
    const uint8_t* text = entry + kFNameEntryTextOffset;
    const size_t step = wide ? 2u : 1u;
    const size_t cap = outSize < kFNameMaxChars ? outSize : kFNameMaxChars;
    __try {
        for (size_t n = 0; n < cap; ++n) {
            const uint8_t* c = text + n * step;
            const uint32_t ch = wide ? static_cast<uint32_t>(c[0] | (c[1] << 8)) : c[0];
            if (ch == 0) {
                out[n] = '\0';
                return true;
            }
            out[n] = PrintableAscii(ch);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        out[0] = '\0';
        return false;
    }
    out[0] = '\0';
    return false;
}

int32_t FNameFindSeh(const uint8_t* const* data, int32_t num, const char* text,
                     const char* second = nullptr, int32_t* secondIndex = nullptr, int32_t start = 0) {
    char buf[256];
    int32_t first = -1;
    __try {
        for (int32_t i = start; i < num; ++i) {
            const uint8_t* entry = data[i];
            if (!entry) continue;
            // Both input-lock getters start with I. Avoid decoding the rest
            // of the table just to compare the two fixed names.
            if (second && entry[kFNameEntryTextOffset] != 'I' && entry[kFNameEntryTextOffset] != 'i') continue;
            const uint32_t packed = *reinterpret_cast<const uint32_t*>(entry + kFNameEntryIndexFlagsOffset);
            if (static_cast<int32_t>(packed >> 1) != i) continue;
            const bool wide = (packed & kFNameEntryWideBit) != 0;
            if (!ReadFNameTextSeh(entry, wide, buf, sizeof(buf))) continue;
            if (first < 0 && _stricmp(buf, text) == 0) first = i;
            if (second && *secondIndex < 0 && _stricmp(buf, second) == 0) *secondIndex = i;
            if (first >= 0 && (!second || *secondIndex >= 0)) break;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return first;
    }
    return first;
}

bool FindInputNames(int32_t& move, int32_t& look, int32_t& cursor, uint64_t until) {
    const uint8_t* const* data = nullptr;
    int32_t num = 0;
    if (!ReadGNames(&data, &num) || num <= 0) return false;
    if (cursor < 0 || cursor > num) cursor = 0;
    if (cursor == num) return true;
    const int32_t end = std::min(num, cursor + 1024);
    if (!IsMemoryReadable(data + cursor, static_cast<size_t>(end - cursor)*sizeof(void*))) return false;
    while (cursor < end && FeedbackNowUs() < until) {
        int32_t other = -1;
        const int32_t next = std::min(end,cursor+64);
        const auto first = FNameFindSeh(data,next,"IsMoveInputIgnored","IsLookInputIgnored",&other,cursor);
        cursor = next;
        if (first > 0) move = first;
        if (other > 0) look = other;
        if (move > 0 && look > 0) return true;
    }
    return cursor == num || (move > 0 && look > 0);
}

bool FNameText(int32_t index, char* out, size_t outSize) {
    if (!out || outSize < kFNameTextBufMin) return false;
    out[0] = '\0';
    bool wide = false;
    const uint8_t* entry = ReadFNameEntry(index, &wide);
    if (!entry) return false;
    return ReadFNameTextSeh(entry, wide, out, outSize);
}

int32_t FNameFind(const char* text) {
    if (!text || !text[0]) return -1;
    const uint8_t* const* data = nullptr;
    int32_t num = 0;
    if (!ReadGNames(&data, &num) || num <= 0 ||
        !IsMemoryReadable(data, static_cast<size_t>(num) * sizeof(void*))) return -1;
    return FNameFindSeh(data, num, text);
}

} // namespace bsi_ds::patterns
