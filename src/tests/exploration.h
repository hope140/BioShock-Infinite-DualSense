#pragma once

// Synthetic XInput polls and UE positions. Does not start any game or device.
void TestExploration() {
    using namespace bsi_ds;
    namespace ex = bsi_ds::hooks::exploration;
    using Source = hooks::PadSource;
    using E = GameEventType;
    g_currentSuite = "Menu input and contact-only footsteps";
    std::printf("[SUITE] %s\n", g_currentSuite.c_str());

    GameStateSnapshot s{};
    ex::Capture input{};
    Source source = Source::Bridge;
    bool nativeAssigned = false;
    auto poll = [&](uint64_t now, uint16_t keys, int16_t lx = 0, int16_t ly = 0) {
        hooks::detail::PlayerInput pad{};
        pad.Observe(0, source != Source::Missing, now, 0, 0, keys, source);
        input.Poll(s, pad, nativeAssigned, lx, ly);
    };
    auto take = [&](uint64_t now) { return input.Take(s, source, nativeAssigned, now); };

    constexpr uint16_t up = 1, down = 2, right = 8, left = 4, a = 0x1000, b = 0x2000;
    CHECK(ex::MenuFor(s) == ex::Menu::None);
    CHECK(ex::IsGroundStep(0) && ex::IsGroundStep(3) && ex::IsGroundStep(8));
    CHECK(!ex::IsGroundStep(1) && !ex::IsGroundStep(2) && !ex::IsGroundStep(9) &&
          !ex::IsGroundStep(10) && !ex::IsGroundStep(11));
    s.timestampMs = 1000;
    s.worldEpoch = 4;
    ex::MenuView row{10,11,1,0,0,20,3,true};
    auto view = [&](uint64_t t, ex::MenuView state) { return input.ObserveMenu(s,state,t); };
    auto begin = [&](uint16_t key, ex::MenuView state) {
        input = {};
        poll(1000,0);
        view(1095,state);
        poll(1100,key);
    };
    auto result = [&](ex::MenuView next) {
        CHECK(!view(1102,next));
        CHECK(take(1103).event.type == E::None);
        view(1110,next);
        return take(1111).event.type;
    };
    for (const auto key : {up,down,right,left,a,b}) {
        begin(key,row);
        ex::MenuDecision decision{};
        CHECK(!input.ObserveMenu(s,row,1101,&decision) && decision == ex::MenuDecision::Unchanged);
        CHECK(result(row) == E::None); // redraw, inactive button or slider limit
        begin(key,row);
        CHECK(result({}) == E::None);
    }
    for (int fps : {30,60,120,240}) {
        begin(down,row);
        for (int frame=1; frame <= fps*4; ++frame) {
            const uint64_t now = 1100 + frame*1000/fps;
            CHECK(!view(now,row));
            poll(now,down);
            CHECK(take(now).event.type == E::None);
        }
        auto next = row;
        next.row = 2; // skip disabled
        CHECK(!view(5110,next));
        CHECK(view(5120,next));
        CHECK(take(5120).event.type == E::MenuNavigate);
        CHECK(take(5121).event.type == E::None);
    }
    auto other = row;
    begin(a,row);
    ++other.depth;
    CHECK(result(other) == E::None); // same top page, background activity only
    begin(a,row);
    poll(1101,a|b);
    ++other.page;
    CHECK(result(other) == E::None);
    auto disabled = row;
    disabled.enabled = false;
    begin(a,disabled);
    CHECK(result(other) == E::None);
    begin(a,row);
    CHECK(!view(1101,other) && !view(1102,row) && !view(1110,row));
    CHECK(take(1112).event.type == E::None);
    other = row;
    other.row = 4;
    begin(up,row);
    CHECK(result(other) == E::MenuNavigate); // wrap-around
    begin(up,row);
    poll(1101,0);
    CHECK(result(other) == E::None); // released before unrelated refresh
    begin(up,row);
    other.list++;
    CHECK(result(other) == E::None);
    begin(up,row);
    other = row;
    other.row = 1;
    other.enabled = false;
    CHECK(result(other) == E::None);
    other = row;
    ++other.value;
    begin(right,row);
    CHECK(result(other) == E::MenuNavigate);
    begin(left,row);
    CHECK(result(other) == E::None); // wrong direction
    begin(right,row);
    CHECK(!view(1102,other) && !view(1103,row) && !view(1111,row)); // reverted
    CHECK(take(1111).event.type == E::None);
    for (int k=0;k<6;++k) {
        auto invalid = other;
        if (k == 0) invalid.enabled = false;
        if (k == 1) ++invalid.option;
        if (k == 2) ++invalid.tab;
        if (k == 3) ++invalid.list;
        if (k == 4) ++invalid.row;
        if (k == 5) ++invalid.page;
        begin(right,row);
        CHECK(result(invalid) == E::None);
    }
    begin(a,row);
    other = row;
    ++other.page;
    ++other.depth;
    CHECK(result(other) == E::MenuConfirm);
    begin(b,other);
    CHECK(result(row) == E::MenuBack);
    begin(right,row);
    ++s.playerGeneration;
    CHECK(result(other) == E::None);
    begin(a,row);
    ++s.worldEpoch;
    CHECK(result(other) == E::None);
    begin(b,other);
    s.inLoading = true;
    CHECK(result(row) == E::None);
    s.inLoading = false;
    for (const bool pause : {false,true}) {
        for (const bool bt : {false,true}) {
            s.inGameplay = s.playerAlive = s.paused = s.inputLocked = pause;
            s.inMenu = !pause;
            input = {};
            for (int i=0;i<4;++i) {
                uint8_t bytes[78]{};
                const int shift = bt ? 1 : 0;
                bytes[0] = bt ? 0x31 : 0x01;
                bytes[1+shift] = 128;
                bytes[2+shift] = i < 2 ? 128 : 0;
                bytes[8+shift] = 8;
                BridgedXInputGamepad pad{};
                CHECK(ParseDualSenseInputReport(bytes,bt ? 78 : 64,true,0,pad,bt));
                const auto now = 1000 + 50*i;
                view(now,i == 3 ? other : row);
                poll(now,pad.wButtons,pad.sThumbLX,pad.sThumbLY);
                if (i==2) CHECK(pad.sThumbLY > 30000);
            }
            CHECK(take(1151).event.type == E::None); // page changed under a held stick
            input = {};
            poll(1000,0);
            view(1098,row);
            poll(1100,0,0,23000);
            auto next = row;
            next.row = 2;
            view(1101,next);
            view(1110,next);
            const auto change = take(1111);
            CHECK(change.menuActive && change.event.type == E::MenuNavigate && change.event.param2 == 1);
        }
    }
    begin(b,row);
    s.paused = false;
    s.timestampMs = 1110;
    ++s.playerGeneration;
    auto resumed = take(1111);
    CHECK(!resumed.menuActive && resumed.event.type == E::MenuBack && resumed.event.intParam == 1);
    CHECK(take(1112).event.type == E::None);
    s.paused = true;
    s.timestampMs = 1000;
    begin(a,row);
    s.paused = false;
    s.timestampMs = 1110;
    ++s.worldEpoch;
    CHECK(take(1111).event.type == E::None);
    s.paused = true;
    s.timestampMs = 1000;
    source = Source::Native;
    nativeAssigned = false;
    begin(a,row);
    CHECK(result(other) == E::None);
    nativeAssigned = true;
    begin(a,row);
    source = Source::Missing;
    CHECK(result(other) == E::None);
    s.inputLocked = false;
    s.paused = false;
    nativeAssigned = false;
    source = Source::Bridge;
    int pawn = 0;
    auto walk = [&](uint64_t start, float rate, unsigned dt, uint8_t physics, bool contacts = true) {
        input = {};
        unsigned count = 0;
        unsigned nextContact = 500;
        for (unsigned ms = 0; ms <= 10000; ms += dt) {
            const auto now = start + ms;
            s.timestampMs = now;
            poll(now, 0);
            hooks::capture::Position pos{ms * rate * 0.001f, 0, 0};
            input.Sample(s, physics, &pos);
            const bool notified = contacts && ms >= nextContact;
            if (notified) {
                input.PlayerEffect(&pawn, &pawn, now);
                nextContact += 500;
            }
            const auto step = take(now);
            if (step.event.type == E::None) continue;
            CHECK(notified && step.event.param2 == 1.f);
            CHECK(!step.menuActive && step.event.type == E::Footstep && step.event.timestampMs == now);
            CHECK(step.event.intParam == static_cast<int>(count % 2));
            CHECK(step.event.param1 > 0 && step.event.param1 <= 1);
            if (rate <= 340) CHECK(step.event.param1 >= 0.28f && step.event.param1 <= 0.78f);
            if (rate >= 600) CHECK(step.event.param1 >= 0.85f);
            CHECK(take(now).event.type == E::None);
            ++count;
        }
        return count;
    };
    // Same number of ground notifications at every speed. Motion alone
    // stays silent even if no player effect ever arrives.
    for (const unsigned dt : {10u, 16u, 33u, 50u}) {
        for (const float speed : {160.f,240.f,410.f,600.f,900.f}) {
            CHECK(walk(8000,speed,dt,1,false) == 0);
            CHECK(walk(8000,speed,dt,1) == (10000u/dt*dt)/500u);
        }
    }
    CHECK(walk(23000, 0, 10, 1) == 0);
    CHECK(walk(28000, 5, 20, 1) == 0);
    CHECK(walk(33000, 240, 20, 2) == 0);
    CHECK(walk(38000, 240, 20, 0x11) == 0);
    CHECK(walk(43000, 240, 20, 4) == 0);
    CHECK(walk(48000, 8000, 20, 1) == 0); // Teleport-sized discontinuities.
    for (auto flag : {&GameStateSnapshot::inLoading, &GameStateSnapshot::paused,
                      &GameStateSnapshot::inCinematic, &GameStateSnapshot::inputLocked,
                      &GameStateSnapshot::isFalling, &GameStateSnapshot::onSkyline,
                      &GameStateSnapshot::playerAlive}) {
        s.*flag = !(s.*flag);
        CHECK(walk(53000, 230, 20, 1) == 0);
        s.*flag = !(s.*flag);
    }
    source = Source::Native;
    CHECK(walk(58000, 230, 20, 1) == 0); // Physical Xbox not assigned to the mod.

    // A pending step cannot survive loss of the player, a gap, or a switch to UI.
    ex::Footsteps steps;
    auto ground = [&](uint64_t at, float x) {
        s.timestampMs = at;
        const hooks::capture::Position pos{x, 0, 0};
        steps.Sample(s, 1, &pos);
    };
    // Repeated stop-start movements alone never create contacts.
    float x = 0;
    bool silent = true;
    for (unsigned ms = 0; ms <= 5000; ms += 10) {
        const bool moving = ms % 560 < 410;
        if (moving) x += 2.4f;
        ground(60000 + ms, x);
        silent &= steps.Take(s.timestampMs).type == E::None;
    }
    CHECK(silent);
    // Keep actual contacts pending across the transition checks below.
    steps = {};
    ground(65000, 0);
    ground(65050, 30);
    ground(65100, 60);
    ground(65200, 120);
    CHECK(steps.Take(65200).type == E::None);
    ground(65260, 156);
    ground(65300, 180);
    steps.PlayerEffect(65300);
    auto pending = steps;
    CHECK(pending.Take(65300).type == E::Footstep);
    ++s.playerGeneration;
    ground(65320, 160);
    CHECK(steps.Take(65320).type == E::None);
    ground(65420, 210);
    steps.PlayerEffect(65420);
    ground(65800, 260);
    CHECK(steps.Take(65800).type == E::None);
    ground(65900, 320);
    ground(66000, 380);
    ground(66100, 440);
    ground(66120, 452);
    steps.PlayerEffect(66120);
    pending = steps;
    CHECK(pending.Take(66120).type == E::Footstep);
    s.paused = true;
    ground(66130, 458);
    CHECK(steps.Take(66130).type == E::None);
}

void TestStepSync() {
    using namespace bsi_ds;
    using E = GameEventType;
    using Source = hooks::PadSource;
    g_currentSuite = "Player step effects, duplicate rejection and silent gaps";
    std::printf("[SUITE] %s\n", g_currentSuite.c_str());
    GameStateSnapshot s{};
    s.inGameplay = s.playerAlive = true;
    s.inMenu = false;
    hooks::exploration::Capture in{};
    int player = 1, npc = 2;
    auto sample = [&](uint64_t now, float x, uint8_t physics = 1) {
        s.timestampMs = now;
        hooks::detail::PlayerInput pad{};
        pad.Observe(0, true, now, 0, 0, 0, Source::Bridge);
        in.Poll(s, pad, false);
        const hooks::capture::Position pos{x, 0, 0};
        in.Sample(s, physics, &pos);
    };
    auto take = [&](uint64_t now) { return in.Take(s, Source::Bridge, false, now).event; };
    auto effect = [&](uint64_t now) { in.PlayerEffect(&player, &player, now); };

    // Irregular real contacts determine cadence independently of speed.
    // Extra calls for another pawn and duplicate dispatches must stay silent.
    constexpr unsigned cues[] = {210, 740, 1230, 1910, 2260, 2600, 2840, 3050, 3360, 3610, 3830};
    for (const auto rate : {240.f, 600.f}) {
        in = {};
        size_t k = 0;
        bool clean = true;
        for (unsigned ms = 0; ms <= 4750; ms += 10) {
            const uint64_t now = 1000 + ms;
            sample(now, ms * rate * .001f);
            in.PlayerEffect(&npc, &player, now);
            if (k && ms == cues[k - 1] + 50) effect(now);
            if (k < std::size(cues) && ms == cues[k]) {
                effect(now + 3);
                effect(now + 4);
                auto e = take(now + 5);
                CHECK(e.type == E::Footstep && e.timestampMs == now + 3 && e.param2 == 1);
                CHECK(e.intParam == static_cast<int>(k % 2));
                CHECK(std::fabs(e.param1 - FootstepAtSpeed(rate).strength) < .001f);
                ++k;
            }
            clean &= take(now + 6).type == E::None;
        }
        CHECK(clean && k == std::size(cues));
        // The old 1250 ms fallback must neither tap nor swallow the next contact.
        for (unsigned ms = 4760; ms <= 5090; ms += 10) {
            sample(1000 + ms, ms * rate * .001f);
            CHECK(take(1000 + ms).type == E::None);
        }
        effect(6095);
        const auto contact = take(6095);
        CHECK(contact.type == E::Footstep && contact.timestampMs == 6095 && contact.param2 == 1);
        CHECK(contact.intParam == static_cast<int>(k % 2));
        for (unsigned ms = 5100; ms <= 5300; ms += 10) sample(1000 + ms, ms * rate * .001f);
        effect(6305);
        const auto resumed = take(6306);
        CHECK(resumed.type == E::Footstep && resumed.param2 == 1 && resumed.timestampMs == 6305);
    }
    in = {};
    sample(7000, 0);
    CHECK(bsi_ds::hooks::exploration::FootSide("L_Foot") == 0);
    CHECK(bsi_ds::hooks::exploration::FootSide("GenericHumanRFoot") == 1);
    CHECK(bsi_ds::hooks::exploration::FootSide("LFoot_IKTarget") == -1);
    in.PlayerEffect(&player, &player, 7001, 1);
    CHECK(take(7001).type == E::None); // No motion yet.
    sample(7020, 4);
    const auto early = take(7020);
    CHECK(early.timestampMs == 7001 && early.intParam == 1); // Animation fired one view early.
    sample(7040, 4);
    sample(7140, 4);
    effect(7145);
    sample(7240, 4);
    sample(7260, 8);
    CHECK(take(7260).type == E::None);
    effect(7262);
    s.paused = true;
    sample(7270, 10);
    effect(7272);
    CHECK(take(7275).type == E::None);
    s.paused = false;
    sample(7290, 14, 2);
    effect(7291);
    CHECK(take(7292).type == E::None);
    sample(7300, 16);
    sample(7320, 20);
    effect(7325);
    ++s.playerGeneration;
    sample(7330, 22);
    CHECK(take(7331).type == E::None);
    sample(7350, 26);
    effect(7450);
    CHECK(take(7450).type == E::None); // Stale motion sample.
    sample(7460, 48);
    effect(7461);
    CHECK(in.Take(s, Source::Missing, false, 7462).event.type == E::None);
    // Cross the old startup threshold without consuming the first side.
    bool quiet = true;
    for (int i = 0; i <= 53; ++i) {
        sample(8000 + i * 10, i * 6.f);
        quiet &= take(8000 + i * 10).type == E::None;
    }
    CHECK(quiet);
    effect(8532);
    const auto first = take(8534);
    CHECK(first.type == E::Footstep && first.param2 == 1 && first.timestampMs == 8532);
    CHECK(first.intParam == 0 && take(8535).type == E::None);
    in = {};
    bool carried = true;
    for (int i = 0; i <= 100; ++i) {
        sample(9000 + i*10, i*5.f);
        carried &= take(9000 + i*10).type == E::None;
    }
    CHECK(carried);
    in.PlayerEffect(&player, &player, 10001, 1);
    const auto real = take(10002);
    CHECK(real.type == E::Footstep && real.param2 == 1 && real.intParam == 1);
}
