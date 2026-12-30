#pragma once

void TestFeelMix() {
    using enum GameEventType;
    g_currentSuite = "Per-grip sustained load, overload, fresh edges and precision";
    ModConfig cfg;
    const float gain = cfg.masterIntensity*cfg.hapticsIntensity;
    float error = 0;
    for (int i=0;i<=65536;++i) {
        const float angle = i*(6.28318530718f/65536);
        error = std::max(error,std::abs(audio::Carrier(angle)-std::sin(angle)));
    }
    CHECK(error < .000001f);

    // Meter time is based on frames. Vary sample rates, block sizes and the
    // duration of silence without using a wall-clock sleep.
    for (unsigned rate : {44100u,48000u,96000u}) {
        audio::Sustain meter;
        meter.Configure(float(rate));
        auto advance = [&](float x,unsigned ms) {
            float level = 0;
            for (unsigned n=0;n<ms*(rate/100)/10;++n) level = meter.Advance(x);
            return level;
        };
        CHECK(advance(.06f,1000) == 1.f);
        CHECK(advance(.06f,5000) < .85f);
        CHECK(advance(.06f,14000) == 0.f);
        meter.Silence(rate*11);
        CHECK(advance(.06f,100) == 1.f);
    }
    std::array<float,480*4> pcm{};
    auto render = [&](DualSenseHapticSynth& synth) { return synth.Render4Ch(pcm.data(),480,48000); };
    auto energy = [&](int ch) {
        double sum = 0;
        for (size_t i=ch;i<pcm.size();i+=4) sum += pcm[i]*pcm[i];
        return sum;
    };
    DualSenseHapticSynth synth;
    auto state = MakeBaseGameplayState();
    state.vigorHolding = true;
    state.vigorHoldSeconds = 1.5f;
    float late = 0;
    for (unsigned i=0;i<2050;++i) {
        synth.UpdateContinuous(state,gain,1000+i*10);
        const auto peak = render(synth);
        if (i>=2000) late = std::max(late,peak);
    }
    CHECK(late == 0);
    state.scene.windRight = .6f;
    synth.UpdateContinuous(state,gain,21500);
    CHECK(render(synth) > .01f && energy(3)>energy(2));
    synth.TriggerEvent({ShieldBreak,21510},gain);
    CHECK(render(synth) > .8f);
    synth.Reset();
    CHECK(render(synth)==0);

    // A brake change on a settled rail restores short detail. Repeated
    // control reports at the same level do not keep the carrier awake.
    state = MakeBaseGameplayState();
    state.onSkyline = true;
    state.horizontalSpeedUu = 720;
    auto ride = [&](unsigned count,float brake) {
        float peak = 0;
        state.skylineInputY = brake;
        for (unsigned i=0;i<count;++i) {
            state.timestampMs+=10;
            synth.UpdateContinuous(state,gain,state.timestampMs);
            peak = std::max(peak,render(synth));
        }
        return peak;
    };
    ride(2000,0);
    CHECK(ride(40,0)<.04f);
    CHECK(ride(10,-.9f)>.10f);
    ride(80,-.9f);
    CHECK(ride(50,-.91f)<.05f);
    state.horizontalSpeedUu=0;
    state.verticalSpeedUu=-720;
    CHECK(state.RailSpeed()==720);
    state.onSkyline=false;
    CHECK(state.RailSpeed()==0);
    state.onSkyline=true;
    state.verticalSpeedUu=NAN;
    CHECK(state.RailSpeed()==0);
    synth.Reset();
    CHECK(render(synth)==0);
    state.horizontalSpeedUu = INFINITY;
    state.vigorHoldSeconds = NAN;
    state.vigorHolding = true;
    state.scene.machine = NAN;
    state.scene.windRight = INFINITY;
    synth.UpdateContinuous(state,gain,29000);
    GameEvent invalid{DamageTaken,29000};
    invalid.param1 = NAN;
    synth.TriggerEvent(invalid,gain);
    CHECK(!render(synth) && !synth.ActiveVoiceCount());
    pcm.fill(1);
    CHECK(!synth.Render4Ch(pcm.data(),480,NAN));
    CHECK(std::all_of(pcm.begin(),pcm.end(),[](float x){return x==0;}));

    // Direction comes from the current listener. A global source or a
    // platform underneath the player cannot fabricate a left/right lead.
    auto direction = [&](float y, int yaw, uint32_t object = 7) {
        scene::Tracker world;
        scene::Batch batch;
        batch.Push({scene::Kind::Position,object,0,1000,y,0,0});
        auto start = scene::Posted(scene::machines[0].play,object,77);
        start.ms = 1000;
        batch.Push(start);
        auto s = MakeBaseGameplayState();
        s.scene = world.Update(batch,{0,0,0,yaw,true},s,immersion::Mode::Gameplay,1000,.34f);
        synth.Reset();
        synth.UpdateContinuous(s,gain,1000);
        render(synth);
        return std::pair{energy(2),energy(3)};
    };
    const auto side = direction(400,0);
    CHECK(side.second>side.first*2);
    const auto reverse = direction(400,32768);
    CHECK(std::abs(side.first-reverse.second)<1e-6 && std::abs(side.second-reverse.first)<1e-6);
    const auto under = direction(0,0);
    CHECK(under.first>0 && under.first==under.second);
    const auto unknown = direction(-800,0,scene::globalObject);
    CHECK(unknown.first==unknown.second && unknown.first>0);
    // Combat result routing must also work in an additional scene slot.
    {
        scene::Tracker world;
        scene::Batch batch;
        batch.Push({scene::Kind::Collapse,2,4,1000});
        batch.Push({scene::Kind::Head,0,0,1000});
        auto s = MakeBaseGameplayState();
        auto texture = world.Update(batch,{},s,immersion::Mode::Gameplay,1000,.34f);
        CHECK(!texture.cueResult && texture.additional[0].result && texture.additional[0].right>0);
    }
    // A low-priority pulse cannot steal a full bank of critical accents.
    synth.Reset();
    HapticSynthVoice voice{};
    voice.leftGain = .005f;
    voice.bus = HapticBus::Critical;
    for (int i=0;i<DualSenseHapticSynth::kMaxVoices;++i) synth.AddVoice(voice);
    voice.bus = HapticBus::Mechanical;
    voice.rightGain = 1;
    synth.AddVoice(voice);
    CHECK(synth.ActiveVoiceCount()==DualSenseHapticSynth::kMaxVoices);
    CHECK(render(synth)>0 && energy(3)==0);
    for (int i=0;i<20;++i) render(synth);
    CHECK(synth.ActiveVoiceCount()==0 && !render(synth));

    // Changing WASAPI buffer boundaries must not move or duplicate an edge.
    auto split = [&](unsigned size) {
        DualSenseHapticSynth test;
        auto s = MakeBaseGameplayState();
        s.onSkyline = true;
        s.horizontalSpeedUu = 740;
        std::vector<float> result(4800*4);
        test.UpdateContinuous(s,gain,1000);
        test.SetEnvironment(.35f,.10f,.4f);
        test.TriggerEvent({WeaponFired,1000,WeaponCategory::Shotgun},gain);
        for (unsigned i=0;i<4800;i+=size)
            test.Render4Ch(result.data()+i*4,std::min(size,4800-i),48000);
        return result;
    };
    CHECK(split(37) == split(4800));
    CHECK(split(128) == split(480));

    // The motor fast path is identical to the full mixer at unity, including
    // a change of direction and decay all the way to digital silence.
    audio::ImmersiveSynth fast, full;
    fast.SetAmbient(.82f,.31f);
    full.SetAmbient(.82f,.31f);
    CHECK(fast.MotorsOnly());
    bool identical = true;
    for (int i=0;i<14000;++i) {
        if (i==1000) { fast.SetAmbient(.1f,.8f); full.SetAmbient(.1f,.8f); }
        if (i==3500) { fast.SetAmbient(0,0); full.SetAmbient(0,0); }
        audio::ImmersiveSynth::Background x{},y{};
        float tl=0,tr=0,ml=0,mr=0;
        fast.MixMotors(1.f/48000,x);
        full.MixSplit(1.f/48000,tl,tr,ml,mr,0,0,0,0,y);
        identical &= x.left==y.left && x.right==y.right && x.restoreL==y.restoreL &&
                     x.restoreR==y.restoreR && !tl && !tr && !ml && !mr && fast.Busy()==full.Busy();
    }
    CHECK(identical && !fast.Busy());
    fast.SetEnvironment(0,0,.3f);
    CHECK(!fast.MotorsOnly());

    // Under continuous load, a real weather change still registers. It must
    // never retrigger an unrelated held source on the opposite grip.
    state = MakeBaseGameplayState();
    synth.Reset();
    state.scene.windLeft = state.scene.windRight = .5f;
    for (int i=0;i<2100;++i) {
        synth.UpdateContinuous(state,gain,1000+i*10);
        render(synth);
    }
    CHECK(energy(2)==0 && energy(3)==0);
    state.scene.windRight = .9f;
    synth.UpdateContinuous(state,gain,22000);
    CHECK(render(synth)>.01f && energy(2)==0 && energy(3)>0);

    // Several writers can be publishing the last sample of a dirty page
    // at the same time as the consumer clears its marker.
    scene::Mailbox inbox;
    scene::Batch pending;
    std::atomic<unsigned> finished{0};
    auto writer = [&](unsigned offset) {
        for (unsigned n=0;n<15000;++n)
            inbox.Push({scene::Kind::Position,1+offset+n%24,0,1000+n,float(n)});
        ++finished;
    };
    std::array<unsigned,72> latest{};
    unsigned lost=0;
    auto drain = [&] {
        inbox.Drain(pending);
        lost+=pending.missedValues;
        for (size_t i=0;i<pending.valueCount;++i) {
            const auto& v=pending.values[i];
            if (v.object && v.object<=latest.size())
                latest[v.object-1]=std::max(latest[v.object-1],unsigned(v.x));
        }
    };
    std::thread a(writer,0), b(writer,24), c(writer,48);
    while (finished.load()!=3) { drain(); std::this_thread::yield(); }
    a.join(); b.join(); c.join();
    drain();
    CHECK(!lost);
    for (size_t i=0;i<latest.size();++i) CHECK(latest[i]==14976+i%24);

    // Interleave both lanes across sequence wrap, a sparse ticket range,
    // a delayed unregister, and a duplicate ticket. In all cases the
    // surviving impact must use the new position after object retirement.
    for (unsigned pattern=0; pattern<5; ++pattern) {
        scene::Tracker world;
        pending.Clear();
        const uint32_t first = pattern==0 ? UINT32_MAX-30 : 100;
        for (unsigned i=1;i<=100;++i) {
            scene::Signal position{scene::Kind::Position,i,0,3000,0,0,20};
            position.sequence = first+i*(pattern==1 ? 10 : 1);
            if (pattern==2 && i==20) position.sequence = first+19;
            pending.Push(position);
        }
        scene::Signal stop{scene::Kind::StopObject,7};
        stop.ms=pattern==3 ? 2999 : 3000;
        stop.sequence=pattern>=3 ? first+101 : first;
        pending.Push(stop);
        scene::Signal hit{scene::Kind::Glass,7,22,3001};
        hit.sequence=first+(pattern==1 ? 1010 : 102);
        pending.Push(hit);
        const auto texture = world.Update(pending,{0,0,0,0,true},MakeBaseGameplayState(3001),
                                          immersion::Mode::Gameplay,3001,.34f);
        CHECK((texture.impactLeft>0)==(pattern!=4));
    }
}

void TestSustainedControls() {
    using enum GameEventType;
    g_currentSuite = "Long holds, automatic recoil, pulse-only fallback";
    ModConfig cfg{};
    auto s = MakeBaseGameplayState();
    for (auto cat : {VigorCategory::ShockJockey,VigorCategory::Possession,VigorCategory::MurderOfCrows}) {
        s.vigor = cat;
        s.vigorHolding = true;
        int previous=8;
        for (float t : {1.3f,2.2f,3.7f}) {
            s.vigorHoldSeconds=t;
            auto cmd=BuildVigorTrigger(s,cfg);
            CHECK(cmd.mode==TriggerEffectMode::Vibration && cmd.params[1]<=previous);
            previous=cmd.params[1];
        }
        s.vigorHoldSeconds=5.3f;
        CHECK(BuildVigorTrigger(s,cfg).mode==TriggerEffectMode::Feedback);
        CHECK(BuildVigorTrigger(s,cfg,true).mode==TriggerEffectMode::Vibration);
        s.vigorHasEnoughSalts=false;
        CHECK(BuildVigorTrigger(s,cfg).mode==TriggerEffectMode::Off);
        s.vigorHasEnoughSalts=true;
    }
    cfg.maxTriggerForce=1;
    s.vigor=VigorCategory::OldManWinter;
    auto ice=BuildVigorTrigger(s,cfg);
    CHECK(*std::max_element(ice.params.begin(),ice.params.end())==1);
    cfg=ModConfig{};
    auto caps = MakeBtCaps();
    FeedbackEngine engine(cfg);
    s=MakeBaseGameplayState();
    s.weapon=WeaponCategory::MachineGun;
    s.rawRightTrigger=220;
    ControllerOutputFrame frame{};
    int first=0,last=0,rate=0;
    for (unsigned i=0;i<70;++i) {
        const uint64_t t=1000+i*80;
        engine.Tick(s,{{WeaponFired,t,s.weapon}},t,true,caps,frame);
        if (i==3) { first=frame.rightTrigger.params[1]; rate=frame.rightTrigger.params[2]; }
        last=frame.rightTrigger.params[1];
    }
    CHECK(last>0 && last<first && frame.rightTrigger.params[2]==rate);
    s.rawRightTrigger=0;
    engine.Tick(s,{},6600,true,caps,frame);
    CHECK(frame.rightTrigger.mode!=TriggerEffectMode::Vibration);
    s.rawRightTrigger=220;
    engine.Tick(s,{{WeaponFired,6800,s.weapon}},6800,true,caps,frame);
    CHECK(frame.rightTrigger.params[1]==first);

    for (bool audio : {false,true}) {
        caps.usesDirectAudioHaptics=audio;
        for (bool rail : {true,false}) {
            engine.ResetState();
            s=MakeBaseGameplayState();
            s.onSkyline=rail;
            s.horizontalSpeedUu=760;
            s.vigorHolding=!rail;
            s.vigorHoldSeconds=1.2f;
            unsigned pulses=0;
            for (unsigned i=0;i<400;++i) {
                engine.Tick(s,{},1000+10*i,false,caps,frame);
                if (frame.hasHapticPulse) {
                    ++pulses;
                    CHECK(!frame.haptic.useHdPreset && frame.haptic.durationMs<=55);
                }
            }
            CHECK(pulses==(audio ? 0u : 1u));
            if (rail) {
                s.skylineInputY=-1;
                engine.Tick(s,{},5010,false,caps,frame);
                CHECK(frame.hasHapticPulse==!audio);
            }
        }
        engine.ResetState();
        s=MakeBaseGameplayState();
        int early=0,late=0;
        for (unsigned i=0;i<420;++i) {
            uint64_t t=1000+10*i;
            GameEvent motor{VanillaRumbleAmbient,t};
            motor.param1=motor.param2=.90f;
            engine.Tick(s,{motor},t,false,caps,frame);
            if (frame.hasHapticPulse) {
                if (i<50) ++early;
                if (i>300) ++late;
            }
        }
        CHECK((early>0)==!audio && early<=7 && !late);
        GameEvent change{VanillaRumbleAmbient,5300};
        change.param1=.45f;
        engine.Tick(s,{change},5300,false,caps,frame);
        CHECK(frame.hasHapticPulse==!audio);
    }
}
