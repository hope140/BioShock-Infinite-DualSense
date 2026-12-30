#pragma once

// End-to-end synthetic gameplay sequences. All output stops at the command or
// PCM boundary. Physical I/O, game objects and Wwise assets are not involved.
void TestEventPipeline() {
    using namespace bsi_ds;
    using enum GameEventType;
    g_currentSuite = "Capture overload, cross-channel event arbitration and audio timing";
    std::printf("[SUITE] %s\n", g_currentSuite.c_str());

    GameEventQueue capture;
    GameEvent shot{WeaponFired, 1000, WeaponCategory::MachineGun};
    GameEvent ambient{VanillaRumbleAmbient, 1000};
    ambient.param1 = 0.25f;
    ambient.param2 = 0.4f;
    capture.Push(ambient);
    ambient.param2 = 0.98f;
    capture.Push(ambient);
    ambient.param2 = 0.28f;
    capture.Push(ambient);
    std::vector<GameEvent> batch;
    capture.Drain(batch);
    CHECK(capture.Dropped() == 0 && capture.Coalesced() == 2);
    CHECK(batch.size() == 1 && batch[0].param2 == 0.28f); // newest sample wins
    batch = {ambient, {AmbientStop, 1001}, shot};
    CHECK(NormalizeEventBatch(batch) == 1 && batch.front().type == AmbientStop && batch.back().type == WeaponFired);
    batch = {{AmbientStop, 999}, ambient, {Footstep, 1001}};
    CHECK(NormalizeEventBatch(batch) == 1 && batch.front().type == VanillaRumbleAmbient && batch.back().type == Footstep);
    batch = {{Footstep, 1000}, shot};
    CHECK(NormalizeEventBatch(batch) == 1 && batch.front().type == WeaponFired);
    capture.Push(ambient);
    for (size_t n = 1; n < GameEventQueue::kCapacity; ++n) capture.Push(shot);
    capture.Push({ShieldBreak, 1001});
    capture.Push({MeleeExecution, 1002});
    capture.Push(ambient);
    capture.Drain(batch);
    CHECK(capture.Dropped() == 3 && batch.size() == GameEventQueue::kCapacity);
    CHECK(batch.front().type == WeaponFired && batch.back().type == MeleeExecution);
    CHECK(batch[batch.size() - 2].type == ShieldBreak);
    CHECK(NormalizeEventBatch(batch) == 0); // preserve genuine burst shots
    capture.Push(ambient);
    capture.Clear();
    capture.Drain(batch);
    CHECK(batch.empty() && capture.Dropped() == 3 && capture.Coalesced() == 2);

    ModConfig cfg{};
    auto state = MakeBaseGameplayState(1000);
    state.weapon = shot.weapon;
    state.rawRightTrigger = 200;
    state.weaponFiring = true;
    auto caps = MakeUsbCaps();
    ControllerOutputFrame frame{};
    auto render = [](const std::vector<GameEvent>& events) {
        DualSenseHapticSynth synth;
        for (const auto& ev : events) synth.TriggerEvent(ev, 0.85f);
        std::vector<float> buffer(960 * 4);
        synth.Render4Ch(buffer.data(), 960, 48000.0f);
        return buffer;
    };
    const auto clean = render({shot});
    for (bool reverse : {true, false}) {
        batch = {ambient, shot};
        if (reverse) std::reverse(batch.begin(), batch.end());
        auto audio = batch;
        CHECK(NormalizeEventBatchForAudio(audio) == 1);
        CHECK(audio.size() == 1 && render(audio) == clean);
        CHECK(NormalizeEventBatch(batch) == 1);
        CHECK(batch.size() == 1 && batch[0].type == WeaponFired);
        CHECK(render(batch) == clean);
        FeedbackEngine one(cfg);
        CHECK(one.Tick(state, batch, 1000, false, caps, frame));
        CHECK(frame.hasHapticPulse && frame.haptic.priority == 72 && frame.hapticEventMs == 1000);
    }
    batch = {ambient, {VigorChargeStart, 1000}};
    CHECK(NormalizeEventBatch(batch) == 0 && batch.size() == 2);
    batch = {{MeleeSwing, 1000}, {MeleeMiss, 1000}, {MeleeHit, 1000}, ambient};
    CHECK(NormalizeEventBatch(batch) == 3 && batch.size() == 1 && batch.front().type == MeleeHit);

    // Both preview and game keep motion on the PCM path. A real stop must
    // survive combat, and the background should recover after 180 ms.
    FeedbackPipeline pipeline;
    batch = {ambient, shot, {Footstep, 1000}, {AmbientStop, 1000}};
    pipeline.Prepare(batch, cfg, immersion::Mode::Gameplay, 1000, 1.f);
    CHECK(pipeline.AudioEvents().size() == 3 && pipeline.AudioEvents().back().type == AmbientStop);
    CHECK(batch.size() == 2 && batch.front().type == WeaponFired);
    const float ducked = pipeline.Levels().rain;
    batch.clear();
    pipeline.Prepare(batch, cfg, immersion::Mode::Gameplay, 1179, 1.f);
    CHECK(ducked > 0 && pipeline.Levels().rain == ducked);
    pipeline.Prepare(batch, cfg, immersion::Mode::Gameplay, 1180, 1.f);
    CHECK(pipeline.Levels().rain > ducked * 3);
    batch = {shot, {MenuConfirm, 1200}};
    pipeline.Prepare(batch, cfg, immersion::Mode::Menu, 1200, 1.f);
    CHECK(pipeline.AudioEvents().size() == 1 && pipeline.AudioEvents()[0].type == MenuConfirm);
    CHECK(pipeline.Levels().rain == 0);

    for (auto type : {ShieldBreak, MeleeExecution}) {
        auto current = state;
        FeedbackEngine switching(cfg);
        switching.Tick(current, {shot}, 1000, true, caps, frame);
        switching.Tick(current, {{type, 1008}}, 1008, false, caps, frame);
        CHECK(!frame.hasHapticPulse);
        current.weapon = WeaponCategory::Shotgun;
        ++current.weaponGeneration;
        switching.Tick(current, {}, 1016, false, caps, frame);
        CHECK(!frame.hasHapticPulse);
        switching.Tick(current, {}, 1024, false, caps, frame);
        CHECK(frame.hasHapticPulse && frame.hapticEventMs == 1008 && frame.haptic.priority >= 90);
        current.weapon = WeaponCategory::Pistol;
        ++current.weaponGeneration;
        switching.Tick(current, {{WeaponFired, 1050, current.weapon}}, 1050, false, caps, frame);
        CHECK(!frame.hasHapticPulse); // swap cannot preempt an ongoing critical cue
    }

    auto ambientStrength = [&](int gain) {
        auto local = cfg;
        local.ambientHapticsGain = gain;
        FeedbackEngine fallback(local);
        fallback.Tick(state, {ambient}, 1000, true, MakeBtCaps(), frame);
        return frame.hasHapticPulse ? frame.haptic.largeMotorLeft : 0;
    };
    CHECK(ambientStrength(0) == 0 && ambientStrength(45) > 0 && ambientStrength(45) < ambientStrength(100));

    FeedbackEngine environment(cfg);
    environment.Tick(state, {ambient}, 1000, true, MakeBtCaps(), frame);
    CHECK(frame.hasHapticPulse);
    environment.Tick(state, {{AmbientStop, 1010}}, 1010, false, MakeBtCaps(), frame);
    CHECK(frame.stopHaptics && !frame.hasHapticPulse);
    environment.Tick(state, {{AmbientStop, 1011}}, 1011, false, MakeBtCaps(), frame);
    CHECK(!frame.stopHaptics);
    environment.Tick(state, {ambient}, 1100, false, MakeBtCaps(), frame);
    CHECK(!frame.hasHapticPulse); // stale report cannot revive the motor
    ambient.timestampMs = 1100;
    environment.Tick(state, {ambient}, 1100, false, MakeBtCaps(), frame);
    CHECK(frame.hasHapticPulse);
    environment.Tick(state, {{ShieldBreak, 1130}}, 1130, false, MakeBtCaps(), frame);
    CHECK(frame.hasHapticPulse && frame.haptic.priority == 100);
    environment.Tick(state, {{AmbientStop, 1140}}, 1140, false, MakeBtCaps(), frame);
    CHECK(!frame.stopHaptics);

    // A higher priority event inside the 24 ms packet limit survives exactly once.
    FeedbackEngine critical(cfg);
    CHECK(critical.Tick(state, {shot}, 1000, true, caps, frame));
    auto shield = GameEvent{ShieldBreak, 1008};
    critical.Tick(state, {shield}, 1008, false, caps, frame);
    CHECK(!frame.hasHapticPulse);
    critical.Tick(state, {}, 1016, false, caps, frame);
    CHECK(!frame.hasHapticPulse);
    CHECK(critical.Tick(state, {}, 1024, false, caps, frame));
    CHECK(frame.hasHapticPulse && frame.haptic.priority == 100 && frame.hapticEventMs == 1008);
    const auto retained = frame.haptic;
    FeedbackEngine immediate(cfg);
    CHECK(immediate.Tick(state, {shield}, 1008, true, caps, frame));
    CHECK(frame.haptic.hdIntensity == retained.hdIntensity && frame.haptic.frequencyHz == retained.frequencyHz &&
          frame.haptic.waveform == retained.waveform && frame.haptic.durationMs == retained.durationMs);
    critical.Tick(state, {}, 1050, false, caps, frame);
    CHECK(!frame.hasHapticPulse);

    for (int boundary = 0; boundary < 5; ++boundary) {
        auto st = state;
        auto cap = caps;
        FeedbackEngine engine(cfg);
        engine.Tick(st, {shot}, 1000, true, cap, frame);
        engine.Tick(st, {shield}, 1008, false, cap, frame);
        if (boundary == 0) engine.OutputChanged();
        if (boundary == 1) ++st.playerGeneration;
        if (boundary == 2) cap.usesDirectAudioHaptics = true;
        if (boundary == 3) st.paused = true;
        engine.Tick(st, {}, boundary == 4 ? 1100 : 1024, false, cap, frame);
        CHECK(!frame.hasHapticPulse);
        st.paused = false;
        engine.Tick(st, {}, 1120, false, caps, frame);
        CHECK(!frame.hasHapticPulse);
    }

    audio::AudioBatchLatency timing;
    timing.Observe({VigorChargeStart, 900}); // no discrete audio voice
    timing.Observe(shot);
    timing.Observe(shield);
    auto first = timing.Take();
    timing.Observe({MeleeHit, 1012}); // next batch, arrived during ReleaseBuffer
    timing.Commit(first, 1015, true);
    CHECK(timing.Summary().count == 1 && timing.Summary().lastUs == 15000);
    timing.Commit(timing.Take(), 1016, true);
    CHECK(timing.Summary().count == 2 && timing.Summary().lastUs == 4000);
    timing.Observe(shot);
    first = timing.Take();
    timing.Cancel();
    timing.Commit(first, 1018, true);
    timing.Observe(shot);
    timing.Commit(timing.Take(), 1024, false);
    timing.Commit(timing.Take(), 1032, true);
    CHECK(timing.Summary().count == 2);
    timing.Clear();
    CHECK(!timing.Summary().count);

    g_currentSuite = "Campaign and DLC combat state isolation";
    std::printf("[SUITE] %s\n", g_currentSuite.c_str());
    for (int transition = 0; transition < 6; ++transition) {
        FeedbackEngine engine(cfg);
        auto st = state;
        CHECK(engine.Tick(st, {shot}, 1000, true, caps, frame));
        CHECK(frame.hasRightTrigger && frame.rightTrigger.mode == TriggerEffectMode::Vibration);
        if (transition == 0) st.weapon = WeaponCategory::Repeater;
        if (transition == 1) ++st.weaponGeneration; // same type, new instance
        if (transition == 2) ++st.playerGeneration;
        if (transition == 3) st.paused = true;
        if (transition == 4) st.weaponReloading = true;
        if (transition == 5) st.inCinematic = true;
        engine.Tick(st, {}, 1008, true, caps, frame);
        st.paused = st.weaponReloading = st.inCinematic = false;
        CHECK(engine.Tick(st, {}, 1016, true, caps, frame));
        CHECK(!engine.LastWeaponShotMs() && !frame.hasHapticPulse);
        CHECK(frame.hasRightTrigger && frame.rightTrigger == BuildWeaponTrigger(st, false, false, cfg));
    }

    // A shot and weapon selection can arrive on opposite sides of the 100 Hz snapshot.
    {
        FeedbackEngine engine(cfg);
        auto st = state;
        st.weaponGeneration = 5;
        GameEvent upcoming = shot;
        upcoming.weaponGeneration = 6;
        CHECK(engine.Tick(st, {upcoming}, 1000, true, caps, frame));
        CHECK(frame.hasHapticPulse && frame.rightTrigger.mode != TriggerEffectMode::Vibration);
        st.weaponGeneration = 6;
        CHECK(engine.Tick(st, {}, 1008, true, caps, frame));
        CHECK(frame.rightTrigger.mode == TriggerEffectMode::Vibration && !frame.hasHapticPulse);
        st.weaponGeneration = 7;
        CHECK(engine.Tick(st, {upcoming}, 1016, true, caps, frame));
        CHECK(!engine.LastWeaponShotMs() && frame.rightTrigger.mode != TriggerEffectMode::Vibration);
    }

    for (auto gun : {"Weapon_MachineGun_Player", "Weapon_Repeater_Vox", "Weapon_BeamCannon_DLC",
                     "Weapon_Crossbow_BaS", "Weapon_FairgroundShotgun"}) {
        for (auto vigor : {"Plasmid_VoltSwarm", "Plasmid_WinterBolt_DLC", "Plasmid_Chameleon_BaS"}) {
            FeedbackEngine engine(cfg);
            auto st = state;
            st.weapon = ClassifyWeaponArchetype(gun);
            st.vigor = ClassifyVigorArchetype(vigor);
            st.vigorHolding = true;
            st.vigorHoldSeconds = 0.5f;
            st.rawLeftTrigger = 180;
            GameEvent fire{WeaponFired, 2000, st.weapon};
            CHECK(engine.Tick(st, {fire}, 2000, true, caps, frame));
            CHECK(frame.hasHapticPulse && frame.hapticEventMs == 2000);
            CHECK(frame.leftTrigger == BuildVigorTrigger(st, cfg));
            st.inLoading = true;
            CHECK(engine.Tick(st, {}, 2010, false, caps, frame) && frame.resetToUserProfile);
            st.inLoading = false;
            st.vigorHolding = false;
            st.rawLeftTrigger = 0;
            st.vigorHasEnoughSalts = false;
            st.ammoInMag = 0;
            CHECK(engine.Tick(st, {}, 2020, false, caps, frame));
            CHECK(frame.hasRightTrigger && frame.rightTrigger == BuildWeaponTrigger(st, false, false, cfg));
            CHECK(frame.hasLeftTrigger && frame.leftTrigger == BuildVigorTrigger(st, cfg));
            CHECK(!frame.hasHapticPulse && engine.LastWeaponShotMs() == 0);
        }
    }
}
