#pragma once

// Synthetic XInput polls and UE positions. Does not start any game or device.
void TestExploration() {
    using namespace bsi_ds;
    namespace ex = bsi_ds::hooks::exploration;
    using Source = hooks::PadSource;
    using E = GameEventType;
    g_currentSuite = "Menu input and displacement-based footsteps";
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

    constexpr uint16_t up = 1, down = 2, a = 0x1000, b = 0x2000;
    CHECK(ex::MenuFor(s) == ex::Menu::None); // Startup defaults are not evidence of a menu.
    s.timestampMs = 1000;
    CHECK(ex::MenuFor(s) == ex::Menu::FrontEnd);
    poll(1000, a);
    poll(1100, a); // Held through entry.
    CHECK(take(1100).event.type == E::None);
    poll(1110, 0);
    poll(1120, a);
    poll(1121, 0); // Very short press, before the worker wakes up.
    CHECK(take(1122).event.type == E::None);
    CHECK(!input.MenuChanged(s, ex::MenuResult::Back, 1123));
    CHECK(input.MenuChanged(s, ex::MenuResult::Confirm, 1124));
    CHECK(!input.MenuChanged(s, ex::MenuResult::Confirm, 1125));
    const auto first = take(1127);
    CHECK(first.menuActive && first.event.type == E::MenuConfirm && first.event.timestampMs == 1124);
    CHECK(take(1128).event.type == E::None);
    poll(1130, a); // Contact bounce.
    CHECK(take(1131).event.type == E::None);
    poll(1200, 0);
    poll(1210, b);
    CHECK(input.MenuChanged(s, ex::MenuResult::Back, 1211));
    CHECK(take(1211).event.type == E::MenuBack);
    for (uint64_t t = 1220; t <= 2000; t += 10) poll(t, b);
    CHECK(take(2000).event.type == E::None);
    poll(2001, 0);
    poll(2010, up);
    const auto pausedView = take(2011);
    CHECK(pausedView.menuActive && pausedView.event.type == E::None);
    CHECK(input.MenuChanged(s, ex::MenuResult::Row, 2012));
    CHECK(take(2012).event.type == E::MenuNavigate);
    // Holding against a boundary never repeats on a timer. Later actual
    // changes, including wrap-around and skipping a disabled row, each count once.
    for (uint64_t t = 2013; t <= 5210; ++t) {
        poll(t, up);
        CHECK(take(t).event.type == E::None);
    }
    CHECK(!ex::CommittedRow(-1, 0, 0) && !ex::CommittedRow(1, 1, 1));
    CHECK(!ex::CommittedRow(1, 2, 1) && !ex::CommittedRow(0, -1, -1));
    CHECK(ex::CommittedRow(0, 4, 4) && ex::CommittedRow(4, 2, 2));
    CHECK(input.MenuChanged(s, ex::MenuResult::Row, 5210));
    CHECK(take(5210).event.type == E::MenuNavigate);
    poll(5220, down);
    CHECK(!input.MenuChanged(s, ex::MenuResult::Row, 5221));
    CHECK(take(5221).event.type == E::None);
    poll(5270, 0x0008);
    CHECK(!input.MenuChanged(s, ex::MenuResult::Row, 5271));
    CHECK(take(5271).event.type == E::None);
    CHECK(!input.MenuChanged(s, ex::PostedMenuResult(2972300756u), 5272));
    CHECK(take(5272).event.type == E::None); // A successful post alone is insufficient.
    CHECK(input.MenuChanged(s, ex::MenuResult::Value, 5273, 24));
    CHECK(take(5273).event.type == E::MenuNavigate);
    CHECK(!input.MenuChanged(s, ex::PostedMenuResult(2972300756u), 5274));
    CHECK(!input.MenuChanged(s, ex::MenuResult::Value, 5275, 24));
    CHECK(ex::PostedMenuResult(3099526874u) == ex::MenuResult::None);
    CHECK(ex::PostedMenuResult(3958124314u) == ex::MenuResult::Confirm);
    CHECK(ex::PostedMenuResult(3168673696u) == ex::MenuResult::Back);
    CHECK(ex::PostedMenuResult(1820361693u) == ex::MenuResult::Confirm);
    CHECK(ex::IsGroundStep(0) && ex::IsGroundStep(3) && ex::IsGroundStep(8));
    CHECK(!ex::IsGroundStep(1) && !ex::IsGroundStep(2) && !ex::IsGroundStep(9) &&
          !ex::IsGroundStep(10) && !ex::IsGroundStep(11));
    poll(5300, 0);
    CHECK(!take(5551).menuActive);
    poll(5560, 0);
    poll(5610, up);
    CHECK(!take(5610).menuActive);

    s.timestampMs = 6000;
    s.inGameplay = s.playerAlive = s.paused = true;
    s.inputLocked = true;
    s.inMenu = false;
    CHECK(ex::MenuFor(s) == ex::Menu::Pause);
    // Parse real report layouts. Full travel, diagonals, reversal and a
    // long hold must still reach the game without producing a menu pulse.
    auto report = [&](uint64_t now, bool bluetooth, uint8_t lx, uint8_t ly, uint8_t buttons) {
        uint8_t bytes[78]{};
        const int shift = bluetooth ? 1 : 0;
        bytes[0] = bluetooth ? 0x31 : 0x01;
        bytes[1+shift] = lx; bytes[2+shift] = ly;
        bytes[3+shift] = ly; bytes[4+shift] = lx;
        bytes[8+shift] = buttons;
        BridgedXInputGamepad state{};
        const bool ok = ParseDualSenseInputReport(bytes, bluetooth ? 78 : 64, true, 0, state, bluetooth);
        poll(now, state.wButtons, state.sThumbLX, state.sThumbLY);
        return ok && (!lx ? state.sThumbLX < -30000 : state.sThumbLX > 30000)
                  && (!ly ? state.sThumbRX < -30000 : state.sThumbRX > 30000);
    };
    for (const bool pause : {false, true}) {
        for (const bool bt : {false, true}) {
            input = {};
            s.timestampMs = 6000;
            s.inGameplay = s.playerAlive = s.paused = s.inputLocked = pause;
            s.inMenu = !pause;
            bool silent = true, axesValid = true;
            for (uint64_t ms = 0; ms <= 2000; ms += 10) {
                s.timestampMs = 6000 + ms;
                axesValid &= report(s.timestampMs, bt, ms < 900 ? 0 : 255, ms < 1400 ? 255 : 0, 8);
                silent &= take(s.timestampMs).event.type == E::None;
            }
            CHECK(axesValid && silent);
            CHECK(report(8100, bt, 255, 0, 0));
            CHECK(take(8100).event.type == E::None);
            CHECK(input.MenuChanged(s, ex::MenuResult::Row, 8101));
            CHECK(take(8101).event.type == E::MenuNavigate);
            report(8110, bt, 255, 0, 8);
            report(8200, bt, 255, 0, 0x28);
            CHECK(take(8200).event.type == E::None);
            CHECK(input.MenuChanged(s, ex::MenuResult::Confirm, 8201));
            CHECK(take(8202).event.type == E::MenuConfirm);
            report(8210, bt, 0, 255, 8);
            report(8310, bt, 0, 255, 0x48);
            CHECK(take(8310).event.type == E::None);
            CHECK(input.MenuChanged(s, ex::MenuResult::Back, 8311));
            CHECK(take(8312).event.type == E::MenuBack);

            // No pulse without an actual index transition. A held stick can
            // follow multiple real rows but cannot repeat against a boundary.
            auto change = [&](uint64_t now) {
                input.MenuChanged(s, ex::MenuResult::Row, now);
                return take(now).event;
            };
            report(8350, bt, 128, 128, 8);
            CHECK(change(8500).type == E::None);
            report(8510, bt, 128, 110, 8); // drift
            CHECK(change(8515).type == E::None);
            report(8550, bt, 0, 128, 8);
            CHECK(change(8552).type == E::None);
            report(8600, bt, 128, 0, 8);
            CHECK(take(8600).event.type == E::None);
            const auto row = change(8605);
            CHECK(row.type == E::MenuNavigate && row.param2 == 1);
            CHECK(change(8615).type == E::None);
            for (uint64_t at = 8620; at < 9620; at += 20) {
                report(at, bt, 128, 0, 8);
                CHECK(take(at).event.type == E::None);
            }
            CHECK(change(9620).type == E::MenuNavigate);
            CHECK(change(9700).type == E::None); // stale intent
            report(9710, bt, 128, 255, 8);
            CHECK(change(9715).type == E::MenuNavigate);
            report(9800, bt, 128, 255, 0); // d-pad and stick together
            input.MenuChanged(s, ex::MenuResult::Row, 9802);
            const auto dpad = take(9803).event;
            CHECK(dpad.type == E::MenuNavigate && dpad.param2 == 0);
            CHECK(change(9810).type == E::None);
            report(9920, bt, 128, 255, 0x28);
            CHECK(!input.MenuChanged(s, ex::MenuResult::Row, 9921));
            CHECK(input.MenuChanged(s, ex::MenuResult::Confirm, 9922));
            CHECK(take(9922).event.type == E::MenuConfirm);
            report(9930, bt, 128, 255, 8);
            CHECK(change(9940).type == E::None);
            s.inLoading = true;
            CHECK(change(9950).type == E::None);
            s.inLoading = false;
        }
    }
    input = {};
    s.timestampMs = 6000;
    poll(6000, 0);
    poll(6200, 0);
    poll(6400, a);
    CHECK(input.MenuChanged(s, ex::MenuResult::Confirm, 6400));
    CHECK(take(6491).event.type == E::None); // Never replay delayed feedback.
    poll(6500, 0);
    poll(6600, b);
    s.inLoading = true;
    input.Sample(s, 0, nullptr);
    const auto enteringLoad = take(6601);
    CHECK(!enteringLoad.menuActive && enteringLoad.event.type == E::None);
    s.inLoading = false;
    s.inCinematic = true;
    CHECK(ex::MenuFor(s) == ex::Menu::Pause);
    s.paused = false;
    CHECK(ex::MenuFor(s) == ex::Menu::None);
    s.inCinematic = false;
    CHECK(ex::MenuFor(s) == ex::Menu::None);
    s.inputLocked = false;
    poll(6700, 0);
    poll(6800, up);
    CHECK(!take(6800).menuActive); // A stale gameplay view is never a pause menu.

    s.timestampMs = 7000;
    s.paused = true;
    source = Source::Native;
    poll(7000, 0);
    poll(7100, a);
    CHECK(!take(7100).menuActive);
    nativeAssigned = true;
    poll(7110, 0);
    poll(7210, b);
    CHECK(input.MenuChanged(s, ex::MenuResult::Back, 7210));
    CHECK(take(7210).event.type == E::MenuBack);
    poll(7220, 0);
    poll(7380, up);
    CHECK(input.MenuChanged(s, ex::MenuResult::Row, 7381));
    ++s.playerGeneration;
    CHECK(take(7382).event.type == E::None);
    poll(7390, 0);
    poll(7490, a);
    source = Source::Missing;
    CHECK(take(7490).event.type == E::None);

    s.paused = false;
    nativeAssigned = false;
    source = Source::Bridge;
    auto walk = [&](uint64_t start, float rate, unsigned dt, uint8_t physics) {
        input = {};
        unsigned count = 0;
        uint64_t lastStep = 0;
        for (unsigned ms = 0; ms <= 10000; ms += dt) {
            const auto now = start + ms;
            s.timestampMs = now;
            poll(now, 0);
            hooks::capture::Position pos{ms * rate * 0.001f, 0, 0};
            input.Sample(s, physics, &pos);
            const auto step = take(now);
            if (step.event.type == E::None) continue;
            CHECK(!step.menuActive && step.event.type == E::Footstep && step.event.timestampMs == now);
            CHECK(step.event.intParam == static_cast<int>(count % 2));
            CHECK(step.event.param1 > 0 && step.event.param1 <= 1);
            if (rate <= 340) CHECK(step.event.param1 >= 0.28f && step.event.param1 <= 0.78f);
            if (rate >= 600) CHECK(step.event.param1 >= 0.85f);
            CHECK(!lastStep || now - lastStep >= (rate <= 340 ? 646u : 426u));
            CHECK(take(now).event.type == E::None);
            lastStep = now;
            ++count;
        }
        return count;
    };
    const int slow = static_cast<int>(walk(8000, 160, 10, 1));
    const int lowFps = static_cast<int>(walk(13000, 160, 50, 1));
    const auto normal = walk(18000, 240, 10, 1);
    const auto brisk = walk(18000, 410, 20, 1);
    const auto run = walk(18000, 600, 10, 1);
    std::printf("  10s at 160/240/410/600 UU/s: %d/%u/%u/%u steps\n", slow, normal, brisk, run);
    CHECK(slow >= 12 && slow <= 14 && std::abs(lowFps - slow) <= 1);
    CHECK(normal >= 14 && normal <= 16 && normal < brisk && brisk < run);
    CHECK(run >= 21 && run <= 24);
    for (const unsigned dt : {16u, 33u, 50u}) {
        CHECK(std::abs(static_cast<int>(walk(18000, 240, dt, 1)) - static_cast<int>(normal)) <= 1);
        CHECK(std::abs(static_cast<int>(walk(18000, 900, dt, 1)) - static_cast<int>(run)) <= 2);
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
    // Repeated stop-start movements cannot bypass the walking cadence.
    float x = 0;
    uint64_t last = 0;
    for (unsigned ms = 0; ms <= 5000; ms += 10) {
        const bool moving = ms % 560 < 410;
        if (moving) x += 2.4f;
        ground(60000 + ms, x);
        if (steps.Take(s.timestampMs).type == E::None) continue;
        CHECK(moving && (!last || s.timestampMs - last >= 646));
        last = s.timestampMs;
    }
    CHECK(last != 0);
    // A short nudge doesn't produce a step. Keep a real pending step for
    // the transition checks below, even with the slower initial cadence.
    steps = {};
    ground(65000, 0);
    ground(65050, 30);
    ground(65100, 60);
    ground(65200, 120);
    CHECK(steps.Take(65200).type == E::None);
    ground(65260, 156);
    ground(65300, 180);
    auto pending = steps;
    CHECK(pending.Take(65300).type == E::Footstep);
    ++s.playerGeneration;
    ground(65320, 160);
    CHECK(steps.Take(65320).type == E::None);
    ground(65420, 210);
    ground(65800, 260);
    CHECK(steps.Take(65800).type == E::None);
    ground(65900, 320);
    ground(66000, 380);
    ground(66100, 440);
    ground(66120, 452);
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
    g_currentSuite = "Player step effects, duplicate rejection and fallback";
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
        in.Sample(s, physics, &pos, true);
    };
    auto take = [&](uint64_t now) { return in.Take(s, Source::Bridge, false, now).event; };
    auto effect = [&](uint64_t now) { in.PlayerEffect(&player, &player, now); };

    // Irregular effects, including a cadence faster than the displacement estimator.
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
        // After a real gap, fall back once, then immediately follow a new effect.
        for (unsigned ms = 4760; ms <= 5090; ms += 10) sample(1000 + ms, ms * rate * .001f);
        auto fallback = take(6090);
        CHECK(fallback.type == E::Footstep && fallback.param2 == 0 && fallback.timestampMs == 6090);
        effect(6095); // Already dispatched, no second tap.
        CHECK(take(6095).type == E::None);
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
    // No notifications at all: first estimate waits for the initial cue.
    // If the real one arrives before delivery it replaces the pending estimate.
    bool quiet = true;
    for (int i = 0; i <= 53; ++i) {
        sample(8000 + i * 10, i * 6.f);
        if (i < 53) quiet &= take(8000 + i * 10).type == E::None;
    }
    auto copy = in;
    const auto estimate = copy.Take(s, Source::Bridge, false, 8530).event;
    CHECK(quiet && estimate.type == E::Footstep && estimate.param2 == 0);
    effect(8532);
    const auto replaced = take(8534);
    CHECK(replaced.type == E::Footstep && replaced.param2 == 1 && replaced.timestampMs == 8532);
    CHECK(replaced.intParam == estimate.intParam && take(8535).type == E::None);
    in = {};
    s.stationaryVelocity = true;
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
