#pragma once

#include <cstdint>
#include <type_traits>

namespace bsi_ds {

enum class ResetBackend : uint32_t { None, DsxPipe, DsxUdp, Hid };

// Snapshot of a successful write. No pointers, STL objects or process-local handles.
struct ResetTarget {
    ResetBackend backend = ResetBackend::None;
    int32_t controllerIndex = -1;
    uint32_t serverPid = 0;
    uint16_t udpPort = 0;
    char dsxMac[32]{};
    wchar_t hidPath[1024]{};
    wchar_t hidContainer[39]{};
    char hidMac[13]{};

    bool operator==(const ResetTarget&) const = default;
};
static_assert(std::is_trivially_copyable_v<ResetTarget>);

} // namespace bsi_ds
