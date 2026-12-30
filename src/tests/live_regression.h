#pragma once

// Regressions derived from the 26635214 main-game session. Only
// representative numeric stimuli; no user logs, saves or device access.
void TestActionOwnership() {
    using enum GameEventType;
    using namespace hooks::exploration;
    g_currentSuite = "Live session: ownership, resume, contact and outcome ordering";
    std::printf("[SUITE] %s\n",g_currentSuite.c_str());
    GameStateSnapshot s = MakeBaseGameplayState();
    s.worldEpoch = 3;
    EventTimeline timeline;
    std::vector<GameEvent> batch;
    auto run = [&](uint64_t now, std::initializer_list<GameEvent> list) {
        batch = list;
        timeline.Resolve(batch,s,now);
        return std::count_if(batch.begin(),batch.end(),[](const auto& e){return e.type==VanillaRumbleAmbient;});
    };
    auto motor = [](uint64_t t) {
        GameEvent e{VanillaRumbleAmbient,t}; e.param1=e.param2=.6f; return e;
    };
    const struct Episode { GameEventType type; int ms, amp, fn; } observed[] = {
        {WeaponFired,50,45,1},{WeaponFired,60,50,1},{VigorCast,100,67,0},{VigorCast,80,35,1},
        {DamageTaken,150,22,1},{DamageTaken,150,23,1},{DamageTaken,150,64,1},
        {DamageTaken,150,65,1},{DamageTaken,150,66,1}
    };
    for (const auto& e : observed) {
        timeline.Reset();
        s.wave = {};
        run(1000,{{e.type,1000}});
        CHECK(batch.size()==1 && batch[0].type==e.type);
        const unsigned old = timeline.Counts().withheld;
        for (int t=1010;t<1000+e.ms;t+=10) {
            s.wave = {uint64_t(t),1001,4,e.ms,e.amp,e.fn};
            CHECK(!run(t,{motor(t)}) && !run(t+8,{}));
        }
        CHECK(timeline.Counts().withheld>old);
        run(1001+e.ms,{{AmbientStop,1001u+e.ms}});
        CHECK(batch.size()==1 && batch.front().type==AmbientStop);
        s.wave = {};
        CHECK(!run(1170,{motor(1170)}) && run(1178,{})==1);
    }
    // A profile alone, a different action, an inferred injury, another
    // world, another pad or an expired copy cannot claim the tail.
    for (int i=0;i<8;++i) {
        s.wave = {};
        timeline.Reset();
        GameEvent injury{i==1 ? WeaponFired : DamageTaken,2000};
        injury.inferred = i==2;
        if (i) run(2000,{injury});
        if (i==3) ++s.worldEpoch;
        if (i==4) ++s.inputEpoch;
        s.wave = {i==5 ? 2000u : 2050u,2000,9,i==6 ? 4250 : 150,i==7 ? 47 : 23,1};
        run(2050,{motor(2050)});
        CHECK(run(2058,{})==1);
    }
    // Changing wave before the old end: preserve independent motion.
    timeline.Reset();
    s.wave = {3000,3000,1,150,23,1};
    run(3000,{{DamageTaken,3000},motor(3000)});
    s.wave = {3035,3035,2,4250,200,0};
    run(3035,{motor(3035)});
    CHECK(run(3043,{})==1);
    // Real second source. The anonymous 260 ms render gate must keep
    // uncorrelated copies quiet without muting a proven new long wave.
    auto renderAfterShot = [&](int scenario) {
        DualSenseHapticSynth synth;
        synth.Reset();
        timeline.Reset();
        s.wave = {};
        run(6000,{{WeaponFired,6000,WeaponCategory::Pistol}});
        synth.TriggerEvent(batch.front(),1);
        std::vector<float> pcm(4800*4);
        synth.Render4Ch(pcm.data(),4800,48000);
        if (scenario) {
            if (scenario>=2) s.wave = {6100,scenario==3 ? 6005u : 6090u,42,4250,0,0,true};
            if (scenario==4) s.wave.observed=6050;
            run(6100,{motor(6100)});
            CHECK(run(6108,{})==1);
            CHECK(bool(batch[0].separateMotorMs)==(scenario==2));
            synth.TriggerEvent(batch[0],.75f);
        }
        synth.Render4Ch(pcm.data(),4800,48000);
        return pcm;
    };
    const auto solo = renderAfterShot(0);
    CHECK(renderAfterShot(1)==solo);
    CHECK(renderAfterShot(2)!=solo);
    CHECK(renderAfterShot(3)==solo);
    CHECK(renderAfterShot(4)==solo);
    // The same action cannot own a subsequent replay of the same asset.
    WaveOwnership owner;
    WaveOwnership::Counts stats;
    owner.Observe({WeaponFired,3100});
    CHECK(owner.Match({3110,3100,4,50,45,1},3110,stats));
    CHECK(!owner.Match({3120,3115,5,50,45,1},3120,stats));
    CHECK(stats.gun==1);
    // Real 62 ms damage interval. Both direct impulses survive.
    timeline.Reset();
    run(4000,{{DamageTaken,4000}});
    run(4062,{{DamageTaken,4062}});
    CHECK(batch.size()==1 && batch[0].type==DamageTaken);
    GameEvent inferred{SkylineDetach,4200}; inferred.inferred=true;
    run(4200,{inferred}); run(4216,{});
    CHECK(batch.size()==1);
    run(4240,{{SkylineDetach,4240}});
    CHECK(batch.empty());
    run(4250,{{SkylineAttach,4250}});
    run(4270,{{SkylineDetach,4270}});
    CHECK(batch.size()==1);

    hooks::capture::Movement move;
    hooks::capture::Position p{};
    auto sample = [&](uint64_t now, uint8_t kind,float dz) {
        p.z += dz; s.timestampMs = now; move.Update(s,kind,&p,.01f);
    };
    sample(1277180,1,0);
    sample(1277190,2,-9.66f);
    sample(1277200,1,-4.f);
    CHECK(std::abs(move.LandingEffect(2,1277219).param1-.624f)<.002f);
    sample(1277340,2,-2.757f);
    sample(1277350,1,-1.f);
    CHECK(move.LandingEffect(2,1277360).type==None);
    sample(1277480,2,-2.678f);
    sample(1277490,1,-1.f);
    CHECK(move.LandingEffect(2,1277500).type==None);
    sample(1277520,2,-6.f);
    CHECK(move.LandingEffect(2,1277521).type==GroundLanding);
    sample(1277530,1,-10.f);
    CHECK(move.LandingEffect(2,1278000).type==None);

    Navigation nav;
    MenuView options{55,0,3,2}, page{33,0,2,0};
    options.tabIdentity=456;
    auto setup = [&](uint16_t key) {
        nav = {};
        s.paused=true; s.inMenu=false; s.timestampMs=1000;
        nav.Poll(s,1000,0,0,0);
        nav.Observe(options,1098);
        nav.Poll(s,1100,key,0,0);
    };
    for (bool drained : {false,true}) {
        setup(0x2000);
        CHECK(!nav.Observe(page,1101) && nav.Observe(page,1110));
        if (drained) CHECK(nav.Take(1111).event.action==1);
        nav.Poll(s,1112,0,0,0);
        nav.Poll(s,1113,0x2000,0,0);
        s.paused=false; s.timestampMs=1129;
        nav.Sync(s);
        const auto close = nav.Take(1130).event;
        CHECK(drained ? close.type==None : (close.action==1 && close.intParam==1 && close.type==MenuBack));
        CHECK(nav.Take(1131).event.type==None);
    }
    for (int variant=0; variant<6; ++variant) {
        auto other=options; ++other.tab; ++other.tabIdentity;
        if (variant==1) other.tabIdentity=0;
        if (variant==2) other.tab=options.tab;
        if (variant==3) ++other.depth;
        if (variant==4) other.tabIdentity=options.tabIdentity;
        setup(variant==5 ? 8 : 0x200);
        CHECK(!nav.Observe(other,1101));
        CHECK(nav.Observe(other,1110)==(variant==0));
        const auto event=nav.Take(1111).event;
        CHECK(variant==0 ? event.type==MenuNavigate && event.action==1 : event.type==None);
    }
    // Pending step immediately before contact, and another callback
    // immediately after it. The next independent ground step survives.
    Capture input;
    hooks::detail::PlayerInput pad{};
    hooks::capture::Position ground{};
    s.paused=false;
    s.inMenu=false;
    auto walk = [&](uint64_t t) {
        s.timestampMs=t;
        pad.Observe(0,true,t,0,0,0,hooks::PadSource::Bridge);
        input.Poll(s,pad,false);
        ground.x+=5;
        input.Sample(s,1,&ground);
    };
    walk(3000); walk(3020);
    input.PlayerEffect(&s,&s,3021);
    input.Landed(3025);
    input.PlayerEffect(&s,&s,3030);
    CHECK(input.Take(s,hooks::PadSource::Bridge,false,3031).event.type==None);
    walk(3110); walk(3180);
    input.PlayerEffect(&s,&s,3181);
    CHECK(input.Take(s,hooks::PadSource::Bridge,false,3182).event.type==Footstep);
    Interactions actions;
    s.timestampMs=5000; s.paused=false; s.onSkyline=true;
    actions.Sample(s,{});
    actions.Combat(5001);
    actions.Notify(InteractionKind::Transfer,5010);
    CHECK(actions.Take(5011).intParam==int(InteractionKind::Transfer));
    actions.Notify(InteractionKind::Transfer,5020);
    CHECK(actions.Take(5021).type==None);
}

void TestRideAndSpace() {
    using namespace scene;
    using immersion::Mode;
    g_currentSuite = "Physical rail, load pairing, moving support and listener space";
    std::printf("[SUITE] %s\n",g_currentSuite.c_str());
    auto s=MakeBaseGameplayState();
    s.worldEpoch=3;
    Tracker tracker;
    View camera{0,0,0,0,true};
    Batch batch;
    auto tick = [&](uint64_t now, std::initializer_list<Signal> signals, Mode mode=Mode::Gameplay) {
        batch.Clear();
        s.timestampMs=now;
        for (auto e:signals) {
            if (!e.ms) e.ms=now;
            if (!e.world) e.world=s.worldEpoch;
            batch.Push(e);
        }
        return tracker.Update(batch,camera,s,mode,now,1);
    };
    const auto travel=Posted(loops[0].play,7,88);
    const auto brake=Posted(loops[2].play,8,89);
    const auto electric=Posted(loops[6].play,7,90);
    const Signal anchor{Kind::Position,7,0,0,20,0,30};
    const Signal part{Kind::Position,8,0,0,25,0,25};
    const Signal remote{Kind::Position,9,0,0,1800,0,0};
    const auto stranger=Posted(loops[0].play,9,91);
    for (unsigned i=0;i<99;++i)
        CHECK(!tick(1000+i*10,{remote,stranger,{Kind::Throttle,9,0,0,1}}).railMotion);
    s.onSkyline=true;
    s.horizontalSpeedUu=s.velocityX=600;
    auto cruise=tick(2010,{});
    CHECK(!cruise.rail && cruise.railMotion>0);
    CHECK(!tick(2020,{remote,stranger}).rail);
    s.velocityX=575; s.velocityY=170;
    s.verticalSpeedUu=340;
    s.skylineInputY=-1; s.skylineAccelDelta=500;
    const auto curve=tick(2040,{});
    CHECK(curve.railTurn>0 && curve.railSlope>0 && curve.railMotion>cruise.railMotion);
    CHECK(tick(2040,{}).railMotion==curve.railMotion);
    s.velocityX=-575; s.velocityY=-170;
    CHECK(tick(2050,{}).railTurn<curve.railTurn);
    const auto dry=tick(2060,{anchor,travel});
    CHECK(dry.rail>0 && dry.railMotion>0);
    CHECK(tick(2070,{part,brake}).rail>dry.rail);
    CHECK(tick(2075,{{Kind::Position,8,0,0,180,0,0}}).rail==dry.rail);
    CHECK(tick(2080,{{Kind::StopInstance,0,89}}).rail==dry.rail);
    CHECK(tick(2090,{electric}).railElectric>0);
    CHECK(tick(2100,{remote,stranger}).railElectric>0);
    CHECK(!tick(2110,{{Kind::StopInstance,0,88}}).rail);
    CHECK(!tick(2120,{electric},Mode::Scripted).railMotion);
    s.onSkyline=false;
    tick(2200,{anchor,travel});
    s.onSkyline=true;
    CHECK(tick(2310,{}).rail>0); // 110 ms lead with real local position
    s.onSkyline=false;
    CHECK(!tick(2330,{}).railMotion);
    tick(2340,{anchor,travel});
    tick(2350,{{Kind::StopObject,7}});
    s.onSkyline=true;
    CHECK(!tick(2360,{}).rail);
    s.horizontalSpeedUu=0; s.verticalSpeedUu=0;
    CHECK(!tick(2370,{travel}).railMotion);
    s.horizontalSpeedUu=500;
    CHECK(!tick(2380,{{Kind::Position,7,0,0,1024,0,0}}).rail);
    tick(2500,{});
    CHECK(!tick(2650,{}).rail);
    s.onSkyline=false;
    tracker.Reset();
    for (unsigned i=0;i<115;++i) {
        const auto now=3000+70*i;
        s.support={now,5,280,200,20,true};
        const auto m=tick(now,{});
        if (i==0 || i==110) CHECK(!m.machine);
        if (i==4) CHECK(m.machine>0 && !m.machinePan && m.machineHz<60);
    }
    s.support={11050,5,500,320,0,true};
    CHECK(tick(11050,{}).machine>0);
    s.isFalling=true;
    CHECK(!tick(11060,{}).machine);
    s.isFalling=false; s.support={};
    tracker.Reset();
    // A door initially takes the exact .55 fallback in the game log.
    const auto door=Posted(1937272046u,7,1);
    const Signal right{Kind::Position,7,0,0,400,0,0};
    const auto unlocated=tick(12000,{door});
    CHECK(unlocated.cueLeft==unlocated.cueRight && unlocated.cueLeft>0);
    const auto located=tick(12005,{right});
    CHECK(located.cueRight>located.cueLeft*2);
    camera.yaw=32768;
    const auto flipped=tick(12010,{});
    CHECK(flipped.cueLeft>flipped.cueRight);
    CHECK(!tick(12020,{{Kind::Obstruction,7,0,0,1}}).cueLeft);
    CHECK(!tick(12030,{{Kind::StopObject,7},right}).cueRight);
    tracker.Reset(); camera.yaw=0;
    const auto depart=Posted(1206218482u,7,14);
    CHECK(tick(13000,{depart,right}).cueRight>0);
    tick(13200,{});
    CHECK(!tick(13300,{}).cueLeft); // never jump back to unlocated gain
    tracker.Reset();
    Signal hit{Kind::Hit}; hit.action=22; hit.target=3;
    const auto first=tick(14000,{hit});
    hit.kind=Kind::Head;
    CHECK(tick(14010,{hit}).cueHz==215 && first.cueHz==162);
    hit.kind=Kind::Kill;
    CHECK(tick(14020,{hit}).cueHz==85);
    hit.kind=Kind::HeadKill;
    const auto improved=tick(14030,{hit});
    CHECK(improved.cueHz==198 && improved.cueRight<Texture(Kind::HeadKill).right);
    CHECK(tick(14060,{hit}).cueHz==83); // original onset, including tail
    Signal other=hit; other.kind=Kind::Hit; other.target=4;
    const auto two=tick(14065,{other});
    CHECK(two.cueHz==162 && two.additional[2].hz==83);
    CHECK(!tick(14170,{hit}).cueHz);
    tracker.Reset();
    Signal fallback{Kind::Kill}; fallback.origin=Origin::Clock;
    tick(14500,{fallback});
    CHECK(tick(14520,{hit}).cueRight<Texture(Kind::HeadKill).right);
    CHECK(tick(14565,{fallback}).cueHz==83);
    CHECK(!tick(14660,{}).cueHz);
    CHECK(tracker.Results().duplicate && tracker.Results().promoted);

    // Through the actual 48 kHz mixer: independent direction, consistent
    // block size and no speaker output or phantom motion after release.
    auto pcm = [&](SceneTexture texture,bool riding,unsigned block) {
        DualSenseHapticSynth synth;
        synth.Reset();
        auto state = MakeBaseGameplayState();
        state.onSkyline = riding;
        state.horizontalSpeedUu = riding ? 720.f : 0.f;
        state.scene = texture;
        std::array<float,480*4> samples{};
        double l = 0, r = 0;
        bool clean=true;
        for (unsigned i=0;i<40;++i) {
            if (i<14) synth.UpdateContinuous(state,1,1000+i*10);
            for (unsigned f=0; f<480; f+=block)
                synth.Render4Ch(samples.data()+f*4,block,48000);
            for (size_t f=0;f<samples.size();f+=4) {
                const auto a=samples[f+2], b=samples[f+3];
                clean &= !samples[f] && !samples[f+1] && std::isfinite(a) && std::isfinite(b);
                if (i>=38) clean &= std::abs(a)<.001f && std::abs(b)<.001f;
                if (i<14) { l+=a*a; r+=b*b; }
            }
        }
        CHECK(clean);
        return std::pair{l,r};
    };
    const auto doorR=pcm(located,false,480);
    const auto doorL=pcm(flipped,false,240);
    CHECK(doorR.second>2*doorR.first && doorL.first>2*doorL.second);
    auto left=curve;
    left.railTurn=-1;
    auto rightTurn=curve;
    rightTurn.railTurn=1;
    const auto l=pcm(left,true,480), r=pcm(rightTurn,true,480);
    CHECK(l.first>l.second && r.first<r.second);
    CHECK(l==pcm(left,true,120));
    CHECK(pcm(cruise,true,480)!=pcm({},true,480));
    CHECK(pcm(curve,false,480).first==0);
    auto powered=curve;
    powered.railElectric=1;
    CHECK(pcm(powered,true,480)!=pcm(curve,true,480));
    auto invalid=curve;
    invalid.railMotion=invalid.railTurn=invalid.railSlope=invalid.railElectric=NAN;
    CHECK(pcm(invalid,true,480)==pcm({},true,480));
}

// Replay a single local log from stdin. Never use the write time of the
// buffered SourceProof line as its event time. BeginFire is only a timing
// hypothesis: unlike a live WeaponFired it cannot prove consumption.
int ReplaySession() {
    using enum GameEventType;
    char line[2048]{};
    std::vector<WaveObservation> waves;
    std::vector<GameEvent> actions;
    unsigned rows=0, starts=0, samples=0, eligible=0, longSegments=0, sessions=0;
    unsigned ceramic=0,brick=0,metal=0,wood=0,blasts=0;
    uint64_t offset=0, pending=0;
    int elapsed=0;
    while (std::fgets(line,sizeof(line),stdin)) {
        ++rows;
        if (std::strstr(line,"BSI-DualSense V") && std::strstr(line,"starting (PID=")) ++sessions;
        unsigned seconds=0, millis=0;
        if (sscanf_s(line,"[%u.%u]",&seconds,&millis)!=2 || millis>=1000) continue;
        const uint64_t logged=1000ull*seconds+millis;
        const char* proof=std::strstr(line,"SourceProof: ms=");
        if (!proof) {
            if (std::strstr(line,"Trace: Surface ") || std::strstr(line,"Trace: Unmapped PhysicalMaterial ")) {
                const auto* from=std::strchr(line,39);
                const auto* to=from ? std::strchr(from+1,39) : nullptr;
                if (to && to-from<96) {
                    const std::string name(from+1,to);
                    const auto mat=ClassifySurfaceMaterial(name.c_str());
                    ceramic+=mat==SurfaceMaterial::Ceramic;
                    brick+=mat==SurfaceMaterial::Brick;
                    metal+=mat==SurfaceMaterial::HollowMetal;
                    wood+=mat==SurfaceMaterial::HollowWood;
                }
            }
            if (std::strstr(line,"Trace: DamageTaken ") && std::strstr(line," kind=2 ")) ++blasts;
            if (std::strstr(line,"Trace: BeginFire hand=Gun")) actions.push_back({WeaponFired,logged});
            else if (std::strstr(line,"Trace: BeginFire hand=Vigor")) actions.push_back({VigorCast,logged});
            else if (std::strstr(line,"Trace: DamageTaken ")) actions.push_back({DamageTaken,logged});
            continue;
        }
        unsigned long long at=0;
        const auto* data=std::strstr(proof,"data=");
        int d[6]{};
        if (sscanf_s(proof,"SourceProof: ms=%llu",&at)!=1 || !data || at>0x7fffffffffffffffULL ||
            sscanf_s(data,"data=%d,%d,%d,%d,%d,%d",d,d+1,d+2,d+3,d+4,d+5)!=6) return 2;
        if (at>=logged) offset=std::max(offset,uint64_t(at-logged));
        if (std::strstr(proof,"topic=wave ")) {
            pending=0;
            if (!std::strstr(proof,"state=start ")) continue;
            ++starts;
            if (!std::strstr(proof,"owner=player ") || std::strstr(proof,"reason=disabled ") ||
                d[0] || d[1]<0 || d[1]>40 || d[2]<=0 || d[3]==1 || d[4]) continue;
            pending=at;
            elapsed=d[1];
        } else if (std::strstr(proof,"topic=sample state=read ")) {
            ++samples;
            if (at==pending && pending && d[0]==0 && d[1]>0 && d[2]==d[3] && d[4]==d[5]) {
                if (d[1]>200) ++longSegments;
                if (at>=unsigned(elapsed)) waves.push_back({at,at-elapsed,starts,d[1],d[2],d[4]});
            }
            pending=0;
        }
    }
    if (sessions!=1 || !starts || !offset || !samples || std::ferror(stdin)) return 2;
    std::sort(actions.begin(),actions.end(),[](const auto& a,const auto& b){return a.timestampMs<b.timestampMs;});
    using F=WaveOwnership::Family;
    WaveOwnership owner;
    WaveOwnership::Counts c{};
    unsigned invalid=0;
    size_t cursor=0;
    for (auto w:waves) {
        if (w.onset<offset) continue;
        w.observed-=offset;
        w.onset-=offset;
        const auto f=WaveOwnership::Identify(w);
        if (f!=F::Unknown) ++eligible;
        // Simulate both orders within one sampling interval. Do not claim
        // an actual output count: motor writes are absent from this log.
        const auto now=std::max(w.observed,w.onset+16);
        while (cursor<actions.size() && actions[cursor].timestampMs<=now) owner.Observe(actions[cursor++]);
        if (owner.Match(w,now,c) && (f==F::Unknown || w.length>200)) ++invalid;
    }
    std::printf("rows=%u starts=%u samples=%u profiles=%u longStarts=%u potentialGun=%u potentialVigor=%u "
                "damage=%u invalid=%u\n",rows,starts,samples,eligible,longSegments,c.gun,c.vigor,c.damage,invalid);
    std::printf("reclassified ceramic=%u brick=%u hollowMetal=%u hollowWood=%u blastInjuries=%u\n",
                ceramic,brick,metal,wood,blasts);
    return invalid ? 1 : 0;
}
