#pragma once

// Synthetic discovery snapshots. The test never enumerates Windows devices.
void TestHidIdentity() {
    using namespace bsi_ds;
    g_currentSuite = "HID identity, unique selection and Bluetooth report fixtures";
    std::printf("[SUITE] %s\n", g_currentSuite.c_str());
    CHECK(NormalizeMac("00:11:22:aA:bb:cc") == "001122AABBCC");
    CHECK(NormalizeMac("00-11-22-aa-bb-cc") == "001122AABBCC");
    CHECK(NormalizeMac("00-11:22-aa-bb-cc").empty());
    CHECK(NormalizeMac("001122aabbcc") == "001122AABBCC");
    CHECK(NormalizeMac("001122AABBCCDD").empty());
    CHECK(NormalizeMac("000000000000").empty());
    CHECK(NormalizeMac("ff:FF:ff:FF:ff:ff").empty());
    CHECK(ParseDevicePreference("") == DeviceBinding{});
    CHECK(ParseDevicePreference("{00000000-0000-0000-0000-000000000000}").ambiguous);
    CHECK(ParseDevicePreference("{00000000-0000-0000-ffff-ffffffffffff}").ambiguous);
    CHECK(ParseDevicePreference("{00000000-0000-0000-ZZZZ-AABBCCDDEEFF}").ambiguous);
    CHECK(ParseDevicePreference("bad preference").ambiguous);

    DeviceBinding wired{};
    wired.hidPath = L"hid#usb-A";
    wired.containerId = L"{01234567-89AB-CDEF-0123-456789ABCDEF}";
    wired.productId = 0x0CE6;
    wired.inputLength = 64;
    wired.outputLength = 48;
    wired.mac = "001122AABBCC";
    DeviceBinding bt{};
    bt.hidPath = L"hid#bt-B";
    bt.mac = "001122AABBDD";
    bt.productId = 0x0DF2;
    bt.bluetooth = true;
    bt.inputLength = bt.outputLength = 78;
    DeviceBinding virt = wired;
    virt.hidPath = L"hid#virtual-C";
    virt.virtualHid = true;
    virt.containerId.clear();
    virt.mac.clear();

    const auto guid = ParseDevicePreference("{01234567-89ab-cdef-0123-456789abcdef}");
    CHECK(!guid.ambiguous && guid.containerId == wired.containerId);
    CHECK(SelectDualSense({}).hidPath.empty() && !SelectDualSense({}).ambiguous);
    CHECK(SelectDualSense({wired}) == wired);
    CHECK(SelectDualSense({wired, bt}).ambiguous);
    CHECK(SelectDualSense({bt, wired}).hidPath.empty());
    CHECK(SelectDualSense({bt, wired}, guid).hidPath == wired.hidPath);
    CHECK(SelectDualSense({bt}, guid).ambiguous);
    CHECK(SelectDualSense({wired}, ParseDevicePreference("bad preference")).ambiguous);
    const auto chooseBt = ParseDevicePreference("00:11:22:AA:BB:DD");
    CHECK(SelectDualSense({wired, bt}, chooseBt).hidPath == bt.hidPath);
    CHECK(SelectDualSense({bt, wired}, chooseBt).multiple);
    CHECK(SelectDualSense({wired}, chooseBt).ambiguous);
    CHECK(SelectDualSense({wired}, chooseBt, true, true).hidPath.empty());
    CHECK(SelectDualSense({wired}, {}, true, true).hidPath.empty());
    CHECK(SelectDualSense({wired, virt}, chooseBt, true, true).hidPath == virt.hidPath);
    CHECK(SelectDualSense({wired, virt}, chooseBt, true, false).ambiguous);
    auto otherVirtual = virt;
    otherVirtual.hidPath = L"hid#virtual-D";
    CHECK(SelectDualSense({virt, otherVirtual}, chooseBt, true, true).ambiguous);
    otherVirtual.mac = bt.mac;
    CHECK(SelectDualSense({virt, otherVirtual}, chooseBt, true, false).hidPath == otherVirtual.hidPath);
    CHECK(SelectDualSense({otherVirtual, bt}, chooseBt).ambiguous);
    auto stale = wired;
    stale.mac = bt.mac;
    CHECK(SelectDualSense({wired, bt}, stale).ambiguous);
    stale = wired;
    stale.hidPath = L"hid#re-enumerated";
    CHECK(SelectDualSense({wired}, stale).ambiguous);

    stale = wired;
    stale.virtualHid = true;
    CHECK(SelectDualSense({wired}, stale).ambiguous);
    stale = wired;
    stale.productId = 0x0DF2;
    CHECK(SelectDualSense({wired}, stale).ambiguous);

    const auto reset = MakeHidResetTarget(wired);
    CHECK(reset.backend == ResetBackend::Hid && reset.hidPath == wired.hidPath);
    CHECK(reset.hidMac == wired.mac && reset.hidContainer == wired.containerId);
    stale = wired;
    stale.mac = bt.mac;
    CHECK(MakeHidResetTarget(stale) != reset);
    stale = wired;
    stale.containerId.clear();
    CHECK(MakeHidResetTarget(stale) != reset);
    stale = wired;
    stale.ambiguous = true;
    CHECK(MakeHidResetTarget(stale).backend == ResetBackend::None);
    stale = wired;
    stale.hidPath.assign(1024, L'X');
    CHECK(MakeHidResetTarget(stale).backend == ResetBackend::None);

    // Hand-assembled legacy 31 02 layout. The final four bytes were independently
    // calculated with zlib.crc32(0xA2 || bytes[0..73]) and encoded little-endian.
    // A passing fixture checks serialization; it does not verify firmware acceptance.
    constexpr uint8_t expected[78] = {
        0x31, 0x02, 0x0f, 0x14, 0xc8, 0x78, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x25,
        0x48, 0x00, 0x05, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x26, 0xfc, 0x03,
        0x00, 0x49, 0x92, 0x24, 0x00, 0x00, 0x1c, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x0a, 0x3c, 0xb4, 0xff, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x85, 0x01, 0x52, 0x03,
    };
    uint8_t actual[78]{};
    BuildDualSenseBtReport(TriggerCommand::MakeVibration(2, 5, 28),
                           TriggerCommand::MakeWeapon(3, 6, 6),
                           {60, 180, 255, 255}, true, 120, 200, actual, 1);
    CHECK(std::memcmp(actual, expected, sizeof(expected)) == 0);
    BuildDualSenseBtReport(TriggerCommand::MakeOff(), TriggerCommand::MakeOff(), {}, false, 0, 0, actual, -1, false);
    CHECK(actual[2] == 0x0C && actual[12] == 5 && actual[23] == 5);
    CHECK(actual[74] == 0xFC && actual[75] == 0x30 && actual[76] == 0x94 && actual[77] == 0x05);
}
