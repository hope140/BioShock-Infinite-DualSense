#pragma once

// Synthetic DSX replies and HID inventories only. No device access, ports or profile files.
void TestRouting() {
    using namespace bsi_ds;
    g_currentSuite = "DSX slot selection, device binding, missing targets and route changes";
    std::printf("[SUITE] %s\n", g_currentSuite.c_str());
    BackendCapabilities caps{};
    const std::string pads = R"({"Status":"OK","isControllerConnected":true,"Devices":[{"Index":0,"DeviceType":"Xbox"},{"Index":2,"DeviceType":"DualSense","MacAddress":"aa-bb-cc-dd-ee-02","ConnectionType":"Bluetooth"},{"Index":1,"DeviceType":"DualSense Edge","MacAddress":"AABBCCDDEE01","ConnectionType":"USB"},{"Index":3,"IsConnected":false}]})";
    CHECK(ParseDsxResponseJson(pads, -1, caps));
    CHECK(caps.controllerConnected && caps.dsxIndex == 1 && caps.dsxConnectedCount == 3);
    CHECK(caps.dsxMac == "AA:BB:CC:DD:EE:01" && caps.connection == ConnectionKind::Usb);
    CHECK(ParseDsxResponseJson(pads, -1, caps, 1, "AABBCCDDEE02"));
    CHECK(caps.dsxIndex == 2 && caps.connection == ConnectionKind::Bluetooth);
    CHECK(ParseDsxResponseJson(pads, 1, caps, 2, "AABBCCDDEE02") && caps.dsxIndex == 1);
    CHECK(ParseDsxResponseJson(pads, 3, caps) && !caps.controllerConnected);
    CHECK(ParseDsxResponseJson(pads, 0, caps) && !caps.controllerConnected && !caps.compatibleDevice);
    CHECK(ParseDsxResponseJson(R"({"Status":"OK","Devices":[{"DeviceType":"DualSense"},{"DeviceType":"DualSense"}]})", -1, caps));
    CHECK(!caps.controllerConnected && caps.dsxConnectedCount == 2);
    CHECK(!ParseDsxResponseJson(R"({"Status":"OK","Devices":[{"Index":1},{"Index":1}]})", 1, caps));
    CHECK(!ParseDsxResponseJson(R"({"Status":"OK","Devices":[{"Index":18}]})", -1, caps));
    CHECK(!ParseDsxResponseJson(R"({"Status":"OK","Devices":[null,{"Index":0}]})", -1, caps));
    CHECK(!ParseDsxResponseJson(R"({"Status":"OK","isControllerConnected":truee})", -1, caps));
    CHECK(!ParseDsxResponseJson(R"({"Status":"OK","Devices":[{"Index":0,"IsConnected":"false"}]})", -1, caps));
    CHECK(ParseDsxResponseJson(R"({"Status":"OK","isControllerConnected":true})", 1, caps) && !caps.controllerConnected);

    struct Recorder final : IControllerBackend {
        bool hid = false;
        bool online = true;
        bool writable = true;
        unsigned slots = 1;
        int index = 2;
        int probes = 0;
        int writes = 0;
        int resets = 0;
        int resetFailures = 0;
        std::string address = "AA:BB:CC:DD:EE:02";
        DeviceBinding chosen{};
        const char* Name() const override { return hid ? "Mock HID" : "Mock DSX"; }
        void SetBinding(const DeviceBinding& next) override { chosen = next; }
        bool ProbeStatus(BackendCapabilities& result) override {
            ++probes;
            result = {};
            result.serverReachable = result.controllerConnected = online;
            result.backendName = Name();
            result.binding = chosen;
            result.connection = hid && !chosen.bluetooth ? ConnectionKind::Usb : ConnectionKind::Bluetooth;
            if (!hid) {
                result.dsxIndex = index;
                result.dsxMac = address;
                result.dsxConnectedCount = slots;
            }
            return online;
        }
        ResetTarget OutputTarget(const BackendCapabilities& state) const override {
            if (!hid) return DsxOutputTarget(state, ResetBackend::DsxUdp, 0, 54321);
            return MakeHidResetTarget(chosen);
        }
        bool ApplyFrame(const ControllerOutputFrame&, BackendCapabilities& result) override {
            ++writes;
            return writable && ProbeStatus(result);
        }
        bool ResetToDefault() override {
            ++resets;
            if (!resetFailures) return true;
            --resetFailures;
            return false;
        }
        void Shutdown() override {}
    };

    DeviceBinding a{}, b{};
    a.hidPath = L"Bluetooth A";
    a.bluetooth = true;
    a.mac = "AABBCCDDEE02";
    a.inputLength = a.outputLength = 78;
    b.hidPath = L"USB B";
    b.mac = "AABBCCDDEE01";
    b.inputLength = 64;
    b.outputLength = 48;
    b.containerId = L"{12345678-1234-4321-ABCD-ABCDE1234567}";
    DeviceBinding virt = b;
    virt.hidPath = L"Virtual A";
    virt.containerId.clear();
    virt.virtualHid = true;
    virt.mac.clear();
    ControllerOutputFrame frame{};
    frame.hasLeftTrigger = true;
    auto run = [&](const ModConfig& cfg, std::vector<DeviceBinding> inventory, auto verify) {
        auto dsx = std::make_unique<Recorder>();
        auto hid = std::make_unique<Recorder>();
        auto* primary = dsx.get();
        auto* secondary = hid.get();
        secondary->hid = true;
        TransportManager tm(cfg, std::move(dsx), std::move(hid), std::move(inventory));
        verify(tm, *primary, *secondary);
    };
    ModConfig cfg{};
    cfg.transportMode = TransportMode::Auto;
    run(cfg, {b, a}, [&](TransportManager& tm, Recorder& dsx, Recorder& hid) {
        CHECK(tm.PollConnection(1000) && tm.NeedsSync());
        CHECK(tm.Capabilities().binding.hidPath == a.hidPath && tm.Capabilities().binding.multiple);
        CHECK(hid.probes == 0 && tm.SendFrame(frame, 1010));
        CHECK(dsx.writes == 1 && hid.writes == 0 && !tm.NeedsSync());
        CHECK(tm.Capabilities().binding.hidPath == a.hidPath);
        dsx.address = "AA:BB:CC:DD:EE:03";
        CHECK(!tm.SendFrame(frame, 1020)); // an acknowledgement for another MAC is not ours
        CHECK(!tm.IsDualSenseActive() && tm.CurrentResetTarget().controllerIndex == 2);
        CHECK(tm.PollConnection(3100));
        CHECK(tm.Capabilities().binding.ambiguous && tm.Capabilities().binding.bluetooth);
        CHECK(!tm.ResetController() && dsx.resets == 0);
    });
    run(cfg, {b, virt}, [&](TransportManager& tm, Recorder& dsx, Recorder& hid) {
        CHECK(tm.PollConnection(1000) && tm.Capabilities().binding.virtualHid);
        CHECK(tm.Capabilities().binding.hidPath == virt.hidPath);
        CHECK(tm.SendFrame(frame, 1010) && hid.writes == 1 && !dsx.writes);
        CHECK(!tm.PollConnection(3010));
        dsx.slots = 2; // no unique link from this unnumbered virtual endpoint to either DSX slot
        CHECK(tm.PollConnection(5010));
        CHECK(tm.Capabilities().binding.ambiguous && tm.Capabilities().binding.multiple);
        CHECK(tm.SendFrame(frame, 5020) && dsx.writes == 1 && hid.resets == 1);
    });
    run(cfg, {virt}, [&](TransportManager& tm, Recorder& dsx, Recorder& hid) {
        CHECK(tm.PollConnection(1000));
        hid.writable = false;
        CHECK(!tm.SendFrame(frame, 1010));
        CHECK(tm.PollConnection(2300) && tm.Capabilities().backendName == dsx.Name());
        CHECK(tm.SendFrame(frame, 2310) && dsx.writes == 1);
        hid.writable = true;
        CHECK(tm.PollConnection(4400) && tm.Capabilities().binding.virtualHid);
        CHECK(tm.SendFrame(frame, 4410) && hid.writes == 2 && dsx.resets == 1);
    });

    // DSX output can be explicitly disabled or temporarily unavailable.
    // Keep a uniquely matched read-only pad without ever probing HID for writes.
    for (auto mode : {TransportMode::DsxUdp, TransportMode::DsxPipe, TransportMode::Auto}) {
        ModConfig readonly{};
        readonly.transportMode = mode;
        readonly.directHidFallback = false;
        run(readonly, {a}, [&](TransportManager& tm, Recorder& dsx, Recorder& hid) {
            dsx.online = false;
            CHECK(!tm.PollConnection(1000) && !tm.IsDualSenseActive());
            CHECK(!tm.Capabilities().binding.ambiguous && tm.Capabilities().binding.hidPath == a.hidPath);
            CHECK(!tm.SendFrame(frame, 1010) && hid.probes == 0 && hid.writes == 0);
        });
        readonly.dsxControllerIndex = 3;
        readonly.preferredDevice = b.mac;
        run(readonly, {a, b}, [&](TransportManager& tm, Recorder& dsx, Recorder& hid) {
            CHECK(!tm.PollConnection(1000) && tm.Capabilities().binding.ambiguous);
            dsx.online = false;
            CHECK(!tm.PollConnection(2500) && tm.Capabilities().binding.hidPath == b.hidPath);
            CHECK(!tm.SendFrame(frame, 2510) && hid.probes == 0 && hid.writes == 0);
            readonly.preferredDevice.clear();
            tm.UpdateConfig(readonly);
            CHECK(!tm.PollConnection(2600) && tm.Capabilities().binding.ambiguous);
        });
    }
    run(cfg, {virt}, [&](TransportManager& tm, Recorder& dsx, Recorder& hid) {
        CHECK(tm.PollConnection(1000) && tm.SendFrame(frame, 1010));
        hid.resetFailures = 1;
        dsx.slots = 2;
        CHECK(tm.PollConnection(3000) && hid.resets == 2);
        CHECK(tm.SendFrame(frame, 3010) && dsx.writes == 1);
        tm.Shutdown();
        CHECK(hid.resets == 2 && dsx.resets == 1);
    });
    run(cfg, {virt}, [&](TransportManager& tm, Recorder& dsx, Recorder& hid) {
        CHECK(tm.PollConnection(1000) && tm.SendFrame(frame, 1010));
        hid.resetFailures = 2;
        dsx.slots = 2;
        CHECK(tm.PollConnection(3000) && hid.resets == 2);
        CHECK(tm.CurrentResetTarget() == MakeHidResetTarget(virt));
        CHECK(tm.SendFrame(frame, 3010) && dsx.writes == 1);
        CHECK(tm.CurrentResetTarget().backend == ResetBackend::DsxUdp);
        tm.Shutdown();
        CHECK(hid.resets == 3 && dsx.resets == 1); // Shutdown also releases the retained old target.
    });
    run(cfg, {virt}, [&](TransportManager& tm, Recorder& dsx, Recorder& hid) {
        CHECK(tm.PollConnection(1000) && tm.SendFrame(frame, 1010));
        hid.resetFailures = 2;
        dsx.slots = 2;
        CHECK(tm.PollConnection(3000) && tm.SendFrame(frame, 3010));
        hid.chosen.mac = "AABBCCDDEE99"; // same path, different occupant
        tm.Shutdown();
        CHECK(hid.resets == 2 && dsx.resets == 1);
    });

    cfg.dsxControllerIndex = 3;
    run(cfg, {b}, [&](TransportManager& tm, Recorder& dsx, Recorder& hid) {
        CHECK(!tm.PollConnection(1000) && tm.Capabilities().serverReachable);
        CHECK(!tm.IsDualSenseActive() && tm.Capabilities().binding.ambiguous);
        dsx.online = false;
        CHECK(!tm.PollConnection(2500) && hid.probes == 0);
        ModConfig preferred = cfg;
        preferred.preferredDevice = "AABBCCDDEE01";
        tm.UpdateConfig(preferred);
        CHECK(tm.PollConnection(2600) && tm.Capabilities().binding.hidPath == b.hidPath);
        CHECK(tm.SendFrame(frame, 2610) && hid.writes == 1);
    });
    cfg.transportMode = TransportMode::DirectHid;
    run(cfg, {a, b}, [&](TransportManager& tm, Recorder& dsx, Recorder& hid) {
        CHECK(!tm.PollConnection(1000) && tm.Capabilities().binding.ambiguous);
        CHECK(hid.probes == 0 && dsx.probes == 0);
        auto preferred = cfg;
        preferred.preferredDevice = "AA:BB:CC:DD:EE:02";
        tm.UpdateConfig(preferred);
        CHECK(tm.PollConnection(1010) && tm.Capabilities().binding.hidPath == a.hidPath);
        CHECK(tm.SendFrame(frame, 1020));
        preferred.preferredDevice = "{12345678-1234-4321-abcd-abcde1234567}";
        tm.UpdateConfig(preferred);
        CHECK(tm.PollConnection(1030) && tm.Capabilities().binding.hidPath == b.hidPath);
        CHECK(hid.resets == 1 && tm.SendFrame(frame, 1040));
        preferred.preferredDevice = "AABBCCDDEE03";
        tm.UpdateConfig(preferred);
        CHECK(!tm.PollConnection(1050) && tm.Capabilities().binding.ambiguous);
        CHECK(!tm.SendFrame(frame, 1100) && hid.writes == 2 && hid.resets == 2);
    });
}
