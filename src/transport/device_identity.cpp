#include "transport/device_identity.h"

#include <windows.h>
#include <cfgmgr32.h>
#include <hidsdi.h>
#include <setupapi.h>
#include <initguid.h>
#include <devpkey.h>

#include <algorithm>
#include <cstdio>
#include <cwchar>
#include <iterator>
#include <utility>

namespace bsi_ds {
namespace {

constexpr uint16_t kSonyVid = 0x054C;
constexpr uint16_t kDualSensePid = 0x0CE6;
constexpr uint16_t kDualSenseEdgePid = 0x0DF2;

char UpperHex(char c) {
    if ((c >= '0' && c <= '9') || (c >= 'A' && c <= 'F')) return c;
    if (c >= 'a' && c <= 'f') return static_cast<char>(c - 'a' + 'A');
    return 0;
}

std::wstring ContainerText(const GUID& guid) {
    char text[39]{};
    sprintf_s(text, "{%08lX-%04X-%04X-%02X%02X-%02X%02X%02X%02X%02X%02X}",
              guid.Data1, guid.Data2, guid.Data3, guid.Data4[0], guid.Data4[1],
              guid.Data4[2], guid.Data4[3], guid.Data4[4], guid.Data4[5], guid.Data4[6], guid.Data4[7]);
    return ParseDevicePreference(text).containerId;
}

std::string SerialMac(std::wstring_view serial) {
    if (serial.size() != 12 && serial.size() != 17) return {};
    std::string ascii;
    for (const auto ch : serial) {
        if (ch > 127) return {};
        ascii.push_back(static_cast<char>(ch));
    }
    return NormalizeMac(ascii);
}

// USB report length alone does not distinguish a physical controller from
// a virtual USB controller. Inspect PnP ancestry, including the emulated hub.
bool VirtualBus(std::wstring_view id) {
    return id.find(L"VIRTUALPAD") != id.npos || id.find(L"VIGEMBUS") != id.npos ||
           id.find(L"DSXBUS") != id.npos || id.find(L"DSXUSB") != id.npos;
}

void UpperAscii(wchar_t* text, size_t length) {
    for (size_t i = 0; i < length; ++i) {
        if (text[i] >= L'a' && text[i] <= L'z') text[i] -= L'a' - L'A';
    }
}

void ReadIdentity(DEVINST instance, DeviceBinding& result) {
    GUID container{};
    DEVPROPTYPE type = 0;
    ULONG size = sizeof(container);
    if (CM_Get_DevNode_PropertyW(instance, &DEVPKEY_Device_ContainerId, &type,
                                 reinterpret_cast<PBYTE>(&container), &size, 0) == CR_SUCCESS &&
        type == DEVPROP_TYPE_GUID && size == sizeof(container)) {
        result.containerId = ContainerText(container);
    }

    for (int depth = 0; depth < 10; ++depth) {
        wchar_t id[MAX_DEVICE_ID_LEN]{};
        if (CM_Get_Device_IDW(instance, id, MAX_DEVICE_ID_LEN, 0) == CR_SUCCESS) {
            UpperAscii(id, std::size(id));
            const std::wstring_view deviceId(id);
            if (VirtualBus(deviceId)) result.virtualHid = true;
            // The Bluetooth enumeration node exposes its address even on stacks
            // where the HID serial descriptor is unavailable.
            constexpr std::wstring_view prefix = L"BTHENUM\\DEV_";
            if (deviceId.starts_with(prefix)) {
                const auto address = SerialMac(deviceId.substr(prefix.size(), 12));
                if (!address.empty()) result.mac = address;
                break;
            }
            if (deviceId.starts_with(L"PCI\\") || deviceId.starts_with(L"ACPI\\")) break;
        }
        for (const auto* key : {&DEVPKEY_Device_Service, &DEVPKEY_Device_HardwareIds}) {
            wchar_t property[1024]{};
            size = sizeof(property);
            if (CM_Get_DevNode_PropertyW(instance, key, &type, reinterpret_cast<PBYTE>(property), &size, 0) != CR_SUCCESS ||
                (type != DEVPROP_TYPE_STRING && type != DEVPROP_TYPE_STRING_LIST)) continue;
            const size_t length = size / sizeof(wchar_t);
            UpperAscii(property, length);
            if (VirtualBus(std::wstring_view(property, length))) result.virtualHid = true;
        }
        DEVINST parent{};
        if (CM_Get_Parent(&parent, instance, 0) != CR_SUCCESS || parent == instance) break;
        instance = parent;
    }
}

bool DescribeHandle(HANDLE handle, DeviceBinding& result) {
    HIDD_ATTRIBUTES attrs{};
    attrs.Size = sizeof(attrs);
    if (!HidD_GetAttributes(handle, &attrs) || attrs.VendorID != kSonyVid ||
        (attrs.ProductID != kDualSensePid && attrs.ProductID != kDualSenseEdgePid)) return false;
    PHIDP_PREPARSED_DATA descriptor = nullptr;
    if (!HidD_GetPreparsedData(handle, &descriptor) || !descriptor) return false;
    HIDP_CAPS caps{};
    const auto status = HidP_GetCaps(descriptor, &caps);
    HidD_FreePreparsedData(descriptor);
    if (status != HIDP_STATUS_SUCCESS || caps.UsagePage != 0x01 || caps.Usage != 0x05 ||
        caps.InputReportByteLength < 10 || caps.InputReportByteLength > 128) return false;
    result.productId = attrs.ProductID;
    result.inputLength = caps.InputReportByteLength;
    result.outputLength = caps.OutputReportByteLength;
    result.bluetooth = result.inputLength >= 78 || result.outputLength == 78 || result.inputLength == 10;
    wchar_t serial[128]{};
    if (HidD_GetSerialNumberString(handle, serial, sizeof(serial))) {
        serial[std::size(serial) - 1] = L'\0';
        result.mac = SerialMac(serial);
    }
    return true;
}

bool EqualId(const std::wstring& a, const std::wstring& b) {
    return _wcsicmp(a.c_str(), b.c_str()) == 0;
}

} // namespace

std::string NormalizeMac(std::string_view value) {
    if (value.size() != 12 && value.size() != 17) return {};
    std::string result;
    result.reserve(12);
    for (size_t i = 0; i < value.size(); ++i) {
        if (value.size() == 17 && i % 3 == 2) {
            if ((value[i] != ':' && value[i] != '-') || value[i] != value[2]) return {};
            continue;
        }
        const char digit = UpperHex(value[i]);
        if (!digit) return {};
        result.push_back(digit);
    }
    if (result == "000000000000" || result == "FFFFFFFFFFFF") return {};
    return result;
}

DeviceBinding ParseDevicePreference(std::string_view value) {
    DeviceBinding result{};
    if (value.empty()) return result;
    if (value.size() != 38 || value.front() != '{' || value.back() != '}') {
        result.mac = NormalizeMac(value);
        result.ambiguous = result.mac.empty();
        return result;
    }
    result.ambiguous = true;
    std::wstring guid(1, L'{');
    for (size_t i = 1; i < value.size() - 1; ++i) {
        if (i == 9 || i == 14 || i == 19 || i == 24) {
            if (value[i] != '-') return result;
            guid.push_back(L'-');
        } else {
            const char digit = UpperHex(value[i]);
            if (!digit) return result;
            guid.push_back(static_cast<wchar_t>(digit));
        }
    }
    guid.push_back(L'}');
    if (guid == L"{00000000-0000-0000-0000-000000000000}" ||
        guid == L"{00000000-0000-0000-FFFF-FFFFFFFFFFFF}") return result;
    result.containerId = std::move(guid);
    result.ambiguous = false;
    return result;
}

DeviceBinding ReadDeviceIdentity(std::wstring_view instanceId) {
    DeviceBinding identity{};
    if (instanceId.empty() || instanceId.size() >= MAX_DEVICE_ID_LEN ||
        instanceId.find(L'\0') != std::wstring_view::npos) return identity;
    DEVINST node{};
    std::wstring id(instanceId);
    if (CM_Locate_DevNodeW(&node, id.data(), CM_LOCATE_DEVNODE_NORMAL) == CR_SUCCESS) {
        ReadIdentity(node, identity);
    }
    return identity;
}

std::vector<DeviceBinding> EnumerateDualSenseDevices() {
    std::vector<DeviceBinding> devices;
    GUID hidGuid{};
    HidD_GetHidGuid(&hidGuid);
    HDEVINFO list = SetupDiGetClassDevsW(&hidGuid, nullptr, nullptr, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (list == INVALID_HANDLE_VALUE) return devices;
    SP_DEVICE_INTERFACE_DATA iface{};
    iface.cbSize = sizeof(iface);
    for (DWORD i = 0; SetupDiEnumDeviceInterfaces(list, nullptr, &hidGuid, i, &iface); ++i) {
        DWORD bytes = 0;
        SetupDiGetDeviceInterfaceDetailW(list, &iface, nullptr, 0, &bytes, nullptr);
        if (bytes < sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W)) continue;
        std::vector<BYTE> storage(bytes);
        auto* detail = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_W*>(storage.data());
        detail->cbSize = sizeof(*detail);
        SP_DEVINFO_DATA node{};
        node.cbSize = sizeof(node);
        if (!SetupDiGetDeviceInterfaceDetailW(list, &iface, detail, bytes, nullptr, &node)) continue;

        HANDLE handle = CreateFileW(detail->DevicePath, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                     OPEN_EXISTING, 0, nullptr);
        if (handle == INVALID_HANDLE_VALUE) continue;
        DeviceBinding device{};
        const bool supported = DescribeHandle(handle, device);
        CloseHandle(handle);
        if (!supported) continue;
        device.hidPath = detail->DevicePath;
        ReadIdentity(node.DevInst, device);
        devices.push_back(std::move(device));
    }
    SetupDiDestroyDeviceInfoList(list);
    return devices;
}

DeviceBinding SelectDualSense(const std::vector<DeviceBinding>& devices, const DeviceBinding& request,
                              bool virtualOnly, bool singleDsx) {
    DeviceBinding unavailable{};
    unavailable.multiple = request.multiple || devices.size() > 1;
    unavailable.ambiguous = request.ambiguous || virtualOnly || !devices.empty() ||
                            !request.hidPath.empty() || !request.containerId.empty() || !request.mac.empty();
    if (request.ambiguous) return unavailable;
    const auto mac = NormalizeMac(request.mac);
    if (!request.mac.empty() && mac.empty()) return unavailable;
    const DeviceBinding* matched = nullptr;
    const DeviceBinding* unnumbered = nullptr;
    size_t virtualCount = 0;
    for (const auto& device : devices) {
        if (device.ambiguous || device.hidPath.empty()) continue;
        if (virtualOnly) {
            if (!device.virtualHid || device.bluetooth || device.outputLength != 48) continue;
            ++virtualCount;
        }
        if (!request.hidPath.empty() && !EqualId(request.hidPath, device.hidPath)) continue;
        // When reopening an already selected interface, reject a reused path
        // with a different descriptor or a physical / virtual bus change.
        if (!request.hidPath.empty() && request.productId &&
            (request.productId != device.productId || request.bluetooth != device.bluetooth ||
             request.virtualHid != device.virtualHid || request.inputLength != device.inputLength ||
             request.outputLength != device.outputLength)) continue;
        if (!request.containerId.empty() && !EqualId(request.containerId, device.containerId)) continue;
        if (!mac.empty() && mac != NormalizeMac(device.mac)) {
            if (virtualOnly && singleDsx && device.mac.empty()) unnumbered = &device;
            continue;
        }
        if (matched) return unavailable;
        matched = &device;
    }
    if (!matched && virtualCount == 1 && singleDsx) matched = unnumbered;
    if (!matched) return unavailable;
    if (virtualOnly && !singleDsx && request.hidPath.empty() && request.containerId.empty() && mac.empty())
        return unavailable;
    DeviceBinding chosen = *matched;
    chosen.multiple = unavailable.multiple;
    chosen.dsxIndex = request.dsxIndex;
    return chosen;
}

void* OpenBoundDualSense(const DeviceBinding& selected, bool output) {
    if (selected.hidPath.empty() || selected.ambiguous) return nullptr;
    if (output && selected.outputLength != (selected.bluetooth ? 78 : 48)) return nullptr;
    HANDLE handle = CreateFileW(selected.hidPath.c_str(), output ? GENERIC_READ | GENERIC_WRITE : GENERIC_READ,
                                 FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                                 output ? 0 : FILE_FLAG_OVERLAPPED, nullptr);
    if (handle == INVALID_HANDLE_VALUE) return nullptr;
    DeviceBinding actual{};
    if (!DescribeHandle(handle, actual) || actual.productId != selected.productId ||
        actual.inputLength != selected.inputLength || actual.outputLength != selected.outputLength ||
        (!actual.mac.empty() && !selected.mac.empty() && actual.mac != selected.mac)) {
        CloseHandle(handle);
        return nullptr;
    }
    return handle;
}

} // namespace bsi_ds
