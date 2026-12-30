#pragma once

void TestSourceProof() {
    using namespace menu_fixture;
    using namespace hooks::proof;
    g_currentSuite = "Read-only scene evidence, owner validation and missing data";
    CHECK(Classify("XPlayerController") == Family::Main);
    CHECK(Classify("XDLC2PlayerController") == Family::DLC2);
    CHECK(Classify("XDLCCPlayerController") == Family::DLCC);
    CHECK(Classify("OtherXDLCCPlayerController") == Family::Unknown);
    Journal journal;
    Reader<Metadata> reader;
    Block pc, manager, wave, sample, pawn, base, volume, vectorProp, samplesProp, inner;
    Type vectorType{"Vector",{}};
    vectorProp.Put(0x58,&vectorType); vectorProp.Put(0x30,12);
    Type waveSample{"WaveformSample",{{"Duration","FloatProperty",4},
        {"LeftAmplitude","ByteProperty",0},{"RightAmplitude","ByteProperty",1},
        {"LeftFunction","ByteProperty",2},{"RightFunction","ByteProperty",3}}};
    samplesProp.Put(0x58,&inner); inner.Put(0x58,&waveSample); inner.Put(0x30,8);
    Type waveType{"XForceFeedbackWaveform",{{"AffectedPlayerController","ObjectProperty",48},
        {"bIsLooping","BoolProperty",52,8},{"Samples","ArrayProperty",56,0,&samplesProp},
        {"EffectOwner","ObjectProperty",68}}};
    Type managerType{"ForceFeedbackManager",{{"FFWaveform","ObjectProperty",48},
        {"CurrentSample","IntProperty",52},{"ElapsedTime","FloatProperty",56},
        {"ScaleAllWaveformsBy","FloatProperty",60},{"bIsPaused","BoolProperty",64,1},
        {"bAllowsForceFeedback","BoolProperty",64,2}}};
    Type pawnType{"XPawn",{{"Base","ObjectProperty",48},{"PhysicsVolume","ObjectProperty",52},
        {"Velocity","StructProperty",56,0,&vectorProp}}};
    Type actorType{"Actor",{{"Velocity","StructProperty",56,0,&vectorProp}}};
    Type weather{"XWeatherVolume",{{"CachedValue_CurrentWindIntensity","FloatProperty",48},
        {"CurrentGustState","ByteProperty",52},{"NormalizedWindDirection","StructProperty",56,0,&vectorProp},
        {"WindPushesPlayers","BoolProperty",68,4}}};
    pc.Put(48,&manager);
    manager.Put(0x20,&managerType); manager.Put(48,&wave); manager.Put(56,.125f);
    manager.Put(60,.8f); manager.Put(64,2);
    wave.Put(0x20,&waveType); wave.Put(48,&pc); wave.Put(52,8); wave.Array(56,&sample,1,1);
    sample.Put(0,0x01022832); sample.Put(4,.25f);
    pawn.Put(0x20,&pawnType); pawn.Put(48,&base); pawn.Put(52,&volume);
    pawn.Put(56,hooks::capture::Position{3,4,80});
    base.Put(0x20,&actorType); base.Put(56,hooks::capture::Position{0,0,80});
    volume.Put(0x20,&weather); volume.Put(48,.625f); volume.Put(52,2);
    volume.Put(56,hooks::capture::Position{0,1,0}); volume.Put(68,4);
    std::array<Record,unsigned(Topic::Count)> seen{};
    journal.Begin(Family::DLC2,7);
    auto collect = [&] {
        CHECK(!journal.Drain([&](const Record& r) {
            CHECK(r.world == 7 && r.family == Family::DLC2);
            seen[unsigned(r.topic)] = r;
        }));
    };
    auto run = [&](uint64_t now) {
        reflect::LookupBudget budget{UINT64_MAX,64};
        reader.SamplePlayer(&pc,&pawn,48,now,budget,journal);
        collect();
    };
    auto check = [&](Topic topic,const char* state,const char* owner,const char* why) {
        const auto& r = seen[unsigned(topic)];
        return !std::strcmp(r.state,state) && !std::strcmp(r.owner,owner) && !std::strcmp(r.reason,why);
    };
    run(1000);
    CHECK(check(Topic::Wave,"baseline","player","clock"));
    const Values clock{0,125,800,0,1,0}, segment{0,250,50,40,2,1};
    CHECK(seen[unsigned(Topic::Wave)].data == clock);
    CHECK(seen[unsigned(Topic::Sample)].data == segment);
    CHECK(check(Topic::Support,"attach","base","velocity"));
    CHECK(seen[unsigned(Topic::Support)].data[1] == 80 && seen[unsigned(Topic::Support)].data[2] == 5);
    CHECK(check(Topic::Wind,"enter","volume","local"));
    CHECK(seen[unsigned(Topic::Wind)].data[0] == 625 && seen[unsigned(Topic::Wind)].data[4] == 1000);
    manager.Put(56,.012f); wave.Put(48,&base); volume.Put(48,0.f);
    run(1100);
    CHECK(check(Topic::Wave,"rewind","foreign","clock"));
    CHECK(check(Topic::Wind,"calm","volume","local"));
    CHECK(check(Topic::Support,"moving","base","velocity"));
    manager.Put(64,3); manager.Put(52,1); volume.Put(48,NAN); base.Put(56,NAN);
    run(1200);
    CHECK(check(Topic::Wave,"paused","foreign","clock"));
    CHECK(check(Topic::Sample,"missing","wave","bounds"));
    CHECK(check(Topic::Support,"missing","base","velocity"));
    CHECK(check(Topic::Wind,"missing","volume","fields"));
    manager.Put(52,0); manager.Put(56,NAN);
    pawn.Put(48,0); pawn.Put(52,&base);
    run(1300);
    CHECK(check(Topic::Wave,"missing","manager","clock"));
    CHECK(check(Topic::Support,"stop","pawn","none"));
    CHECK(check(Topic::Wind,"stop","pawn","other-volume"));
    manager.Put(56,.2f); manager.Put(60,0.f); sample.Put(4,-1.f);
    run(1400);
    CHECK(check(Topic::Sample,"missing","wave","duration"));
    CHECK(check(Topic::Wave,"baseline","foreign","zero"));
    manager.Put(48,0); run(1500);
    CHECK(check(Topic::Wave,"stop","manager","empty"));
    manager.Put(48,&wave); run(1550);
    CHECK(check(Topic::Wave,"start","foreign","zero"));
    pc.Put(48,0); run(1600);
    CHECK(check(Topic::Wave,"missing","unknown","manager"));

    // The decision path also works with logging off. Resolve real x86
    // metadata offsets, including the missing pause flag seen in play.
    GameStateSnapshot snapshot{};
    Reader<Metadata> shared;
    pc.Put(48,&manager); manager.Put(48,0); manager.Put(64,2); manager.Put(60,1.f);
    manager.Put(56,.008f); manager.Put(52,0);
    wave.Put(48,&pc); wave.Put(52,0); sample.Put(0,0x01012d2d); sample.Put(4,.05f);
    pawn.Put(48,&base); base.Put(56,hooks::capture::Position{0,0,80});
    actorType.fields.push_back({"Location","StructProperty",80,0,&vectorProp});
    auto read = [&](uint64_t now, bool permitted = true) {
        reflect::LookupBudget allowed{UINT64_MAX,permitted ? 64u : 0u};
        shared.SamplePlayer(&pc,&pawn,48,now,allowed,nullptr,true,true,snapshot);
    };
    read(2000);
    manager.Put(48,&wave); read(2020);
    CHECK(snapshot.wave.serial && snapshot.wave.onset==2012);
    CHECK(WaveOwnership::Identify(snapshot.wave)==WaveOwnership::Family::Gun);
    const auto identity=snapshot.wave.serial;
    manager.Put(56,.024f); read(2036);
    CHECK(snapshot.wave.serial==identity && snapshot.wave.onset==2012);
    read(2050,false);
    CHECK(!snapshot.wave.serial);
    read(2070);
    CHECK(!snapshot.support.serial); // static location beats stale velocity
    base.Put(80,hooks::capture::Position{0,0,7});
    read(2140);
    CHECK(!snapshot.support.serial); // one displacement cannot become a ride
    base.Put(80,hooks::capture::Position{0,0,14});
    read(2210);
    CHECK(snapshot.support.serial && snapshot.support.displaced && snapshot.support.speed==100);
    read(2280);
    CHECK(!snapshot.support.serial);
    for (int fault=0;fault<8;++fault) {
        manager.Put(48,0); read(2400+fault*100);
        manager.Put(48,&wave);
        manager.Put(64,fault==0 ? 3 : fault==1 ? 0 : 2);
        manager.Put(60,fault==2 ? 0.f : 1.f);
        wave.Put(48,fault==3 ? &base : &pc);
        wave.Put(52,fault==4 ? 8 : 0);
        sample.Put(0,fault==5 ? 0x01012e2d : fault==6 ? 0x01022d2d : 0x01012d2d);
        sample.Put(4,fault==7 ? 4.25f : .05f);
        read(2420+fault*100);
        CHECK(fault==7 ? snapshot.wave.serial && snapshot.wave.sustained : !snapshot.wave.serial);
    }
    shared.Invalidate();
    sample.Put(4,.05f);
    read(3300);
    CHECK(!snapshot.wave.serial);
    // Exercise actual component fields and the actor-array revalidation path.
    struct RainMeta : Metadata {
        static bool Name(int32_t id, char* out, size_t size) {
            if (id==8) return strcpy_s(out,size,"DLCC_Mirror_Shatter_Glass_par")==0;
            if (id==9) return strcpy_s(out,size,"ColumbiaRain_par")==0;
            return id == 7 && strcpy_s(out,size,"RainDripCam_par") == 0;
        }
    };
    hooks::BasicWeatherSources<RainMeta> rain;
    Type particle{"ParticleSystemComponent",{{"Owner","ObjectProperty",48}}};
    Block asset, lens, remote;
    uint8_t bytes[512]{};
    auto put = [&](size_t off,auto v) { std::memcpy(bytes+off,&v,sizeof(v)); };
    asset.Put(patterns::kUObjectNameIndexOffset,7);
    put(0x20,&particle); put(hooks::points::kParticleTemplate,&asset);
    put(hooks::points::kParticleFlags,0x80); put(48,&remote);
    pc.Put(76,&lens);
    rain.Activate(bytes);
    auto refresh = [&](uint64_t now) {
        reflect::LookupBudget budget{UINT64_MAX,64};
        const auto signal = rain.Refresh(now,&pawn,&pc,80,76,budget,&journal);
        collect();
        return signal;
    };
    CHECK(refresh(1700).kind == scene::Kind::None);
    CHECK(check(Topic::Rain,"idle","unknown","foreign"));
    put(48,&lens);
    CHECK(refresh(1800).x == .48f && check(Topic::Rain,"start","camera","attached"));
    pc.Put(76,&remote);
    CHECK(refresh(1900).x == 0 && check(Topic::Rain,"stop","unknown","foreign"));
    put(48,0);
    CHECK(refresh(2000).kind == scene::Kind::None && check(Topic::Rain,"idle","unknown","owner"));
    const void* entry = bytes;
    pawn.Array(80,&entry,1,1);
    reflect::LookupBudget budget{UINT64_MAX,64};
    rain.Discover(&pawn,&pc,80,76,2010,budget);
    CHECK(refresh(2010).x == .48f && check(Topic::Rain,"start","pawn","attached"));
    entry = nullptr;
    CHECK(refresh(2110).x == 0 && check(Topic::Rain,"stop","unknown","owner"));
    put(48,&pc);
    CHECK(refresh(2210).x == .48f);
    put(hooks::points::kParticleFlags,0x84);
    CHECK(refresh(2310).x == 0 && check(Topic::Rain,"stop","unknown","stale"));

    put(hooks::points::kParticleFlags,0x80);
    asset.Put(patterns::kUObjectNameIndexOffset,9);
    rain.Activate(bytes);
    CHECK(refresh(2410).x==.60f);
    // remote is still the active lens from the previous camera swap.
    put(48,&remote);
    CHECK(refresh(2510).x==.60f);
    pc.Put(76,&lens);
    CHECK(refresh(2610).x==0 && check(Topic::Rain,"stop","unknown","foreign"));
    Type matrixType{"Matrix",{}};
    Block matrixProp;
    matrixProp.Put(0x58,&matrixType); matrixProp.Put(0x30,64);
    particle.fields.push_back({"LocalToWorld","StructProperty",128,0,&matrixProp});
    for (unsigned i=0;i<4;++i) put(128+i*20,1.f);
    put(128+48,33.f); put(128+52,-140.f);
    asset.Put(patterns::kUObjectNameIndexOffset,8);
    auto flush=[&](uint64_t now) {
        scene::Signal result{};
        reflect::LookupBudget time{UINT64_MAX,64};
        rain.FlushBursts(now,time,[&](auto e){result=e;});
        return result;
    };
    rain.Activate(bytes,&pawn,0,3010);
    CHECK(flush(3020).kind==scene::Kind::None); // discovery cannot replay an old effect
    rain.Activate(bytes,nullptr,0,3100);
    const auto hit=flush(3110);
    CHECK(hit.origin==scene::Origin::Particle && hit.kind==scene::Kind::Glass && hit.ms==3100);
    CHECK(hit.x==33.f && hit.y==-140.f && !hit.z && flush(3111).kind==scene::Kind::None);
    rain.Activate(bytes,nullptr,0,3150);
    rain.Remove(bytes);
    CHECK(flush(3160).kind==scene::Kind::None);
    rain.Activate(bytes,nullptr,0,3200);
    put(128+48,NAN);
    CHECK(flush(3201).kind==scene::Kind::None);
    put(128+48,12.f);
    CHECK(flush(3300).kind==scene::Kind::None);
    rain.Activate(bytes,nullptr,0,3410);
    put(hooks::points::kParticleTemplate,&remote);
    CHECK(flush(3420).kind==scene::Kind::None);
    pawn.Put(52,&volume);
    volume.Put(48,.625f);
    shared.Invalidate();
    read(3500);
    CHECK(!snapshot.weather.observed);
    read(3570);
    CHECK(snapshot.weather.observed==3570 && snapshot.weather.y==1.f);
    volume.Put(68,0);
    read(3640);
    CHECK(!snapshot.weather.observed);
    Journal noisy;
    for (unsigned i=0;i<200;++i) noisy.BudgetMiss(4000+i*10);
    unsigned retained=0;
    CHECK(!noisy.Drain([&](const Record&){++retained;}));
    CHECK(retained==1 && noisy.BudgetMisses()==200 && !noisy.BudgetMisses());

    // Journal boundaries, repetition suppression and independent overflow.
    journal.Begin(Family::DLCC,8);
    for (int i=0;i<50;++i) journal.Note(3000+i,Topic::Menu,"unchanged","player","ready");
    int n = 0;
    CHECK(journal.Drain([&](const Record& r) {
        ++n;
        CHECK(r.family == Family::DLCC && r.world == 8);
    }) == 0 && n == 1);
    for (int i=0;i<200;++i) journal.Note(3100+i,Topic::Menu,"accepted","player","ready",{},true);
    n = 0;
    CHECK(journal.Drain([&](const Record&) { ++n; }) == 72 && n == 128);
    CHECK(journal.Drain([](const Record&) {}) == 0);
}
