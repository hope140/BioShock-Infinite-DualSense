#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace bsi_ds {

// A selection is copied across subsystems. No cached HANDLE or borrowed pointers.
// ambiguous means "do not pick another device", including a missing explicit target.
struct DeviceBinding {
    std::wstring hidPath;
    std::wstring containerId;
    std::string mac;
    bool virtualHid = false;
    bool bluetooth = false;
    bool ambiguous = false;
    uint16_t productId = 0;
    uint16_t inputLength = 0;
    uint16_t outputLength = 0;
    int dsxIndex = -1;
    bool multiple = false;

    bool operator==(const DeviceBinding&) const = default;
};

// A topology-only change (such as a second pad appearing) should not clear
// already matched input or interrupt a held trigger.
inline bool SameInputDevice(const DeviceBinding& a, const DeviceBinding& b) {
    return a.hidPath == b.hidPath && a.mac == b.mac && a.containerId == b.containerId &&
           a.virtualHid == b.virtualHid && a.bluetooth == b.bluetooth && a.ambiguous == b.ambiguous &&
           a.productId == b.productId && a.inputLength == b.inputLength && a.outputLength == b.outputLength &&
           (!a.hidPath.empty() || a.dsxIndex == b.dsxIndex);
}

std::string NormalizeMac(std::string_view value);
DeviceBinding ParseDevicePreference(std::string_view value);
// Read shared PnP identity for a related interface (e.g. the 4-channel audio adapter).
// This inspects the device tree without opening a HID input or output handle.
DeviceBinding ReadDeviceIdentity(std::wstring_view instanceId);
std::vector<DeviceBinding> EnumerateDualSenseDevices();

// Require a unique match. A virtual endpoint is eligible for DSX passthrough
// only with bus evidence and either matching identity or a unique DSX pairing.
DeviceBinding SelectDualSense(const std::vector<DeviceBinding>& devices,
                              const DeviceBinding& request = {},
                              bool virtualOnly = false,
                              bool singleDsx = false);

// Re-check the descriptor on the final handle before processing reports.
// Only the output backend requests write access. The bridge is read-only.
void* OpenBoundDualSense(const DeviceBinding& selected, bool output);

} // namespace bsi_ds
