#pragma once

// Synthetic levels and in-memory PCM only. No capture, render device or transport.
void TestImmersiveAudio() {
    using namespace bsi_ds;
    using enum GameEventType;
    g_currentSuite = "Continuous motor levels, menu, footsteps and bounded environmental audio";
    std::printf("[SUITE] %s\n", g_currentSuite.c_str());

    struct Stats {
        float left = 0, right = 0, peak = 0, jump = 0;
        bool gripsOnly = true;
    };
    auto inspect = [](const std::vector<float>& pcm) {
        Stats out;
        for (size_t i = 0; i < pcm.size(); i += 4) {
            out.gripsOnly &= pcm[i] == 0 && pcm[i + 1] == 0 &&
                             std::isfinite(pcm[i + 2]) && std::isfinite(pcm[i + 3]);
            out.left += std::fabs(pcm[i + 2]);
            out.right += std::fabs(pcm[i + 3]);
            for (size_t j = i + 2; j <= i + 3; ++j) {
                out.peak = std::max(out.peak, std::fabs(pcm[j]));
                out.jump = std::max(out.jump, std::fabs(pcm[j] - (i ? pcm[j - 4] : 0.0f)));
            }
        }
        return out;
    };
    auto render = [](DualSenseHapticSynth& synth, size_t ms) {
        std::vector<float> pcm(ms * 48 * 4);
        synth.Render4Ch(pcm.data(), ms * 48, 48000.0f);
        return pcm;
    };
    GameEvent motor{VanillaRumbleAmbient, 1000};
    motor.param1 = 1.0f;
    motor.param2 = 0.35f;
    {
        // Same samples as the direct synth, even when several submissions
        // precede a render callback. A hard reset wins over a pending fade.
        audio::RenderCommands pending;
        std::vector<GameEvent> scratch;
        scratch.reserve(GameEventQueue::kCapacity);
        ModConfig config;
        GameStateSnapshot player{};
        player.inGameplay = player.playerAlive = true;
        player.inMenu = false;
        player.weapon = WeaponCategory::Pistol;
        GameEvent fire{WeaponFired, 1000, player.weapon};
        GameEvent foot{Footstep, 1001};
        foot.param1 = 0.8f;
        DualSenseHapticSynth direct, buffered;
        direct.Reset();
        buffered.Reset();
        direct.UpdateContinuous(player, config.masterIntensity * config.hapticsIntensity, 1001);
        direct.TriggerEvent(fire, audio::EventIntensity(fire.type, config));
        direct.TriggerEvent(foot, audio::EventIntensity(foot.type, config));
        direct.SetEnvironment(0, 0, 0.15f);
        pending.Submit(player, {fire}, config, 1000, 0, 0, 0);
        pending.Submit(player, {foot}, config, 1001, 0, 0, 0.15f);
        pending.Apply(buffered, scratch);
        CHECK(scratch.size() == 2);
        CHECK(render(direct, 10) == render(buffered, 10));
        pending.Apply(buffered, scratch);
        CHECK(render(direct, 10) == render(buffered, 10));
        pending.Submit(player, {fire}, config, 1010, 0, 0, 0);
        pending.Silence(false);
        pending.Silence(true);
        pending.Apply(buffered, scratch);
        CHECK(inspect(render(buffered, 24)).peak == 0);
        pending.Submit({}, {{MenuNavigate, 1040}}, config, 1040, 0, 0, 0);
        pending.Apply(buffered, scratch);
        CHECK(inspect(render(buffered, 24)).peak > 0);
        pending.Submit(player, {motor}, config, 1100, 0, 0, 0);
        pending.Submit(player, {{AmbientStop, 1105}}, config, 1105, 0, 0, 0);
        pending.Apply(buffered, scratch);
        CHECK(scratch.size() == 1 && scratch.front().type == AmbientStop);
    }
    auto sustained = [&](size_t interval) {
        DualSenseHapticSynth synth;
        std::vector<float> pcm(320 * 48 * 4);
        for (size_t ms = 0; ms < 320; ms += interval) {
            motor.timestampMs = 1000 + ms;
            synth.TriggerEvent(motor, 1.0f);
            synth.Render4Ch(pcm.data() + ms * 48 * 4, interval * 48, 48000.f);
        }
        CHECK(synth.ActiveVoiceCount() == 0); // Never evict a weapon voice.
        synth.TriggerEvent({AmbientStop, 1320}, 0);
        const auto tail = inspect(render(synth, 96));
        CHECK(tail.peak > 0 && tail.peak <= 0.26f);
        CHECK(inspect(render(synth, 16)).peak == 0);
        return pcm;
    };
    const auto baseline = sustained(16);
    const auto stats = inspect(baseline);
    CHECK(stats.gripsOnly && stats.left > stats.right && stats.right > 0);
    CHECK(stats.peak > 0.1f && stats.peak <= 0.26f && stats.jump < 0.006f);
    // Holding a level must give identical samples regardless of callback rate.
    CHECK(sustained(8) == baseline);
    CHECK(sustained(32) == baseline);
    CHECK(sustained(64) == baseline);

    DualSenseHapticSynth single;
    single.TriggerEvent(motor, 1.0f);
    CHECK(inspect(render(single, 180)).peak > 0);
    CHECK(inspect(render(single, 24)).peak == 0); // A lost stop cannot leave motors active.
    single.TriggerEvent(motor, 1.0f);
    single.TriggerEvent({AmbientStop}, 0);
    CHECK(inspect(render(single, 32)).peak == 0); // Stop in the same batch cancels immediately.

    ModConfig cfg{};
    cfg.masterIntensity = cfg.hapticsIntensity = 1.0f;
    cfg.enableMenuHaptics = cfg.enableFootsteps = cfg.translateAmbientRumble = true;
    cfg.menuHapticsGain = 50;
    cfg.footstepGain = 25;
    cfg.ambientHapticsGain = 75;
    CHECK(audio::EventIntensity(MenuBack, cfg) == 0.5f);
    CHECK(audio::EventIntensity(Footstep, cfg) == 0.25f);
    CHECK(audio::EventIntensity(VanillaRumbleAmbient, cfg) == 0.75f);
    cfg.enableMenuHaptics = cfg.enableFootsteps = cfg.translateAmbientRumble = false;
    CHECK(audio::EventIntensity(MenuNavigate, cfg) == 0 && audio::EventIntensity(Footstep, cfg) == 0);
    CHECK(audio::EventIntensity(VanillaRumbleAmbient, cfg) == 0 && audio::EventIntensity(WeaponFired, cfg) == 1);

    auto cue = [&](GameEventType type, int side = 0, float strength = 1.0f) {
        DualSenseHapticSynth synth;
        GameEvent e{type, 2000};
        e.intParam = side;
        e.param1 = strength;
        synth.TriggerEvent(e, 1.0f);
        // The menu suspends combat layers, not the one-shot UI response.
        synth.UpdateContinuous({}, 1.0f, 2000);
        auto pcm = render(synth, 144);
        CHECK(inspect(render(synth, 16)).peak == 0);
        return pcm;
    };
    const auto nav = cue(MenuNavigate), confirm = cue(MenuConfirm), back = cue(MenuBack);
    CHECK(nav != confirm && confirm != back && nav != back);
    auto tail = [&](const std::vector<float>& pcm, int ms) {
        return inspect(std::vector<float>(pcm.begin() + ms * 48 * 4, pcm.end())).peak;
    };
    CHECK(tail(nav, 29) == 0 && tail(confirm, 45) == 0 && tail(back, 43) == 0);
    CHECK(inspect(nav).peak > .19f && inspect(confirm).peak > inspect(nav).peak);
    for (const auto* pcm : {&nav, &confirm, &back}) {
        const auto m = inspect(*pcm);
        CHECK(m.gripsOnly && m.left > 0 && m.right > 0 && m.peak < 0.27f && m.jump < 0.01f);
    }
    const auto left = inspect(cue(Footstep, 0)), right = inspect(cue(Footstep, 1));
    CHECK(left.left > 2 * left.right && right.right > 2 * right.left);
    CHECK(left.left == right.right && left.right == right.left && left.gripsOnly && right.gripsOnly);
    CHECK(inspect(cue(Footstep, 0, 0.5f)).peak < left.peak);
    CHECK(inspect(cue(Footstep, 0, 0)).peak == 0);
    cfg.interactionGain = 50;
    CHECK(audio::EventIntensity(Interaction, cfg) == .5f);
    cfg.enableInteractions = false;
    CHECK(audio::EventIntensity(Interaction, cfg) == 0);
    for (int i = 0; i < static_cast<int>(InteractionKind::Count); ++i) {
        const auto action = inspect(cue(Interaction, i));
        CHECK(action.gripsOnly && action.peak > .04f && action.peak < .27f && action.jump < .01f);
        if (i == static_cast<int>(InteractionKind::Salts)) CHECK(action.left > 2*action.right);
        if (i == static_cast<int>(InteractionKind::Ammo)) CHECK(action.right > 2*action.left);
    }
    CHECK(inspect(cue(Interaction, -1)).peak == 0);
    const auto walking = inspect(cue(Footstep, 0, FootstepAtSpeed(240).strength));
    const auto running = inspect(cue(Footstep, 0, FootstepAtSpeed(600).strength));
    CHECK(walking.gripsOnly && running.gripsOnly);
    // Perceptual range contract: normal walk has clear sole presence, sprint is substantially heavier without clipping.
    CHECK(walking.peak >= 0.06f && walking.peak <= 0.18f);
    CHECK(running.peak >= walking.peak * 1.35f && running.peak <= 0.30f);
    CHECK(walking.jump < 0.008f && running.jump < 0.012f);
    CHECK(walking.left > 2 * walking.right && running.left > 2 * running.right);
    std::printf("  Step PCM peaks at 240/600 UU/s: %.4f/%.4f\n", walking.peak, running.peak);

    DualSenseHapticSynth environment;
    environment.SetEnvironment(1, 0, 0);
    const auto bass = inspect(render(environment, 180));
    CHECK(bass.gripsOnly && bass.left > 0 && bass.right == 0 && bass.peak <= 0.18f);
    CHECK(inspect(render(environment, 24)).peak == 0);
    environment.SetEnvironment(0, 0, 1);
    const auto drops = inspect(render(environment, 180));
    CHECK(drops.gripsOnly && drops.left > 0 && drops.right > 0 && drops.left != drops.right);
    CHECK(drops.peak <= 0.12f && drops.jump < 0.005f);
    CHECK(inspect(render(environment, 24)).peak == 0);
    // Body, bass and rain can coincide. Check continuous rendering across
    // callbacks and verify the cap even if an analyzer over-reports energy.
    std::vector<float> pcm(48000 * 4);
    for (size_t i = 0; i < 100; ++i) {
        environment.SetEnvironment(3, 2, 1);
        environment.TriggerEvent(motor, 1.5f);
        environment.Render4Ch(pcm.data() + i * 480 * 4, 480, 48000.0f);
    }
    const auto combined = inspect(pcm);
    CHECK(combined.gripsOnly && combined.peak < 0.32f && combined.jump < 0.01f);
    environment.Reset();
    CHECK(inspect(render(environment, 32)).peak == 0);

    // Switching and firing within one worker tick must leave the new tail
    // intact, even when the event arrives one snapshot ahead of the weapon.
    for (bool eventFirst : {false, true}) {
        DualSenseHapticSynth switched, reference;
        GameStateSnapshot st{};
        st.inGameplay = st.playerAlive = true;
        st.inMenu = false;
        st.weapon = WeaponCategory::Pistol;
        st.weaponGeneration = 4;
        switched.UpdateContinuous(st, .68f, 5000);
        GameEvent first{WeaponFired, 5008, WeaponCategory::Shotgun};
        first.weaponGeneration = 5;
        if (eventFirst) {
            switched.TriggerEvent(first, .68f);
            switched.UpdateContinuous(st, .68f, 5008);
        }
        st.weapon = first.weapon;
        st.weaponGeneration = 5;
        switched.UpdateContinuous(st, .68f, 5016);
        if (!eventFirst) switched.TriggerEvent(first, .68f);
        reference.TriggerEvent(first, .68f);
        const auto actual = render(switched, 120);
        CHECK(actual == render(reference, 120));
        CHECK(tail(actual, 20) > .30f);
    }
    for (int delay : {0, 4, 10, 16}) {
        DualSenseHapticSynth transition;
        transition.TriggerEvent({WeaponFired, 1000, WeaponCategory::RPG}, .68f);
        render(transition, 8);
        transition.BeginSoftSilence();
        if (delay) render(transition, delay);
        transition.TriggerEvent({MenuNavigate, 1008u + delay}, .25f);
        auto menu = render(transition, 120);
        CHECK(inspect(menu).peak > .03f && tail(menu, 30) == 0.f);
        CHECK(!transition.ActiveVoiceCount());
    }

    // Rendering incidental texture must never advance the gunshot noise seed.
    // Compare samples, not just voice counts, for the same-ms deduplication rule.
    DualSenseHapticSynth clean;
    GameEvent shot{WeaponFired, 5000, WeaponCategory::Pistol};
    clean.TriggerEvent(shot, 0.85f);
    environment.TriggerEvent(shot, 0.85f);
    motor.timestampMs = 5000;
    environment.TriggerEvent(motor, 0.85f);
    CHECK(render(environment, 128) == render(clean, 128));
}
