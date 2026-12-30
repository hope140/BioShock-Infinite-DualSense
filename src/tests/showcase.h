#pragma once

namespace bsi_gui {

struct ShowcaseTest {
    static void Run() {
        using namespace bsi_ds;
        g_currentSuite = "Showcase timing, controls and cancellation (no device I/O)";
        std::printf("[SUITE] %s\n", g_currentSuite.c_str());
        // No Initialize or Tick. Only use the in-memory part of the session.
        for (int kind = 0; kind < 4; ++kind) {
            LiveControllerSession session;
            session.StartShowcase();
            if (kind != 3) session.ArmOutput(true, false);
            session.QueueTestEvent(GameEventType::WeaponFired);
            ModConfig cfg{};
            if (kind == 0) cfg.enableHaptics = false;
            if (kind == 1) cfg.dsxControllerIndex = 1;
            if (kind == 2) cfg.usbAudioHaptics = UsbAudioHapticsMode::Off;
            if (kind == 3) cfg.preferredDevice = "other";
            session.UpdateConfig(cfg);
            CHECK(!session.IsShowcaseRunning() && !session.Sandbox().liveOutputActive);
            CHECK(!session.output_.stopAtMs && session.pendingEvents_.empty());
        }
        LiveControllerSession ab;
        ModConfig muted{};
        muted.masterIntensity = muted.hapticsIntensity = 0;
        muted.footstepGain = 0;
        ab.UpdateConfig(muted);
        ab.StartShowcase(-1, true);
        GameStateSnapshot state;
        ModConfig active;
        float rain = 0;
        std::vector<GameEvent> events;
        for (int offset : {0, 6100}) {
            events.clear();
            ab.StepShowcase(ab.showcaseStartMs_ + offset, state, events, rain, active);
            CHECK(active.masterIntensity == 0 && active.hapticsIntensity == 0 && active.footstepGain == 0);
            CHECK(events.size() == 1 && events.front().type == GameEventType::Footstep);
            if (!offset && !events.empty()) CHECK(std::fabs(events.front().param1 - .17882f) < .0001f);
        }
        ab.StepShowcase(ab.showcaseStartMs_ + 12000, state, events, rain, active);
        CHECK(!ab.IsShowcaseRunning() && !ab.Sandbox().liveOutputActive);

        for (int interval : {8, 16, 33}) {
            LiveControllerSession gun;
            gun.StartShowcase(2);
            int shots = 0, dry = 0, last = 0;
            for (int ms = 0; ms < 4400; ms += interval) {
                events.clear();
                gun.StepShowcase(gun.showcaseStartMs_ + ms, state, events, rain, active);
                for (const auto& e : events) {
                    if (e.type == GameEventType::WeaponFired) {
                        CHECK(!last);
                        ++shots;
                        if (e.intParam == 2) ++last;
                        CHECK(state.ammoInMag == 4 - shots);
                        CHECK((e.intParam == 2) == (state.ammoInMag == 0));
                    }
                    if (e.type == GameEventType::WeaponDryFire) {
                        ++dry;
                        CHECK(last == 1 && state.ammoInMag == 0);
                    }
                }
            }
            CHECK(shots == 4 && last == 1 && dry == 1 && state.ammoInMag == 10);
        }
    }
};

} // namespace bsi_gui
