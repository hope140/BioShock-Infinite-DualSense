#pragma once

// Regressions from the independent V1.1.0 audit. No endpoint, pad or game.
void TestTimeline() {
    using namespace bsi_ds;
    using enum GameEventType;
    g_currentSuite = "Event ownership, deadlines and final PCM arbitration";
    std::printf("[SUITE] %s\n", g_currentSuite.c_str());
    ModConfig cfg;
    auto s = MakeBaseGameplayState(1000);
    s.rawRightTrigger = 210;
    s.weapon = WeaponCategory::Pistol;
    s.weaponGeneration = 1;
    s.vigor = VigorCategory::ShockJockey;
    s.vigorGeneration = 1;
    s.vigorHasEnoughSalts = true;
    const auto caps = MakeBtCaps();
    GameEvent shot{WeaponFired, 1001, s.weapon};
    shot.weaponGeneration = 1;
    GameEvent motor{VanillaRumbleAmbient, 1000};
    motor.param1 = motor.param2 = 1;
    auto render = [&](int order) {
        audio::RenderCommands commands;
        DualSenseHapticSynth synth;
        synth.Reset();
        std::vector<GameEvent> scratch;
        if (order == 1) commands.Submit(s,{motor},cfg,1000,0,0,0);
        commands.Submit(s,{shot},cfg,1001,0,0,0);
        if (order == 2) {
            auto late = motor;
            late.timestampMs = 1002;
            commands.Submit(s,{late},cfg,1002,0,0,0);
        }
        commands.Apply(synth,scratch);
        std::vector<float> pcm(3840*4);
        synth.Render4Ch(pcm.data(),3840,48000);
        return pcm;
    };
    GameEventQueue saturated;
    std::vector<GameEvent> drained;
    for (size_t i=0; i<GameEventQueue::kCapacity; ++i) saturated.Push(shot);
    saturated.Push({AmbientStop,1002});
    saturated.Drain(drained);
    CHECK(drained.size()==GameEventQueue::kCapacity+1 && drained.back().type==AmbientStop);
    CHECK(!saturated.Dropped());
    const auto single = render(0);
    CHECK(render(1) == single);
    CHECK(render(2) == single);
    FeedbackEngine engine(cfg);
    ControllerOutputFrame f{};
    engine.Tick(s,{{VigorCast,1000,WeaponCategory::None,s.vigor}},1000,true,caps,f);
    s.vigor = VigorCategory::DevilsKiss;
    ++s.vigorGeneration;
    engine.Tick(s,{},1010,true,caps,f);
    CHECK(f.leftTrigger == BuildVigorTrigger(s,cfg,false));
    s.timestampMs = 1301;
    engine.Tick(s,{shot},1301,true,caps,f);
    CHECK(!f.hasHapticPulse && f.rightTrigger.mode != TriggerEffectMode::Vibration);
    for (bool ride : {false,true}) {
        DualSenseHapticSynth synth;
        synth.Reset();
        s.onSkyline = ride;
        s.horizontalSpeedUu = 700;
        s.vigorHolding = !ride;
        synth.BeginSoftSilence(); // first active control after a mode transition
        synth.UpdateContinuous(s,.68f,1400);
        std::array<float,480*4> pcm{};
        CHECK(synth.Render4Ch(pcm.data(),480,48000) > .001f);
        for (int i=0;i<45;++i) synth.Render4Ch(pcm.data(),480,48000);
        CHECK(synth.Render4Ch(pcm.data(),480,48000) < 1e-5f);
    }
    // Cross-batch arbitration with real capture stamps. Never delay a
    // dedicated shot to wait for an anonymous motor.
    EventTimeline timeline;
    s = MakeBaseGameplayState();
    s.worldEpoch = 3;
    s.playerGeneration = 5;
    s.vigorGeneration = 2;
    s.weaponGeneration = 1;
    std::vector<GameEvent> batch;
    auto run = [&](uint64_t now, std::initializer_list<GameEvent> input) {
        batch = input;
        timeline.Resolve(batch,s,now);
        return batch.size();
    };
    CHECK(run(1000,{motor}) == 0);
    CHECK(run(1001,{shot}) == 1 && batch[0].type == WeaponFired);
    CHECK(run(1010,{}) == 0);
    CHECK(run(1011,{motor}) == 0 && run(1020,{}) == 0);
    motor.timestampMs = 1500;
    CHECK(run(1500,{motor}) == 0);
    CHECK(run(1501,{{AmbientStop,1501}}) == 1 && batch[0].type == AmbientStop);
    CHECK(run(1510,{}) == 0);
    motor.timestampMs = 1600;
    CHECK(run(1600,{motor}) == 0 && run(1608,{}) == 1);
    CHECK(run(1820,{{AmbientStop,1000}}) == 1);
    shot.timestampMs = 1900;
    shot.worldEpoch = 2;
    CHECK(run(1900,{shot}) == 0);
    shot.worldEpoch = 3;
    shot.playerGeneration = 6;
    CHECK(run(1900,{shot}) == 0);
    shot.playerGeneration = 5;
    auto other = shot;
    shot.sequence = 2;
    other.sequence = 1;
    CHECK(run(1900,{shot,other}) == 2 && batch[0].sequence == 1);
    for (auto kind : {DamageTaken,SkylineDetach}) {
        timeline.Reset();
        GameEvent fallback{kind,2000};
        fallback.inferred = true;
        CHECK(run(2000,{fallback}) == 0 && run(2005,{{kind,2005}}) == 1);
        CHECK(run(2020,{}) == 0);
        fallback.timestampMs = 2030;
        CHECK(run(2030,{fallback}) == 0 && run(2050,{}) == 0);
        fallback.timestampMs = 2200;
        CHECK(run(2200,{fallback}) == 0 && run(2216,{}) == 1);
    }
    GameEvent old{VigorCast,2300,WeaponCategory::None,VigorCategory::ReturnToSender};
    old.vigorGeneration = 1;
    CHECK(run(2300,{old}) == 0);
    old.vigorGeneration = 2;
    auto release = old;
    release.type = VigorShieldRelease;
    release.timestampMs = 2306;
    CHECK(run(2300,{old}) == 0 && run(2306,{release}) == 1);
    CHECK(run(2320,{}) == 0);
    GameEvent end{VigorChargeEnd,2322};
    end.vigorGeneration = 2;
    CHECK(run(2322,{end}) == 0 && run(2340,{}) == 0); // already released
    end.timestampMs = 2370;
    CHECK(run(2370,{end}) == 0 && run(2387,{}) == 1); // real cancel
    GameEvent hit{MeleeHit,2400};
    hit.action = 101;
    GameEvent exec{MeleeExecution,2401};
    exec.action = hit.action;
    CHECK(run(2400,{hit}) == 0 && run(2401,{exec}) == 1);
    CHECK(run(2410,{}) == 0);
    batch = {hit,exec};
    CHECK(NormalizeEventBatchForAudio(batch) == 1 && batch[0].type == MeleeExecution);
    ++hit.action;
    batch = {hit,exec};
    CHECK(NormalizeEventBatchForAudio(batch) == 0 && batch.size() == 2);
    s.isFalling = true;
    GameEvent contact{GroundLanding,2500};
    contact.param1 = .18f;
    contact.param2 = 200;
    CHECK(run(2500,{contact}) == 0);
    s.timestampMs = 2510;
    s.isFalling = false;
    s.verticalSpeedUu = -1200;
    CHECK(run(2510,{}) == 1 && std::abs(batch[0].param1-920.f/1100.f) < .001f);
    CHECK(run(2530,{}) == 0);
    const auto descent = (920.f/1100.f);
    contact.timestampMs = s.timestampMs = 2540;
    contact.param1 = descent;
    contact.param2 = 1200;
    CHECK(run(2540,{contact}) == 1 && std::abs(batch[0].param1-descent) < .001f);
    // Both hands replaced in one view. Only the two current edges survive.
    auto nextShot = shot;
    nextShot.weaponGeneration = ++s.weaponGeneration;
    auto nextCast = old;
    nextCast.vigor = VigorCategory::ShockJockey;
    nextCast.vigorGeneration = ++s.vigorGeneration;
    nextShot.timestampMs = nextCast.timestampMs = old.timestampMs = shot.timestampMs = 2550;
    CHECK(run(2550,{shot,nextShot,old,nextCast}) == 2);
    CHECK(batch.size()==2 && (batch[0].weaponGeneration == s.weaponGeneration ||
                               batch[1].weaponGeneration == s.weaponGeneration));
    CHECK(batch.size()==2 && (batch[0].vigorGeneration == s.vigorGeneration ||
                               batch[1].vigorGeneration == s.vigorGeneration));
    shot = nextShot;
    motor.timestampMs = 2600;
    CHECK(run(2600,{motor}) == 0);
    ++s.worldEpoch;
    CHECK(run(2609,{}) == 0);
    audio::RenderCommands late;
    DualSenseHapticSynth silent;
    silent.Reset();
    shot.timestampMs = 2700;
    shot.worldEpoch = s.worldEpoch;
    late.Submit(s,{shot},cfg,2700,0,0,0);
    late.Apply(silent,batch,2900);
    std::array<float,480*4> output{};
    CHECK(!silent.Render4Ch(output.data(),480,48000));
}

void TestSceneTimeline() {
    using namespace bsi_ds;
    using namespace bsi_ds::scene;
    using immersion::Mode;
    g_currentSuite = "Object lifetime, instance ordering and scene control";
    Tracker w;
    Batch batch;
    View camera{0,0,0,0,true};
    auto state = MakeBaseGameplayState();
    state.worldEpoch = 2;
    auto go = [&](uint64_t now, std::initializer_list<Signal> input, Mode mode = Mode::Gameplay) {
        batch.Clear();
        for (auto s : input) {
            s.ms = now;
            batch.Push(s);
        }
        return w.Update(batch,camera,state,mode,now,1);
    };
    const Signal position{Kind::Position,1,0,0,0,0,15};
    auto glass = Posted(1035816334u,1,91);
    const auto level = go(1000,{position,glass}).impactLeft;
    w.Reset();
    CHECK(level > 0 && go(1001,{{Kind::StopObject,1},position,glass}).impactLeft == level);
    w.Reset();
    CHECK(!go(1002,{position,{Kind::StopObject,1},glass}).impactLeft);
    w.Reset();
    CHECK(go(1003,{position,{Kind::Position,56},{Kind::Position,90},{Kind::Position,145},
                   {Kind::Position,234},glass}).impactLeft == level);
    CHECK(!w.Evictions());
    w.Reset();
    auto lift = Posted(machines[0].play,1,200);
    lift.world = 1;
    CHECK(!go(1004,{lift}).machine);
    lift.world = 2;
    CHECK(go(1005,{lift}).machine > 0);
    for (unsigned t=1100;t<=2000;t+=100) go(t,{});
    CHECK(!go(2001,{}).machine);
    CHECK(go(2010,{position}).machine > 0);
    w.Reset();
    state.paused = false;
    state.onSkyline = true;
    state.horizontalSpeedUu = 600;
    const auto travel = Posted(3951177568u,17,7);
    const auto accel = Posted(962897295u,17,8);
    const Signal throttle{Kind::Throttle,17,0,0,1};
    const auto cruise = go(3000,{travel}).rail;
    w.Reset();
    CHECK(go(3001,{travel,throttle}).rail > cruise);
    w.Reset();
    const auto entering = go(3002,{accel,travel}).rail;
    w.Reset();
    CHECK(entering > cruise && entering == go(3003,{travel,accel}).rail);
    w.Reset();
    const auto wind = go(3100,{{Kind::WindIntensity,1,0,0,1},{Kind::WindVolume,1,0,0,1}});
    CHECK(wind.windLeft > 0 && go(3110,{{Kind::WindIntensity,2,0,0,.2f}}).windLeft == wind.windLeft);
    w.Reset();
    go(3200,{Posted(1462399051u,globalObject,25)});
    go(3400,{Posted(1428200943u,globalObject,26)});
    CHECK(w.StructureCue().kind != Kind::Docked);
    w.Reset();
    Signal head{Kind::Head};
    head.target = 7;
    const auto a = go(3500,{head});
    head.target = 8;
    CHECK(go(3520,{head}).cueRight == a.cueRight);
    head.kind = Kind::HeadKill;
    go(3600,{head});
    head.kind = Kind::Kill;
    CHECK(go(3700,{head}).cueHz == 83);
    head.target = 9;
    CHECK(go(3710,{head}).cueHz == 85);
}
