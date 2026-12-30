#pragma once

// Relative cost of only the grouped player and inventory reads. A frame
// contains other work; neither the delta nor the ratio predicts game FPS.
void TestSampleReadCost() {
    using namespace bsi_ds::patterns;
    struct Sample {
        std::array<uint32_t, 7> fields{};
        uint32_t melee = 0, gun = 0, vigor = 0;
        bool operator==(const Sample&) const = default;
    };
    static constexpr uint32_t offsets[] = {kPawnDeadFlagsOffset, kPawnHealthOffset, kUObjectClassOffset,
        kPawnInventoryMgrOffset, kActorLocationOffset, kActorPhysicsOffset, bsi_ds::hooks::points::kPawnStance};
    std::array<uint32_t, 1024> pawn{}, slots{};
    for (uint32_t i = 0; i < pawn.size(); ++i) {
        pawn[i] = i * 17;
        slots[i] = i * 37;
    }
    FieldBlock<4, 32> bounded(pawn.data());
    uint32_t value = 0;
    CHECK(bounded.GetAt(28, value) && value == pawn[7]);
    CHECK(!bounded.GetAt(3, value) && !bounded.GetAt(29, value) &&
          !bounded.GetAt(SIZE_MAX, value) && value == pawn[7]);
    auto read = [&](bool grouped) {
        Sample a;
        uint32_t r = 0, l = 0;
        if (!grouped) {
            if (!IsMemoryReadable(pawn.data(), kPawnDeadFlagsOffset + 4)) return a;
            for (unsigned i = 0; i < std::size(offsets); ++i)
                ReadField(pawn.data(), offsets[i], a.fields[i]);
            ReadField(slots.data(), kMgrMeleeSlotOffset, a.melee);
            ReadField(slots.data(), kMgrRhIndexOffset, r);
            ReadField(slots.data(), kMgrLhIndexOffset, l);
            ReadField(slots.data(), kMgrMeleeSlotOffset + 4*r, a.gun);
            ReadField(slots.data(), kMgrMeleeSlotOffset + 4*l, a.vigor);
        } else {
            FieldBlock<0, kPawnDeadFlagsOffset + 4> body(pawn.data());
            body.Get<offsets[0]>(a.fields[0]);
            body.Get<offsets[1]>(a.fields[1]);
            body.Get<offsets[2]>(a.fields[2]);
            body.Get<offsets[3]>(a.fields[3]);
            body.Get<offsets[4]>(a.fields[4]);
            body.Get<offsets[5]>(a.fields[5]);
            body.Get<offsets[6]>(a.fields[6]);
            FieldBlock<kMgrMeleeSlotOffset, kMgrLhIndexOffset + 4> inv(slots.data());
            std::array<uint32_t,kMgrMaxSlotIndex+1> items{};
            inv.Get<kMgrMeleeSlotOffset>(items);
            inv.Get<kMgrRhIndexOffset>(r);
            inv.Get<kMgrLhIndexOffset>(l);
            a.melee = items[0];
            a.gun = items[r];
            a.vigor = items[l];
        }
        return a;
    };
    for (unsigned i = 1; i <= kMgrMaxSlotIndex; ++i) {
        slots[kMgrRhIndexOffset/4] = i;
        slots[kMgrLhIndexOffset/4] = kMgrMaxSlotIndex + 1 - i;
        const auto sample = read(true);
        CHECK(sample == read(false) && sample.gun == slots[kMgrMeleeSlotOffset/4+i]);
    }
    std::array<double,7> times[2]{};
    uint32_t sums[2]{};
    for (int run = -1; run < 7; ++run) {
        for (int lane = 0; lane < 2; ++lane) {
            const int mode = (run+lane+2)%2;
            const auto start = std::chrono::steady_clock::now();
            for (unsigned j = 0; j < 10000; ++j) {
                slots[kMgrRhIndexOffset/4] = 1+j%kMgrMaxSlotIndex;
                const auto sample = read(mode != 0);
                sums[mode] += sample.gun + sample.vigor + sample.fields[j%7];
            }
            const auto elapsed = std::chrono::steady_clock::now() - start;
            if (run >= 0) times[mode][run] = std::chrono::duration<double,std::micro>(elapsed).count()/10000;
        }
    }
    CHECK(sums[0] == sums[1] && sums[0] != 0);
    for (auto& timeset : times) std::sort(timeset.begin(),timeset.end());
    std::printf("  Synthetic reads, median (7 x 10000): single=%.4f block=%.4f us/sample\n",
                times[0][3], times[1][3]);
}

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
    CHECK(CanHandleRumble(true, 1000, state, 1180));
    CHECK(!CanHandleRumble(true, 1000, state, 1181));
    CHECK(!CanHandleRumble(true, 1000, state, 1700));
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
    CHECK(!pad.ChangedSource(hooks::PadSource::Native,1180));
    CHECK(pad.ChangedSource(hooks::PadSource::Native,1181));
    CHECK(pad.ChangedSource(hooks::PadSource::Missing,1002));
    CHECK(pad.ChangedSource(hooks::PadSource::Bridge,1002));
    CHECK(state.rawLeftTrigger == 123 && state.rawRightTrigger == 241 && state.rawButtons == 0x1010);
    pad.Observe(0, false, 1003);
    CHECK(!pad.Apply(state, 1003));
    CHECK(pad.ChangedSource(hooks::PadSource::Native,1004));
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
    using Tail = patterns::FieldBlock<0x40, 0x50>;
    const Tail before(obj);
    CHECK(before.Get<0x4C>(value) && value == sentinel);
    value = 77;
    const Tail crossing(obj + 1);
    CHECK(!crossing.Get<0x4C>(value) && value == 77);
    const Tail missing(nullptr);
    CHECK(!missing.Get<0x4C>(value) && value == 77);
    // Protection changes after a successful read must not consume the guard.
    CHECK(patterns::ReadField(obj, 0x4C, value));
    CHECK(VirtualProtect(memory, page, PAGE_READWRITE | PAGE_GUARD, &oldProtection) != FALSE);
    CHECK(!patterns::IsMemoryReadable(obj, sizeof(value)));
    CHECK(!patterns::ReadField(obj, 0x4C, value));
    const Tail guarded(obj);
    CHECK(!guarded.Get<0x4C>(value));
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
