// Standalone deterministic 48 kHz 4-channel haptic waveform analyzer & perceptual verifier.
// Renders real DualSenseHapticSynth & FeedbackEngine outputs offline with zero hardware or game coupling.
#include "common/config.h"
#include "common/event_queue.h"
#include "common/feedback_engine.h"
#include "common/footsteps.h"
#include "common/weapon_catalog.h"
#include "game/immersion.h"
#include "game/scene.h"
#include "transport/dualsense_audio_haptics.h"

#include <algorithm>
#include <cmath>
#include <chrono>
#include <cstdio>
#include <string>
#include <vector>

namespace {

using namespace bsi_ds;
constexpr float kSr = 48000.0f;
constexpr double kTwoPi = 6.283185307179586;

struct Metrics {
    double peak = 0.0;
    double rms = 0.0;
    double peakL = 0.0;
    double peakR = 0.0;
    double rmsL = 0.0;
    double rmsR = 0.0;
    double lrDb = 0.0;
    double peakMs = 0.0;
    double rise10to90Ms = 0.0;
    double dcOffset = 0.0;
    double maxSlew = 0.0;
    double spkPeak = 0.0;
    double bandLowPct = 0.0;   // 20-80 Hz
    double bandMidPct = 0.0;   // 80-200 Hz
    double bandHighPct = 0.0;  // 200-400 Hz
    double bandBuzzPct = 0.0;  // >400 Hz (400-4000 Hz)
    double centroidHz = 0.0;
};

Metrics Analyze(const std::vector<float>& pcm) {
    Metrics m{};
    const size_t n = pcm.size() / 4;
    if (n == 0) return m;

    double sumL = 0, sumR = 0, sumSqL = 0, sumSqR = 0;
    size_t peakIdx = 0;
    for (size_t i = 0; i < n; ++i) {
        const double spk = std::max(std::fabs(pcm[i * 4 + 0]), std::fabs(pcm[i * 4 + 1]));
        const double l = pcm[i * 4 + 2];
        const double r = pcm[i * 4 + 3];
        m.spkPeak = std::max(m.spkPeak, spk);
        sumL += l;
        sumR += r;
        sumSqL += l * l;
        sumSqR += r * r;
        m.peakL = std::max(m.peakL, std::fabs(l));
        m.peakR = std::max(m.peakR, std::fabs(r));
        const double p = std::max(std::fabs(l), std::fabs(r));
        if (p > m.peak) {
            m.peak = p;
            peakIdx = i;
        }
        if (i > 0) {
            m.maxSlew = std::max(m.maxSlew, std::fabs(l - pcm[(i - 1) * 4 + 2]));
            m.maxSlew = std::max(m.maxSlew, std::fabs(r - pcm[(i - 1) * 4 + 3]));
        }
    }
    m.rmsL = std::sqrt(sumSqL / static_cast<double>(n));
    m.rmsR = std::sqrt(sumSqR / static_cast<double>(n));
    m.rms = std::sqrt(0.5 * (sumSqL + sumSqR) / static_cast<double>(n));
    m.dcOffset = std::max(std::fabs(sumL / static_cast<double>(n)), std::fabs(sumR / static_cast<double>(n)));
    m.peakMs = static_cast<double>(peakIdx) * 1000.0 / kSr;
    if (m.rmsL > 1e-7 && m.rmsR > 1e-7) {
        m.lrDb = 20.0 * std::log10(std::max(m.rmsL, m.rmsR) / std::min(m.rmsL, m.rmsR));
    } else if (m.rmsL > 1e-7 || m.rmsR > 1e-7) {
        m.lrDb = 60.0;
    }

    // Time between the first 10% and 90% peak crossings
    if (m.peak > 1e-5) {
        size_t t10 = 0, t90 = peakIdx;
        bool got10 = false;
        for (size_t i = 0; i <= peakIdx; ++i) {
            const double p = std::max(std::fabs(pcm[i * 4 + 2]), std::fabs(pcm[i * 4 + 3]));
            if (!got10 && p >= 0.10 * m.peak) { t10 = i; got10 = true; }
            if (p >= 0.90 * m.peak) { t90 = i; break; }
        }
        m.rise10to90Ms = static_cast<double>(t90 >= t10 ? (t90 - t10) : 0) * 1000.0 / kSr;
    }

    // Goertzel-style discrete spectral sampling across 20..3600 Hz on the louder grip
    const bool useRight = (m.rmsR > m.rmsL);
    const size_t specLen = std::min<size_t>(n, 4800); // first 100 ms captures transient + body cleanly
    double lowP = 0, midP = 0, highP = 0, buzzP = 0, weightedF = 0, totalP = 0;
    auto probeFreq = [&](double hz, double step) {
        double re = 0.0, im = 0.0;
        const double w = kTwoPi * hz / kSr;
        for (size_t i = 0; i < specLen; ++i) {
            const double x = useRight ? pcm[i * 4 + 3] : pcm[i * 4 + 2];
            re += x * std::cos(w * static_cast<double>(i));
            im -= x * std::sin(w * static_cast<double>(i));
        }
        const double pwr = (re * re + im * im) * step;
        totalP += pwr;
        weightedF += hz * pwr;
        if (hz < 80.0) lowP += pwr;
        else if (hz < 200.0) midP += pwr;
        else if (hz <= 400.0) highP += pwr;
        else buzzP += pwr;
    };
    for (double f = 20.0; f <= 400.0; f += 10.0) probeFreq(f, 10.0);
    for (double f = 450.0; f <= 3600.0; f += 100.0) probeFreq(f, 100.0);
    if (totalP > 1e-12) {
        m.bandLowPct = 100.0 * lowP / totalP;
        m.bandMidPct = 100.0 * midP / totalP;
        m.bandHighPct = 100.0 * highP / totalP;
        m.bandBuzzPct = 100.0 * buzzP / totalP;
        m.centroidHz = weightedF / totalP;
    }
    return m;
}

std::vector<float> RenderOneEvent(const GameEvent& ev, const ModConfig& cfg, size_t durationMs) {
    DualSenseHapticSynth synth;
    const float gain = audio::EventIntensity(ev.type, cfg);
    synth.TriggerEvent(ev, gain);
    std::vector<float> pcm(durationMs * 48 * 4, 0.0f);
    synth.Render4Ch(pcm.data(), durationMs * 48, kSr);
    return pcm;
}

int g_checks = 0;
int g_fails = 0;
void Expect(bool cond, const char* msg) {
    ++g_checks;
    if (!cond) {
        ++g_fails;
        std::printf("[FAIL] %s\n", msg);
    }
}

void PrintRow(const char* name, const Metrics& m) {
    std::printf("| %-24s | %6.2f%% | %6.2f%% | %5.1fms | %5.1fHz | %5.1f%% | %5.1f%% | %4.1fdB | %.4f |\n",
                name, m.peak * 100.0, m.rms * 100.0, m.peakMs, m.centroidHz,
                m.bandLowPct + m.bandMidPct, m.bandBuzzPct, m.lrDb, m.dcOffset);
}

#include "sustain_bench.h"

} // namespace

int main() {
    ModConfig cfg{}; // Default Native Immersion preset
    std::printf("====================================================================================================\n");
    std::printf(" BSI-DualSense 48 kHz Offline Haptic Benchmark (Preset: Native Immersion master=%.2f hap=%.2f foot=%d)\n",
                cfg.masterIntensity, cfg.hapticsIntensity, cfg.footstepGain);
    std::printf("====================================================================================================\n");
    std::printf("| %-24s | %7s | %7s | %7s | %7s | %6s | %6s | %6s | %-6s |\n",
                "Scenario", "Peak", "RMS", "PeakAt", "Centr", "<200Hz", ">400Hz", "L/R", "DC");
    std::printf("|--------------------------|---------|---------|---------|---------|--------|--------|--------|--------|\n");

    // Compare soft UI and exploration cues against the active preset at 48 kHz.
    auto shortCue = [&](const char* label, GameEventType type, int kind = 0) {
        GameEvent e{type, 1000};
        e.intParam = kind;
        auto m = Analyze(RenderOneEvent(e, cfg, 160));
        PrintRow(label, m);
        return m;
    };
    const auto nav = shortCue("Menu navigate", GameEventType::MenuNavigate);
    const auto confirm = shortCue("Menu confirm", GameEventType::MenuConfirm);
    const auto coins = shortCue("Pickup coins", GameEventType::Interaction, static_cast<int>(InteractionKind::Coins));
    shortCue("Jump", GameEventType::JumpTakeoff);
    shortCue("Salts ready", GameEventType::SaltsReady);
    shortCue("Trap armed", GameEventType::VigorTrapArmed);
    Expect(nav.peak > .025 && nav.peak < confirm.peak && confirm.peak < .095, "UI cues are ranked and brief");
    Expect(coins.peak > .015 && coins.peak < .1, "Coin pickup remains a small distinct cue");

    // Measure the last second of a six-second hold, after ramps settle.
    // Values are digital full-scale fractions, not actuator displacement.
    auto sustained = [&](const char* label, bool rail, bool hold, bool rumble, bool rain) {
        DualSenseHapticSynth synth;
        GameStateSnapshot st{};
        st.inGameplay = st.playerAlive = true;
        st.inMenu = false;
        st.onSkyline = rail;
        st.horizontalSpeedUu = 720;
        st.vigor = VigorCategory::ShockJockey;
        st.vigorHolding = st.vigorHasEnoughSalts = hold;
        st.vigorHoldSeconds = 1.2f;
        constexpr size_t frames = 480;
        std::vector<float> buffer(100 * frames * 4);
        const auto env = immersion::Mix(cfg, immersion::Mode::Gameplay, rain ? 1.f : 0.f, 0, 0, 0, false);
        const auto scale = cfg.masterIntensity * cfg.hapticsIntensity;
        for (size_t tick = 0; tick < 600; ++tick) {
            const uint64_t now = 1000 + tick * 10;
            if (rumble) {
                GameEvent motor{GameEventType::VanillaRumbleAmbient, now};
                motor.param1 = motor.param2 = 1.f;
                synth.TriggerEvent(motor, audio::EventIntensity(motor.type, cfg));
            }
            synth.SetEnvironment(0.f, 0.f, env.rain);
            synth.UpdateContinuous(st, scale, now);
            synth.Render4Ch(buffer.data() + (tick % 100) * frames * 4, frames, kSr);
        }
        const auto m = Analyze(buffer);
        PrintRow(label, m);
        Expect(m.spkPeak == 0 && m.rms > .001 && m.peak < .4, "Continuous layer audible only on grips, with headroom");
        return m;
    };
    const auto cruise = sustained("Rail cruise 6s", true, false, false, false);
    const auto charge = sustained("Shock hold 6s", false, true, false, false);
    const auto ambient = sustained("Full ambient 6s", false, false, true, false);
    const auto drops = sustained("Rain 6s", false, false, false, true);
    Expect(charge.rmsL > charge.rmsR * 4 && drops.rms < ambient.rms && drops.rms < cruise.rms,
           "Charge is left-localized and rain stays behind continuous sources");

    Expect(cruise.rms > .045 && cruise.rms < .070 && charge.rms > .035 && charge.rms < .070,
           "Sustained rail and hold retain texture within the default RMS budget");
    Expect(ambient.rms < .060 && drops.rms < .012, "Bed and rain leave space for movement");
    // 1. Footsteps across speeds & 5 surfaces + crouch
    auto evalStep = [&](const char* label, float speed, SurfaceMaterial mat, bool crouch = false) {
        GameEvent ev{GameEventType::Footstep, 1000};
        ev.intParam = 0;
        ev.param1 = FootstepAtSpeed(speed).strength;
        ev.param2 = 1.0f;
        ev.param3 = crouch ? 1.0f : 0.0f;
        ev.surface = mat;
        const auto m = Analyze(RenderOneEvent(ev, cfg, 110));
        PrintRow(label, m);
        Expect(m.spkPeak == 0.0, "Default speaker strictly silent during footsteps");
        Expect(m.dcOffset < 0.004, "Footstep DC offset < 0.4%");
        Expect(m.bandBuzzPct < 8.0, "Footstep >400Hz buzz < 8%");
        Expect(m.maxSlew < 0.10, "Footstep smooth (no click step)");
        return m;
    };

    const auto mSlow = evalStep("Step Slow (120 Stone)", 120.0f, SurfaceMaterial::Stone);
    const auto mWalk = evalStep("Step Walk (240 Stone)", 240.0f, SurfaceMaterial::Stone);
    const auto mFast = evalStep("Step Fast (360 Stone)", 360.0f, SurfaceMaterial::Stone);
    const auto mSprint = evalStep("Step Sprint (600 Stone)", 600.0f, SurfaceMaterial::Stone);
    const auto mWood = evalStep("Step Walk (240 Wood)", 240.0f, SurfaceMaterial::Wood);
    const auto mMetal = evalStep("Step Walk (240 Metal)", 240.0f, SurfaceMaterial::Metal);
    const auto mWater = evalStep("Step Walk (240 Water)", 240.0f, SurfaceMaterial::Water);
    const auto mGravel = evalStep("Step Walk (240 Gravel)", 240.0f, SurfaceMaterial::Gravel);
    const auto mCarpet = evalStep("Step Walk (240 Carpet)", 240.0f, SurfaceMaterial::Carpet);
    const auto mCrouch = evalStep("Step Crouch (140 Stone)", 140.0f, SurfaceMaterial::Stone, true);

    Expect(mWalk.peak > nav.peak * .85 && mSprint.peak > confirm.peak,
           "A menu tick does not overwhelm walking, and sprint is heavier than confirm");
    Expect(mSlow.peak >= 0.025 && mSlow.peak < mWalk.peak, "Slow walk gentle yet perceptible (< normal walk)");
    Expect(mWalk.peak >= 0.035 && mWalk.peak <= 0.10, "Normal walk in target 3.5%-10% presence band");
    Expect(mWalk.peak < mFast.peak && mFast.peak < mSprint.peak, "Strict monotonic speed scaling");
    Expect(mSprint.peak >= 0.07 && mSprint.peak <= 0.16, "Sprint weighty yet leaves >15 dB combat headroom");
    Expect(mWalk.peakMs <= 8.0, "Normal walk reaches crisp sole-contact peak rapidly (<= 8 ms)");
    Expect(mWalk.lrDb >= 9.0, "Footstep L/R spatial separation >= 9 dB");
    Expect(mMetal.centroidHz > mWood.centroidHz, "Metal surface sounds brighter than hollow Wood");
    Expect(mCarpet.peak < mMetal.peak, "Carpet softer than Metal");
    Expect(mCrouch.peak < mWalk.peak * 0.75, "Crouch step distinctly quieter than normal walk");

    // 2. 5-Second Continuous Sprint Anti-Fatigue RMS Check
    {
        DualSenseHapticSynth synth;
        std::vector<float> sprint5s(5000 * 48 * 4, 0.0f);
        const float gain = audio::EventIntensity(GameEventType::Footstep, cfg);
        int side = 0;
        for (size_t ms = 0; ms < 5000; ms += 10) {
            if (ms % 320 == 0) {
                GameEvent e{GameEventType::Footstep, 1000 + ms};
                e.intParam = (side++ & 1);
                e.param1 = FootstepAtSpeed(600.0f).strength;
                e.param2 = 1.0f;
                e.surface = SurfaceMaterial::Stone;
                synth.TriggerEvent(e, gain);
            }
            synth.Render4Ch(sprint5s.data() + ms * 48 * 4, 10 * 48, kSr);
        }
        const auto m5s = Analyze(sprint5s);
        PrintRow("5s Continuous Sprint", m5s);
        Expect(m5s.rms <= 0.025, "5s continuous sprint RMS <= 2.5% (software target)");
    }

    // 3. Representative Weapons + Saros Low Ammo + Reload + DryFire
    auto evalGun = [&](const char* label, WeaponCategory cat, float ammoFrac = 0.6f, int intParam = 0) {
        GameEvent ev{GameEventType::WeaponFired, 2000, cat};
        ev.param3 = ammoFrac;
        ev.intParam = intParam;
        const auto m = Analyze(RenderOneEvent(ev, cfg, 220));
        PrintRow(label, m);
        Expect(m.spkPeak == 0.0, "Default speaker strictly silent during weapons");
        Expect(m.bandBuzzPct < 8.0, "Weapon >400Hz buzz < 8% (Butterworth LPF verified)");
        Expect(m.dcOffset < 0.008, "Weapon DC offset bounded");
        Expect(m.peak <= 0.96, "Peak limiter prevents clipping");
        return m;
    };

    const auto mPistol = evalGun("Gun Pistol", WeaponCategory::Pistol);
    const auto mPistolLow = evalGun("Gun Pistol (Low 15%)", WeaponCategory::Pistol, 0.15f);
    const auto mRevolver = evalGun("Gun HandCannon", WeaponCategory::HandCannon);
    const auto mShotgun = evalGun("Gun Shotgun", WeaponCategory::Shotgun);
    const auto mSniper = evalGun("Gun SniperRifle", WeaponCategory::SniperRifle);
    const auto mRpg = evalGun("Gun RPG", WeaponCategory::RPG);
    const auto mXbow = evalGun("Gun Crossbow", WeaponCategory::Crossbow);
    const auto mRadar = evalGun("Gun RadarRange", WeaponCategory::RadarRange);

    const double walkToShotgunDb = 20.0 * std::log10(mShotgun.peak / std::max(1e-5, mWalk.peak));
    std::printf("  Dynamic Range (Normal Walk -> Shotgun): %.1f dB\n", walkToShotgunDb);
    Expect(walkToShotgunDb >= 16.0 && walkToShotgunDb <= 28.0, "Clean 16-28 dB dynamic range from walk to shotgun");
    Expect(mPistol.peakR > mPistol.peakL * 1.8, "Guns remain right-grip primary");
    Expect(mShotgun.peak > mPistol.peak * 1.35, "Shotgun substantially heavier than Pistol");
    Expect(mPistolLow.centroidHz >= mPistol.centroidHz, "Saros low-ammo cue brightens pistol signature");
    Expect(mRpg.rms > mPistol.rms * 2.0, "RPG propulsion tail carries >2x Pistol RMS energy");
    Expect(mXbow.centroidHz > mShotgun.centroidHz * 1.5, "Crossbow string twang distinct from Shotgun boom");
    Expect(mRadar.centroidHz > mRevolver.centroidHz * 1.5, "RadarRange microwave distinct from HandCannon");

    // 4. Representative Vigors + 360 Directional Damage + ShieldBreak
    auto evalVigor = [&](const char* label, VigorCategory vig, int trap = 0) {
        GameEvent ev{GameEventType::VigorCast, 3000};
        ev.vigor = vig;
        ev.intParam = trap;
        const auto m = Analyze(RenderOneEvent(ev, cfg, 220));
        PrintRow(label, m);
        Expect(m.bandBuzzPct < 10.0, "Vigor >400Hz buzz < 10%");
        return m;
    };
    const auto mShock = evalVigor("Vigor ShockJockey", VigorCategory::ShockJockey);
    const auto mFire = evalVigor("Vigor DevilsKiss", VigorCategory::DevilsKiss);
    const auto mPoss = evalVigor("Vigor Possession", VigorCategory::Possession);
    const auto mPeep = evalVigor("Vigor PeepingTom", VigorCategory::PeepingTom);
    Expect(mShock.peakL > mShock.peakR * 2.0, "Vigors remain left-grip primary");
    Expect(mPeep.peak < mFire.peak * 0.65, "PeepingTom stealth veil stays subtle");
    Expect(mPoss.peak > 0.25, "Possession has dedicated tactile signature");

    GameEvent dmgLeft{GameEventType::DamageTaken, 4000};
    dmgLeft.param1 = 0.65f; dmgLeft.damageKind = DamageKind::Explosion; dmgLeft.dirX = -1.0f;
    const auto mDmgL = Analyze(RenderOneEvent(dmgLeft, cfg, 220));
    PrintRow("Damage Explosion Left", mDmgL);
    Expect(mDmgL.rmsL > mDmgL.rmsR * 1.6, "Left explosion clearly localized to left grip");

    GameEvent shBreak{GameEventType::ShieldBreak, 4500};
    const auto mBreak = Analyze(RenderOneEvent(shBreak, cfg, 240));
    PrintRow("ShieldBreak Critical", mBreak);
    Expect(mBreak.peak >= 0.72 && mBreak.peak <= 0.96, "ShieldBreak delivers full peak impact without clipping");
    Expect(mBreak.bandBuzzPct < 10.0, "ShieldBreak noise properly band-limited below 400 Hz");

    // 5. Concurrent Run-and-Gun Per-Hand Sidechain Verification
    {
        DualSenseHapticSynth sGunOnly, sRunGun;
        GameEvent shot{GameEventType::WeaponFired, 5000, WeaponCategory::Pistol};
        GameEvent step{GameEventType::Footstep, 5000};
        step.intParam = 0; // Left foot
        step.param1 = FootstepAtSpeed(580.0f).strength;
        step.param2 = 1.0f;
        step.surface = SurfaceMaterial::Metal;

        const float gShot = audio::EventIntensity(shot.type, cfg);
        const float gStep = audio::EventIntensity(step.type, cfg);
        sGunOnly.TriggerEvent(shot, gShot);
        sRunGun.TriggerEvent(shot, gShot);
        sRunGun.TriggerEvent(step, gStep);

        std::vector<float> pGun(110 * 48 * 4), pRun(110 * 48 * 4);
        sGunOnly.Render4Ch(pGun.data(), 110 * 48, kSr);
        sRunGun.Render4Ch(pRun.data(), 110 * 48, kSr);
        const auto mGun = Analyze(pGun);
        const auto mRun = Analyze(pRun);
        PrintRow("Run&Gun (Pistol+LStep)", mRun);
        Expect(mRun.rmsL > mGun.rmsL * 1.03, "Per-hand sidechain preserves left-foot locomotion during right-hand shot");
    }

    // 6. Preset Monotonicity (Light < Native < Heavy)
    {
        ModConfig cLight{}, cNative{}, cHeavy{};
        ApplyFeelPreset(cLight, 0);
        ApplyFeelPreset(cNative, 1);
        ApplyFeelPreset(cHeavy, 2);
        GameEvent walk{GameEventType::Footstep, 1000};
        walk.param1 = FootstepAtSpeed(240.0f).strength;
        walk.param2 = 1.0f;
        const auto pL = Analyze(RenderOneEvent(walk, cLight, 110)).peak;
        const auto pN = Analyze(RenderOneEvent(walk, cNative, 110)).peak;
        const auto pH = Analyze(RenderOneEvent(walk, cHeavy, 110)).peak;
        std::printf("  Preset Walk Peaks (Light / Native / Heavy): %.2f%% / %.2f%% / %.2f%%\n",
                    pL * 100.0, pN * 100.0, pH * 100.0);
        Expect(pL < pN && pN < pH, "Strict preset monotonicity (Light < Native < Heavy)");
    }

    // 7. 60 / 120 / 180 Hz Tick Cadence Invariance on Continuous Sky-Line Texture
    {
        auto renderAtHz = [&](int hz) {
            DualSenseHapticSynth synth;
            GameStateSnapshot st{};
            st.inGameplay = st.playerAlive = st.onSkyline = true;
            st.inMenu = false;
            st.horizontalSpeedUu = 720.0f;
            const size_t stepFrames = static_cast<size_t>(48000 / hz);
            const size_t steps = 48000 / stepFrames;
            std::vector<float> pcm(steps * stepFrames * 4, 0.0f);
            for (size_t i = 0; i < steps; ++i) {
                synth.UpdateContinuous(st, cfg.masterIntensity * cfg.hapticsIntensity, 1000 + i * stepFrames / 48);
                synth.Render4Ch(pcm.data() + i * stepFrames * 4, stepFrames, kSr);
            }
            return Analyze(pcm).rms;
        };
        const double r60 = renderAtHz(60);
        const double r120 = renderAtHz(120);
        const double r180 = renderAtHz(180);
        std::printf("  Continuous Sky-Line RMS @ 60/120/180 Hz: %.4f / %.4f / %.4f\n", r60, r120, r180);
        Expect(r60 > 0.05 && std::fabs(r60 - r180) < 0.004 && std::fabs(r120 - r180) < 0.004,
               "Continuous synthesis active & invariant across 60/120/180 Hz");
    }

    std::printf("====================================================================================================\n");
    TestSustainedMix(cfg);
    std::printf(" HAPTIC BENCH SUMMARY: %d/%d checks passed (%d failed)\n", g_checks - g_fails, g_checks, g_fails);
    std::printf("====================================================================================================\n");
    return g_fails == 0 ? 0 : 1;
}
