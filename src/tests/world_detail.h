#pragma once

void TestWorldDetail() {
    using namespace scene;
    using immersion::Mode;
    using enum GameEventType;
    g_currentSuite="Main/DLC scene evidence, pressure, surface resonance and no ghost effects";
    std::printf("[SUITE] %s\n",g_currentSuite.c_str());
    CHECK(AttachedRain("NurseryDrizzle_par")>0 && AttachedRain("ColumbiaRain_par")>0);
    CHECK(!AttachedRain("MailRain_par") && !AttachedRain("BloodDrip_par"));
    CHECK(ParticleKind("DLCC_Mirror_Shatter_Glass_par")==Kind::Glass);
    CHECK(ParticleKind("RockSplash_par")==Kind::Water);
    CHECK(ParticleKind("CitizenSplash_running_loop_par")==Kind::None);
    CHECK(ParticleKind("BuildingCollapseDust_PAR")==Kind::Collapse);
    CHECK(ParticleKind("ExplosionsInSky_par")==Kind::None);
    CHECK(ParticleKind("Beam_ExplosionWarning_PAR")==Kind::None);
    CHECK(ParticleKind("DLCC_UnderwaterExplosion_par")==Kind::Blast);
    CHECK(WaveKind("LightningRumble")==Kind::Lightning);
    CHECK(Posted(2903486338u,42,34).kind==Kind::Blast);
    CHECK(Posted(33122608u,42,34).kind==Kind::Collapse);
    CHECK(Posted(3102835621u,42,34).kind==Kind::None); // ambiguous music/structure
    using M=SurfaceMaterial;
    const char* names[]={"Ceramic","Brick_Grey","Brick_Red","Wood_Hollow","Metal_Hollow"};
    const M mats[]={M::Ceramic,M::Brick,M::Brick,M::HollowWood,M::HollowMetal};
    auto audio=[](GameEvent e) {
        DualSenseHapticSynth synth;
        synth.Reset();
        std::vector<float> pcm(12000*4);
        synth.TriggerEvent(e,.7f);
        synth.Render4Ch(pcm.data(),12000,48000);
        bool valid=true;
        double power=0;
        for (size_t i=0;i<pcm.size();i+=4) {
            valid &= !pcm[i] && !pcm[i+1] && std::isfinite(pcm[i+2]) && std::isfinite(pcm[i+3]) &&
                     std::abs(pcm[i+2])<=.951f && std::abs(pcm[i+3])<=.951f;
            power+=std::abs(pcm[i+2])+std::abs(pcm[i+3]);
        }
        CHECK(valid && power>0);
        return pcm;
    };
    for (unsigned i=0;i<std::size(names);++i) {
        CHECK(ClassifySurfaceMaterial(names[i])==mats[i]);
        CHECK(std::strcmp(SurfaceMaterialName(mats[i]),"Default"));
        for (auto t:{Footstep,GroundLanding}) {
            GameEvent e{t,1000};
            e.param1=.6f;
            e.surface=mats[i];
            const auto actual=audio(e);
            e.surface=i==3 ? M::Wood : i==4 ? M::Metal : M::Stone;
            CHECK(audio(e)!=actual);
        }
    }
    Tracker tracker;
    Batch batch;
    auto state=MakeBaseGameplayState(1000);
    View camera{0,0,0,0,true};
    std::vector<GameEvent> actions;
    auto frame=[&](uint64_t ms,std::initializer_list<Signal> signals,Mode mode=Mode::Gameplay) {
        batch.Clear();
        state.timestampMs=ms;
        for (auto s:signals) { if (!s.ms) s.ms=ms; batch.Push(s); }
        return tracker.Update(batch,camera,state,mode,ms,.525f,false,&actions);
    };
    state.weather={1000,1,0,1,1};
    CHECK(!frame(1000,{}).windLeft);
    state.weather.observed=1100;
    const auto breeze=frame(1100,{});
    CHECK(breeze.windRight>breeze.windLeft && breeze.windLeft>0);
    camera.yaw=32768;
    CHECK(frame(1120,{}).windLeft>breeze.windLeft);
    CHECK(!frame(1130,{{Kind::WindBlock,7,0,0,1}}).windLeft);
    CHECK(!frame(1140,{{Kind::WindIntensity,7,0,0,1},{Kind::WindVolume,7,0,0,1}}).windRight);
    tracker.Reset();
    CHECK(!frame(1280,{}).windLeft);
    state.weather={};
    camera.yaw=0;
    Signal glass{Kind::Glass}; glass.y=110; glass.origin=Origin::Particle;
    CHECK(frame(1300,{glass}).impactHz==205);
    CHECK(!frame(1310,{Posted(2446119241u,8,5)}).cueHz);
    tracker.Reset();
    Signal burst{Kind::Blast};
    burst.origin=Origin::Particle;
    burst.y=170;
    const auto hit=frame(1500,{burst});
    CHECK(hit.impactHz==42 && hit.impactRight>hit.impactLeft);
    CHECK(frame(1510,{burst}).impactRight<hit.impactRight);
    CHECK(!frame(1520,{},Mode::Silent).impactRight);
    burst.y=4500;
    CHECK(!frame(1530,{burst}).impactRight);
    burst.y=NAN;
    CHECK(!frame(1540,{burst}).impactRight);
    burst.y=-320;
    GameEvent damage{DamageTaken,694625};
    damage.damageKind=DamageKind::Explosion;
    damage.dirX=-.57f; damage.dirY=.82f; damage.param1=.55f;
    actions={damage};
    const auto first=frame(694625,{burst,Posted(3677572263u,2,10)});
    CHECK(!first.impactLeft && !first.cueLeft);
    CHECK(actions[0].param3>0 && audio(actions[0])!=audio(damage));
    actions.clear();
    CHECK(!frame(694660,{burst}).impactLeft);
    burst.y=310;
    CHECK(frame(694685,{burst}).impactRight>0);
    damage.timestampMs=695797;
    damage.dirX=-.32f; damage.dirY=.95f;
    actions={damage};
    frame(695797,{});
    CHECK(actions[0].param3>0 && tracker.Stats().localBlast==2);
    actions.clear();
    burst.y=-320;
    CHECK(frame(695920,{burst}).impactLeft>0);
    damage.timestampMs=695935;
    actions={damage};
    CHECK(!frame(695935,{}).impactLeft && !actions[0].param3);
    actions.clear();
    burst.kind=Kind::Collapse;
    const auto rubble=frame(696100,{burst});
    CHECK(rubble.cueLeft>rubble.cueRight && rubble.cueHz==38);
    state.nativeSampleAt=696130;
    state.nativeSegmentMs=4250;
    const auto longScene=frame(696130,{},Mode::Scripted);
    CHECK(longScene.nativePitch<0);
    CHECK(!frame(696180,{},Mode::Scripted).nativePitch);
    state.nativeSampleAt=696200;
    state.nativeSegmentMs=50;
    CHECK(frame(696200,{},Mode::Scripted).nativePitch>0);
    auto bed=[](float pitch,bool motor) {
        DualSenseHapticSynth synth;
        synth.Reset();
        GameStateSnapshot s{};
        s.scene.nativePitch=pitch;
        synth.UpdateContinuous(s,1,1000);
        if (motor) {
            GameEvent m{VanillaRumbleAmbient,1000};
            m.param1=m.param2=.75f;
            synth.TriggerEvent(m,1.f);
        }
        std::vector<float> pcm(2400*4);
        synth.Render4Ch(pcm.data(),2400,48000);
        return pcm;
    };
    CHECK(bed(15,false)==std::vector<float>(2400*4));
    CHECK(bed(15,true)!=bed(0,true));
}

void TestRenderAccounting() {
    using enum GameEventType;
    using namespace audio;
    g_currentSuite="Final audio admission, event class latency and adaptive padding";
    std::printf("[SUITE] %s\n",g_currentSuite.c_str());
    RenderAhead ahead(1056,480,48000);
    CHECK(ahead.Target()==816 && ahead.Request(576)==240);
    CHECK(ahead.Request(336)==480);
    CHECK(ahead.Request(0)==1056 && ahead.Target()==1056);
    CHECK(ahead.Request(336)==720);
    for (unsigned rate:{44100u,48000u,96000u}) for (unsigned period:{0u,48u,120u,240u,480u,960u,1200u}) {
        RenderAhead a(1056,period,rate);
        CHECK(a.Target()<=1056 && a.Target()>=std::min(1056u,period));
        for (unsigned pad=1;pad<=1056;pad+=27)
            CHECK(a.Request(pad)+pad<=1056);
    }
    AudioBatchLatency timing;
    auto state=MakeBaseGameplayState(1050);
    RenderCommands command;
    DualSenseHapticSynth synth;
    synth.Reset();
    ModConfig cfg{};
    std::vector<GameEvent> scratch;
    GameEvent pickup{Interaction,1000}; pickup.intParam=int(InteractionKind::Ammo);
    GameEvent shot{WeaponFired,1046,WeaponCategory::Pistol};
    command.Submit(state,{pickup},cfg,1040,0,0,0);
    command.Submit(state,{shot,{Footstep,1044}},cfg,1048,0,0,0);
    auto b=timing.Take();
    command.Apply(synth,scratch,1049,&b);
    timing.Commit(b,1050,true);
    const auto& r=timing.Report().routes;
    CHECK(r[unsigned(Route::Fire)].total.p95Us==4000);
    CHECK(r[unsigned(Route::Step)].total.p95Us==6000);
    CHECK(r[unsigned(Route::Interaction)].total.p95Us==50000);
    CHECK(r[unsigned(Route::Interaction)].before.p95Us==40000);
    CHECK(r[unsigned(Route::Interaction)].render.p95Us==10000);
    CHECK(timing.Summary().p95Us==50000);
    state.scene.caughtItem=true;
    pickup.timestampMs=1098;
    command.Submit(state,{pickup},cfg,1100,0,0,0);
    b=timing.Take();
    command.Apply(synth,scratch,1100,&b);
    CHECK(!b.firstMs);
    timing.Commit(b,1101,true);
    CHECK(r[unsigned(Route::Interaction)].total.count==1);
    b=timing.Take();
    b.Observe({MenuConfirm,1100},1102);
    b.Observe({WeaponFired,1105},1107);
    timing.Commit(b,1108,true);
    CHECK(r[unsigned(Route::Menu)].total.lastUs==8000 && r[unsigned(Route::Fire)].total.lastUs==3000);
    auto cancelled=timing.Take();
    cancelled.Observe({MenuConfirm,1110},1111);
    timing.Cancel(); timing.Commit(cancelled,1120,true);
    CHECK(r[unsigned(Route::Menu)].total.count==1);
    CHECK(RouteFor(DamageTaken)==Route::Injury && RouteFor(VigorCast)==Route::Vigor);
    CHECK(RouteFor(SkylineAttach)==Route::Movement && RouteFor(MenuBack)==Route::Menu);
    hooks::exploration::Interactions actions;
    auto read=[&](uint64_t at) {state.timestampMs=at; actions.Sample(state,{});};
    read(2000); read(2100); read(2200);
    actions.Notify(InteractionKind::Use,2200);
    CHECK(actions.Deadline()==2240);
    read(2210); read(2220);
    CHECK(actions.Deadline()==2224 && actions.Take(2223).type==None);
    CHECK(actions.Take(2224).type==Interaction);
    FeedbackPipeline pipeline;
    CHECK(pipeline.WaitMs(2500,2505)==5);
    CHECK(pipeline.WaitMs(2500,2499)==1);
    CHECK(pipeline.WaitMs(2500,0)==8);
    scratch={{VigorChargeEnd,2500}};
    pipeline.Prepare(scratch,cfg,immersion::Mode::Gameplay,2500,0,0,0,0,&state);
    CHECK(pipeline.WaitMs(2514,0)==2);
}

// Synthetic guarded x86 object. Compare only the old and new gun field
// reads with identical values. Never assert absolute timing on other hosts.
void TestGuardedSampleCost() {
    using namespace patterns;
    std::array<unsigned char,4096> item{};
    for (unsigned i=0;i<item.size();++i) item[i]=static_cast<unsigned char>(i*29u+17u);
    auto measure=[&](bool grouped) {
        const auto start=std::chrono::steady_clock::now();
        uint64_t sum=0;
        for (int n=0;n<12000;++n) {
            uint32_t flags=0,mag=0,reserve=0,a=0,b=0;
            if (grouped) {
                FieldBlock<kWeaponFlagsOffset,kWeaponCurChargeOffset+4> gun(item.data());
                gun.Get<kWeaponFlagsOffset>(flags);
                gun.Get<kWeaponAmmoCountOffset>(mag);
                gun.Get<kWeaponSpareAmmoOffset>(reserve);
                gun.Get<kWeaponMaxChargeOffset>(a);
                gun.Get<kWeaponCurChargeOffset>(b);
            } else {
                if (!IsMemoryReadable(item.data(),kWeaponCurChargeOffset+4)) return uint64_t(0);
                ReadField(item.data(),kWeaponFlagsOffset,flags);
                FieldBlock<kWeaponAmmoCountOffset,kWeaponSpareAmmoOffset+4> ammo(item.data());
                ammo.Get<kWeaponAmmoCountOffset>(mag);
                ammo.Get<kWeaponSpareAmmoOffset>(reserve);
                FieldBlock<kWeaponMaxChargeOffset,kWeaponCurChargeOffset+4> heat(item.data());
                heat.Get<kWeaponMaxChargeOffset>(a);
                heat.Get<kWeaponCurChargeOffset>(b);
            }
            sum+=uint64_t(flags)+mag+reserve+a+b;
        }
        const double elapsed=std::chrono::duration<double,std::micro>(std::chrono::steady_clock::now()-start).count();
        std::printf("  Guarded gun fields: %s n=12000 mean=%.3fus\n",grouped?"grouped":"previous",elapsed/12000);
        return sum;
    };
    const auto previous=measure(false);
    CHECK(previous && previous==measure(true));
}
