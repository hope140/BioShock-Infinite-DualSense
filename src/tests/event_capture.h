#pragma once

// Synthetic object identities and sampled values only. No engine hooks or device I/O.
void TestEventCapture() {
    using namespace bsi_ds;
    namespace capture = bsi_ds::hooks::capture;
    g_currentSuite = "Event capture, resource edges, lifecycle and movement";
    std::printf("[SUITE] %s\n", g_currentSuite.c_str());

    int pc{}, pawn{}, cls{}, dlc{}, gun{}, alternate{}, vigor{};
    capture::Equipment slot{};
    CHECK(!slot.Observe(nullptr, nullptr));
    CHECK(slot.Observe(&gun, nullptr)); // archetype not ready yet
    CHECK(!slot.Observe(&gun, &cls) && slot.archetype == &cls);
    CHECK(!slot.Observe(&gun, nullptr) && slot.archetype == &cls);
    CHECK(slot.Observe(&gun, &dlc)); // engine reused the actor address
    CHECK(slot.Observe(&alternate, &dlc)); // same weapon category, different instance
    CHECK(slot.Observe(nullptr, nullptr) && slot.generation == 4);

    // A lighthouse inventory may expose the melee object while neither hand
    // holds an item. Index zero and the unsigned "no slot" sentinel are empty.
    using capture::Hand;
    int melee{};
    CHECK(!capture::IsHandIndex(0, patterns::kMgrMaxSlotIndex));
    CHECK(!capture::IsHandIndex(UINT32_MAX, patterns::kMgrMaxSlotIndex));
    CHECK(capture::IsHandIndex(1, patterns::kMgrMaxSlotIndex));
    CHECK(capture::IsHandIndex(patterns::kMgrMaxSlotIndex, patterns::kMgrMaxSlotIndex));
    CHECK(!capture::IsHandIndex(patterns::kMgrMaxSlotIndex + 1, patterns::kMgrMaxSlotIndex));
    capture::HandSlot current{&gun, true}, empty{nullptr, true}, unreadable{};
    CHECK(current.Matches(&gun, nullptr));
    CHECK(!current.Matches(&alternate, &alternate));
    CHECK(!empty.Matches(&gun, &gun));
    CHECK(unreadable.Matches(&gun, &gun));
    CHECK(!unreadable.Matches(&gun, nullptr));
    CHECK(!unreadable.Matches(&gun, &alternate));
    CHECK(!unreadable.Matches(nullptr, nullptr));
    CHECK(capture::ValidHand(&gun, &melee, &vigor, &pawn, &pawn, Hand::Gun, Hand::Gun));
    CHECK(capture::ValidHand(&vigor, &melee, &gun, &pawn, &pawn, Hand::Vigor, Hand::Vigor));
    CHECK(!capture::ValidHand(&melee, &melee, nullptr, &pawn, &pawn, Hand::Vigor, Hand::Vigor));
    CHECK(!capture::ValidHand(&gun, &melee, &gun, &pawn, &pawn, Hand::Gun, Hand::Gun));
    CHECK(!capture::ValidHand(&gun, &melee, nullptr, &pawn, &alternate, Hand::Gun, Hand::Gun));
    CHECK(!capture::ValidHand(&gun, &melee, nullptr, &pawn, &pawn, Hand::Gun, Hand::Vigor));
    CHECK(!capture::ValidHand(&gun, &melee, nullptr, &pawn, &pawn, Hand::Unknown, Hand::Gun));
    CHECK(capture::CanInspectMelee(ModConfig{}.enableDetailedMelee, true, true, &melee, &pawn, &pawn));
    CHECK(!capture::CanInspectMelee(false, true, true, &melee, &pawn, &pawn));
    CHECK(!capture::CanInspectMelee(true, false, false, &melee, &pawn, &pawn));
    CHECK(!capture::CanInspectMelee(true, true, true, &melee, &pawn, &alternate));
    CHECK(!capture::CanInspectMelee(true, true, true, nullptr, &pawn, &pawn));
    CHECK(capture::CanInspectMelee(true, true, false, &melee, &pawn, &pawn));
    CHECK(capture::CanInspectMelee(true, false, true, &melee, &pawn, &pawn));
    CHECK(capture::ValidFireMode(0) && capture::ValidFireMode(1));
    CHECK(!capture::ValidFireMode(2) && !capture::ValidFireMode(255));

    capture::SampleGate samples{};
    CHECK(samples.Begin(1000));
    samples.Finish();
    CHECK(!samples.Begin(1009));
    CHECK(samples.Begin(1010));
    CHECK(!samples.Begin(1020)); // Nested callback while resolving UE properties.
    samples.Finish();
    unsigned published = 0;
    for (unsigned call = 0; call < 20000; ++call) {
        if (!samples.Begin(2000 + call / 20)) continue;
        ++published;
        samples.Finish();
    }
    CHECK(published == 100); // 20k viewpoint calls over 1s at a 1ms timer resolution.
    CHECK(!samples.Begin(3050, false));
    CHECK(samples.Begin(3050, true)); // input resumed before the next idle poll
    samples.Finish();
    CHECK(!samples.Begin(3149, false));
    CHECK(samples.Begin(3150, false));
    samples.Finish();
    capture::ClassKey properties{};
    CHECK(properties.Changed(&cls));
    CHECK(!properties.Changed(nullptr) && !properties.Changed(&cls));
    CHECK(properties.Changed(&dlc));

    capture::PlayerLife life{};
    CHECK(life.Observe(&pc, &pawn, &cls, true, false));
    CHECK(!life.Observe(&pc, &pawn, &cls, true, false));
    CHECK(life.Observe(&pc, &pawn, &cls, false, false));
    CHECK(!life.Observe(&pc, &pawn, &cls, false, false));
    CHECK(life.Observe(&pc, &pawn, &cls, true, false)); // respawn, same address
    CHECK(life.Observe(&pc, &pawn, &cls, true, true));  // long sampling gap
    CHECK(life.Observe(&pc, &pawn, &dlc, true, false));
    CHECK(life.generation == 5);

    capture::FireAttempt shot{&gun};
    CHECK(!shot.Empty(1, false));
    CHECK(!shot.Empty(-1, false));
    CHECK(!shot.Empty(0, true));
    CHECK(shot.Empty(0, false));
    capture::FireAttempt nested{&vigor, &shot};
    nested.Consumed(&gun);
    CHECK(shot.consumed && !nested.consumed && !shot.Empty(0, false));
    CHECK(!nested.Insufficient(10, 10)); // last affordable cast
    CHECK(nested.Insufficient(9, 10));
    CHECK(!nested.Insufficient(-1, 10) && nested.Insufficient(0, 0));
    nested.Consumed(&vigor);
    nested.Ended(&vigor);
    CHECK(!nested.Insufficient(0, 10) && nested.ended && !shot.ended);

    capture::Reload reload{};
    CHECK(!reload.End());
    CHECK(reload.Start() && !reload.Start());
    CHECK(!capture::Reload::Inserted(true, 4, 4, 1));
    CHECK(capture::Reload::Inserted(true, 4, 5, 1));
    CHECK(capture::Reload::Inserted(true, 5, 6, 1));
    CHECK(!capture::Reload::Inserted(false, 4, 5, 0));
    CHECK(reload.End() && !reload.End());
    reload.Sample(true);
    reload.Sample(false);
    CHECK(!reload.End());

    capture::VigorHold hold{};
    CHECK(hold.Begin(1000) && !hold.Begin(1100));
    CHECK(hold.Update(1250, true, true, 0) && hold.Elapsed(1250) == 250);
    CHECK(!hold.Update(1251, true, true, 0));
    CHECK(!hold.Update(1500, true, true, 0)); // stale engine firing bit
    CHECK(!hold.End());
    CHECK(hold.Begin(1800) && hold.Elapsed(2120) == 320);
    CHECK(hold.End() && !hold.Update(2130, true, false, 0));
    CHECK(!hold.Update(2140, false, false, 0));
    CHECK(hold.Update(2150, true, false, 0) && hold.Elapsed(2150) == 0);

    GameStateSnapshot snap{};
    capture::VigorHold disconnected{};
    CHECK(disconnected.Begin(3000));
    CHECK(disconnected.Update(3020, true, true, 200));
    CHECK(!disconnected.Update(3060, true, false, 0));
    CHECK(!disconnected.Update(3090, true, true, 0) && !disconnected.since);
    CHECK(disconnected.Begin(3100) && disconnected.Elapsed(3110) == 10);
    capture::VigorHold keyboard{};
    CHECK(keyboard.Begin(3000) && keyboard.Update(3600, true, false, 0));

    capture::Shield shield{};
    float fraction = 0;
    shield.Discharge();
    CHECK(!shield.Update(snap, 2, 0, 100, fraction) && snap.shieldBroken);
    shield.Recharge();
    CHECK(!shield.Update(snap, 0, 20, 100, fraction) && snap.shieldRecharging);
    CHECK(!shield.Update(snap, 4, 100, 100, fraction) && !snap.shieldRecharging);
    CHECK(shield.Update(snap, 0, 80, 100, fraction) && std::fabs(fraction - .2f) < .0001f);
    CHECK(!shield.Update(snap, 0, 20, 50, fraction)); // a different meter
    shield.Recharge();
    CHECK(!shield.Update(snap, 0, -1, 0, fraction) && snap.shieldRecharging);
    CHECK(!shield.Update(snap, 0, -1, 0, fraction) && !snap.shieldRecharging);
    CHECK(!shield.Update(snap, 0, 15, 50, fraction)); // no previous valid sample

    CHECK(capture::PreloadLevel(0, 0) == 0 && capture::PreloadLevel(4, -1) == 0);
    CHECK(capture::PreloadLevel(5, 0) == 1 && capture::PreloadLevel(0, 2) == 2);
    CHECK(!capture::SecondaryCast(0, false) && !capture::SecondaryCast(255, false));
    CHECK(capture::SecondaryCast(0, true) && capture::SecondaryCast(1, false));
    capture::MeleeSwing swing{&gun};
    CHECK(swing.Result(false) == GameEventType::None);
    CHECK(swing.Result(true) == GameEventType::MeleeSwing);
    swing.confirmed = true;
    CHECK(swing.Result(true) == GameEventType::MeleeHit);
    CHECK(!swing.Miss(&alternate));
    CHECK(!swing.Miss(&gun) && swing.Result(true) == GameEventType::MeleeHit);
    swing = {&gun};
    CHECK(swing.Miss(&gun) && !swing.Miss(&gun));
    CHECK(swing.Result(true) == GameEventType::MeleeMiss);
    capture::Retry retry{};
    CHECK(retry.Try(0) && !retry.Try(499));
    CHECK(retry.Try(500) && retry.Try(1500) && retry.Try(3500));
    CHECK(!retry.Try(99999));

    capture::Movement movement{};
    capture::Position pos{};
    auto sample = [&](uint64_t t, uint8_t physics, float x) {
        snap.timestampMs = t;
        pos.x = x;
        return movement.Update(snap, physics, &pos, 0.01f);
    };
    CHECK(sample(100, 1, 0).type == GameEventType::None);
    CHECK(sample(110, 0x11, 9).type == GameEventType::SkylineAttach);
    CHECK(snap.onSkyline && std::fabs(snap.horizontalSpeedUu - 900.0f) < .01f);
    CHECK(sample(120, 0x11, 18).type == GameEventType::None);
    CHECK(sample(130, 2, 20).type == GameEventType::SkylineDetach);
    CHECK(sample(389, 1, 30).type == GameEventType::None);
    CHECK(sample(400, 2, 35).type == GameEventType::None);
    CHECK(sample(660, 1, 45).type == GameEventType::None); // No callback at the old time threshold.
    CHECK(sample(670, 0x11, 90000).type == GameEventType::None);
    CHECK(snap.horizontalSpeedUu == 0.0f);
    CHECK(movement.Update(snap, 1, nullptr, .01f).type == GameEventType::None);
    CHECK(sample(680, 0x11, 0).type == GameEventType::None);
    CHECK(sample(690, 2, 10).type == GameEventType::SkylineDetach);
    movement = {}; // gap, pause, load or new pawn
    CHECK(sample(2010, 1, 10).type == GameEventType::None);

    // A descent, however fast or long, must not manufacture a landing.
    auto descend = [&](uint64_t at, uint8_t physics, float dz) {
        pos.z += dz;
        CHECK(sample(at, physics, 10).type == GameEventType::None);
    };
    for (unsigned i = 1; i <= 100; ++i) descend(2010 + 10*i, 2, -15.f);
    descend(3020, 1, -3.f);
    for (unsigned kind : {0u,1u,3u,4u,5u,6u,7u,8u,9u,11u,258u})
        CHECK(movement.LandingEffect(kind,3021).type == GameEventType::None);
    const auto fast = movement.LandingEffect(2,3022);
    CHECK(fast.type == GameEventType::GroundLanding && fast.timestampMs == 3022);
    CHECK(fast.param1 == 1.f && fast.param2 == 1500.f);
    CHECK(movement.LandingEffect(10,3023).type == GameEventType::None);
    CHECK(movement.Update(snap, 1, nullptr, .01f).type == GameEventType::None);
    CHECK(movement.LandingEffect(2,3030).type == GameEventType::None);

    // Callback on either side of the ground sample. Short and long falls
    // with the same peak must produce the same impact, including crouch.
    auto fall = [&](unsigned frames, float dz, bool early, unsigned kind) {
        movement = {};
        pos = {};
        descend(4000, 1, 0);
        for (unsigned i = 1; i <= frames; ++i) descend(4000 + 10*i, 2, dz);
        const auto ground = 4010 + 10*frames;
        const auto at = early ? ground-1 : ground+15;
        if (!early) descend(ground, 1, 0);
        const auto contact = movement.LandingEffect(kind, at);
        CHECK(contact.type == GameEventType::GroundLanding && contact.timestampMs == at);
        if (early) descend(ground, 1, 0);
        CHECK(movement.LandingEffect(kind,ground+30).type == GameEventType::None);
        return contact;
    };
    const auto brief = fall(2,-8.f,true,10);
    const auto longFall = fall(120,-8.f,false,2);
    const auto soft = fall(120,-2.f,false,10);
    CHECK(brief.param2 == 800.f && brief.param1 == longFall.param1);
    CHECK(std::fabs(brief.param1 - 520.f/1100.f) < .0001f);
    CHECK(soft.param1 == .18f && soft.param1 < brief.param1 && brief.param1 < fast.param1);

    movement = {};
    descend(6000, 1, 0);
    descend(6010, 4, -2.f);
    descend(6020, 1, -10.f); // Last interval contains the fastest descent.
    CHECK(movement.LandingEffect(10,6060).param2 == 1000.f);
    descend(6200, 2, -15.f);
    descend(6210, 1, 0);
    descend(6350, 1, 0);
    const auto stale = movement.LandingEffect(2,6351);
    CHECK(stale.type == GameEventType::GroundLanding && stale.param2 == 0 && stale.param1 == .18f);
    descend(6500, 2, -15.f);
    descend(6510, 1, -9000.f); // Position discontinuity invalidates the peak.
    CHECK(movement.LandingEffect(2,6511).param2 == 0);
    descend(6700, 2, -15.f);
    movement = {};
    const auto freshPawn = movement.LandingEffect(10,6710);
    CHECK(freshPawn.type == GameEventType::GroundLanding && freshPawn.param1 == .18f);
}
