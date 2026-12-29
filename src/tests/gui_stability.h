#pragma once

// Included inside the suite's anonymous namespace, after CHECK.
void TestGuiStability() {
    bsi_ds::GameStateSnapshot preview{};
    preview.inGameplay = preview.playerAlive = preview.vigorHasEnoughSalts = true;
    preview.inMenu = false;
    preview.weapon = bsi_ds::WeaponCategory::Pistol;
    preview.vigor = bsi_ds::VigorCategory::ShockJockey;
    preview.weaponFiring = preview.onSkyline = preview.vigorHolding = true;
    preview.vigorHoldSeconds = 1.2f;
    preview.vigorFireMode = 1;
    preview.horizontalSpeedUu = 650;
    preview.health = 6;
    preview.maxHealth = 100;
    const auto pulse = bsi_gui::PulseSnapshot(preview);
    CHECK(!pulse.onSkyline && !pulse.vigorHolding && !pulse.weaponFiring);
    CHECK(pulse.vigorHoldSeconds == 0 && pulse.vigorFireMode == 0 && pulse.horizontalSpeedUu == 0);
    CHECK(pulse.health == pulse.maxHealth && pulse.weapon == preview.weapon && pulse.vigor == preview.vigor);
    CHECK(preview.onSkyline && preview.vigorHolding);

    // Exercise the actual mixer entirely in memory. The same scene must sustain live output,
    // while a single shot must decay to silence without waiting for another GUI tick.
    bsi_ds::DualSenseHapticSynth synth;
    std::vector<float> samples(4800 * 4);
    synth.UpdateContinuous(preview, 0.85f, 2000);
    CHECK(synth.Render4Ch(samples.data(), 4800, 48000.0f) > 0.01f);
    synth.Reset();
    synth.TriggerEvent({bsi_ds::GameEventType::WeaponFired, 2000, preview.weapon}, 0.85f);
    synth.UpdateContinuous(pulse, 0.85f, 2000);
    CHECK(synth.Render4Ch(samples.data(), 4800, 48000.0f) > 0.01f);
    for (int i = 0; i < 3; ++i) synth.Render4Ch(samples.data(), 4800, 48000.0f);
    CHECK(synth.Render4Ch(samples.data(), 4800, 48000.0f) == 0.0f);

    bsi_ds::ControllerOutputFrame frame{};
    frame.hasLeftTrigger = frame.hasRightTrigger = frame.hasLightbar = frame.hasPlayerLed = true;
    frame.hasAudioRouting = frame.resetToUserProfile = frame.hasHapticPulse = true;
    frame.haptic.durationMs = 74;
    const auto single = bsi_gui::PulseOnly(frame);
    CHECK(single.hasHapticPulse && single.haptic.durationMs == 74);
    CHECK(!single.hasLeftTrigger && !single.hasRightTrigger && !single.hasLightbar && !single.hasPlayerLed);
    CHECK(!single.hasAudioRouting && !single.resetToUserProfile);

    bsi_gui::OutputDeadline output{};
    CHECK(!output.Expired(1000));
    output.Arm(1000, false, true, 74);
    CHECK(output.controller && !output.live && !output.Expired(1073) && output.Expired(1074));
    output = {};
    output.Arm(1000, false, false);
    CHECK(!output.controller && !output.Expired(1300) && output.Expired(2000));
    output.Arm(2000, true, true);
    output.Arm(2100, true, false);
    CHECK(output.live && output.controller && !output.Expired(2500) && output.Expired(2600));

    bsi_gui::LaunchWait launch;
    launch.Begin();
    CHECK(launch.Pending(false, 90000));
    launch.Finish(true, 90000);
    CHECK(launch.Pending(false, 90001));
    CHECK(!launch.Pending(true, 90100) && !launch.Pending(false, 90101));
    launch.Begin();
    launch.Finish(false, 1);
    CHECK(!launch.Pending(false, 2));
    launch.Begin();
    launch.Finish(true, 100);
    CHECK(!launch.Pending(false, 60100));

    const std::wstring a = L"D:\\Game A";
    const std::wstring b = L"D:\\Game B\\";
    const std::wstring repoIni = L"D:\\Project\\config\\bsi_dualsense.ini";
    CHECK(bsi_gui::GameConfigPath(b) == L"D:\\Game B\\bsi_dualsense.ini");
    CHECK(bsi_gui::CanSaveConfig(bsi_gui::GameConfigPath(a), a, true, repoIni, false));
    CHECK(!bsi_gui::CanSaveConfig(bsi_gui::GameConfigPath(a), b, true, repoIni, true));
    CHECK(!bsi_gui::CanSaveConfig({}, a, true, repoIni, true));
    CHECK(!bsi_gui::CanSaveConfig(repoIni, b, true, repoIni, true));
    CHECK(!bsi_gui::CanSaveConfig(repoIni, b, false, repoIni, false));
    CHECK(bsi_gui::CanSaveConfig(repoIni, b, false, repoIni, true));
    CHECK(bsi_gui::QuoteArgument(L"D:\\O'Brien & [Games]\\") == L"\"D:\\O'Brien & [Games]\\\\\"");
}
