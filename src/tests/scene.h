#pragma once

// Uses game-space fixtures only. No hooks or playback device.
void TestSceneSignals() {
    using namespace bsi_ds;
    using namespace bsi_ds::scene;
    using immersion::Mode;
    g_currentSuite = "Scene sources, spatial mix, lifecycle and independent PCM";
    std::printf("[SUITE] %s\n", g_currentSuite.c_str());

    Tracker world;
    View view{10, 20, 30, 0, true};
    GameStateSnapshot state{};
    state.playerAlive = state.inGameplay = true;
    state.inMenu = false;
    auto update = [&](uint64_t now, std::initializer_list<Signal> signals,
                      Mode mode = Mode::Gameplay, float gain = 1.f, bool reset = false) {
        Batch batch;
        for (auto signal : signals) {
            if (!signal.ms) signal.ms = now;
            batch.Push(signal);
        }
        return world.Update(batch, view, state, mode, now, gain, reset);
    };

    CHECK(Parameter(4003389919u) == Kind::None); // Shared player/AI signal
    CHECK(Posted(3283250959u, 1, 7).kind == Kind::None); // Rail enabled in benchmark, no player on it
    CHECK(Posted(3099526874u, 2, 7).kind == Kind::None);
    CHECK(Posted(1035816334u, 2, 0).kind == Kind::None);
    for (const auto& loop : loops) {
        CHECK(Posted(loop.play, 7, 42).kind == loop.kind);
        const auto end = Posted(loop.stop, 7, 43);
        CHECK(end.stop && !end.instance && end.kind == loop.kind);
    }
    Signal strength{Parameter(2068227505u), 42, 0, 0, 1.f};
    Signal volume{Parameter(4244623852u), 42, 0, 0, .64f};
    Signal pan{Parameter(2084992206u), 42, 0, 0, .9f};
    Signal block{Parameter(2013850633u), 42, 0, 0, 1.f};
    CHECK(update(1000, {strength}).windLeft == 0);
    auto wrong = volume;
    wrong.object++;
    CHECK(update(1010, {wrong}).windLeft == 0);
    auto breeze = update(1020, {volume, pan}, Mode::Scripted);
    CHECK(breeze.windRight > breeze.windLeft && breeze.windLeft > 0);
    CHECK(update(1030, {block}).windRight == 0);
    block.x = 0;
    CHECK(update(1040, {block}).windRight > 0);
    for (unsigned at = 1100; at <= 2500; at += 100) update(at, {});
    CHECK(update(2501, {}).windRight == 0);
    CHECK(update(2510, {strength,volume}, Mode::Menu).windLeft == 0);
    CHECK(update(2520, {}).windLeft == 0);
    CHECK(update(2530, {strength,volume}, Mode::Gameplay, 0).windLeft == 0);
    CHECK(update(2540, {strength,volume}, Mode::Gameplay, 1, true).windLeft == 0);

    // +Y in UE is right for yaw=0. The incoming triple is (Y,Z,X).
    Signal pos{Kind::Position, 7, 0, 0, 120,30,10};
    auto glass = Posted(1035816334u, 7, 51);
    CHECK(!update(2600, {glass}).impactHz);
    CHECK(!update(2601, {pos,Posted(1035816334u, 135, 52)}).impactHz); // slot collision
    auto hit = update(2602, {glass}, Mode::Scripted);
    CHECK(hit.impactHz == 205 && hit.impactRight > hit.impactLeft && hit.impactLeft > 0);
    CHECK(update(2609, {glass}).impactRight < hit.impactRight); // duplicate cannot retrigger
    CHECK(update(2610, {{Kind::StopInstance,0,99}}).impactRight > 0);
    CHECK(!update(2620, {{Kind::StopInstance,0,51}}).impactRight);
    CHECK(!update(2630, {{Kind::Obstruction,7,0,0,1},glass}).impactRight);
    view.yaw = 32768;
    hit = update(2635, {{Kind::Obstruction,7},glass});
    CHECK(hit.impactLeft > hit.impactRight);
    CHECK(!update(2720, {}).impactLeft);
    CHECK(!update(2890, {glass}).impactLeft); // stale position
    view.valid = false;
    CHECK(!update(2900, {pos,glass}).impactLeft);
    view.valid = true;
    pos.x = 12000;
    CHECK(!update(2910, {pos,glass}).impactLeft);
    pos.x = 120;
    CHECK(update(2920, {pos,glass}).impactLeft > 0);
    view.x += 5000;
    CHECK(!update(2930, {strength,volume}).impactLeft);
    CHECK(!update(2940, {}).windLeft);
    CHECK(!update(2950, {pos,glass}, Mode::Silent).impactHz);

    auto ride = Posted(3951177568u, 7, 88);
    const auto brake = Posted(3907920083u, 7, 89);
    CHECK(!update(3000, {ride,brake}).rail);
    state.onSkyline = true;
    state.horizontalSpeedUu = 600;
    CHECK(!update(3010, {brake}).rail);
    const auto cruise = update(3020, {ride,Posted(2606938141u,7,100)});
    CHECK(cruise.rail > 0);
    CHECK(update(3030, {Posted(3907920083u,8,91)}).rail == cruise.rail);
    CHECK(update(3040, {brake}).rail > cruise.rail);
    CHECK(update(3050, {Posted(2606938141u,7,90)}).rail == cruise.rail);
    CHECK(update(3060, {Posted(3951177568u,7,96),{Kind::StopInstance,0,88}}).rail > 0);
    CHECK(!update(3070, {{Kind::StopObject,7}}).rail);
    CHECK(update(3080, {ride}).rail > 0);
    CHECK(!update(3090, {ride}, Mode::Scripted).rail);
    CHECK(!update(3100, {}).rail);
    Batch burst;
    for (size_t i = 0; i < burst.items.size()+1; ++i) burst.Push(ride);
    CHECK(burst.overflow && !world.Update(burst,view,state,Mode::Gameplay,3110,1).rail);
    CHECK(update(3120, {strength,volume}).windLeft > 0);
    CHECK(!update(3121, {{Kind::StopObject,globalObject}}).windLeft);
    CHECK(!update(3130, {Posted(3951177568u, globalObject, 87)}).rail);
    CHECK(update(3140, {ride,brake}).rail > cruise.rail);
    CHECK(update(3141, {Posted(3951177568u,7,98)}).rail == cruise.rail);
    CHECK(!update(3150, {Posted(1001976010u,7,99)}).rail);
    CHECK(!update(3160, {strength, {Kind::WindVolume,42,0,0,NAN}}).windRight);

    view.x = 10;
    world.Reset();
    auto wet = update(3200, {pos,Posted(1879507491u,7,70)});
    CHECK(wet.impactHz == 93 && wet.impactLeft > wet.impactRight);
    auto blast = update(3210, {Posted(3521140193u,7,71)});
    CHECK(blast.impactHz == 42 && blast.impactLeft > wet.impactLeft);
    CHECK(update(3211, {glass}).impactHz == 42);
    CHECK(!update(3220, {{Kind::StopObject,7}}).impactHz);
    CHECK(!update(3221, {glass}).impactHz);
    CHECK(update(3230, {pos,Posted(268739078u,7,72)}).impactHz == 148);
    CHECK(!update(3500, {}).impactHz);

    // World textures must survive a simultaneous unrelated weapon event.
    auto pcm = [&](SceneTexture layer, bool shot, bool scripted) {
        audio::RenderCommands commands;
        DualSenseHapticSynth synth;
        synth.Reset();
        std::vector<GameEvent> scratch;
        std::vector<float> result(4800*4);
        ModConfig cfg;
        GameStateSnapshot snap{};
        snap.inGameplay = !scripted;
        snap.inMenu = false;
        snap.playerAlive = true;
        snap.scene = layer;
        std::vector<GameEvent> events;
        if (shot) events.push_back({GameEventType::WeaponFired, 1000, WeaponCategory::Pistol});
        commands.Submit(snap, events, cfg, 1000, 0, 0, 0);
        commands.Apply(synth, scratch);
        synth.Render4Ch(result.data(), 4800, 48000);
        return result;
    };
    CHECK(PlayerRain("LighthouseDrizzlePlayer_par") > PlayerRain("RainDripCam_par"));
    CHECK(Posted(233074526u,7,90).kind == Kind::Lightning);
    CHECK(Posted(4217394774u,7,90).kind == Kind::Bell);
    CHECK(Posted(3000698704u,7,90).kind == Kind::None); // also used by dock water
    CHECK(!PlayerRain("LighthouseDrizzleLocalized_par") && !PlayerRain("MailRain_par"));
    CHECK(WaveKind("Tears_Standard") == Kind::Tear && WaveKind("Gun") == Kind::None);
    CHECK(WaveKind("LP_Rumble_HookOverPin_Light") == Kind::Pin);
    CHECK(PickResult(0) == Kind::None && PickResult(3) == Kind::None);
    CHECK(PickResult(1) == Kind::Unlock && PickResult(2) == Kind::BrokenPick);
    CHECK(HitResult(true,false,1) == Kind::Head && HitResult(true,true,1) == Kind::HeadKill);
    CHECK(HitResult(false,true,1) == Kind::Kill && HitResult(false,false,1) == Kind::None);
    CHECK(HitResult(true,false,7) == Kind::Hit && HitResult(true,false,8) == Kind::Hit);
    KillClock kills{};
    CHECK(!kills.Observe(81) && !kills.Observe(81) && kills.Observe(83));
    CHECK(!kills.Observe(5) && !kills.Observe(NAN) && !kills.Observe(44));
    CatchCycle cycle{};
    CHECK(!cycle.Observe(3,true) && !cycle.Observe(3,true) && !cycle.Observe(0,false));
    CHECK(!cycle.Observe(1,false) && !cycle.Observe(2,true) && !cycle.Observe(0,false));
    CHECK(!cycle.Observe(3,false) && cycle.Observe(3,true) && !cycle.Observe(3,true));
    CHECK(!cycle.Observe(2,true) && cycle.Observe(3,false));

    world.Reset();
    for (auto m : machines) {
        const auto start = Posted(m.play,17,100);
        CHECK(update(3600,{start}).machine > 0);
        CHECK(update(3601,{Posted(m.stop,18,101)}).machine > 0);
        CHECK(!update(3602,{Posted(m.stop,17,101)}).machine);
        world.Reset();
    }
    const auto car = Posted(machines[0].play,17,100);
    const auto deck = Posted(machines[5].play,18,101);
    const auto rideMix = update(3700,{car,deck});
    CHECK(rideMix.machineHz == 47);
    CHECK(update(3701,{Posted(machines[1].stop,17,200)}).machine == rideMix.machine);
    CHECK(update(3702,{{Kind::StopInstance,0,100}}).machineHz == 65);
    CHECK(!update(3703,{{Kind::StopObject,globalObject}}).machine);
    CHECK(update(3704,{{Kind::NativeLoop,0,0,0,1}}).machine > 0);
    CHECK(!update(3705,{{Kind::NativeLoop}}).machine);
    CHECK(update(3706,{{Kind::Rain,0,0,0,.72f}}).rain == .72f);
    CHECK(!update(3707,{{Kind::Rain}}).rain);
    CHECK(!update(3708,{{Kind::Rain,0,0,0,NAN}}).rain);
    CHECK(update(3710,{{Kind::Rain,0,0,0,.4f}},Mode::Scripted).rain > 0);
    CHECK(!update(3950,{}).rain);
    const auto crash = update(3960,{Posted(3453409611u,18,103),car});
    CHECK(crash.cueHz == 38 && crash.machine > 0);
    CHECK(!update(3970,{{Kind::StopInstance,0,103}}).cueLeft);
    CHECK(!update(3980,{car},Mode::Menu).machine && !update(3990,{}).machine);
    CHECK(update(4000,{{Kind::Hit},{Kind::HeadKill},{Kind::Kill}}).cueHz == 198);
    CHECK(update(4070,{{Kind::Kill}}).cueHz == 83);
    CHECK(!update(4180,{}).cueLeft);
    const auto pin = update(4200,{Posted(1588708027u,12,5)});
    CHECK(pin.cueHz == 228 && pin.cueRight > pin.cueLeft);
    CHECK(update(4210,{{Kind::Pin}}).cueRight < pin.cueRight);
    CHECK(update(4220,{Posted(3465931315u,12,6)}).cueHz == 112);
    CHECK(update(4240,{{Kind::Unlock},{Kind::Pin}}).cueRight < .43f);
    CHECK(!update(4250,{},Mode::Silent).cueHz);
    CHECK(!update(4260,{{Kind::Tear,0,0,4020}}).cueHz);
    CHECK(!update(4270,{{Kind::Catch}},Mode::Menu).cueHz);
    const auto tear = update(4280,{{Kind::Tear}},Mode::Scripted);
    CHECK(tear.cueLeft > 0 && update(4300,{}).cueHz > tear.cueHz);
    CHECK(!update(4310,{},Mode::Gameplay,1,true).cueHz);
    CHECK(pcm(rideMix,false,true) != pcm({},false,true));
    CHECK(pcm(tear,true,false) != pcm({},true,false));
    CHECK(pcm(crash,false,true) != pcm(rideMix,false,true));
    const auto sample = pcm(breeze, false, true);
    float left = 0, right = 0;
    bool clean = true;
    for (size_t i = 0; i < sample.size(); i += 4) {
        left += std::abs(sample[i+2]); right += std::abs(sample[i+3]);
        clean &= !sample[i] && !sample[i+1] && std::isfinite(left) && std::isfinite(right);
    }
    CHECK(clean && right > left && left > 0);
    CHECK(pcm(hit,true,false) != pcm({},true,false));
    CHECK(pcm({},false,true) == std::vector<float>(4800 * 4));
}

void TestMovingStructures() {
    using namespace bsi_ds;
    using namespace bsi_ds::scene;
    using immersion::Mode;
    g_currentSuite = "Moving structures, docking, transport and structural impacts";
    std::printf("[SUITE] %s\n", g_currentSuite.c_str());
    Tracker tracker;
    View camera{0,0,0,0,true};
    GameStateSnapshot player{};
    player.inGameplay = player.playerAlive = true;
    player.inMenu = false;
    Batch batch;
    auto step = [&](uint64_t at, std::initializer_list<Signal> list, Mode mode = Mode::Gameplay,
                    bool reset = false, float gain = .5f) {
        batch.Clear();
        for (auto s : list) { if (!s.ms) s.ms = at; batch.Push(s); }
        return tracker.Update(batch,camera,player,mode,at,gain,reset);
    };
    const auto prep = Posted(1462399051u,31,11);
    const auto end = Posted(1428200943u,31,12);
    CHECK(Posted(2285420808u,31,5).kind == Kind::None); // mix change only
    CHECK(Posted(2844248713u,31,5).kind == Kind::None);
    CHECK(Posted(1462399051u,31,0).kind == Kind::None);
    CHECK(Posted(1206218482u,31,10).kind == Kind::Depart);
    CHECK(Posted(4040531153u,31,10).kind == Kind::Move);
    CHECK(Posted(3690824147u,31,10).kind == Kind::Approach);
    CHECK(Posted(2105348656u,31,10).kind == Kind::BridgeSeat);
    const auto plain = step(1000,{end});
    CHECK(plain.cueLeft > 0 && tracker.StructureCue().kind == Kind::Latch);
    const auto teeth = step(1200,{Posted(2117082481u,31,13)});
    CHECK(teeth.cueRight > teeth.cueLeft);
    const auto tooth = step(1330,{});
    CHECK(tooth.cueLeft > tooth.cueRight);
    tracker.Reset();
    // Replay the authored 1.628 s preparation-to-seat interval. Keep the
    // view live so the normal 250 ms discontinuity protection still applies.
    const auto early = step(2000,{prep},Mode::Scripted);
    for (unsigned t=2010; t<3600; t+=10) step(t,{},Mode::Scripted);
    CHECK(step(3600,{}).cueLeft > 2*early.cueLeft);
    const auto dock = step(3628,{end,end});
    CHECK(tracker.StructureCue().kind == Kind::Docked && dock.cueLeft > 2*plain.cueLeft);
    CHECK(dock.cueRight == dock.cueLeft);
    CHECK(step(3670,{end}).cueLeft < dock.cueLeft);
    CHECK(step(3820,{}).cueHz < dock.cueHz);
    CHECK(step(4000,{}).cueLeft > 0);
    CHECK(!step(4220,{}).cueLeft);
    CHECK(step(4250,{end}).cueLeft == plain.cueLeft); // proof consumed
    for (auto stop : {Signal{Kind::StopObject,31}, Signal{Kind::StopObject,globalObject},
                      Signal{Kind::StopInstance,0,11}}) {
        tracker.Reset();
        step(5000,{prep});
        CHECK(!step(5100,{stop}).cueLeft);
        CHECK(step(5200,{end}).cueLeft == plain.cueLeft);
    }
    tracker.Reset();
    step(5300,{prep});
    CHECK(step(5500,{Posted(1428200943u,52,12)}).cueLeft == plain.cueLeft);
    CHECK(step(5655,{end}).cueLeft == dock.cueLeft);
    CHECK(!step(5660,{{Kind::StopInstance,0,12}}).cueLeft);
    tracker.Reset();
    step(6000,{prep});
    for (unsigned t=6200; t<=8600; t+=200) step(t,{});
    CHECK(step(8610,{end}).cueLeft == plain.cueLeft);
    tracker.Reset();
    step(9000,{prep});
    player.paused = true;
    CHECK(!step(9100,{},Mode::Menu).cueLeft);
    player.paused = false;
    CHECK(step(9200,{end}).cueLeft == plain.cueLeft);
    step(9400,{prep});
    CHECK(!step(9600,{end},Mode::Gameplay,true).cueLeft);
    CHECK(step(9610,{end}).cueLeft == plain.cueLeft);
    CHECK(!step(9700,{prep},Mode::Gameplay,false,0).cueLeft);
    CHECK(!step(9900,{{Kind::Position,31,0,0,0,0,5500},end}).cueLeft);
    tracker.Reset();
    CHECK(!step(10000,{{Kind::Obstruction,31,0,0,1},prep}).cueLeft);
    CHECK(step(10200,{{Kind::Obstruction,31},end}).cueLeft == plain.cueLeft);

    for (const auto& m : machines) {
        if (m.kind < Kind::Transit || m.kind > Kind::Bridge) continue;
        tracker.Reset();
        const auto start = Posted(m.play,42,100);
        CHECK(start.source == m.play && start.kind == m.kind);
        const auto low = step(11000,{start});
        CHECK(low.machine > 0 && step(11200,{}).machine > low.machine);
        CHECK(step(11210,{Posted(m.play,42,101),{Kind::StopInstance,0,100}}).machine > 0);
        CHECK(!step(11300,{Posted(m.stop,42,102)}).machine);
        step(11400,{start});
        for (unsigned t=11600; t<=35400; t+=200) step(t,{});
        CHECK(!step(35410,{}).machine);
    }
    tracker.Reset();
    const auto crash = step(36000,{Posted(4205172318u,7,10),Posted(1309183480u,7,11)});
    CHECK(crash.cueHz == 38 && crash.cueRight > 0 && !crash.additional[0].right);
    CHECK(step(36050,{Posted(1309183480u,7,12)}).cueLeft < crash.cueLeft);
    CHECK(step(36200,{{Kind::Hit}}).additional[0].right > 0);
    CHECK(!step(36300,{},Mode::Silent).cueLeft);

    // Check the actual grip samples at 48 kHz, including the ramp, impact
    // and return to silence. Nothing reaches an output device.
    DualSenseHapticSynth synth;
    synth.Reset();
    float peaks[4]{};
    bool clean = true;
    for (unsigned t=0; t<2800; t+=8) {
        const auto now = 40000+t;
        player.timestampMs = now;
        player.scene = t == 0 ? step(now,{prep}) : t == 1624 ? step(now,{end}) : step(now,{});
        synth.UpdateContinuous(player,1.f,now);
        std::array<float,384*4> pcm{};
        synth.Render4Ch(pcm.data(),384,48000);
        auto& peak = peaks[t<1624 ? 0 : t<1800 ? 1 : t<2224 ? 2 : 3];
        for (size_t i=0; i<pcm.size(); i+=4) {
            clean &= !pcm[i] && !pcm[i+1] && std::isfinite(pcm[i+2]) && std::isfinite(pcm[i+3]);
            if (t<2224 || t>=2600)
                peak = std::max({peak,std::abs(pcm[i+2]),std::abs(pcm[i+3])});
        }
    }
    CHECK(clean && peaks[0] > .01f && peaks[1] > peaks[0]*1.4f && peaks[1] < .5f);
    CHECK(peaks[2] > .005f && peaks[2] < peaks[1] && peaks[3] < .0001f);
    std::printf("  Dock PCM peaks: approach %.4f, seat %.4f, tail %.4f, settled %.6f\n",
                peaks[0],peaks[1],peaks[2],peaks[3]);
}

// Simulate callback ordering and contention without an engine, pad or device.
void TestSceneRegressions() {
    using namespace bsi_ds;
    using namespace bsi_ds::scene;
    using Mode = immersion::Mode;
    using E = GameEventType;
    namespace ex = bsi_ds::hooks::exploration;
    g_currentSuite = "Scene admission, recovery, concurrent capture and source arbitration";
    std::printf("[SUITE] %s\n", g_currentSuite.c_str());

    Tracker t;
    View camera{0,0,0,0,true};
    GameStateSnapshot s{};
    s.playerAlive = s.inGameplay = true;
    s.inMenu = false;
    Batch batch;
    auto go = [&](uint64_t now, std::initializer_list<Signal> list, Mode mode = Mode::Gameplay,
                  bool changedWorld = false) {
        batch.Clear();
        for (auto e : list) { e.ms = now; batch.Push(e); }
        return t.Update(batch,camera,s,mode,now,.5f,changedWorld);
    };
    const Signal nearPos{Kind::Position,1,0,0,0,0,10}, farPos{Kind::Position,1,0,0,0,0,8000};
    const auto lift = Posted(machines[0].play,1,10);
    const Signal stop{Kind::StopInstance,0,10};
    const auto rail = Posted(3951177568u,7,55);
    CHECK(!go(1000,{lift,farPos}).machine);
    CHECK(go(1010,{nearPos}).machine > 0);
    CHECK(!go(1020,{{Kind::Obstruction,1,0,0,1,1}}).machine);
    CHECK(go(1030,{{Kind::Obstruction,1}}).machine > 0);
    CHECK(!go(1040,{farPos}).machine);
    CHECK(!go(1050,{stop,nearPos}).machine);
    CHECK(go(1060,{nearPos,{Kind::Position,129,0,0,0,0,30},Posted(1035816334u,1,7)}).impactLeft > 0);
    CHECK(go(1070,{lift}).machine > 0);
    s.paused = true;
    CHECK(!go(1080,{},Mode::Silent).machine && !go(1090,{},Mode::Menu).machine);
    GameStateSnapshot frozen{};
    frozen.paused = true;
    frozen.worldEpoch = 1;
    CHECK(!t.Update(batch,camera,frozen,Mode::Menu,1095,.5f).machine);
    s.paused = false;
    CHECK(go(1100,{nearPos}).machine > 0);
    s.paused = true;
    CHECK(!go(1110,{stop},Mode::Menu).machine);
    s.paused = false;
    CHECK(!go(1120,{}).machine);
    CHECK(go(1130,{lift}).machine > 0);
    CHECK(!go(1140,{},Mode::Gameplay,true).machine && !go(1150,{}).machine);
    s.timestampMs = 1150;
    s.horizontalSpeedUu = 600;
    CHECK(!go(1160,{rail}).rail);
    s.onSkyline = true;
    CHECK(go(1170,{}).rail > 0);
    s.onSkyline = false;
    CHECK(!go(1180,{}).rail);
    CHECK(!go(1190,{rail,{Kind::StopInstance,0,55}}).rail);
    s.onSkyline = true;
    CHECK(!go(1200,{}).rail);
    s.onSkyline = false;
    go(1210,{});
    go(1220,{rail});
    s.onSkyline = true;
    CHECK(!go(1320,{}).rail);
    s.onSkyline = false;

    t.Reset();
    CHECK(go(1400,{lift}).machine > 0);
    Mailbox mail;
    mail.Push({Kind::Kill,0,0,1410});
    for (unsigned i=0;i<1400;++i)
        mail.Push({Kind::Position,i%140,0,1410,float(i),0,10});
    mail.Drain(batch);
    const auto full = t.Update(batch,camera,s,Mode::Gameplay,1410,.5f);
    bool newest = true;
    for (size_t i=0;i<batch.valueCount;++i)
        newest &= batch.values[i].x == float(1260 + batch.values[i].object);
    CHECK(newest && !batch.missedValues && !batch.missedEvents && batch.valueCount == 140);
    CHECK(full.machine > 0 && full.cueRight > 0);
    for (unsigned i=0;i<1800;++i) mail.Push({Kind::Position,i,0,1415,0,0,10});
    mail.Push({Kind::Catch,0,0,1415});
    mail.Drain(batch);
    CHECK(batch.missedValues && !batch.missedEvents && batch.count == 1);
    const auto saturated = t.Update(batch,camera,s,Mode::Gameplay,1415,.5f);
    CHECK(saturated.caughtItem && saturated.cueRight > 0);
    for (unsigned i=0;i<240;++i) mail.Push({Kind::Hit,0,0,1420});
    mail.Push({Kind::StopInstance,0,10,1420});
    mail.Drain(batch);
    CHECK(batch.missedEvents && !batch.missedStops);
    CHECK(!t.Update(batch,camera,s,Mode::Gameplay,1420,.5f).machine);
    CHECK(go(1440,{lift}).machine > 0);
    batch.Clear();
    batch.missedStops = 1;
    batch.Push({Kind::Catch,0,0,1450});
    const auto guarded = t.Update(batch,camera,s,Mode::Gameplay,1450,.5f);
    CHECK(!guarded.machine && guarded.caughtItem);
    // Each producer has unique instances. A consumer must never see half a
    // signal, a duplicate, or a silent loss even when draining between writes.
    std::atomic<unsigned> done{0};
    auto produce = [&](unsigned id) {
        for (unsigned i=0; i<500; ++i) mail.Push({Kind::Hit,id,id*500+i,1500+i});
        done.fetch_add(1);
    };
    std::thread p0(produce,0), p1(produce,1), p2(produce,2);
    std::array<bool,1500> seen{};
    unsigned total = 0, lost = 0;
    bool intact = true;
    auto drain = [&] {
        mail.Drain(batch);
        lost += batch.missedEvents;
        for (size_t i = 0; i < batch.count; ++i) {
            const auto& q = batch.items[i];
            if (q.instance >= seen.size() || seen[q.instance] || q.object != q.instance/500 ||
                q.ms != 1500 + q.instance%500 || q.kind != Kind::Hit) intact = false;
            else seen[q.instance] = true;
            ++total;
        }
    };
    while (done.load() != 3) { drain(); std::this_thread::yield(); }
    p0.join(); p1.join(); p2.join(); drain();
    CHECK(intact && total && total+lost == seen.size());
    t.Reset();
    Signal clock{Kind::Kill};
    clock.origin = Origin::Clock;
    CHECK(go(1600,{{Kind::HeadKill}}).cueRight > 0);
    const auto before = go(1700,{});
    CHECK(go(1700,{clock}).cueRight == before.cueRight);
    CHECK(go(1900,{clock}).cueRight > 0);
    t.Reset();
    const auto opening = go(2000,{Posted(866732954u,301,44)});
    const auto confirmed = go(2004,{{Kind::StopInstance,0,44},{Kind::Unlock}});
    CHECK(confirmed.cueRight > 0 && confirmed.cueRight < opening.cueRight);
    t.Reset();
    auto first = go(2100,{{Kind::Tear}},Mode::Scripted);
    auto both = go(2110,{{Kind::Hit}});
    CHECK(first.cueLeft > 0 && both.cueLeft > 0 && both.additional[0].right > 0);
    CHECK(!go(2120,{},Mode::Menu).cueLeft);
    auto render = [](SceneTexture texture, std::vector<GameEvent> events) {
        audio::RenderCommands commands;
        DualSenseHapticSynth synth;
        synth.Reset();
        std::vector<GameEvent> scratch;
        std::vector<float> result(4800*4);
        ModConfig cfg;
        cfg.enableSceneHaptics = true;
        GameStateSnapshot snap{};
        snap.inGameplay = snap.playerAlive = true;
        snap.inMenu = false;
        snap.scene = texture;
        commands.Submit(snap,events,cfg,1000,0,0,0);
        commands.Apply(synth,scratch);
        synth.Render4Ch(result.data(),4800,48000);
        return result;
    };
    const auto loop = go(2200,{{Kind::NativeLoop,0,0,0,1}});
    GameEvent motor{E::VanillaRumbleAmbient,1000};
    motor.param1 = motor.param2 = .45f;
    CHECK(loop.ownsRumble && render(loop,{motor}) == render(loop,{}));
    CHECK(render({},{motor}) != render({},{}));
    auto handoff = go(2400,{{Kind::Catch}});
    ex::Interactions resources;
    for (int i = 0; i <= 2; ++i) {
        s.timestampMs = 2200 + i*100;
        resources.Sample(s,{i == 2 ? 80.f : 50.f});
    }
    CHECK(resources.Take(2401,true).type == E::None);
    CHECK(resources.Take(2420,false).type == E::Interaction);
    GameEvent item{E::Interaction,1000};
    item.intParam = int(InteractionKind::Health);
    CHECK(handoff.caughtItem && render(handoff,{item}) == render(handoff,{}));
    item.intParam = int(InteractionKind::Crouch);
    CHECK(render(handoff,{item}) != render(handoff,{}));
    CHECK(!go(2641,{}).caughtItem);

    ex::Navigation nav;
    GameStateSnapshot menu = s;
    menu.worldEpoch = 9;
    menu.paused = true;
    menu.timestampMs = 3000;
    nav.Poll(menu,3000,0,0,0);
    nav.Observe({70,12,1,0,0,1,2,true},3098);
    nav.Poll(menu,3100,0x2000,0,0);
    auto resumed = menu;
    resumed.paused = false;
    resumed.timestampMs = 3101;
    nav.Sync(resumed);
    auto returned = nav.Take(3102);
    CHECK(!returned.menuActive && returned.event.type == E::MenuBack);
    std::vector<GameEvent> out{returned.event};
    immersion::Filter(out,Mode::Gameplay,ModConfig{});
    CHECK(out.size()==1 && nav.Take(3103).event.type==E::None);

    hooks::capture::TrapState trap;
    CHECK(trap.Ready() && !trap.Sample(true) && trap.Consume(0));
    CHECK(!trap.Sample(true) && !trap.Consume(0));
    CHECK(!trap.Sample(false) && trap.Sample(true) && !trap.Ready());
    hooks::capture::MeleeSwing swing{&trap};
    CHECK(!swing.Hit(&s,3) && !swing.Hit(&trap,1) && !swing.confirmed);
    CHECK(swing.Hit(&trap,3) && swing.Result(true)==E::MeleeHit);
}
