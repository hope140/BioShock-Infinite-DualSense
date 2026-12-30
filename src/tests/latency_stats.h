#pragma once

// Included by the offline suite. Only the injected in-memory backend receives commands.
void TestLatencyStats() {
    using namespace bsi_ds;
    g_currentSuite = "Latency windows, coalesced pulses and successful controller writes";
    std::printf("[SUITE] %s\n", g_currentSuite.c_str());

    LatencyWindow window;
    LatencySummary values{};
    CHECK(values.count == 0);
    for (uint32_t n = 1; n <= 20; ++n) values = window.Add(n);
    CHECK(values.count == 20 && values.p95Us == 19 && values.maxUs == 20);
    window.Clear();
    for (uint32_t n = 128; n; --n) values = window.Add(n);
    CHECK(values.count == 128 && values.lastUs == 1 && values.p95Us == 122 && values.maxUs == 128);
    values = window.Add(0);
    CHECK(values.count == 128 && !values.lastUs && values.p95Us == 121 && values.maxUs == 127);
    for (uint32_t n = 0; n < 256; ++n) values = window.Add(7);
    CHECK(values.count == 128 && values.p95Us == 7 && values.maxUs == 7);
    window.Clear();
    values = window.Add(UINT64_MAX);
    CHECK(values.count == 1 && values.p95Us == UINT32_MAX && values.maxUs == UINT32_MAX);
    window.Clear();
    values = window.Add(0);
    CHECK(values.count == 1 && values.lastUs == 0 && values.p95Us == 0 && values.maxUs == 0);

    struct Mock final : IControllerBackend {
        std::atomic<bool> fail{false};
        const char* Name() const override { return "Latency mock"; }
        bool ProbeStatus(BackendCapabilities& result) override {
            result = {};
            result.backendName = Name();
            result.serverReachable = result.controllerConnected = true;
            result.dsxIndex = 0;
            return true;
        }
        ResetTarget OutputTarget(const BackendCapabilities& caps) const override {
            return DsxOutputTarget(caps, ResetBackend::DsxUdp, 0, 54321);
        }
        bool ApplyFrame(const ControllerOutputFrame&, BackendCapabilities& result) override {
            std::this_thread::sleep_for(std::chrono::milliseconds(3));
            return !fail.load() && ProbeStatus(result);
        }
        bool ResetToDefault() override { return true; }
        void Shutdown() override {}
    };
    auto until = [](auto ready) {
        const auto limit = bsi_ds::FeedbackNowMs() + 3000;
        while (!ready()) {
            if (bsi_ds::FeedbackNowMs() >= limit) return false;
            Sleep(1);
        }
        return true;
    };
    ModConfig cfg{};
    cfg.transportMode = TransportMode::DsxUdp;
    auto mock = std::make_unique<Mock>();
    auto* sink = mock.get();
    auto manager = std::make_unique<TransportManager>(cfg, std::move(mock));
    std::atomic<bool> ready{false}, release{false};
    ControllerIo io(cfg, [&](bool, const ResetTarget& target) {
        if (target.backend == ResetBackend::None || release.load()) return;
        ready = true;
        until([&] { return release.load(); });
    }, std::move(manager));
    CHECK(until([&] { return io.Snapshot().Connected(); }));
    const auto epoch = io.Snapshot().epoch;
    ControllerOutputFrame light{};
    light.hasLightbar = true;
    CHECK(io.Submit(light, epoch));
    CHECK(until([&] { return ready.load(); }));
    CHECK(!io.Snapshot().queueToAck.count);
    ControllerOutputFrame pulse{};
    pulse.hasHapticPulse = true;
    pulse.haptic.durationMs = 100;
    pulse.haptic.priority = 80;
    pulse.hapticEventMs = bsi_ds::FeedbackNowMs() - 25;
    const auto source = pulse.hapticEventMs;
    CHECK(io.Submit(pulse, epoch));
    pulse.haptic.priority = 10;
    pulse.hapticEventMs = 0;
    CHECK(io.Submit(pulse, epoch)); // losing pulse cannot replace the source time
    release = true;
    CHECK(until([&] { return io.Snapshot().confirmed; }));
    const auto snapshot = io.Snapshot();
    CHECK(snapshot.queueToAck.count == 1 && snapshot.backendWrite.count == 1);
    CHECK(snapshot.queueToAck.lastUs >= snapshot.backendWrite.lastUs && snapshot.backendWrite.lastUs > 0);
    CHECK(snapshot.applied.hapticEventMs == source && snapshot.eventToAck.count == 1);
    CHECK(snapshot.eventToAck.lastUs >= 25000 && snapshot.eventToAck.lastUs % 1000 == 0);
    CHECK(io.Submit(pulse, epoch)); // no event timestamp, still a valid output write
    CHECK(until([&] { return io.Snapshot().queueToAck.count == 2; }));
    CHECK(io.Snapshot().eventToAck.count == 1);
    pulse.hapticEventMs = bsi_ds::FeedbackNowMs() + 10000;
    CHECK(io.Submit(pulse, epoch)); // a future timestamp cannot underflow a duration
    CHECK(until([&] { return io.Snapshot().queueToAck.count == 3; }));
    CHECK(io.Snapshot().eventToAck.count == 1);
    CHECK(io.Reset(true));
    CHECK(!io.Submit(light, epoch));
    CHECK(io.Snapshot().backendWrite.count == 3); // no samples for reset or a cancelled submission
    sink->fail = true;
    CHECK(io.Submit(light, io.Snapshot().epoch));
    CHECK(until([&] { return io.Snapshot().failedWrites == 1; }));
    const auto disconnected = io.Snapshot();
    CHECK(!disconnected.queueToAck.count && !disconnected.backendWrite.count && !disconnected.eventToAck.count);
    io.Shutdown();
}
