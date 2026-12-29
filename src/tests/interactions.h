#pragma once

void TestInteractions() {
    using namespace bsi_ds;
    using namespace bsi_ds::hooks::exploration;
    using K = InteractionKind;
    using E = GameEventType;
    g_currentSuite = "Exploration, resource changes, movement and action merging";
    std::printf("[SUITE] %s\n", g_currentSuite.c_str());
    GameStateSnapshot s{};
    s.inGameplay = s.playerAlive = true;
    s.inMenu = false;
    s.playerGeneration = s.weaponGeneration = s.vigorGeneration = 1;
    s.weapon = WeaponCategory::Pistol;
    s.vigor = VigorCategory::Possession;
    Readings r{50, .5f, 15, 20, 0, true, true};
    Interactions actions{};
    uint64_t now = 1000;
    auto sample = [&](unsigned dt = 20) {
        now += dt;
        s.timestampMs = now;
        actions.Sample(s, r);
    };
    auto wait = [&](unsigned ms = 500) {
        while (ms) {
            const auto dt = std::min(ms, 50u);
            sample(dt);
            ms -= dt;
            CHECK(actions.Take(now).type == E::None);
        }
    };
    auto notify = [&](K kind) { actions.Notify(kind, now); };
    auto expect = [&](K kind) {
        auto e = actions.Take(now);
        CHECK(e.type == E::Interaction && e.intParam == static_cast<int>(kind));
        CHECK(actions.Take(now).type == E::None);
    };
    wait();
    // One sweep of a container can generate all of these on separate frames.
    notify(K::Use);
    sample(10);
    notify(K::Container);
    CHECK(actions.Take(now).type == E::None);
    sample(10);
    notify(K::Pickup);
    r.ammo += 5;
    sample(10);
    expect(K::Ammo);
    sample(80);
    notify(K::Pickup);
    notify(K::Coins);
    CHECK(actions.Take(now).type == E::None);
    wait();
    for (auto k : {K::Use, K::Container, K::Pickup, K::Coins, K::Jump}) {
        notify(k);
        notify(k);
        sample(41);
        expect(k);
        wait();
    }
    // Item-specific cues supersede a generic grant in either order.
    notify(K::Pickup);
    r.health += 10;
    sample();
    expect(K::Health);
    for (int i = 0; i < 15; ++i) {
        ++r.health;
        sample(50);
        CHECK(actions.Take(now).type == E::None);
    }
    wait();
    r.salts += 5;
    sample();
    notify(K::Pickup);
    expect(K::Salts);
    wait();
    s.weaponReloading = true;
    r.ammo -= 4;
    sample();
    r.ammo += 4;
    s.weaponReloading = false;
    wait(); // staggered reload writes
    auto saved = r;
    r.health = r.shield = -1;
    r.salts = r.ammo = r.crouched = -1;
    sample();
    r = saved;
    r.shield = 1;
    wait(); // invalid readings and recovery
    r.shield = .63f;
    wait();
    r.shield = 1;
    sample();
    expect(K::ShieldFull);
    wait();
    r.shield = .999f;
    sample();
    r.shield = 1;
    wait(); // meter jitter
    s.weaponZoomed = true;
    sample();
    expect(K::ZoomIn);
    wait();
    s.weaponZoomed = false;
    sample();
    expect(K::ZoomOut);
    wait();
    r.gun = r.vigor = false;
    sample();
    ++s.weaponGeneration;
    ++s.vigorGeneration;
    r.gun = r.vigor = true;
    wait(); // same equipment after a transient empty read
    ++s.weaponGeneration;
    s.weapon = WeaponCategory::Carbine;
    r.ammo += 40;
    sample();
    CHECK(actions.Take(now).type == E::None);
    sample(60);
    expect(K::Weapon);
    wait();
    ++s.vigorGeneration;
    s.vigor = VigorCategory::ShockJockey;
    r.salts += 15;
    sample();
    sample(60);
    expect(K::Vigor);
    wait();
    r.crouched = 1;
    sample();
    expect(K::Crouch);
    wait();
    r.crouched = 0;
    sample();
    expect(K::Stand);
    wait();
    notify(K::Transfer);
    notify(K::Reverse);
    CHECK(actions.Take(now).type == E::None);
    s.onSkyline = true;
    sample();
    notify(K::Transfer);
    expect(K::Transfer);
    wait();
    notify(K::Reverse);
    expect(K::Reverse);
    s.onSkyline = false;
    wait();
    notify(K::Use);
    actions.Combat(now);
    sample();
    notify(K::Pickup);
    wait();
    notify(K::Container);
    sample(91);
    CHECK(actions.Take(now).type == E::None);
    for (auto flag : {&GameStateSnapshot::paused, &GameStateSnapshot::inLoading,
                      &GameStateSnapshot::inMenu, &GameStateSnapshot::inCinematic,
                      &GameStateSnapshot::inputLocked, &GameStateSnapshot::playerAlive}) {
        wait();
        notify(K::Use);
        s.*flag = !(s.*flag);
        sample();
        notify(K::Jump);
        CHECK(actions.Take(now).type == E::None);
        s.*flag = !(s.*flag);
        ++s.weaponGeneration;
        ++r.ammo;
        wait();
    }
    notify(K::Container);
    ++s.playerGeneration;
    sample();
    CHECK(actions.Take(now).type == E::None);
    wait();
    notify(K::Jump);
    sample(160);
    CHECK(actions.Take(now).type == E::None);

    std::vector<GameEvent> batch{{E::Footstep}, {E::Interaction}, {E::Interaction}};
    CHECK(NormalizeEventBatch(batch) == 2 && batch.front().type == E::Interaction);
    batch.push_back({E::WeaponFired});
    CHECK(NormalizeEventBatch(batch) == 1 && batch.front().type == E::WeaponFired);
    ModConfig c{};
    for (auto mode : {immersion::Mode::Menu, immersion::Mode::Scripted, immersion::Mode::Silent}) {
        batch = {{E::Interaction}};
        immersion::Filter(batch, mode, c);
        CHECK(batch.empty());
    }
    c.enableInteractions = false;
    batch = {{E::Interaction}, {E::Footstep}};
    immersion::Filter(batch, immersion::Mode::Gameplay, c);
    CHECK(batch.size() == 1 && batch.front().type == E::Footstep);
}
