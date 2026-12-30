#pragma once

// Included after CHECK in test_suite.cpp. Uses synthetic states and two private
// memory pages only; never initializes hooks, loads a game, or opens a device.
void TestGameStability() {
    using namespace bsi_ds;
    using namespace bsi_ds::hooks::detail;

    uint8_t image = 0;
    HostFingerprint fp{true, patterns::kExpectedTimeDateStamp, patterns::kExpectedSizeOfImage,
                       patterns::kExpectedCheckSum, patterns::kExpectedFileBytes, &image};
    CHECK(patterns::IsSupportedBuild(fp));
    HostFingerprint bad = fp;
    bad.valid = false;
    CHECK(!patterns::IsSupportedBuild(bad));
    bad = fp;
    bad.imageBase = nullptr;
    CHECK(!patterns::IsSupportedBuild(bad));
    bad = fp;
    ++bad.timeDateStamp;
    CHECK(!patterns::IsSupportedBuild(bad));
    bad = fp;
    ++bad.sizeOfImage;
    CHECK(!patterns::IsSupportedBuild(bad));
    bad = fp;
    ++bad.checkSum;
    CHECK(!patterns::IsSupportedBuild(bad));
    bad = fp;
    bad.fileBytes = 0;
    CHECK(!patterns::IsSupportedBuild(bad));
    ++bad.fileBytes;
    CHECK(!patterns::IsSupportedBuild(bad));

    CHECK(CanCaptureGameplay(true, true, true));
    CHECK(!CanCaptureGameplay(false, true, true));
    CHECK(!CanCaptureGameplay(true, false, true));
    CHECK(!CanCaptureGameplay(true, true, false));
    CHECK(!CanCaptureGameplay(true, false, false));

    GameStateSnapshot state{};
    state.timestampMs = 1000;
    state.inGameplay = true;
    state.inMenu = false;
    state.playerAlive = true;
    CHECK(!CanHandleRumble(false, 1000, state, 1000));
    CHECK(!CanHandleRumble(true, 0, state, 1000));
    CHECK(CanHandleRumble(true, 1000, state, 1700));
    CHECK(!CanHandleRumble(true, 1701, state, 1701)); // Stale sampler.
    CHECK(!CanHandleRumble(true, 299, state, 1000));  // Stalled output worker.
    CHECK(CanHandleRumble(true, 1000, state, 999));   // Callback advanced the clock.
    state.timestampMs = 0;
    CHECK(!CanHandleRumble(true, 1000, state, 1000)); // No completed game sample yet.
    state.timestampMs = 1000;
    for (auto flag : {&GameStateSnapshot::paused, &GameStateSnapshot::inLoading,
                      &GameStateSnapshot::inCinematic, &GameStateSnapshot::inMenu,
                      &GameStateSnapshot::inputLocked, &GameStateSnapshot::inGameplay,
                      &GameStateSnapshot::playerAlive}) {
        state.*flag = !(state.*flag);
        CHECK(!CanHandleRumble(true, 1000, state, 1000));
        state.*flag = !(state.*flag);
    }

    PlayerInput pad{};
    pad.Observe(1, true, 1000, 123, 241, 0xffff);
    CHECK(!pad.Apply(state, 1001));
    pad.Observe(0, true, 1000, 123, 241, 0x1010);
    pad.Observe(1, false, 1001);
    CHECK(pad.Apply(state, 1002));
    CHECK(state.rawLeftTrigger == 123 && state.rawRightTrigger == 241 && state.rawButtons == 0x1010);
    pad.Observe(0, false, 1003);
    CHECK(!pad.Apply(state, 1003));
    CHECK(state.rawLeftTrigger == 0 && state.rawRightTrigger == 0 && state.rawButtons == 0);
    pad.Observe(0, true, 1004, 222, 200, 1);
    CHECK(pad.Apply(state, 1005));
    CHECK(!pad.Apply(state, 1705));
    CHECK(state.rawLeftTrigger == 0 && state.rawRightTrigger == 0 && state.rawButtons == 0);

    CHECK(patterns::ContainsRange(0x50, 0x4C, 4));
    CHECK(!patterns::ContainsRange(0x50, 0x4D, 4));
    CHECK(!patterns::ContainsRange(0x50, 0xC0, 4));
    CHECK(!patterns::ContainsRange(0x50, 0, 0));
    CHECK(!patterns::ContainsRange(SIZE_MAX, SIZE_MAX - 1, 4));
    const uint8_t withImmediate[] = {0xB8, 0xC2, 8, 0, 0xC3, 0xC3};
    CHECK(patterns::MatchesReturn(withImmediate, sizeof(withImmediate), 0));
    CHECK(!patterns::MatchesReturn(withImmediate, sizeof(withImmediate), 8));
    const uint8_t adjacent[] = {0xC2, 4, 0, 0xCC, 0xC2, 8, 0};
    CHECK(patterns::MatchesReturn(adjacent, sizeof(adjacent), 4));
    CHECK(!patterns::MatchesReturn(adjacent, sizeof(adjacent), 8));
    CHECK(!patterns::MatchesReturn(adjacent + 3, 4, 8));
    CHECK(!patterns::MatchesReturn(adjacent, 2, 4));
    SYSTEM_INFO info{};
    GetSystemInfo(&info);
    const size_t page = info.dwPageSize;
    auto* memory = static_cast<uint8_t*>(VirtualAlloc(nullptr, page * 2, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    CHECK(memory != nullptr);
    if (!memory) return;
    DWORD oldProtection = 0;
    CHECK(VirtualProtect(memory + page, page, PAGE_NOACCESS, &oldProtection) != FALSE);
    uint8_t* obj = memory + page - 0x50;
    const uint32_t sentinel = 0x12345678;
    std::memcpy(obj + 0x4C, &sentinel, sizeof(sentinel));
    uint32_t value = 0;
    CHECK(patterns::ReadField(obj, 0x4C, value) && value == sentinel);
    CHECK(!patterns::ReadField(obj, 0x4D, value)); // Crosses a protected page.
    CHECK(!patterns::ReadField(obj, 0xC0, value)); // Reflection parent scan.
    CHECK(!patterns::ReadField(obj, SIZE_MAX, value));
    CHECK(!patterns::ReadField(nullptr, 0, value));
    // Protection changes after a successful read must not consume the guard.
    CHECK(patterns::ReadField(obj, 0x4C, value));
    CHECK(VirtualProtect(memory, page, PAGE_READWRITE | PAGE_GUARD, &oldProtection) != FALSE);
    CHECK(!patterns::IsMemoryReadable(obj, sizeof(value)));
    CHECK(!patterns::ReadField(obj, 0x4C, value));
    MEMORY_BASIC_INFORMATION mbi{};
    CHECK(VirtualQuery(memory, &mbi, sizeof(mbi)) != 0 && (mbi.Protect & PAGE_GUARD) != 0);
    CHECK(VirtualFree(memory, 0, MEM_RELEASE) != FALSE);

    hooks::capture::SaltsThreshold threshold;
    CHECK(!threshold.Observe(true, 3, 10));
    CHECK(!threshold.Observe(false, 0, 10) && !threshold.enough);
    CHECK(!threshold.Observe(true, 12, 10)); // re-establish a valid baseline
    CHECK(!threshold.Observe(true, 3, 10));
    CHECK(!threshold.Observe(true, 3, 2)); // different cast mode
    CHECK(!threshold.Observe(true, 3, 10));
    CHECK(threshold.Observe(true, 10, 10));
    CHECK(!threshold.Observe(true, 11, 10));
    CHECK(!threshold.Observe(false, 0, 10) && threshold.enough);
}
