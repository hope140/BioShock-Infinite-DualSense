#pragma once

#include <cstdint>

namespace bsi_ds {

// PE build fingerprint of the host BioShockInfinite.exe.
// Methodology adapted from NachCTE/bioshock-vr-reborn (MIT License).
struct HostFingerprint {
    bool valid = false;
    uint32_t timeDateStamp = 0;
    uint32_t sizeOfImage = 0;
    uint32_t checkSum = 0;
    uint64_t fileBytes = 0;
    const uint8_t* imageBase = nullptr;
};

HostFingerprint QueryHostFingerprint();

} // namespace bsi_ds
