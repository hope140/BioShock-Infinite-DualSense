#include "game/module_id.h"

#include <windows.h>

namespace bsi_ds {

HostFingerprint QueryHostFingerprint() {
    HostFingerprint fp{};
    HMODULE mod = GetModuleHandleW(nullptr);
    if (!mod) return fp;

    auto* base = reinterpret_cast<const uint8_t*>(mod);
    __try {
        const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
        if (dos->e_magic != IMAGE_DOS_SIGNATURE ||
            dos->e_lfanew < static_cast<LONG>(sizeof(*dos)) || dos->e_lfanew > 0x10000) return fp;
        const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS32*>(base + dos->e_lfanew);
        if (nt->Signature != IMAGE_NT_SIGNATURE || nt->FileHeader.Machine != IMAGE_FILE_MACHINE_I386 ||
            nt->FileHeader.SizeOfOptionalHeader < sizeof(IMAGE_OPTIONAL_HEADER32) ||
            nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR32_MAGIC) return fp;

        fp.imageBase = base;
        fp.timeDateStamp = nt->FileHeader.TimeDateStamp;
        fp.sizeOfImage = nt->OptionalHeader.SizeOfImage;
        fp.checkSum = nt->OptionalHeader.CheckSum;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return {};
    }

    wchar_t path[32768];
    const DWORD length = GetModuleFileNameW(nullptr, path, ARRAYSIZE(path));
    if (!length || length >= ARRAYSIZE(path)) return fp;
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    if (!GetFileAttributesExW(path, GetFileExInfoStandard, &fad)) return fp;
    fp.fileBytes = (static_cast<uint64_t>(fad.nFileSizeHigh) << 32) | fad.nFileSizeLow;
    fp.valid = true;
    return fp;
}

} // namespace bsi_ds
