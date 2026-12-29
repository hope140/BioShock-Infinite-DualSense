#pragma once

void TestSceneFeedback() {
    using namespace bsi_ds::hooks;
    using namespace bsi_ds::hooks::detail;
    g_currentSuite = "Lighthouse: scene rumble gating and input attribution";
    std::printf("[SUITE] %s\n", g_currentSuite.c_str());
    GameStateSnapshot s{};
    CHECK(std::strcmp(SampleName(s), "no-fresh-view") == 0);
    s.timestampMs = 1000;
    s.inGameplay = s.playerAlive = true;
    s.inMenu = false;
    s.playerGeneration = 3;
    CHECK(std::strcmp(SampleName(s), "playing") == 0);
    SceneRumble b{};
    constexpr auto bridge = PadSource::Bridge;
    CHECK(!b.Record(s, bridge, 1000, 60000, 60000));
    s.inputLocked = true;
    CHECK(std::strcmp(SampleName(s), "input-locked") == 0);
    CHECK(!b.Record(s, bridge, 1000, 0, 0));
    CHECK(!b.Record(s, PadSource::Native, 1000, 60000, 60000));
    CHECK(!b.Record(s, PadSource::Missing, 1000, 60000, 60000));
    CHECK(!b.Record(s, bridge, 1701, 30000, 30000));
    CHECK(b.Record(s, bridge, 1000, 35000, 0));
    CHECK(b.Record(s, bridge, 1002, 35000, 65000));
    const auto e = b.Take(s, bridge, 1008);
    CHECK(e.type == GameEventType::VanillaRumbleAmbient && e.param1 > 0.5f && e.param2 > 0.98f);
    CHECK(b.Take(s, bridge, 1009).type == GameEventType::None);
    CHECK(b.Record(s, bridge, 1010, 60000, 0));
    CHECK(b.Record(s, bridge, 1011, 0, 51000));
    auto rightOnly = b.Take(s, bridge, 1012);
    CHECK(rightOnly.param1 == 0 && rightOnly.param2 > 0.7f);
    CHECK(b.Record(s, bridge, 1015, 30000, 30000));
    CHECK(b.Record(s, bridge, 1016, 0, 0));
    CHECK(b.Take(s, bridge, 1017).type == GameEventType::AmbientStop);
    CHECK(!b.Record(s, bridge, 1018, 0, 0));
    s.inputLocked = false;
    s.inCinematic = true;
    CHECK(std::strcmp(SampleName(s), "cinematic") == 0);
    CHECK(b.Record(s, bridge, 1100, 0, 55000));
    CHECK(b.Take(s, bridge, 1161).type == GameEventType::None);
    CHECK(b.Record(s, bridge, 1200, 40000, 55000));
    ++s.playerGeneration;
    CHECK(b.Take(s, bridge, 1202).type == GameEventType::None);
    for (auto flag : { &GameStateSnapshot::inLoading, &GameStateSnapshot::inMenu,
                       &GameStateSnapshot::paused, &GameStateSnapshot::playerAlive, &GameStateSnapshot::inGameplay }) {
        CHECK(b.Record(s, bridge, 1220, 65000, 65000));
        s.*flag = !(s.*flag);
        CHECK(!ScriptedScene(s, bridge, 1225));
        CHECK(b.Take(s, bridge, 1225).type == GameEventType::None);
        s.*flag = !(s.*flag);
    }
    CHECK(b.Record(s, bridge, 1250, 60000, 60000));
    CHECK(b.Take(s, PadSource::Native, 1252).type == GameEventType::None);
    CHECK(b.Take(s, bridge, 1254).type == GameEventType::None);

    // Scripted scene: a genuine game request reaches both grip channels,
    // while continuous effects and trigger commands remain suspended.
    DualSenseHapticSynth synth;
    float pcm[512 * 4]{};
    synth.Reset();
    synth.UpdateContinuous(s, 1.f, 1254);
    CHECK(synth.Render4Ch(pcm, 512, 48000.f) == 0.f);
    synth.TriggerEvent(e, 1.f);
    synth.UpdateContinuous(s, 1.f, 1255);
    CHECK(synth.Render4Ch(pcm, 512, 48000.f) > 0.f);
    float left = 0, right = 0;
    bool frontSilent = true;
    for (int i=0;i<512;++i) {
        left += std::fabs(pcm[4*i+2]);
        right += std::fabs(pcm[4*i+3]);
        frontSilent &= pcm[4*i] == 0 && pcm[4*i+1] == 0;
    }
    CHECK(frontSilent && right > left && left > 0);
    synth.Reset();
    CHECK(synth.Render4Ch(pcm, 512, 48000.f) == 0.f);
    ModConfig cfg{};
    FeedbackEngine engine(cfg);
    BackendCapabilities caps{};
    ControllerOutputFrame frame{};
    CHECK(engine.Tick(s, {e}, 1255, true, caps, frame));
    CHECK(frame.resetToUserProfile && !frame.hasHapticPulse &&
          frame.leftTrigger.mode == TriggerEffectMode::Off && frame.rightTrigger.mode == TriggerEffectMode::Off);
    using namespace bsi_ds::immersion;
    CHECK(LighthousePackage("S_Light_P") && LighthousePackage("S_Light_Boat"));
    CHECK(!LighthousePackage("S_Light_P_Loading_SF") && !LighthousePackage("Other"));
    CHECK(ChooseMode(s, bridge, false, true, 1300) == Mode::Silent);
    CHECK(ChooseMode(s, bridge, true, false, 1300) == Mode::Scripted);
    CHECK(ChooseMode(s, bridge, true, true, 1300) == Mode::Menu);
    CHECK(ChooseMode(s, bridge, true, false, 2000) == Mode::Silent);
    s.inLoading = true;
    CHECK(ChooseMode(s, bridge, true, true, 1300) == Mode::Silent);
    s.inLoading = false;
    s.inCinematic = false;
    CHECK(ChooseMode(s, bridge, true, false, 1300) == Mode::Gameplay);

    std::vector<GameEvent> ui{{GameEventType::MenuConfirm}, e, {GameEventType::Footstep}, {GameEventType::WeaponFired}};
    Filter(ui, Mode::Menu, cfg);
    CHECK(ui.size() == 1 && ui.front().type == GameEventType::MenuConfirm);
    cfg.enableMenuHaptics = false;
    Filter(ui, Mode::Menu, cfg);
    CHECK(ui.empty());
    ui = {{GameEventType::MenuNavigate}, e, {GameEventType::Footstep}, {GameEventType::WeaponFired}};
    Filter(ui, Mode::Scripted, cfg);
    CHECK(ui.size() == 1 && ui.front().type == GameEventType::VanillaRumbleAmbient);
    Filter(ui, Mode::Silent, cfg);
    CHECK(ui.empty());
    cfg.enableFootsteps = false;
    ui = {{GameEventType::Footstep}, {GameEventType::WeaponFired}};
    Filter(ui, Mode::Gameplay, cfg);
    CHECK(ui.size() == 1 && ui.front().type == GameEventType::WeaponFired);

    OpeningRain drops;
    CHECK(drops.Update(s,Mode::Scripted,1000) == 0);
    s.lighthouse = true;
    float wet = 0;
    for (uint64_t t=1010; t<=4100; t+=10) wet=drops.Update(s,Mode::Scripted,t);
    CHECK(wet == 1);
    CHECK(drops.Update(s,Mode::Menu,4110) == 0);
    CHECK(drops.Update(s,Mode::Scripted,4120) == 1);
    for (uint64_t t=4130; t<=16000; t+=10) wet=drops.Update(s,Mode::Gameplay,t);
    CHECK(wet > 0 && wet < 1);
    for (uint64_t t=16010; t<=23000; t+=10) wet=drops.Update(s,Mode::Gameplay,t);
    CHECK(wet == 0 && drops.Update(s,Mode::Scripted,23010) == 0); // capsule
    OpeningRain midLevel;
    CHECK(midLevel.Update(s, Mode::Gameplay, 30100)==0 && midLevel.Update(s,Mode::Scripted,30130)==0);
    cfg.masterIntensity = cfg.hapticsIntensity = 1.15f;
    cfg.audioHapticsGain = 100;
    cfg.enableAudioHapticsSupplement = false;
    auto mix = Mix(cfg, Mode::Scripted, 1, 1, 1, 1, false);
    CHECK(mix.rain > 0 && mix.left == 0 && mix.right == 0);
    CHECK(Mix(cfg, Mode::Gameplay, 0, 1, 1, 1, false).rain == 0);
    cfg.enableAudioHapticsSupplement = true;
    mix = Mix(cfg, Mode::Gameplay, 0, 1, .2f, 1, false);
    CHECK(mix.left > mix.right && mix.left <= .70f && mix.right > 0 && mix.rain > 0);
    CHECK(Mix(cfg, Mode::Menu, 1, 1, 1, 1, false).rain == 0);
    CHECK(Mix(cfg, Mode::Gameplay, 0, 1, 1, 1, true).left == 0);
    cfg.enableRainHaptics = false;
    CHECK(Mix(cfg, Mode::Gameplay, 1, 0, 0, 1, false).rain == 0);
}
