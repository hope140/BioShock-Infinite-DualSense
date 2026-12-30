#pragma once

void TestWorldTransitions() {
    using namespace bsi_ds::scene;
    using immersion::Mode;
    g_currentSuite = "World changes, delayed packets, frozen clocks and rail ownership";
    auto s = MakeBaseGameplayState();
    s.worldEpoch = 7;
    Tracker tracker;
    Batch batch;
    View view{0,0,0,0,true};
    auto frame = [&](uint64_t now, std::initializer_list<Signal> input, Mode mode = Mode::Gameplay) {
        batch.Clear();
        for (auto e : input) {
            if (!e.ms) e.ms = now;
            if (!e.world) e.world = s.worldEpoch;
            batch.Push(e);
        }
        return tracker.Update(batch,view,s,mode,now,1);
    };
    auto pos = Signal{Kind::Position,42,0,0,0,0,10};
    auto lift = Posted(machines[0].play,42,51);
    const auto level = frame(1000,{pos,lift}).machine;
    CHECK(level > 0);
    ++s.worldEpoch;
    CHECK(!frame(1010,{pos}).machine); // same pawn address after a reload
    CHECK(frame(1020,{pos,lift}).machine == level);
    s.paused = true;
    frame(1040,{},Mode::Menu);
    CHECK(!frame(20000,{},Mode::Menu).machine);
    s.paused = false;
    CHECK(frame(20100,{pos}).machine == level);
    s.paused = true;
    frame(20110,{},Mode::Menu);
    frame(20120,{{Kind::StopInstance,0,51}},Mode::Silent);
    s.paused = false;
    CHECK(!frame(20130,{pos}).machine);
    frame(20140,{pos,lift});
    view.x = 5000;
    s.timestampMs = 20150;
    pos.z = 5010;
    CHECK(frame(20150,{pos,lift}).machine == level); // new start on the cut
    view.x = 0;
    pos.z = 10;
    CHECK(!frame(20160,{pos}).machine);
    s.playerAlive = false;
    CHECK(!frame(20170,{pos,lift}).machine);
    s.playerAlive = true;
    CHECK(!frame(20180,{pos}).machine);
    s.inLoading = true;
    CHECK(!frame(20190,{pos,lift}).machine);
    s.inLoading = false;
    CHECK(!frame(20200,{pos}).machine);
    tracker.Reset();
    frame(20300,{{Kind::StopObject,42}});
    auto late = lift;
    late.ms = 20290;
    CHECK(!frame(20310,{pos,late}).machine);
    CHECK(frame(20320,{pos,lift}).machine == level);
    CHECK(frame(20330,{{Kind::StopObject,42,0,20305}}).machine == level);
    frame(20340,{{Kind::StopObject,42}});
    auto old = pos;
    old.ms = 20338;
    const auto glass = Posted(1035816334u,42,60);
    CHECK(!frame(20345,{old,glass}).impactLeft);
    CHECK(frame(20350,{pos,glass}).impactLeft > 0);
    batch.Clear();
    batch.missedStops = 1;
    CHECK(!tracker.Update(batch,view,s,Mode::Gameplay,20351,1).impactLeft);
    CHECK(!frame(20355,{glass}).impactLeft);
    CHECK(tracker.Stats().lostStops && tracker.Stats().retired >= 2 && tracker.Stats().cuts == 2);
    // A stop published by an interrupted producer can arrive at resume.
    tracker.Reset();
    frame(20360,{pos,lift});
    s.paused = true;
    frame(20365,{},Mode::Menu);
    s.paused = false;
    CHECK(!frame(20395,{pos,{Kind::StopInstance,0,51,20366}}).machine);
    tracker.Reset();
    s.onSkyline = true;
    s.horizontalSpeedUu = 600;
    auto travel = Posted(loops[0].play,9,4);
    auto brake = Posted(loops[2].play,9,5);
    auto throttle = Signal{Kind::Throttle,9,0,0,1};
    const auto cruise = frame(20400,{travel}).rail;
    const auto loaded = frame(20410,{brake,throttle}).rail;
    CHECK(loaded > cruise && cruise > 0);
    CHECK(!frame(20420,{{Kind::StopInstance,0,4}}).rail);
    travel.instance = 6;
    CHECK(frame(20430,{travel}).rail == cruise); // no old brake, throttle
    tracker.Reset();
    s.onSkyline = false;
    s.timestampMs = 20500;
    CHECK(!frame(20500,{brake,throttle,travel}).rail);
    s.onSkyline = true;
    CHECK(frame(20520,{}).rail == loaded);
    tracker.Reset();
    s.onSkyline = false;
    s.timestampMs = 20530;
    frame(20530,{brake,travel,throttle});
    frame(20535,{{Kind::StopInstance,0,5},{Kind::StopInstance,0,6}});
    s.onSkyline = true;
    CHECK(!frame(20540,{}).rail);
    tracker.Reset();
    frame(20550,{travel,throttle});
    CHECK(frame(20560,{{Kind::Throttle,12,0,0,0}}).rail > cruise);
    // A stop received while paused must also clear the ancillary loop.
    frame(20561,{brake});
    s.paused = true;
    frame(20562,{Posted(loops[2].stop,9,8)},Mode::Menu);
    s.paused = false;
    CHECK(frame(20563,{}).rail == cruise);
    // A delayed callback from an old world cannot overwrite a current position.
    Mailbox inbox;
    auto point = pos;
    point.world = s.worldEpoch;
    point.ms = 20570;
    inbox.Push(point);
    point.world--;
    point.z = 5000;
    inbox.Push(point);
    auto hit = glass;
    hit.ms = 20570;
    hit.world = s.worldEpoch;
    inbox.Push(hit);
    inbox.Drain(batch);
    CHECK(batch.valueCount == 2);
    CHECK(tracker.Update(batch,view,s,Mode::Gameplay,20570,1).impactLeft > 0);
    tracker.Reset();
    s.onSkyline = false;
    auto delayed = lift;
    delayed.sequence = inbox.Issue();
    delayed.ms = 20580;
    inbox.Push({Kind::StopObject,42,0,20580});
    inbox.Drain(batch);
    tracker.Update(batch,view,s,Mode::Gameplay,20580,1);
    inbox.Push(delayed);
    inbox.Drain(batch);
    CHECK(!tracker.Update(batch,view,s,Mode::Gameplay,20581,1).machine);
    delayed.sequence = 0;
    inbox.Push(delayed);
    inbox.Drain(batch);
    CHECK(tracker.Update(batch,view,s,Mode::Gameplay,20582,1).machine > 0);
    tracker.Reset();
    frame(20600,{pos,lift});
    // Repeated polling with no new position must never promote an unlocated source.
    float tail = 0;
    for (uint64_t t = 20700; t <= 67000; t+=100) {
        const float machine = frame(t,{}).machine;
        if (t >= 20900) tail += std::abs(machine);
    }
    CHECK(tail == 0);
    CHECK(frame(67010,{lift}).machine > 0);
    for (uint64_t t=67100; t<=68900; t+=100) frame(t,{});
    CHECK(!frame(68910,{pos}).machine);
    Signal strength{Kind::WindIntensity,7,0,68920,1};
    strength.sequence = 11;
    Signal volume{Kind::WindVolume,7,0,68920,1};
    volume.sequence = 12;
    const auto wind = frame(68920,{strength,volume}).windLeft;
    CHECK(wind > 0);
    strength.x = 0;
    strength.sequence = 10;
    CHECK(frame(68921,{strength}).windLeft == wind);
    Signal stopWind{Kind::StopObject,7,0,68920};
    stopWind.sequence = 9;
    CHECK(frame(68922,{stopWind}).windLeft == wind);
    CHECK(!frame(68923,{{Kind::StopObject,7}}).windLeft);
    // A single attack can hit multiple targets. Deduplication is per victim.
    tracker.Reset();
    Signal head{Kind::Head};
    head.action = 11;
    head.target = 1;
    const auto first = frame(68000,{head});
    head.target = 2;
    CHECK(first.cueRight > 0 && frame(68005,{head}).cueRight == first.cueRight);
    head.kind = Kind::HeadKill;
    CHECK(frame(68020,{head}).cueRight < Texture(Kind::HeadKill).right);
    head.kind = Kind::Kill;
    CHECK(frame(68110,{head}).cueHz == 83);
    head.target = 3;
    CHECK(frame(68111,{head}).cueHz == 85);
    tracker.Reset();
    for (unsigned i=0;i<20;++i) {
        head.target = i+1;
        CHECK(frame(69000+i,{head}).cueHz == 85);
    }
    head.target = 1;
    CHECK(!frame(69160,{head}).cueHz);
}
