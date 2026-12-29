#pragma once

// Included inside the test suite after CHECK. No devices, sockets or threads.
void TestTransportStability() {
    using namespace bsi_ds;
    g_currentSuite = "Transport ownership, response validation and input expiry";
    std::printf("[SUITE] %s\n", g_currentSuite.c_str());

    BridgedInputCache cache;
    BridgedXInputState state{};
    CHECK(!cache.Read(state, 0));
    BridgedXInputGamepad held{};
    held.bRightTrigger = 193;
    held.wButtons = 0x1000;
    cache.Publish(held, 0);
    CHECK(cache.Read(state, 1));
    const auto packet = state.dwPacketNumber;
    cache.Publish(held, 100); // An unchanged valid report extends freshness.
    CHECK(cache.Read(state, 100 + BridgedInputCache::kMaxAgeMs - 1));
    CHECK(state.dwPacketNumber == packet && state.Gamepad.bRightTrigger == 193);
    CHECK(!cache.Read(state, 100 + BridgedInputCache::kMaxAgeMs));
    CHECK(state.Gamepad.wButtons == 0 && state.Gamepad.bRightTrigger == 0);
    cache.Publish(held, 500);
    CHECK(cache.Read(state, 500) && state.dwPacketNumber != packet);
    cache.Invalidate();
    CHECK(!cache.Read(state, 501) && state.Gamepad.bRightTrigger == 0);
    cache.Publish({}, 502);
    CHECK(cache.Read(state, 502) && state.Gamepad.wButtons == 0);

    BackendCapabilities caps{};
    const std::string devices = R"({"Status":"OK","isControllerConnected":true,"Devices":[{"Index":0,"DeviceType":"Xbox"},{"Index":2,"MacAddress":"AA:BB","DeviceType":"DualSense Edge","ConnectionType":1}]})";
    CHECK(ParseDsxResponseJson(devices, 2, caps));
    CHECK(caps.controllerConnected && caps.compatibleDevice && caps.dsxIndex == 2);
    CHECK(caps.dsxMac == "AA:BB" && caps.connection == ConnectionKind::Bluetooth);
    CHECK(ParseDsxResponseJson(devices, 0, caps) && !caps.compatibleDevice);
    CHECK(ParseDsxResponseJson(devices, 1, caps));
    CHECK(caps.serverReachable && !caps.controllerConnected && caps.dsxMac.empty());
    CHECK(ParseDsxResponseJson(R"({"Status":"OK","isControllerConnected":true,"Devices":[{}]})", 0, caps));
    CHECK(!caps.controllerConnected);
    CHECK(ParseDsxResponseJson(R"({"Status":"OK","isControllerConnected":true,"Devices":[]})", -1, caps));
    CHECK(!caps.controllerConnected);
    CHECK(ParseDsxResponseJson(R"({"status":"DSX Received UDP Instructions","isControllerConnected":true})", -1, caps));
    CHECK(caps.controllerConnected);
    CHECK(ParseDsxResponseJson(R"({"Status":"OK","isControllerConnected":false,"Diagnostics":["NoController"]})", -1, caps));
    CHECK(!caps.controllerConnected && caps.lastDiagnostic == "NoController");
    CHECK(!ParseDsxResponseJson(R"({"Status":"error","isControllerConnected":true})", -1, caps));
    CHECK(caps.serverReachable && !caps.controllerConnected);
    CHECK(!ParseDsxResponseJson(R"({"Nested":{"Status":"OK"},"isControllerConnected":true})", -1, caps));
    CHECK(!ParseDsxResponseJson(R"({"Status":"OK","Devices":[)", -1, caps));
    CHECK(!ParseDsxResponseJson(R"({"Status":"OK","Diagnostics":["Warning",{"Code":"InvalidParameter"}]})", -1, caps));
    CHECK(caps.lastDiagnostic == "InvalidParameter");
    CHECK(!ParseDsxResponseJson(R"({"Status":"OK","Diagnostics":["InvalidInstruction"]})", -1, caps));

    ControllerOutputFrame reset{};
    reset.resetToUserProfile = true;
    const auto packetJson = BuildDsxPacketJson(reset, 2);
    CHECK(packetJson.find(R"("type":9,"parameters":[2,0,0,1])") != std::string::npos);
    CHECK(packetJson.find(R"("type":10,"parameters":[2,0])") != std::string::npos);
    CHECK(packetJson.find(R"("type":7,"parameters":[2])") != std::string::npos);

    struct RecordingBackend final : IControllerBackend {
        bool online = true;
        bool resetOk = true;
        bool writeOk = true;
        int index = 2;
        int resets = 0;
        std::string mac = "AA:BB";
        const char* Name() const override { return "test"; }
        bool ProbeStatus(BackendCapabilities& result) override {
            result = {};
            result.backendName = Name();
            result.controllerConnected = result.serverReachable = online;
            result.dsxIndex = index;
            result.dsxMac = mac;
            return online;
        }
        ResetTarget OutputTarget(const BackendCapabilities& result) const override {
            return DsxOutputTarget(result, ResetBackend::DsxUdp, 0, 54321);
        }
        bool ApplyFrame(const ControllerOutputFrame&, BackendCapabilities& result) override {
            return writeOk && ProbeStatus(result);
        }
        bool ResetToDefault() override { ++resets; return resetOk; }
        void Shutdown() override {}
    };
    ModConfig cfg{};
    cfg.transportMode = TransportMode::Auto;
    cfg.directHidFallback = true;
    auto primary = std::make_unique<RecordingBackend>();
    auto fallback = std::make_unique<RecordingBackend>();
    auto* a = primary.get();
    auto* b = fallback.get();
    TransportManager tm(cfg, std::move(primary), std::move(fallback));
    CHECK(tm.PollConnection(1000));
    CHECK(tm.CurrentResetTarget().backend == ResetBackend::None);
    CHECK(tm.SendFrame(reset, 1001) && a->resets == 0 && b->resets == 0);
    ControllerOutputFrame frame{};
    frame.hasLeftTrigger = true;
    CHECK(tm.SendFrame(frame, 1002));
    const auto target = tm.CurrentResetTarget();
    CHECK(target.backend == ResetBackend::DsxUdp && target.controllerIndex == 2 && target.udpPort == 54321);
    CHECK(!tm.PollConnection(1003));
    a->mac = "CC:DD";
    CHECK(!tm.ResetController() && a->resets == 0);
    CHECK(tm.PollConnection(3000)); // Same server and index, different controller.
    CHECK(tm.SendFrame(frame, 3001));
    CHECK(tm.CurrentResetTarget() != target);
    a->resetOk = false;
    CHECK(!tm.ResetController() && tm.CurrentResetTarget().backend != ResetBackend::None);
    a->resetOk = true;
    CHECK(tm.ResetController() && tm.CurrentResetTarget().backend == ResetBackend::None);
    CHECK(tm.ResetController() && a->resets == 2);
    a->online = false;
    CHECK(tm.PollConnection(5000)); // Connected primary -> connected fallback.
    CHECK(tm.SendFrame(frame, 5001));
    a->online = true;
    CHECK(tm.PollConnection(9000));
    CHECK(b->resets == 1);
    a->writeOk = false;
    CHECK(!tm.SendFrame(frame, 9001));
    CHECK(tm.CurrentResetTarget().backend == ResetBackend::None);
    a->writeOk = true;
    CHECK(tm.PollConnection(11000));
    CHECK(tm.PollConnection(11001)); // Full sync remains pending until a write succeeds.
    CHECK(tm.SendFrame(frame, 11002));
    tm.Shutdown();
    tm.Shutdown();
    CHECK(a->resets == 3 && b->resets == 1);
    auto unused = std::make_unique<RecordingBackend>();
    auto* observer = unused.get();
    TransportManager preview(cfg, std::move(unused));
    CHECK(preview.PollConnection(1000));
    preview.Shutdown();
    CHECK(observer->resets == 0);
    auto yielding = std::make_unique<RecordingBackend>();
    auto* prior = yielding.get();
    TransportManager gui(cfg, std::move(yielding));
    CHECK(gui.PollConnection(1000) && gui.SendFrame(frame, 1001));
    gui.DetachWithoutReset();
    gui.Shutdown();
    CHECK(prior->resets == 0 && gui.CurrentResetTarget().backend == ResetBackend::None);
}
