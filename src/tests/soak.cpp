// Offline durability driver. No production backend, joystick, audio endpoint or network is opened.
#include "common/feedback_pipeline.h"
#include "common/feedback_clock.h"
#include "common/feedback_engine.h"
#include "common/logger.h"
#include "common/weapon_catalog.h"
#include "transport/controller_io.h"
#include "transport/dsx_protocol.h"
#include "transport/dualsense_audio_haptics.h"

#include <windows.h>
#include <psapi.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <stdexcept>
#include <thread>

namespace {
using namespace bsi_ds;
using Clock = std::chrono::steady_clock;

void Check(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

struct Resources {
    DWORD handles = 0;
    uint64_t bytes = 0;
    static Resources Sample() {
        Resources r;
        PROCESS_MEMORY_COUNTERS_EX mem{};
        mem.cb = sizeof(mem);
        Check(GetProcessHandleCount(GetCurrentProcess(), &r.handles) &&
              GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&mem), sizeof(mem)),
              "Process metrics unavailable");
        r.bytes = mem.PrivateUsage;
        return r;
    }
    void Compare(const Resources& start) const {
        Check(handles <= start.handles + 4, "Growing process handle count");
        Check(bytes <= start.bytes + 8 * 1024 * 1024, "Private memory exceeds warm baseline by 8 MiB");
    }
};

struct Counters {
    std::atomic<unsigned> writes{}, failures{}, resets{}, delayed{}, restored{}, badSync{};
    std::atomic<bool> failNext{};
};

struct MockPad final : IControllerBackend {
    Counters& metrics;
    bool awaitingSync = true;
    uint64_t offlineUntil = 0;
    explicit MockPad(Counters& c) : metrics(c) {}
    const char* Name() const override { return "Mock-soak"; }
    bool ProbeStatus(BackendCapabilities& caps) override {
        caps = {};
        if (bsi_ds::FeedbackNowMs() < offlineUntil) return false;
        caps.controllerConnected = caps.serverReachable = true;
        caps.backendName = Name();
        caps.connection = ConnectionKind::Usb;
        caps.dsxIndex = 0;
        caps.dsxConnectedCount = 1;
        caps.dsxMac = "AA:11:22:33:44:55";
        caps.supportsAdaptiveTriggers = caps.supportsLightbar = true;
        return true;
    }
    ResetTarget OutputTarget(const BackendCapabilities& caps) const override {
        return DsxOutputTarget(caps, ResetBackend::DsxUdp, 0, 54321);
    }
    bool ApplyFrame(const ControllerOutputFrame& f, BackendCapabilities& caps) override {
        if (metrics.failNext.exchange(false)) {
            ++metrics.failures;
            offlineUntil = bsi_ds::FeedbackNowMs() + 240;
            awaitingSync = true;
            return false;
        }
        if (++metrics.writes % 37 == 0) {
            ++metrics.delayed;
            Sleep(42);
        }
        if (awaitingSync) {
            if (!f.hasLeftTrigger || !f.hasRightTrigger || !f.hasLightbar) ++metrics.badSync;
            else ++metrics.restored;
            awaitingSync = false;
        }
        return ProbeStatus(caps);
    }
    bool ResetToDefault() override { ++metrics.resets; return true; }
    void Shutdown() override {}
};

void WallClock(unsigned seconds) {
    std::printf("[real] Starting %u seconds of live threads with one injected in-memory mock.\n", seconds);
    const auto begin = Clock::now();
    const auto initial = Resources::Sample();
    unsigned rounds = 0, posted = 0, stale = 0, epochs = 0;
    Counters counts;
    Resources warm{}, peak{};
    unsigned reportAt = 30;
    const auto elapsed = [&] { return std::chrono::duration<double>(Clock::now() - begin).count(); };
    do {
        ModConfig cfg{};
        cfg.transportMode = TransportMode::DsxUdp;
        cfg.directHidFallback = false;
        auto transport = std::make_unique<TransportManager>(cfg, std::make_unique<MockPad>(counts));
        ControllerIo io(cfg, {}, std::move(transport));
        ++rounds;
        uint64_t epoch = 0;
        const double end = std::min(elapsed() + 15.0, double(seconds));
        double fault = elapsed() + 0.48;
        double reset = elapsed() + 2.7;
        ControllerOutputFrame frame{};
        frame.hasLeftTrigger = frame.hasRightTrigger = frame.hasLightbar = true;
        frame.leftTrigger = TriggerCommand::MakeFeedback(3, 3);
        frame.rightTrigger = TriggerCommand::MakeWeapon(2, 6, 5);
        while (elapsed() < end) {
            const double t = elapsed();
            const auto snap = io.Snapshot();
            if (snap.epoch != epoch) {
                if (epoch) {
                    Check(!io.Submit(frame, epoch), "Stale epoch was accepted");
                    ++stale;
                }
                epoch = snap.epoch;
                ++epochs;
            }
            if (snap.Connected()) {
                if (t >= fault && t + 2.0 < end) {
                    counts.failNext = true;
                    fault += 4.2;
                }
                if (t >= reset && t + 0.8 < end) {
                    Check(io.Reset(true), "Mock reset acknowledgement failed");
                    reset += 4.2;
                    continue;
                }
                for (int i = 0; i < 6; ++i) {
                    frame.lightbar.r = static_cast<uint8_t>(posted & 255);
                    frame.hasHapticPulse = i == 0;
                    frame.haptic.durationMs = 20;
                    frame.hapticEventMs = bsi_ds::FeedbackNowMs();
                    if (io.Submit(frame, epoch)) ++posted;
                }
            }
            Check(snap.queueToAck.count <= LatencyWindow::kCapacity &&
                  snap.backendWrite.count <= LatencyWindow::kCapacity, "Unbounded latency storage");
            Sleep(4);
        }
        io.Shutdown();
        Check(!io.Submit(frame, epoch), "Accepted writes after shutdown");
        const auto r = Resources::Sample();
        if (rounds == 1) warm = r;
        r.Compare(warm);
        peak.handles = std::max(peak.handles, r.handles);
        peak.bytes = std::max(peak.bytes, r.bytes);
        if (elapsed() >= reportAt || elapsed() >= seconds) {
            std::printf("[real] elapsed=%.3fs rounds=%u posted=%u writes=%u faults=%u synced=%u resets=%u handles=%lu private=%llu\n",
                        elapsed(), rounds, posted, counts.writes.load(), counts.failures.load(), counts.restored.load(),
                        counts.resets.load(), r.handles, static_cast<unsigned long long>(r.bytes));
            reportAt += 30;
        }
    } while (elapsed() < seconds);
    const auto final = Resources::Sample();
    final.Compare(initial);
    Check(counts.badSync == 0 && counts.writes && posted > counts.writes && counts.restored > counts.failures,
          "Mock coalescing or reconnect failed");
    if (seconds >= 10) Check(counts.failures && counts.delayed && counts.resets && stale, "Fault loop incomplete");
    std::printf("[real PASS] %.3fs, epochs=%u stale_rejected=%u delayed=%u handles(start/peak/end)=%lu/%lu/%lu private_bytes=%llu/%llu/%llu\n",
                elapsed(), epochs, stale, counts.delayed.load(), initial.handles, peak.handles, final.handles,
                static_cast<unsigned long long>(initial.bytes), static_cast<unsigned long long>(peak.bytes),
                static_cast<unsigned long long>(final.bytes));
}

void Simulate(unsigned hours) {
    using E = GameEventType;
    constexpr uint64_t step = 8, minute = 60000, hour = 60 * minute;
    constexpr uint64_t wrap = uint64_t{1} << 32;
    constexpr uint64_t startMs = wrap - 120080; // crosses in the middle of a burst
    const uint64_t duration = hours * hour;
    const auto start = Clock::now();
    const auto initial = Resources::Sample();
    Resources peak = initial;
    ModConfig cfg{};
    cfg.enablePlayerLed = true;
    FeedbackEngine engine(cfg);
    FeedbackPipeline pipeline;
    GameEventQueue queue;
    std::vector<GameEvent> events;
    events.reserve(GameEventQueue::kCapacity);
    const auto capacity = events.capacity();
    DualSenseHapticSynth synth;
    constexpr size_t audioFrames = 48 * step;
    std::array<float, audioFrames * 4> samples{};
    BackendCapabilities caps{};
    caps.serverReachable = caps.controllerConnected = caps.supportsAdaptiveTriggers = true;
    caps.supportsRumble = caps.supportsLightbar = true;
    unsigned pulses = 0, resumed = 0, resets = 0, bursts = 0, shots = 0, crossed = 0;
    unsigned guns = 0, vigors = 0;
    uint64_t lastHaptic = 0, railMs = 0, audioNonzero = 0;
    bool wasSuspended = false;
    std::printf("[sim] %u hours of 8 ms ticks with 48 kHz four-channel DSP. No devices.\n", hours);

    for (uint64_t elapsed = 0; elapsed < duration; elapsed += step) {
        const auto now = startMs + elapsed;
        const auto cycle = static_cast<unsigned>(elapsed / minute);
        const auto phase = static_cast<unsigned>(elapsed % minute);
        GameStateSnapshot s{};
        s.timestampMs = now;
        s.inGameplay = s.hasShield = s.vigorHasEnoughSalts = true;
        s.inMenu = false;
        s.onSkyline = elapsed < 30 * minute;
        if (s.onSkyline) {
            s.horizontalSpeedUu = 550.0f + float(phase % 720);
            railMs += step;
        }
        s.paused = !s.onSkyline && phase >= 52000 && phase < 52800;
        s.playerAlive = s.onSkyline || phase < 56000 || phase >= 57000;
        s.playerGeneration = cycle + 1 + (phase >= 57000);
        s.weaponGeneration = s.vigorGeneration = cycle + 1;
        const unsigned gun = cycle % static_cast<unsigned>(WeaponCategory::GenericGun);
        const unsigned vigor = cycle % static_cast<unsigned>(VigorCategory::GenericVigor);
        s.weapon = static_cast<WeaponCategory>(gun + 1);
        s.vigor = static_cast<VigorCategory>(vigor + 1);
        guns |= 1u << gun;
        vigors |= 1u << vigor;
        s.ammoInMag = s.maxMagAmmo = 24;
        s.spareAmmo = 96;
        s.currentSalts = s.maxSalts = 100;
        s.vigorSaltCost = 20;
        s.vigorHolding = phase >= 8000 && phase < 11000;
        s.vigorHoldSeconds = s.vigorHolding ? float(phase - 8000) / 1000.0f : 0;
        s.rawLeftTrigger = s.vigorHolding ? 228 : 0;
        s.weaponFiring = phase < 4000;
        s.weaponHeatOrCharge = s.weaponFiring ? float(phase) / 4000.0f : 0;
        s.weaponReloading = phase >= 4600 && phase < 6200;
        s.rawRightTrigger = s.weaponFiring ? 220 : 0;
        const bool suspended = s.paused || !s.playerAlive;

        if (!phase) {
            caps.connection = cycle % 2 ? ConnectionKind::Bluetooth : ConnectionKind::Usb;
            caps.supportsHdHaptics = caps.connection == ConnectionKind::Usb;
            caps.usesDirectAudioHaptics = cycle % 4 == 0;
            engine.OutputChanged();
        }
        uint32_t order = 0;
        auto push = [&](E type, float amount = 0.0f) {
            GameEvent e{type, now, s.weapon, s.vigor};
            e.weaponGeneration = s.weaponGeneration;
            e.playerGeneration = s.playerGeneration;
            e.sequence = ++order;
            e.param1 = amount;
            queue.Push(e);
        };
        if (s.weaponFiring && !(phase % 80)) { push(E::WeaponFired); ++shots; }
        switch (phase) {
            case 4600: push(E::ReloadStart); break;
            case 5400: push(E::ReloadAmmoInsert); break;
            case 6200: push(E::ReloadEnd); break;
            case 8000: push(E::VigorChargeStart); break;
            case 11000: push(E::VigorCast); break;
            case 13120: push(E::ShieldAbsorb, 0.6f); break;
            case 14400: push(E::ShieldBreak); break;
            case 16240: push(E::ShieldRechargeStart); break;
            case 19360: push(E::MeleeMiss); break;
            case 19680: push(E::MeleeHit); break;
            case 21000: push(E::MeleeExecution); break;
            case 23200: push(E::GroundLanding, 0.9f); break;
            case 32000:
                ++bursts;
                for (int n = 0; n < 512; ++n) push(E::VanillaRumbleAmbient, 0.55f);
                for (int n = 0; n < 256; ++n) push(E::VigorChargeStart);
                push(E::ShieldBreak);
                push(E::WeaponFired);
                break;
        }
        queue.Drain(events);
        Check(events.size() <= GameEventQueue::kCapacity && events.capacity() == capacity, "Queue exceeded bound");
        pipeline.Prepare(events, cfg, suspended ? immersion::Mode::Silent : immersion::Mode::Gameplay, now,0,0,0,0,&s);
        if (phase == 32000) {
            Check(events.size() == GameEventQueue::kCapacity && events.back().type == E::WeaponFired &&
                  events[events.size() - 2].type == E::ShieldBreak, "Critical backlog event lost");
        }
        ControllerOutputFrame f{};
        const bool sent = engine.Tick(s, events, now, false, caps, f);
        if (now == wrap) {
            Check(engine.LastWeaponShotMs() == now, "32-bit timestamp truncated");
            ++crossed;
        }
        if (suspended) {
            if (!wasSuspended) {
                Check(sent && f.resetToUserProfile && f.stopHaptics &&
                      f.leftTrigger.mode == TriggerEffectMode::Off &&
                      f.rightTrigger.mode == TriggerEffectMode::Off, "Suspension failed to release output");
                ++resets;
            }
            synth.Reset();
            Check(!f.hasHapticPulse, "Pulse during suspension");
        } else {
            if (wasSuspended) {
                Check(sent && f.hasRightTrigger && f.hasLeftTrigger && !f.hasHapticPulse,
                      "Resume missed sync or repeated a pulse");
                ++resumed;
            }
            const auto scale = cfg.masterIntensity * cfg.hapticsIntensity;
            synth.UpdateContinuous(s, scale, now);
            for (const auto& event : pipeline.AudioEvents())
                synth.TriggerEvent(event, audio::EventIntensity(event.type, cfg));
        }
        wasSuspended = suspended;
        if (f.hasHapticPulse) {
            Check(!caps.usesDirectAudioHaptics && now - lastHaptic >= 24 && f.haptic.durationMs > 0 &&
                  f.hapticEventMs <= now, "Unexpected timing or duplicate audio pulse");
            ++pulses;
            lastHaptic = now;
        }
        Check(f.leftTrigger.paramCount <= 11 && f.rightTrigger.paramCount <= 11, "Invalid trigger output");

        // The DSP is exercised independently of which mock transport is selected.
        const float amplitude = synth.Render4Ch(samples.data(), audioFrames, 48000.0f);
        Check(std::isfinite(amplitude) && amplitude <= 1.0001f && (!suspended || amplitude == 0),
              "Invalid audio peak or stale voice");
        if (amplitude > 0) ++audioNonzero;
        Check(synth.ActiveVoiceCount() <= DualSenseHapticSynth::kMaxVoices, "Voice capacity exceeded");
        for (size_t i = 0; i < samples.size(); i += 4) {
            Check(samples[i] == 0 && samples[i+1] == 0 &&
                  std::fabs(samples[i+2]) <= 1.0001f && std::fabs(samples[i+3]) <= 1.0001f, "Invalid PCM sample");
        }
        if ((elapsed + step) % minute == 0) {
            const auto r = Resources::Sample();
            r.Compare(initial);
            peak.handles = std::max(peak.handles, r.handles);
            peak.bytes = std::max(peak.bytes, r.bytes);
            if ((elapsed + step) % hour == 0) {
                std::printf("[sim] hours=%u real_elapsed=%.3fs handles=%lu private=%llu\n",
                            unsigned((elapsed + step) / hour), std::chrono::duration<double>(Clock::now() - start).count(),
                            r.handles, static_cast<unsigned long long>(r.bytes));
            }
        }
    }
    const auto end = Resources::Sample();
    end.Compare(initial);
    Check(crossed == 1 && guns == ((1u << unsigned(WeaponCategory::GenericGun)) - 1) &&
          vigors == ((1u << unsigned(VigorCategory::GenericVigor)) - 1), "Incomplete compatibility sweep");
    Check(resumed == resets && resets == (hours * 60 - 30) * 2 && railMs == 30 * minute && pulses && audioNonzero,
          "Incomplete state transitions");
    Check(queue.Coalesced() == bursts * 511 && queue.Dropped() == bursts * 131, "Queue accounting drift");
    std::printf("[sim PASS] hours=%u ticks=%llu crossed_uint32=%u audio_frames=%llu x4 nonzero_ticks=%llu "
                "shots=%u pulses=%u rail_ms=%llu resets=%u resumes=%u bursts=%u injected_drops=%u coalesced=%u "
                "handles(start/peak/end)=%lu/%lu/%lu private_bytes=%llu/%llu/%llu\n",
                hours, duration / step, crossed, duration * 48, audioNonzero,
                shots, pulses, railMs, resets, resumed, bursts, queue.Dropped(), queue.Coalesced(),
                initial.handles, peak.handles, end.handles, initial.bytes, peak.bytes, end.bytes);
}

} // namespace

int main(int argc, char** argv) {
    setvbuf(stdout, nullptr, _IONBF, 0);
    try {
        bsi_ds::log::SetLevel(0);
        Check(argc == 3, "Usage: soak.exe seconds simulated-hours");
        const auto seconds = static_cast<unsigned>(std::atoi(argv[1]));
        const auto hours = static_cast<unsigned>(std::atoi(argv[2]));
        Check((hours || seconds) && hours <= 72 && seconds <= 86400, "Invalid soak duration");
        if (seconds) WallClock(seconds);
        if (hours) Simulate(hours);
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "[FAIL] %s\n", error.what());
        return 1;
    }
}
