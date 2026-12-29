#pragma once

// A gated backend proves that polling and posting from the feedback loop do
// not wait for a synchronous driver write. No clocks are mocked in this test.
void TestControllerIo() {
    using namespace bsi_ds;
    g_currentSuite = "Independent device I/O, coalescing, reset barriers and resync";
    std::printf("[SUITE] %s\n", g_currentSuite.c_str());
    struct SlowDevice final : IControllerBackend {
        std::mutex mutex;
        std::condition_variable gate;
        bool hold = true;
        bool entered = false;
        bool timedOut = false;
        bool failNext = false;
        bool rejectReset = false;
        unsigned resets = 0;
        std::vector<ControllerOutputFrame> writes;
        const char* Name() const override { return "Offline-DSX"; }
        bool ProbeStatus(BackendCapabilities& caps) override {
            caps = {};
            caps.backendName = Name();
            caps.serverReachable = caps.controllerConnected = true;
            caps.supportsAdaptiveTriggers = true;
            caps.connection = ConnectionKind::Usb;
            caps.dsxIndex = 0;
            caps.dsxConnectedCount = 1;
            caps.dsxMac = "AA:11:22:33:44:55";
            return true;
        }
        ResetTarget OutputTarget(const BackendCapabilities& caps) const override {
            return DsxOutputTarget(caps, ResetBackend::DsxUdp, 0, 54321);
        }
        bool ApplyFrame(const ControllerOutputFrame& f, BackendCapabilities& caps) override {
            std::unique_lock lock(mutex);
            entered = true;
            gate.notify_all();
            if (!gate.wait_for(lock, std::chrono::seconds(3), [&] { return !hold; })) timedOut = true;
            if (std::exchange(failNext, false)) return false;
            writes.push_back(f);
            return ProbeStatus(caps);
        }
        bool ResetToDefault() override {
            std::lock_guard lock(mutex);
            ++resets;
            return !std::exchange(rejectReset, false);
        }
        void Shutdown() override {}
        bool Entered() {
            std::unique_lock lock(mutex);
            return gate.wait_for(lock, std::chrono::seconds(2), [&] { return entered; });
        }
        void Release() {
            std::lock_guard lock(mutex);
            hold = false;
            gate.notify_all();
        }
    };
    auto until = [](auto predicate) {
        const auto limit = GetTickCount64() + 3000;
        while (!predicate()) {
            if (GetTickCount64() >= limit) return false;
            Sleep(2);
        }
        return true;
    };
    ModConfig cfg{};
    cfg.transportMode = TransportMode::DsxUdp;
    cfg.enablePlayerLed = true;
    auto device = std::make_unique<SlowDevice>();
    auto* mock = device.get();
    auto manager = std::make_unique<TransportManager>(cfg, std::move(device));
    ControllerIo io(cfg, {}, std::move(manager));
    CHECK(until([&] { return io.Snapshot().Connected(); }));
    const auto first = io.Snapshot();
    CHECK(!first.confirmed);
    CHECK(!io.Submit({}, first.epoch));
    ControllerOutputFrame left{};
    left.hasLeftTrigger = true;
    left.leftTrigger = TriggerCommand::MakeFeedback(3, 5);
    CHECK(io.Submit(left, first.epoch));
    CHECK(mock->Entered());
    CHECK(!io.Snapshot().confirmed);
    ControllerOutputFrame right{};
    right.hasRightTrigger = true;
    right.rightTrigger = TriggerCommand::MakeWeapon(2, 5, 3);
    right.hasHapticPulse = true;
    right.haptic.durationMs = 20;
    CHECK(io.Submit(right, first.epoch));
    ControllerOutputFrame light{};
    light.hasLightbar = true;
    light.lightbar = {45, 50, 70, 80};
    for (int i = 0; i < 50; ++i) {
        light.lightbar.g = static_cast<uint8_t>(i);
        CHECK(io.Submit(light, first.epoch));
    }
    Sleep(45); // the pending pulse is stale, the persistent channels remain valid
    mock->Release();
    CHECK(until([&] { return io.Snapshot().applied.hasLightbar; }));
    const auto after = io.Snapshot();
    CHECK(after.confirmed && after.expiredPulses == 1);
    CHECK(after.applied.leftTrigger == left.leftTrigger && after.applied.rightTrigger == right.rightTrigger);
    CHECK(after.applied.lightbar == light.lightbar && !after.applied.hasHapticPulse);
    {
        std::lock_guard lock(mock->mutex);
        CHECK(!mock->timedOut && mock->writes.size() == 2);
        mock->hold = true;
        mock->entered = false;
    }
    CHECK(io.Submit(left, after.epoch));
    CHECK(mock->Entered());
    CHECK(io.Submit(right, after.epoch));
    CHECK(io.Reset());
    CHECK(!io.Submit(left, after.epoch));
    CHECK(!io.Snapshot().confirmed);
    mock->Release();
    CHECK(until([&] { std::lock_guard lock(mock->mutex); return mock->resets == 1; }));
    {
        std::lock_guard lock(mock->mutex);
        CHECK(mock->writes.size() == 3 && !mock->timedOut);
        mock->failNext = true;
    }
    const auto beforeFailure = io.Snapshot();
    CHECK(io.Submit(left, beforeFailure.epoch));
    CHECK(until([&] { return io.Snapshot().failedWrites == 1; }));
    CHECK(!io.Snapshot().confirmed);
    CHECK(!io.Submit(left, beforeFailure.epoch));
    CHECK(until([&] { return io.Snapshot().Connected(); }));
    const auto reconnect = io.Snapshot();
    CHECK(reconnect.epoch != beforeFailure.epoch);

    FeedbackEngine engine(cfg);
    const auto state = MakeBaseGameplayState(5000);
    ControllerOutputFrame original{}, restored{};
    CHECK(engine.Tick(state, {}, 5000, true, reconnect.caps, original));
    CHECK(!engine.Tick(state, {}, 5001, false, reconnect.caps, restored));
    engine.OutputChanged();
    CHECK(engine.Tick(state, {}, 5002, true, reconnect.caps, restored));
    CHECK(restored.hasLeftTrigger && restored.hasRightTrigger && restored.hasLightbar && restored.hasPlayerLed);
    CHECK(original.leftTrigger == restored.leftTrigger && original.rightTrigger == restored.rightTrigger);
    CHECK(!restored.hasHapticPulse && io.Submit(restored, reconnect.epoch));
    CHECK(until([&] { return io.Snapshot().confirmed; }));
    {
        std::lock_guard lock(mock->mutex);
        mock->failNext = true;
        mock->rejectReset = true;
    }
    CHECK(io.Submit(left, io.Snapshot().epoch));
    CHECK(until([&] { return io.Snapshot().failedWrites == 2; }));
    ControllerOutputFrame paused{};
    paused.resetToUserProfile = true;
    CHECK(io.Submit(paused, io.Snapshot().epoch)); // prior successful write is still owned
    CHECK(until([&] { std::lock_guard lock(mock->mutex); return mock->resets == 3; }));
    CHECK(io.Reset(true));
    io.Shutdown();
    CHECK(mock->resets == 3);

    // Resetting while a pre-write observer is stalled must cancel the unissued frame.
    auto blockedDevice = std::make_unique<SlowDevice>();
    auto* blocked = blockedDevice.get();
    std::atomic<bool> insideObserver{false}, allowWrite{false};
    auto blockedManager = std::make_unique<TransportManager>(cfg, std::move(blockedDevice));
    ControllerIo guarded(cfg, [&](bool, const ResetTarget& target) {
        if (target.backend == ResetBackend::None) return;
        insideObserver = true;
        until([&] { return allowWrite.load(); });
    }, std::move(blockedManager));
    CHECK(until([&] { return guarded.Snapshot().Connected(); }));
    CHECK(guarded.Submit(left, guarded.Snapshot().epoch));
    CHECK(until([&] { return insideObserver.load(); }));
    CHECK(guarded.Reset());
    allowWrite = true;
    blocked->Release();
    CHECK(guarded.Reset(true));
    guarded.Shutdown();
    CHECK(blocked->writes.empty() && blocked->resets == 0);

    DeviceBinding originalPad{};
    originalPad.hidPath = L"same";
    auto withSecond = originalPad;
    withSecond.multiple = true;
    CHECK(SameInputDevice(originalPad, withSecond));
    withSecond.mac = "112233445566";
    CHECK(!SameInputDevice(originalPad, withSecond));

    ModConfig override{};
    ParseConfigText("preferred_hid = AA1122334455\nnative_slot_is_dualsense = true\n", override);
    CHECK(override.preferredDevice == "AA1122334455" && override.nativeSlotIsDualSense);
    ModConfig roundTrip{};
    ParseConfigText(RenderConfigText(override), roundTrip);
    CHECK(override == roundTrip);
    ParseConfigText("preferred_hid = auto\nnative_slot_is_dualsense = 0\n", roundTrip);
    CHECK(roundTrip.preferredDevice.empty() && !roundTrip.nativeSlotIsDualSense);
    CHECK(!hooks::detail::OwnsInput(hooks::PadSource::Native, false));
    CHECK(!hooks::detail::OwnsInput(hooks::PadSource::Missing, true));
    CHECK(hooks::detail::OwnsInput(hooks::PadSource::Bridge, false));
    CHECK(hooks::detail::OwnsInput(hooks::PadSource::Native, true));
}
