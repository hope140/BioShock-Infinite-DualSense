#pragma once

// Pure endpoint, callback and fallback tests. Never start a stream or enumerate hardware.
void TestAudioHealth() {
    using namespace bsi_ds;
    using namespace bsi_ds::audio;
    g_currentSuite = "Audio identity, callback progress and fallback";
    std::printf("[SUITE] %s\n", g_currentSuite.c_str());

    DeviceBinding adapter{};
    auto physical = IdentifyAdapter(adapter, L"{USB}", true, false);
    CHECK(physical.physicalUsb && !physical.virtualDevice && physical.containerId == L"{USB}");
    adapter.containerId = L"{DSX}";
    adapter.virtualHid = true;
    auto emulated = IdentifyAdapter(adapter, L"{USB}", true, false);
    CHECK(!emulated.physicalUsb && emulated.virtualDevice && emulated.containerId == L"{DSX}");
    CHECK(!IdentifyAdapter({}, L"", true, true).physicalUsb);
    CHECK(!IdentifyAdapter({}, L"", false, false).physicalUsb);

    EndpointIdentity wired{L"{FACE}", "000000000001", true, false};
    EndpointIdentity second{L"{DEAD}", "000000000002", true, false};
    EndpointIdentity dsx{L"{CAFE}", "", false, true};
    DeviceBinding pad{};
    pad.containerId = L"{face}";
    pad.mac = wired.mac;
    CHECK(MatchScore(pad, wired) == 4);
    CHECK(!MatchScore(pad, second));
    CHECK(!MatchScore(pad, dsx));
    EndpointIdentity badSerial = wired;
    badSerial.mac = second.mac;
    CHECK(!MatchScore(pad, badSerial));

    pad.ambiguous = true;
    CHECK(!MatchScore(pad, wired));
    pad.ambiguous = false;
    pad.multiple = true;
    CHECK(MatchScore(pad, wired) == 4);
    pad.containerId.clear();
    CHECK(!MatchScore(pad, wired));
    pad.multiple = false;
    CHECK(MatchScore(pad, wired) == 3);
    pad.mac.clear();
    CHECK(MatchScore(pad, wired) > 0);
    CHECK(!MatchScore(pad, dsx)); // No controller to own the virtual endpoint.
    pad.bluetooth = true;
    CHECK(MatchScore(pad, dsx) > 0);
    CHECK(MatchScore(pad, emulated) > 0 && MatchScore(pad, physical) == 0);
    CHECK(!MatchScore(pad, wired));
    pad.bluetooth = false;
    pad.virtualHid = true;
    CHECK(MatchScore(pad, dsx) > 0 && !MatchScore(pad, wired));
    pad.multiple = true;
    CHECK(!MatchScore(pad, dsx));
    pad.containerId = L"{cafe}";
    CHECK(MatchScore(pad, dsx) == 4);

    EndpointChoice choice{};
    CHECK(!choice.Unique() && !choice.Consider(0));
    CHECK(choice.Consider(1) && choice.Unique());
    CHECK(!choice.Consider(1) && !choice.Unique());
    CHECK(choice.Consider(4) && choice.Unique());
    CHECK(!choice.Consider(3) && choice.Unique());
    CHECK(!choice.Consider(4) && !choice.Unique());

    StreamHealth stream(100);
    CHECK(!stream.Ready());
    CHECK(!stream.Stalled(349) && stream.Stalled(350)); // no buffer-ready events or no available frames
    CHECK(stream.Commit(110, true, true) && !stream.Ready());
    CHECK(stream.Commit(120, true, true) && !stream.Ready());
    CHECK(stream.Commit(130, true, true) && stream.Ready());
    CHECK(StreamHealth::Fresh(379, 130) && !StreamHealth::Fresh(380, 130));
    stream.Mute();
    CHECK(!stream.Ready());
    CHECK(stream.Commit(140, true, false) && !stream.Ready());
    CHECK(stream.Commit(350, true, false) && !stream.Stalled(351));
    CHECK(stream.Commit(360, true, true) && !stream.Ready());
    CHECK(stream.Commit(370, true, true) && !stream.Ready());
    CHECK(stream.Commit(380, true, true) && stream.Ready());
    CHECK(!stream.Commit(390, false, true) && !stream.Ready()); // ReleaseBuffer failure
    StreamHealth resumed(400);
    CHECK(!resumed.Commit(650, true, true) && !resumed.Ready()); // Late callback cannot reclaim a stale stream.

    DualSenseAudioHaptics engine;
    engine.SetBinding(pad);
    CHECK(!engine.IsActive() && engine.EndpointName().empty());
    ModConfig cfg{};
    GameStateSnapshot st{};
    st.inGameplay = st.playerAlive = true;
    st.inMenu = false;
    st.weapon = WeaponCategory::Pistol;
    st.ammoInMag = 8;
    st.maxMagAmmo = 12;
    CHECK(!engine.SubmitEventsAndState(st, {}, cfg, 400)); // caller keeps normal output enabled
    BackendCapabilities caps{};
    caps.serverReachable = caps.controllerConnected = caps.supportsRumble = true;
    caps.supportsAdaptiveTriggers = true;
    ControllerOutputFrame fallback{}, recovered{};
    FeedbackEngine feedback(cfg);
    GameEvent shot{GameEventType::WeaponFired, 1000, WeaponCategory::Pistol};
    caps.usesDirectAudioHaptics = engine.SubmitEventsAndState(st, {shot}, cfg, 1000);
    CHECK(feedback.Tick(st, {shot}, 1000, true, caps, fallback));
    CHECK(fallback.hasHapticPulse && fallback.hasRightTrigger);
    shot.timestampMs = 1500;
    caps.usesDirectAudioHaptics = true;
    CHECK(feedback.Tick(st, {shot}, 1500, true, caps, recovered));
    CHECK(!recovered.hasHapticPulse && recovered.hasRightTrigger);
    CHECK(fallback.rightTrigger == recovered.rightTrigger); // routing changes must not alter weapon resistance
    engine.SetBinding({});
    engine.Stop();
    CHECK(!engine.IsActive());
}
