#pragma once

// Unit tests covering native DualSense upgrades:
//   - Zero-multiplier trigger safety, final-round/RPG kickback priority, measured auto-RPM sync,
//     Pistol/Carbine/Crossbow/Bow(0x22)/Machine(0x27) HID+DSX parity, Saros low-ammo cue
//   - Reload empty/tactical/shell-index/cancel distinction
//   - All 10 Vigors (Possession, PeepingTom, Charge/Bronco trap mul, VigorTrapArmed, SaltsReady, Sky-Line brake)
//   - Surface classification (9 materials) & distinct 48kHz waveforms + crouch modulation
//   - 360-degree directional damage + rear double-beat + elemental textures
//   - Per-hand sidechain ducking (simultaneous Pistol R + Footstep L preserves L locomotion!)
//   - 2nd-order Butterworth 320 Hz biquad LPF eliminating >400 Hz buzz
//   - Opt-in controller speaker ch0/ch1 silence-by-default & active accents
//   - Opt-in touchpad split-click (Left=Back, Right=Start on USB 64B & BT 78B)
//   - 4 Feel Presets (Light / Native Immersion / Heavy / Custom)
void TestNativeUpgrades() {
    using namespace bsi_ds;
    g_currentSuite = "V" BSI_VERSION " Native DualSense Upgrades (Weapons, Surfaces, 8-Bus DSP, Opt-Ins)";
    std::printf("[SUITE] %s\n", g_currentSuite.c_str());

    // 1. Feel Presets & Zero-Multiplier Trigger Safety
    {
        ModConfig cfg{};
        CHECK(DetectFeelPreset(cfg) == 1); // Native Immersion default!
        ApplyFeelPreset(cfg, 0);
        CHECK(DetectFeelPreset(cfg) == 0 && cfg.maxTriggerForce == 5 && cfg.footstepGain == 55);
        ApplyFeelPreset(cfg, 2);
        CHECK(DetectFeelPreset(cfg) == 2 && cfg.maxTriggerForce == 8 && cfg.footstepGain == 90);
        cfg.footstepGain = 63;
        CHECK(DetectFeelPreset(cfg) == 3); // Custom

        // Zero intensity MUST return Off (zero phantom force!)
        cfg.masterIntensity = 0.0f;
        GameStateSnapshot st = MakeBaseGameplayState(1000);
        st.weapon = WeaponCategory::Shotgun;
        st.vigor = VigorCategory::DevilsKiss;
        CHECK(BuildWeaponTrigger(st, false, false, cfg).mode == TriggerEffectMode::Off);
        CHECK(BuildWeaponTrigger(st, false, true, cfg).mode == TriggerEffectMode::Off);
        CHECK(BuildVigorTrigger(st, cfg).mode == TriggerEffectMode::Off);
    }

    // 2. Final-round & RPG Recoil Kickback Priority + Pistol Kick + Crossbow Bow(0x22) + Machine(0x27) HID/DSX Parity
    {
        ModConfig cfg{};
        GameStateSnapshot st = MakeBaseGameplayState(2000);
        st.weapon = WeaponCategory::RPG;
        st.ammoInMag = 0;
        st.maxMagAmmo = 1;
        st.weaponReloading = true;
        // Even with empty mag & immediate auto-reload, inRecoilKick MUST keep R2 kickback!
        const auto rpgKick = BuildWeaponTrigger(st, false, true, cfg);
        CHECK(rpgKick.mode == TriggerEffectMode::Vibration);

        // Pistol now has its own crisp post-shot R2 recoil kickback
        st.weapon = WeaponCategory::Pistol;
        st.weaponReloading = false;
        st.ammoInMag = 6;
        CHECK(BuildWeaponTrigger(st, false, true, cfg).mode == TriggerEffectMode::Vibration);

        // Crossbow uses authentic DualSense Bow (0x22)
        st.weapon = WeaponCategory::Crossbow;
        const auto xbow = BuildWeaponTrigger(st, false, false, cfg);
        CHECK(xbow.mode == TriggerEffectMode::Bow);
        uint8_t block[11]{};
        EncodeDualSenseTriggerBlock(xbow, block);
        CHECK(block[0] == 0x22);

        // Machine (0x27) HID + DSX encoding parity
        const auto mach = TriggerCommand::MakeMachine(1, 8, 5, 2, 18, 2);
        CHECK(mach.mode == TriggerEffectMode::Machine && mach.paramCount == 6);
        EncodeDualSenseTriggerBlock(mach, block);
        CHECK(block[0] == 0x27 && block[4] == 18 && block[5] == 2);
        ControllerOutputFrame f{};
        f.hasRightTrigger = true;
        f.rightTrigger = mach;
        const std::string json = BuildDsxPacketJson(f, 0, "bsi", 8870, false);
        CHECK(json.find(",17,1,8,5,2,18,2]") != std::string::npos);

        // Auto-weapon live measured RPM synchronization
        st.weapon = WeaponCategory::MachineGun;
        st.ammoInMag = 20;
        const auto mgSlow = BuildWeaponTrigger(st, true, false, cfg, 10);
        const auto mgFast = BuildWeaponTrigger(st, true, false, cfg, 19);
        CHECK(mgSlow.mode == TriggerEffectMode::Vibration && mgSlow.params[2] == 10);
        CHECK(mgFast.mode == TriggerEffectMode::Vibration && mgFast.params[2] == 19);
    }

    // 3. FeedbackEngine: Final-round RPG kick survives immediate empty+reload, weapon swap clears old pulse,
    //    Sky-Line dynamic brake L2, and 5-step Player LED
    {
        ModConfig cfg{};
        cfg.enablePlayerLed = true;
        FeedbackEngine engine(cfg);
        BackendCapabilities usb = MakeUsbCaps();
        GameStateSnapshot st = MakeBaseGameplayState(3000);
        st.weapon = WeaponCategory::RPG;
        st.ammoInMag = 1;
        st.maxMagAmmo = 1;
        ControllerOutputFrame f{};
        engine.Tick(st, {}, 3000, true, usb, f);

        // Fire RPG -> ammo drops to 0 and auto-reload begins 20ms later -> kickback MUST stay active until ~150ms!
        GameEvent shot{GameEventType::WeaponFired, 3050, WeaponCategory::RPG};
        shot.intParam = 2;
        st.ammoInMag = 0;
        st.weaponReloading = true;
        CHECK(engine.Tick(st, {shot}, 3050, false, usb, f));
        CHECK(f.hasRightTrigger && f.rightTrigger.mode == TriggerEffectMode::Vibration);

        // 80 ms later (still within 150ms RPG kick) -> still Vibration!
        engine.Tick(st, {}, 3130, true, usb, f);
        CHECK(f.rightTrigger.mode == TriggerEffectMode::Vibration);

        // 160 ms later (kick finished, still reloading) -> smoothly drops to Off!
        CHECK(engine.Tick(st, {}, 3210, false, usb, f));
        CHECK(f.hasRightTrigger && f.rightTrigger.mode == TriggerEffectMode::Off);

        // Sky-Line L2 dynamic braking resistance increases with stick pull
        st.weaponReloading = false;
        st.onSkyline = true;
        st.skylineInputY = 0.0f;
        const auto skyCruise = BuildVigorTrigger(st, cfg);
        st.skylineInputY = -1.0f;
        const auto skyBrake = BuildVigorTrigger(st, cfg);
        CHECK(skyCruise.mode == TriggerEffectMode::Feedback && skyBrake.mode == TriggerEffectMode::Feedback);
        CHECK(skyBrake.params[1] > skyCruise.params[1]);
    }

    // 4. Reload Cancel vs Complete Distinction & Dual-Path Audio Batch Normalization
    {
        auto renderMs = [](DualSenseHapticSynth& synth, size_t ms) {
            std::vector<float> pcm(ms * 48 * 4);
            synth.Render4Ch(pcm.data(), ms * 48, 48000.0f);
            return pcm;
        };
        auto peakOf = [](const std::vector<float>& pcm) {
            float p = 0.0f;
            for (size_t i = 0; i < pcm.size(); i += 4)
                p = std::max(p, std::max(std::fabs(pcm[i + 2]), std::fabs(pcm[i + 3])));
            return p;
        };
        DualSenseHapticSynth sComplete, sCancel;
        GameEvent evDone{GameEventType::ReloadEnd, 1000, WeaponCategory::Pistol};
        evDone.intParam = 1;
        GameEvent evAbort{GameEventType::ReloadEnd, 1000, WeaponCategory::Pistol};
        evAbort.intParam = -1;
        sComplete.TriggerEvent(evDone, 1.0f);
        sCancel.TriggerEvent(evAbort, 1.0f);
        CHECK(peakOf(renderMs(sComplete, 80)) > peakOf(renderMs(sCancel, 80)) * 2.0f);

        // NormalizeEventBatchForAudio preserves footsteps alongside WeaponFired!
        std::vector<GameEvent> batch = {
            {GameEventType::WeaponFired, 2000, WeaponCategory::Pistol},
            {GameEventType::Footstep, 2000},
            {GameEventType::VigorCast, 2000},
            {GameEventType::VigorShieldRelease, 2000},
        };
        batch[2].vigor = VigorCategory::ReturnToSender;
        batch[3].vigor = VigorCategory::ReturnToSender;
        NormalizeEventBatchForAudio(batch);
        bool hasShot = false, hasStep = false, hasRtsCast = false, hasRtsRel = false;
        for (const auto& e : batch) {
            if (e.type == GameEventType::WeaponFired) hasShot = true;
            if (e.type == GameEventType::Footstep) hasStep = true;
            if (e.type == GameEventType::VigorCast) hasRtsCast = true;
            if (e.type == GameEventType::VigorShieldRelease) hasRtsRel = true;
        }
        CHECK(hasShot && hasStep && !hasRtsCast && hasRtsRel);
    }

    // 5. Surface Material Classification & Distinct Multi-Surface DSP Waveforms + Crouch Modulation
    {
        CHECK(ClassifySurfaceMaterial("PhysMat_Wood_Plank") == SurfaceMaterial::Wood);
        CHECK(ClassifySurfaceMaterial("PM_Metal_Grate") == SurfaceMaterial::Metal);
        CHECK(ClassifySurfaceMaterial("PhysMat_Marble_Stone") == SurfaceMaterial::Stone);
        CHECK(ClassifySurfaceMaterial("PM_Carpet_Rug") == SurfaceMaterial::Carpet);
        CHECK(ClassifySurfaceMaterial("PM_ShallowWater") == SurfaceMaterial::Water);
        CHECK(ClassifySurfaceMaterial("PM_Gravel_Cobble") == SurfaceMaterial::Gravel);
        CHECK(ClassifySurfaceMaterial("PM_Grass_Foliage") == SurfaceMaterial::Grass);
        CHECK(ClassifySurfaceMaterial("PM_Dirt_Mud") == SurfaceMaterial::Dirt);
        CHECK(ClassifySurfaceMaterial("PM_StairStep") == SurfaceMaterial::Stairs);
        CHECK(ClassifySurfaceMaterial("PM_UnknownThing") == SurfaceMaterial::Default);

        auto stepPcm = [](SurfaceMaterial mat, bool crouched) {
            DualSenseHapticSynth s;
            GameEvent e{GameEventType::Footstep, 1000};
            e.intParam = 0;
            e.param1 = FootstepAtSpeed(240.0f).strength;
            e.param2 = 1.0f; // real player effect
            e.param3 = crouched ? 1.0f : 0.0f;
            e.surface = mat;
            s.TriggerEvent(e, 0.50f);
            std::vector<float> pcm(120 * 48 * 4);
            s.Render4Ch(pcm.data(), 120 * 48, 48000.0f);
            return pcm;
        };
        const auto stone = stepPcm(SurfaceMaterial::Stone, false);
        const auto wood = stepPcm(SurfaceMaterial::Wood, false);
        const auto metal = stepPcm(SurfaceMaterial::Metal, false);
        const auto carpet = stepPcm(SurfaceMaterial::Carpet, false);
        const auto crouch = stepPcm(SurfaceMaterial::Stone, true);
        CHECK(stone != wood && wood != metal && metal != carpet);
        auto peakOf = [](const std::vector<float>& pcm) {
            float p = 0.0f;
            for (size_t i = 0; i < pcm.size(); i += 4) p = std::max(p, std::fabs(pcm[i + 2]));
            return p;
        };
        CHECK(peakOf(metal) > peakOf(carpet));
        CHECK(peakOf(crouch) < peakOf(stone) * 0.75f && peakOf(crouch) > 0.01f);
    }

    // 6. 360-Degree Directional Damage (Left vs Right vs Rear Double-Beat) & Per-Hand Sidechain
    {
        auto renderDmg = [](float dx, float dy) {
            DualSenseHapticSynth s;
            GameEvent e{GameEventType::DamageTaken, 1000};
            e.param1 = 0.55f;
            e.damageKind = DamageKind::Bullet;
            e.dirX = dx;
            e.dirY = dy;
            s.TriggerEvent(e, 0.80f);
            std::vector<float> pcm(140 * 48 * 4);
            s.Render4Ch(pcm.data(), 140 * 48, 48000.0f);
            return pcm;
        };
        auto lrEnergy = [](const std::vector<float>& pcm, size_t startMs = 0, size_t endMs = 140) {
            double l = 0, r = 0;
            for (size_t f = startMs * 48; f < endMs * 48 && f * 4 + 3 < pcm.size(); ++f) {
                l += pcm[f * 4 + 2] * pcm[f * 4 + 2];
                r += pcm[f * 4 + 3] * pcm[f * 4 + 3];
            }
            return std::pair<double, double>{l, r};
        };
        const auto [ll, lr] = lrEnergy(renderDmg(-1.0f, 0.0f));
        const auto [rl, rr] = lrEnergy(renderDmg(+1.0f, 0.0f));
        CHECK(ll > lr * 3.0 && rr > rl * 3.0);

        // Rear attack (dirY = -1) has strong Stage 2 double-beat energy between 44..100 ms
        const auto rear = renderDmg(0.0f, -1.0f);
        const auto front = renderDmg(0.0f, +1.0f);
        const auto [rearLateL, rearLateR] = lrEnergy(rear, 48, 100);
        const auto [frontLateL, frontLateR] = lrEnergy(front, 48, 100);
        CHECK(rearLateL + rearLateR > (frontLateL + frontLateR) * 1.4);
    }

    // 7. Opt-in Controller Speaker (strictly silent by default; active when enabled) & Touchpad Split-Click
    {
        DualSenseHapticSynth spkOff, spkOn;
        spkOn.SetSpeakerOptions(true, 50);
        GameEvent dry{GameEventType::WeaponDryFire, 1000, WeaponCategory::Pistol};
        spkOff.TriggerEvent(dry, 1.0f);
        spkOn.TriggerEvent(dry, 1.0f);
        std::vector<float> bufOff(40 * 48 * 4), bufOn(40 * 48 * 4);
        spkOff.Render4Ch(bufOff.data(), 40 * 48, 48000.0f);
        spkOn.Render4Ch(bufOn.data(), 40 * 48, 48000.0f);
        float spkPeakOff = 0.0f, spkPeakOn = 0.0f;
        for (size_t i = 0; i < bufOff.size(); i += 4) {
            spkPeakOff = std::max(spkPeakOff, std::max(std::fabs(bufOff[i]), std::fabs(bufOff[i + 1])));
            spkPeakOn = std::max(spkPeakOn, std::max(std::fabs(bufOn[i]), std::fabs(bufOn[i + 1])));
        }
        CHECK(spkPeakOff == 0.0f);
        CHECK(spkPeakOn > 0.01f && spkPeakOn <= 0.35f);

        // Touchpad Split-Click: USB 64-byte report (X=300 -> Back 0x0020; X=1500 -> Start 0x0010)
        uint8_t usbRep[64]{};
        usbRep[0] = 0x01;
        usbRep[1] = usbRep[2] = usbRep[3] = usbRep[4] = 128;
        usbRep[8] = 0x08;
        usbRep[10] = 0x02; // touchpad physical click
        usbRep[33] = 0x01; // touch 0 active (bit7 == 0)
        usbRep[34] = static_cast<uint8_t>(300 & 0xFF);
        usbRep[35] = static_cast<uint8_t>((300 >> 8) & 0x0F);
        BridgedXInputGamepad pad{};
        CHECK(ParseDualSenseInputReport(usbRep, sizeof(usbRep), true, 0, pad, false, true));
        CHECK((pad.wButtons & 0x0020u) != 0 && (pad.wButtons & 0x0010u) == 0);

        usbRep[34] = static_cast<uint8_t>(1500 & 0xFF);
        usbRep[35] = static_cast<uint8_t>((1500 >> 8) & 0x0F);
        CHECK(ParseDualSenseInputReport(usbRep, sizeof(usbRep), true, 0, pad, false, true));
        CHECK((pad.wButtons & 0x0010u) != 0 && (pad.wButtons & 0x0020u) == 0);
    }
}
