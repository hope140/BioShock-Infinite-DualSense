#pragma once

// Included in haptic_bench.cpp so that reference and current builds share
// exactly the same stimuli, measurement windows and output units.
struct Exposure {
    double l = 0, r = 0, peak = 0;
    unsigned blocks = 0, quiet = 0, longest = 0, run = 0, knee = 0;
    bool clean = true;
    void Block(const float* pcm) {
        double a = 0, b = 0;
        for (int i=0; i<480; ++i, pcm+=4) {
            const double x = pcm[2], y = pcm[3];
            const double p = std::max(std::abs(x),std::abs(y));
            clean &= std::isfinite(x) && std::isfinite(y) && !pcm[0] && !pcm[1] && p <= .95001;
            a += x*x; b += y*y;
            peak = std::max(p,peak);
            if (p > .78) ++knee; // monotone soft knee is unity up to .78
        }
        if (a+b <= .0001*960) { ++quiet; run = 0; }
        else longest = std::max(longest,++run);
        ++blocks;
        l += a; r += b;
    }
    double Left() const { return std::sqrt(l/(blocks*480)); }
    double Right() const { return std::sqrt(r/(blocks*480)); }
    double Rms() const { return std::sqrt((l+r)/(blocks*960)); }
    void Report(const char* name) const {
        std::printf("%-16s L=%6.3f%% R=%6.3f%% both=%6.3f%% peak=%6.3f%% quiet=%5.1f%% longest=%5ums knee=%7.4f%%\n",
            name,Left()*100,Right()*100,Rms()*100,peak*100,100.*quiet/blocks,
            10*longest,100.*knee/(blocks*480));
    }
};

void TestSustainedMix(const ModConfig& cfg) {
    using enum GameEventType;
    using Clock = std::chrono::steady_clock;
    const float gain = cfg.masterIntensity*cfg.hapticsIntensity;
    std::printf("  Sustained mix: 48 kHz, 10ms RMS windows, quiet <=1%%, soft knee >78%%\n");
    enum Pattern { Idle, Rail, Hold, Motor, Stress, Fight };
    auto run = [&](Pattern kind, const char* label) {
        DualSenseHapticSynth synth;
        synth.Reset();
        GameStateSnapshot st{};
        st.inMenu = false;
        st.playerAlive = st.inGameplay = true;
        st.onSkyline = kind == Rail || kind >= Stress;
        st.horizontalSpeedUu = 720;
        st.vigorHolding = st.vigorHasEnoughSalts = kind == Hold || kind >= Stress;
        st.vigor = VigorCategory::ShockJockey;
        st.vigorHoldSeconds = 1.2f;
        if (kind >= Stress) {
            st.horizontalSpeedUu = 900;
            st.skylineInputY = -1;
            st.scene.rail = .34f;
            st.scene.windLeft = st.scene.windRight = .34f;
            st.scene.machine = .42f*.34f;
            st.scene.machineHz = 47;
        }
        std::array<float,480*4> pcm{};
        Exposure first, sixth, tail, release;
        std::array<double,3000> times{};
        for (int i=0; i<3000; ++i) {
            const uint64_t now = 1000 + i*10;
            if (kind == Motor) {
                GameEvent motor{VanillaRumbleAmbient,now};
                motor.param1 = motor.param2 = 1;
                synth.TriggerEvent(motor,audio::EventIntensity(motor.type,cfg));
            }
            if (kind == Fight) {
                if (i%10 == 0) synth.TriggerEvent({WeaponFired,now,WeaponCategory::MachineGun},gain);
                if (i%200 == 0) synth.TriggerEvent({ShieldBreak,now},gain);
                if (i%50 == 0) synth.TriggerEvent({VigorCast,now,WeaponCategory::None,st.vigor},gain);
            }
            synth.UpdateContinuous(st,gain,now);
            const auto start = Clock::now();
            synth.Render4Ch(pcm.data(),480,kSr);
            times[i] = std::chrono::duration<double,std::micro>(Clock::now()-start).count();
            if (i<100) first.Block(pcm.data());
            if (i>=500 && i<600) sixth.Block(pcm.data());
            if (i>=2000) tail.Block(pcm.data());
        }
        for (int i=0; i<50; ++i) {
            synth.Render4Ch(pcm.data(),480,kSr);
            if (i>=40) release.Block(pcm.data());
        }
        std::sort(times.begin(),times.end());
        std::printf("  %s render/480 frames us p50=%.2f p95=%.2f p99=%.2f\n",
                    label,times[1500],times[2850],times[2970]);
        first.Report("0-1s"); sixth.Report("5-6s"); tail.Report("20-30s");
        Expect(first.clean && sixth.clean && tail.clean && release.clean, "Valid channel routing and ceiling");
        Expect(release.peak == 0, "No stale tails after control loss");
        if (kind == Idle) Expect(!tail.peak && !first.peak, "Idle has digital silence");
#ifndef BSI_BENCH_REFERENCE
        if (kind >= Rail && kind <= Stress) {
            Expect(tail.Rms() < first.Rms()*.32 && tail.Rms() < sixth.Rms(), "Steady exposure declines");
            Expect(tail.Left()<.023 && tail.Right()<.023 && tail.quiet>=240,
                   "Each grip relaxes with quiet intervals");
            Expect(tail.knee == 0 && tail.longest < 400, "No prolonged continuous stimulation or clipping");
        }
        if (kind == Fight) Expect(tail.peak>.82 && tail.knee < 4800,
                                  "Preserve shield break under load with limited compression");
#endif
        return tail.Rms();
    };
    run(Idle,"idle"); run(Rail,"cruise"); run(Hold,"charge"); run(Motor,"native");
    run(Stress,"brake+hold+wind+machine"); run(Fight,"stress+automatic+cast+shield");

    // Two consecutive 4250 ms segments from a real scripted wave. The
    // manager byte (200) is not normalized XInput, so sweep synthetic
    // levels. Refreshing 100 times/s must not renew the constant bed.
    for (float level : {.32f,.80f,1.f}) {
        DualSenseHapticSynth native;
        native.Reset();
        std::array<float,480*4> pcm{};
        Exposure onset, mid, tail, accent, release;
        for (int i=0; i<930; ++i) {
            const uint64_t ms = 1000+10*i;
            if (i < 850) {
                GameEvent e{VanillaRumbleAmbient,ms};
                e.param1 = e.param2 = level;
                native.TriggerEvent(e,.75f);
            }
            if (i==850) native.TriggerEvent({AmbientStop,ms},0);
            if (i==852) native.TriggerEvent({WeaponFired,ms,WeaponCategory::Shotgun},1);
            native.Render4Ch(pcm.data(),480,kSr);
            if (i<50) onset.Block(pcm.data());
            if (i>=425 && i<475) mid.Block(pcm.data());
            if (i>=800 && i<850) tail.Block(pcm.data());
            if (i>=852 && i<875) accent.Block(pcm.data());
            if (i>=920) release.Block(pcm.data());
        }
        std::printf("  2x4250ms level=%.2f onset=%.6f middle=%.6f tail=%.6f shotPeak=%.5f\n",
                    level,onset.Rms(),mid.Rms(),tail.Rms(),accent.peak);
        Expect(onset.clean && mid.clean && tail.clean && accent.clean && release.clean,
               "Long scripted sequence remains finite and isolated");
        Expect(onset.Rms()>.02 && accent.peak>.2 && release.peak<.001,
               "Preserve attack and independent shotgun with clean stop");
#ifndef BSI_BENCH_REFERENCE
        Expect(mid.Rms()<onset.Rms()*.68 && tail.Rms()<onset.Rms()*.07,
               "No sustained rumble renewal at the sample boundary");
#endif
    }
    // End-to-end mailbox cost, including empty drains, high-cardinality
    // updates, discrete contacts and a reserved stop. No Wwise invocation.
    for (unsigned sources : {0u,8u,100u,256u,400u}) {
        scene::Mailbox mail;
        scene::Batch batch;
        scene::Tracker world;
        GameStateSnapshot s{};
        s.playerAlive = s.inGameplay = true;
        s.inMenu = false;
        unsigned lost = 0, stopLoss = 0;
        double checksum = 0;
        std::array<double,500> times{};
        for (unsigned n=0;n<times.size()+50;++n) {
            const uint64_t now = 1000+n*8;
            const auto start = Clock::now();
            for (unsigned j=1;j<=sources;++j) {
                mail.Push({scene::Kind::Position,j,0,now,float(j),0,50});
                mail.Push({scene::Kind::Obstruction,j,0,now,.25f});
            }
            if (sources) {
                mail.Push({scene::Kind::Glass,1,n+1,now});
                mail.Push({scene::Kind::Kill,0,0,now});
                mail.Push({scene::Kind::StopInstance,0,n+1,now});
            }
            mail.Drain(batch);
            auto texture = world.Update(batch,{0,0,0,0,true},s,immersion::Mode::Gameplay,now,.34f);
            if (n>=50) times[n-50] = std::chrono::duration<double,std::micro>(Clock::now()-start).count();
            checksum += texture.cueRight + texture.impactLeft;
            lost += batch.missedValues;
            stopLoss += batch.missedStops + batch.missedEvents;
        }
        std::sort(times.begin(),times.end());
        std::printf("  Mailbox sources=%u us p50=%.2f p95=%.2f p99=%.2f lostValues=%u lostActions=%u\n",
                    sources,times[250],times[475],times[495],lost,stopLoss);
        Expect(!stopLoss && (!sources || checksum>0) && (sources>100 || !lost),
               "Scene throughput and stop admission");
    }

    // Isolate the incremental target cue with identical combat noise seed,
    // source timings, scene envelopes, and worker gain in all four runs.
    auto render = [&](bool shot, bool target) {
        DualSenseHapticSynth synth;
        scene::Tracker world;
        scene::Batch batch;
        GameStateSnapshot state{};
        state.inGameplay = state.playerAlive = true;
        state.inMenu = false;
        std::array<float,480*4*8> pcm{};
        for (unsigned i=0;i<8;++i) {
            const uint64_t now = 1000+i*10;
            batch.Clear();
            if (!i && target) batch.Push({scene::Kind::Head,0,0,now});
            state.scene = world.Update(batch,{},state,immersion::Mode::Gameplay,now,gain*.50f);
            synth.UpdateContinuous(state,gain,now);
            if (!i && shot) synth.TriggerEvent({WeaponFired,now,WeaponCategory::Shotgun},gain);
            synth.Render4Ch(pcm.data()+i*1920,480,kSr);
        }
        return pcm;
    };
    const auto shot = render(true,false), target = render(false,true), mix = render(true,true);
    double isolated = 0, combined = 0, attack = 0, recoil = 0;
    for (size_t i=3; i<shot.size(); i+=4) {
        const double d = mix[i]-shot[i];
        isolated += target[i]*target[i];
        combined += d*d;
        if (i<480*4) attack += d*d;
        recoil = std::max(recoil,double(std::abs(mix[i])));
    }
    std::printf("  Shotgun + head hit, right grip: retained=%.2f%% first10ms=%.3f%% recoil=%.2f%%\n",
                100*std::sqrt(combined/isolated),100*std::sqrt(attack/480),100*recoil);
    Expect(isolated>0 && combined>0 && recoil>.60 && recoil<.78, "Gun and result both present");
#ifndef BSI_BENCH_REFERENCE
    Expect(combined > .42*isolated && std::sqrt(attack/480)>.012, "Retain the short result under recoil");
#endif
}
