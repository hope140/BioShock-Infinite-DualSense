#include "bsi_version.h"
#include "common/feedback_clock.h"
#include "common/config.h"
#include "common/feedback_pipeline.h"
#include "common/feedback_engine.h"
#include "common/logger.h"
#include "common/telemetry.h"
#include "game/game_hooks.h"
#include "game/feedback_state.h"
#include "game/immersion.h"
#include "game/scene.h"
#include "transport/game_audio_capture.h"
#include "game/watchdog_session.h"
#include "transport/dualsense_audio_haptics.h"
#include "transport/controller_io.h"

#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstring>
#include <memory>
#include <vector>

namespace {

HMODULE g_selfModule = nullptr;
HANDLE g_workerThread = nullptr;
std::atomic<bool> g_stopRequested{false};
bool GameInForeground() {
    DWORD pid = 0;
    const auto window = GetForegroundWindow();
    return window && GetWindowThreadProcessId(window,&pid) && pid == GetCurrentProcessId();
}

struct FileStamp {
    bool valid = false;
    FILETIME writeTime{};
    DWORD sizeLow = 0;
    DWORD sizeHigh = 0;

    bool operator==(const FileStamp& o) const {
        return valid == o.valid &&
               writeTime.dwLowDateTime == o.writeTime.dwLowDateTime &&
               writeTime.dwHighDateTime == o.writeTime.dwHighDateTime &&
               sizeLow == o.sizeLow && sizeHigh == o.sizeHigh;
    }
};

FileStamp QueryFileStamp(const std::wstring& path) {
    FileStamp st{};
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    if (GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fad)) {
        st.valid = true;
        st.writeTime = fad.ftLastWriteTime;
        st.sizeLow = fad.nFileSizeLow;
        st.sizeHigh = fad.nFileSizeHigh;
    }
    return st;
}

template <size_t N>
void CopyStr(char (&dst)[N], const std::string& src) {
    std::memset(dst, 0, N);
    if (!src.empty()) {
        const size_t n = src.size() < (N - 1) ? src.size() : (N - 1);
        std::memcpy(dst, src.data(), n);
    }
}

class ScopedTimerResolution {
public:
    explicit ScopedTimerResolution(UINT periodMs = 1) : period_(periodMs) {
        winmm_ = LoadLibraryW(L"winmm.dll");
        if (winmm_) {
            using PeriodFn = UINT(WINAPI*)(UINT);
            auto beginFn = reinterpret_cast<PeriodFn>(GetProcAddress(winmm_, "timeBeginPeriod"));
            endFn_ = reinterpret_cast<void*>(GetProcAddress(winmm_, "timeEndPeriod"));
            if (beginFn && beginFn(period_) == 0) active_ = true;
        }
    }
    ~ScopedTimerResolution() {
        if (active_ && endFn_) {
            using PeriodFn = UINT(WINAPI*)(UINT);
            reinterpret_cast<PeriodFn>(endFn_)(period_);
        }
        if (winmm_) FreeLibrary(winmm_);
    }

private:
    HMODULE winmm_ = nullptr;
    void* endFn_ = nullptr;
    UINT period_ = 1;
    bool active_ = false;
};

DWORD RunWorker() {
    ScopedTimerResolution timerRes(1);
    bsi_ds::ModConfig cfg{};
    const std::wstring cfgPath = bsi_ds::FindDefaultConfigPath(g_selfModule);
    FileStamp lastCfgStamp = QueryFileStamp(cfgPath);
    const bool loadedCfg = bsi_ds::LoadConfigFromFile(cfgPath, cfg);
    if (!loadedCfg && lastCfgStamp.valid) {
        // An existing locked/partial file must not turn an intentionally disabled mod on.
        cfg.enabled = false;
        lastCfgStamp = {};
    }
    bsi_ds::log::Session logger(L"bsi_dualsense.log", cfg.logLevel);
    bsi_ds::log::Info("================================================================");
    bsi_ds::log::Info("BSI-DualSense V" BSI_VERSION " starting (PID=%lu, cfg=%S [%s])",
                      static_cast<unsigned long>(GetCurrentProcessId()),
                      cfgPath.c_str(),
                      loadedCfg ? "loaded" : (cfg.enabled ? "defaults" : "waiting for readable config"));

    bsi_ds::TelemetryPublisher telemetry;
    telemetry.Open();

    uint64_t lastCfgCheckMs = bsi_ds::FeedbackNowMs();
    uint32_t configReloadCount = 0;

    // If started with enabled=0, stay in 100% clean passthrough (no engine hooks installed),
    // but keep telemetry alive and watch bsi_dualsense.ini so the user can hot-enable mid-session!
    if (!cfg.enabled) {
        bsi_ds::log::Info("Mod disabled via config (enabled=0). Standing by in clean passthrough (hot-enable supported).");
        while (!g_stopRequested.load(std::memory_order_relaxed)) {
            const uint64_t nowMs = bsi_ds::FeedbackNowMs();
            if (telemetry.IsOpen()) {
                bsi_ds::LiveTelemetryData td{};
                td.gamePid = GetCurrentProcessId();
                td.configReloadCount = configReloadCount;
                td.lastUpdateTickMs = nowMs;
                td.modEnabled = 0;
                telemetry.Publish(td);
            }
            if (nowMs - lastCfgCheckMs >= 500) {
                lastCfgCheckMs = nowMs;
                const FileStamp curStamp = QueryFileStamp(cfgPath);
                if (curStamp.valid && curStamp != lastCfgStamp) {
                    bsi_ds::ModConfig reloaded{};
                    if (bsi_ds::LoadConfigFromFile(cfgPath, reloaded) && curStamp == QueryFileStamp(cfgPath)) {
                        lastCfgStamp = curStamp;
                        if (!reloaded.enabled) continue;
                        cfg = reloaded;
                        ++configReloadCount;
                        bsi_ds::log::SetLevel(cfg.logLevel);
                        bsi_ds::log::Info("Config hot-enabled (#%u) from passthrough standby! Activating Mod...",
                                          configReloadCount);
                        break;
                    }
                }
            }
            Sleep(120);
        }
        if (g_stopRequested.load(std::memory_order_relaxed) || !cfg.enabled) {
            telemetry.Close();
            return 0;
        }
    }

    if (g_stopRequested.load() || !bsi_ds::hooks::Install(cfg)) {
        bsi_ds::log::Error("Feedback unavailable: no critical hooks. Leaving XInput untouched.");
        const auto stats = bsi_ds::hooks::GetStats();
        while (telemetry.IsOpen() && !g_stopRequested.load()) {
            bsi_ds::LiveTelemetryData td{};
            td.gamePid = GetCurrentProcessId();
            td.lastUpdateTickMs = bsi_ds::FeedbackNowMs();
            td.buildVerified = stats.buildVerified;
            td.hooksFailed = stats.failedCount;
            telemetry.Publish(td);
            Sleep(120);
        }
        telemetry.Close();
        return 0;
    }

    const bool detailedMeleeAtStart = cfg.enableDetailedMelee;
    bsi_ds::WatchdogSession watchdog;
    uint64_t nextWatchdogCheck = 0;
    bsi_ds::ControllerIo transport(cfg, [&](bool enabled, const bsi_ds::ResetTarget& target) {
        // Only the device thread touches the watchdog or publishes recovery targets.
        const auto now = bsi_ds::FeedbackNowMs();
        if (enabled && now >= nextWatchdogCheck) {
            if (!watchdog.Start(g_selfModule)) {
                bsi_ds::log::Error("Cannot start session watchdog. Check installed components.");
                nextWatchdogCheck = now + 30000;
            } else {
                nextWatchdogCheck = now + 2000;
            }
        }
        if (!enabled) nextWatchdogCheck = 0;
        if (watchdog.Child()) watchdog.Publish(enabled ? target : bsi_ds::ResetTarget{});
    });
    auto audioHaptics = std::make_unique<bsi_ds::DualSenseAudioHaptics>();
    bsi_ds::DeviceBinding binding{};
    binding.ambiguous = true;
    audioHaptics->SetBinding(binding);
    if (cfg.enableHaptics && cfg.usbAudioHaptics != bsi_ds::UsbAudioHapticsMode::Off) {
        audioHaptics->Start(cfg.usbAudioHaptics);
    }

    bsi_ds::FeedbackEngine engine(cfg);
    std::vector<bsi_ds::GameEvent> events;
    events.reserve(bsi_ds::GameEventQueue::kCapacity + 10);
    bsi_ds::LatencyWindow computeTimes;
    bsi_ds::LatencySummary computeStats{};
    uint32_t filteredEvents = 0;
    uint32_t playerGeneration = 0, inputEpoch = 0;

    uint64_t lastTelemetryMs = 0;
    uint64_t lastStatsLogMs = bsi_ds::FeedbackNowMs();
    uint64_t lastProofMs = lastStatsLogMs;

    bsi_ds::TriggerCommand lastLeftTrig = bsi_ds::TriggerCommand::MakeOff();
    bsi_ds::TriggerCommand lastRightTrig = bsi_ds::TriggerCommand::MakeOff();
    bsi_ds::LightbarCommand lastLightbar{};
    uint8_t lastEventType = 0;
    int32_t lastHapticFreqHz = 0;
    int32_t lastHapticIntensity = 0;
    uint64_t lastEventTickMs = 0;
    bool pausedByHotDisable = false;
    uint64_t routeEpoch = 0, commandEpoch = 0;
    bool wasForeground = false;
    uint64_t lastFullSyncMs = 0;
    uint64_t seenPulseMs = 0;
    bool audioWasActive = false;
    bool hadInput = false;
    using Mode = bsi_ds::immersion::Mode;
    bsi_ds::FeedbackPipeline pipeline;
    bsi_ds::GameAudioCapture gameAudio;
    bsi_ds::immersion::OpeningRain openingRain;
    bsi_ds::scene::Tracker world;
    bsi_ds::scene::Batch sceneBatch;
    uint32_t sceneSignals = 0, sceneOverflow = 0;
    uint32_t missedValues = 0, missedEvents = 0, missedStops = 0;
    uint32_t windUpdates = 0, railUpdates = 0, nearEvents = 0;
    using SceneKind = bsi_ds::scene::Kind;
    std::array<unsigned, unsigned(SceneKind::HeadKill)+1> observed{};
    uint64_t lastStructureMs = 0;
    uint32_t lastStructureId = 0, docked = 0;
    unsigned traceBudget = 32;
    float machinePeak = 0, cuePeak = 0, particlePeak = 0;
    float windPeak = 0, railPeak = 0, impactPeak = 0, motionPeak = 0;
    const bool sceneAtStart = cfg.enableSceneHaptics;
    bool captureRequested = false;
    uint32_t menuPulses = 0, steps = 0, syncedSteps = 0, ambientUpdates = 0;
    uint32_t stickChanges = 0, interactions = 0;
    uint8_t lastInteraction = 0;
    uint32_t actionCounts[static_cast<int>(bsi_ds::InteractionKind::Count)]{};
    uint8_t bassPeak = 0, rainPeak = 0;
    uint32_t scenePulses = 0;
    uint64_t lastStateLog = 0;
    const char* loggedPhase = nullptr;
    auto loggedSource = bsi_ds::hooks::PadSource::Missing;
    bool loggedAssigned = false;
    bool loggedAudio = false;
    bool loggedEnabled = false;
    bool loggedConnected = false;
    bool loggedReady = false;

    uint64_t checkpointMs=lastStatsLogMs;
    bool freshView=false;
    bool reportingPlay=false;
    bsi_ds::audio::RenderReport lastAudio{};
    auto summary = [&](uint64_t nowMs, const auto& io, bool usbAudioActive, bool useScene, bool closing) {
        bsi_ds::log::Info("Interval: from=%llu to=%llu final=%d",lastStatsLogMs,nowMs,int(closing));
        lastStatsLogMs=nowMs;
        bsi_ds::hooks::LogSamplingCost();
        const auto st = bsi_ds::hooks::GetStats();
        bsi_ds::log::Info("Stats: vp=%u fire=%u vigor=%u reload=%u shield=%u melee=%u sky=%u xiGet=%u xiSet=%u suppressed=%u conn=%d usbAudio=%d bridge=%d psIcons=%d",
                          st.viewPointCalls, st.weaponFireEvents, st.vigorCastEvents,
                          st.reloadEvents, st.shieldEvents, st.meleeEvents, st.skylineEvents,
                          st.xinputGetCalls, st.xinputSetCalls, st.vanillaRumbleSuppressed,
                          io.Connected() ? 1 : 0,
                          usbAudioActive ? 1 : 0,
                          st.inputBridgeConnected ? 1 : 0,
                          st.psButtonIconsActive ? 1 : 0);
        const auto buffer = audioHaptics->EventToBuffer();
        if (cfg.enableDiagnosticTrace || cfg.logLevel >= 3) {
            const auto q=audioHaptics->RenderStats();
            const auto frames=q.frames-lastAudio.frames;
            const auto powerL=std::max(0.,q.leftPower-lastAudio.leftPower);
            const auto powerR=std::max(0.,q.rightPower-lastAudio.rightPower);
            bsi_ds::log::Info("Render: blocks=%llu silent=%llu empty=%llu frames=%llu "
                "rmsL=%.6f rmsR=%.6f knee=%llu peak=%.4f period=%u target=%u padding=%u failures=%llu stalls=%llu",
                q.blocks-lastAudio.blocks,q.silent-lastAudio.silent,q.empty-lastAudio.empty,frames,
                frames?std::sqrt(powerL/frames):0.,frames?std::sqrt(powerR/frames):0.,
                q.knee-lastAudio.knee,q.peak,q.period,q.target,q.padding,q.failures,q.stalls);
            lastAudio=q;
            for (size_t i=0;i<q.routes.size();++i) {
                const auto& r=q.routes[i];
                if (r.total.count)
                    bsi_ds::log::Info("RouteDelay: type=%s n=%u p95us=%u before=%u render=%u maxUs=%u",
                                      bsi_ds::audio::routeNames[i],r.total.count,r.total.p95Us,r.before.p95Us,
                                      r.render.p95Us,r.total.maxUs);
            }
            const auto& wave = pipeline.WaveStats();
            bsi_ds::log::Info("WaveOwnership: gun=%u vigor=%u damage=%u withheld=%u",
                              wave.gun,wave.vigor,wave.damage,wave.withheld);
        }
        if (sceneAtStart) {
            bsi_ds::log::Info("World: enabled=%d signals=%u overflow=%u wind=%u rail=%u impacts=%u "
                              "peakWind=%.3f peakRail=%.3f peakImpact=%.3f",
                              useScene, sceneSignals, sceneOverflow, windUpdates, railUpdates,
                              nearEvents, windPeak, railPeak, impactPeak);
            using K = SceneKind;
            const auto n = [&](K k) { return observed[unsigned(k)]; };
            bsi_ds::log::Info("Encounters: rainSamples=%u loopSamples=%u lift=%u airship=%u door=%u "
                              "collapse=%u blast=%u rumble=%u lightning=%u bell=%u catch=%u tear=%u "
                              "pin=%u unlock=%u broken=%u hit=%u head=%u kill=%u headKill=%u "
                              "particlePeak=%.3f machinePeak=%.3f cuePeak=%.3f",
                              n(K::Rain), n(K::NativeLoop), n(K::Lift)+n(K::LiftStart), n(K::Engine)+n(K::Deck),
                              n(K::DoorOpen)+n(K::DoorClose), n(K::Collapse), n(K::Explosion), n(K::Rumble),
                              n(K::Lightning), n(K::Bell), n(K::Catch), n(K::Tear), n(K::Pin), n(K::Unlock),
                              n(K::BrokenPick), n(K::Hit), n(K::Head), n(K::Kill), n(K::HeadKill),
                              particlePeak, machinePeak, cuePeak);
            bsi_ds::log::Info("Structures: depart=%u move=%u approach=%u bridge=%u teeth=%u "
                              "prepare=%u latch=%u docked=%u seat=%u transit=%u hoist=%u pressure=%u "
                              "arrival=%u start=%u gate=%u lever=%u launch=%u slam=%u shatter=%u surge=%u",
                              n(K::Depart), n(K::Move), n(K::Approach), n(K::Bridge), n(K::Teeth),
                              n(K::DockPrep), n(K::Latch), docked, n(K::BridgeSeat), n(K::Transit),
                              n(K::Hoist), n(K::Pressure), n(K::Arrival), n(K::MotorStart), n(K::GateDrive),
                              n(K::Lever), n(K::Launch), n(K::Slam), n(K::Shatter), n(K::Surge));
            docked = 0;
            traceBudget = 32;
            observed = {};
            if (world.Evictions())
                bsi_ds::log::Info("SceneLocations: cumulativeEvictions=%u",world.Evictions());
            if (cfg.enableDiagnosticTrace || cfg.logLevel >= 3) {
                const auto& w = world.Stats();
                bsi_ds::log::Info("SceneEvidence: localBlast=%u mergedBlast=%u particle=%u nativeSamples=%u "
                    "weather=%u rain=%u preReset=%u late=%u railTimeout=%u railCancelled=%u",
                    w.localBlast,w.mergedBlast,w.particle,w.nativeSegments,w.weather,w.rain,w.preReset,w.late,
                    w.earlyExpired,w.earlyCancelled);
                const auto& results = world.Results();
                bsi_ds::log::Info("SceneMotion: railPhysical=%u paired=%u traverse=%u rejectedEmitter=%u "
                                  "aux=%u peakMotion=%.3f support=%u spatial=%u fallback=%u acquired=%u "
                                  "obscured=%u outside=%u accepted=%u promoted=%u duplicate=%u clock=%u",
                                  w.physical,w.cruise,w.railStarts,w.railRemote,w.auxiliary,motionPeak,
                                  w.platform,w.spatial,w.fallback,w.acquired,w.obscured,w.outside,
                                  results.accepted,results.promoted,results.duplicate,results.clock);
                bsi_ds::log::Info("SceneLifetime: resets=%u cuts=%u rejectedWorld=%u expired=%u retired=%u "
                                  "unpairedRail=%u located=%u missing=%u stopRecovery=%u",
                                  w.resets,w.cuts,w.otherWorld,w.expired,w.retired,w.unpaired,
                                  w.located,w.missing,w.lostStops);
            }
            if (missedValues || missedEvents || missedStops)
                bsi_ds::log::Info("SceneDrops: values=%u events=%u stops=%u",
                                  missedValues, missedEvents, missedStops);
            missedValues = missedEvents = missedStops = 0;
            machinePeak = cuePeak = particlePeak = 0;
            sceneSignals = sceneOverflow = windUpdates = railUpdates = nearEvents = 0;
            windPeak = railPeak = impactPeak = motionPeak = 0;
        }
        bsi_ds::log::Info("Feedback: dropped=%u coalesced=%u filtered=%u expired=%u; p95_us (samples): "
                          "tick=%u(%u) queueToAck=%u(%u) write=%u(%u) eventToAck=%u(%u) eventToBuffer=%u(%u)",
                          st.droppedEvents, st.coalescedEvents, filteredEvents, io.expiredPulses,
                          computeStats.p95Us, computeStats.count, io.queueToAck.p95Us, io.queueToAck.count,
                          io.backendWrite.p95Us, io.backendWrite.count, io.eventToAck.p95Us, io.eventToAck.count,
                          buffer.p95Us, buffer.count);
    };

    while (!g_stopRequested.load(std::memory_order_relaxed)) {
        uint64_t nowMs = bsi_ds::FeedbackNowMs();
        bool configForceSync = false;

        // Live INI hot-reload check (every 500 ms) so GUI sliders take effect in-game immediately
        if (nowMs - lastCfgCheckMs >= 500) {
            lastCfgCheckMs = nowMs;
            const FileStamp curStamp = QueryFileStamp(cfgPath);
            if (curStamp.valid && curStamp != lastCfgStamp) {
                bsi_ds::ModConfig reloaded{};
                if (bsi_ds::LoadConfigFromFile(cfgPath, reloaded) && curStamp == QueryFileStamp(cfgPath)) {
                    lastCfgStamp = curStamp;
                    const bool prevEnabled = cfg.enabled;
                    cfg = reloaded;
                    if (cfg.enableSceneHaptics && !sceneAtStart)
                        bsi_ds::log::Info("Scene observations need a game restart to activate.");
                    ++configReloadCount;
                    bsi_ds::log::SetLevel(cfg.logLevel);
                    bsi_ds::hooks::SetRuntimeFlags(cfg, false, false, false, GameInForeground());
                    transport.UpdateConfig(cfg);
                    engine.UpdateConfig(cfg);
                    pipeline.Reset();

                    if (!cfg.enabled) {
                        if (!pausedByHotDisable) {
                            pausedByHotDisable = true;
                            audioHaptics->SilenceAll();
                            audioHaptics->Stop();
                            lastLeftTrig = bsi_ds::TriggerCommand::MakeOff();
                            lastRightTrig = bsi_ds::TriggerCommand::MakeOff();
                        }
                    } else {
                        if (pausedByHotDisable || !prevEnabled) {
                            pausedByHotDisable = false;
                            engine.ResetState();
                        }
                        if (!cfg.enableHaptics || cfg.usbAudioHaptics == bsi_ds::UsbAudioHapticsMode::Off) {
                            audioHaptics->SilenceAll();
                            audioHaptics->Stop();
                        } else {
                            audioHaptics->Start(cfg.usbAudioHaptics);
                            audioHaptics->UpdateMode(cfg.usbAudioHaptics);
                        }
                        configForceSync = true;
                    }

                    bsi_ds::log::Info("Config hot-reloaded (#%u): enabled=%d master=%.2f wep=%.2f vig=%.2f hap=%.2f maxF=%d lb=%d usbAudio=%s",
                                      configReloadCount,
                                      cfg.enabled ? 1 : 0,
                                      cfg.masterIntensity,
                                      cfg.weaponTriggerIntensity,
                                      cfg.vigorTriggerIntensity,
                                      cfg.hapticsIntensity,
                                      cfg.maxTriggerForce,
                                      cfg.lightbarBrightness,
                                      bsi_ds::UsbAudioHapticsModeToString(cfg.usbAudioHaptics));
                }
            }
        }

        const auto io = transport.Snapshot();
        auto effectiveCaps = io.caps;
        const bool newDevice = !bsi_ds::SameInputDevice(binding, effectiveCaps.binding);
        if (binding != effectiveCaps.binding) {
            binding = effectiveCaps.binding;
            if (newDevice) bsi_ds::hooks::BindInput(binding);
            audioHaptics->SetBinding(binding);
        }
        nowMs = bsi_ds::FeedbackNowMs();
        bsi_ds::GameStateSnapshot snap{};
        bool menuActive = false;
        uint64_t nextInteraction = 0;
        bsi_ds::scene::View camera{};
        // New-world events become visible only with their matching snapshot.
        const bool useScene = sceneAtStart && bsi_ds::hooks::DrainScene(sceneBatch) &&
                              cfg.enableSceneHaptics;
        const auto source = bsi_ds::hooks::ConsumeStateAndEvents(snap, events, nowMs, &menuActive, &camera, &nextInteraction);
        const bool foreground = GameInForeground();
        const bool focusChanged = wasForeground != foreground;
        wasForeground = foreground;
        const bool assigned = bsi_ds::hooks::detail::OwnsInput(source, cfg.nativeSlotIsDualSense);
        const bool outputAllowed = cfg.enabled && assigned && foreground;
        const bool changedPlayer = snap.playerGeneration != playerGeneration;
        playerGeneration = snap.playerGeneration;
        const bool changedInput = inputEpoch != snap.inputEpoch;
        const bool routeChanged = routeEpoch != io.route || changedInput;
        inputEpoch = snap.inputEpoch;
        const bool fenced = commandEpoch != io.epoch;
        commandEpoch = io.epoch;
        if (routeChanged || focusChanged || newDevice) {
            events.clear();
            engine.ResetState();
        }
        if (routeChanged || focusChanged || newDevice || changedPlayer || (hadInput && !outputAllowed)) {
            audioHaptics->SilenceAll();
            pipeline.Reset();
            seenPulseMs = 0;
            lastHapticIntensity = lastHapticFreqHz = 0;
        }
        if (hadInput && (!outputAllowed || changedInput)) {
            if (cfg.enabled) transport.Reset();
            engine.ResetState();
        }
        hadInput = outputAllowed;
        routeEpoch = io.route;

        const auto mode = bsi_ds::immersion::ChooseMode(snap, source, outputAllowed, menuActive, nowMs);
        bool usbAudioActive = cfg.enabled && cfg.enableHaptics && audioHaptics->IsActive();
        const bool suspended = !snap.inGameplay || snap.paused || snap.inMenu ||
                               snap.inLoading || snap.inCinematic || snap.inputLocked || !snap.playerAlive;
        const bool wantCapture = cfg.enableAudioHapticsSupplement && usbAudioActive && outputAllowed &&
                                 (mode == Mode::Gameplay || mode == Mode::Scripted);
        if (wantCapture != captureRequested) {
            if (wantCapture) gameAudio.Start();
            else gameAudio.Stop();
            captureRequested = wantCapture;
        }
        const auto levels = captureRequested ? gameAudio.Read() : bsi_ds::GameAudioLevels{};
        if (sceneAtStart) {
            sceneSignals += static_cast<uint32_t>(sceneBatch.count + sceneBatch.valueCount);
            missedValues += sceneBatch.missedValues;
            missedEvents += sceneBatch.missedEvents;
            missedStops += sceneBatch.missedStops;
            if (sceneBatch.overflow) ++sceneOverflow;
            using bsi_ds::scene::Kind;
            for (size_t i = 0; i < sceneBatch.count + sceneBatch.valueCount; ++i) {
                const auto& signal = i < sceneBatch.count ? sceneBatch.items[i] :
                                     sceneBatch.values[i-sceneBatch.count];
                const auto kind = signal.kind;
                if (kind >= Kind::Rain) {
                    if (kind >= Kind::Water && kind <= Kind::Blast) ++nearEvents;
                    if (!signal.stop && unsigned(kind) < observed.size() &&
                        ((kind != Kind::Rain && kind != Kind::NativeLoop) || signal.x > 0))
                        ++observed[unsigned(kind)];
                }
                else if (kind >= Kind::Throttle) ++railUpdates;
                else if (kind >= Kind::WindIntensity) ++windUpdates;
            }
            const bool sceneEndpoint = usbAudioActive && (audioHaptics->IsPhysicalUsbEndpoint() || io.Connected());
            const float gain = useScene && outputAllowed && sceneEndpoint ?
                cfg.hapticsIntensity * cfg.masterIntensity * (cfg.sceneHapticsGain * .01f) : 0.f;
            snap.scene = world.Update(sceneBatch, camera, snap, mode, bsi_ds::FeedbackNowMs(), gain,
                                      routeChanged || focusChanged || newDevice,&events);
            if (sceneBatch.count) {
                const auto cue = world.StructureCue();
                if (cue.ms && (cue.ms != lastStructureMs || cue.source != lastStructureId)) {
                    lastStructureMs = cue.ms;
                    lastStructureId = cue.source;
                    const bool locked = cue.kind == Kind::Docked;
                    if (locked) ++docked;
                    if (traceBudget && (cfg.enableDiagnosticTrace || cfg.logLevel >= 3)) {
                        --traceBudget;
                        bsi_ds::log::Info("Structure: id=%u docked=%d durationMs=%u spatialGain=%.2f located=%d pan=%.2f",
                            cue.source, locked, bsi_ds::scene::Texture(cue.kind).length, cue.x, int(cue.located), cue.y);
                    }
                }
            }
            windPeak = std::max({windPeak, snap.scene.windLeft, snap.scene.windRight});
            railPeak = std::max(railPeak, snap.scene.rail);
            motionPeak = std::max(motionPeak,snap.scene.railMotion);
            impactPeak = std::max({impactPeak, snap.scene.impactLeft, snap.scene.impactRight});
            machinePeak = std::max(machinePeak, snap.scene.machine);
            cuePeak = std::max({cuePeak, snap.scene.cueLeft, snap.scene.cueRight});
            for (const auto& cue : snap.scene.additional)
                cuePeak = std::max({cuePeak, cue.left, cue.right});
            particlePeak = std::max(particlePeak, snap.scene.rain);
        }
        // The opt-in world path never infers precipitation from a map name.
        const float legacyRain = openingRain.Update(snap, mode, nowMs);
        const float opening = cfg.enableSceneHaptics ? snap.scene.rain * (cfg.sceneHapticsGain * .01f) : legacyRain;
        filteredEvents += pipeline.Prepare(events, cfg, mode, nowMs, opening,
                                           levels.lowLeft, levels.lowRight, levels.rain, &snap);
        const auto& env = pipeline.Levels();
        const auto& audioEvents = pipeline.AudioEvents();
        int displayedRank = 1;
        for (const auto& ev : audioEvents) {
            const int rank = bsi_ds::EventRank(ev.type);
            if (rank >= displayedRank && !bsi_ds::AmbientLevel(ev.type)) {
                displayedRank = rank;
                lastEventType = static_cast<uint8_t>(ev.type);
                lastEventTickMs = ev.timestampMs ? ev.timestampMs : nowMs;
            }
        }
        usbAudioActive = pipeline.Submit(*audioHaptics, snap, cfg, nowMs, routeChanged || configForceSync);
        const bool sceneAudio = mode == Mode::Scripted && usbAudioActive;
        if (usbAudioActive && mode != Mode::Silent) {
            for (const auto& e : audioEvents) {
                if (bsi_ds::IsNavigation(e.type)) {
                    ++menuPulses;
                    if (cfg.enableDiagnosticTrace || cfg.logLevel >= 3)
                        bsi_ds::log::Info("MenuSubmit: ms=%llu world=%u action=%u type=%u resume=%d",
                                          e.timestampMs,snap.worldEpoch,e.action,unsigned(e.type),int(e.intParam==1));
                }
                if (e.type == bsi_ds::GameEventType::MenuNavigate && e.param2 == 1) ++stickChanges;
                if (e.type == bsi_ds::GameEventType::Interaction &&
                    e.intParam >= 0 && e.intParam < static_cast<int>(bsi_ds::InteractionKind::Count)) {
                    ++interactions;
                    ++actionCounts[e.intParam];
                    lastInteraction = static_cast<uint8_t>(1 + e.intParam);
                }
                if (e.type == bsi_ds::GameEventType::Footstep) {
                    ++steps;
                    if (e.param2 == 1.0f) ++syncedSteps;
                }
                if (e.type == bsi_ds::GameEventType::VanillaRumbleAmbient) {
                    ++ambientUpdates;
                    if (sceneAudio) ++scenePulses;
                }
            }
            bassPeak = std::max(bassPeak, static_cast<uint8_t>(std::max(env.left, env.right) * 100.f));
            rainPeak = std::max(rainPeak, static_cast<uint8_t>(env.rain * 100.f));
        }
        effectiveCaps.usesDirectAudioHaptics = usbAudioActive;
        if (usbAudioActive) effectiveCaps.supportsHdHaptics = true;
        const bool audioChanged = audioWasActive != usbAudioActive;
        audioWasActive = usbAudioActive;
        if (fenced) engine.OutputChanged();
        if (outputAllowed && !suspended) transport.RenewControl(io.epoch,nowMs);
        if (outputAllowed) {
            // Independent of changing lightbar deltas. A new route gets all persistent channels.
            const bool fullSync = fenced || audioChanged || configForceSync ||
                                  (!suspended && nowMs - lastFullSyncMs >= 4500);
            bsi_ds::ControllerOutputFrame frame{};
            const auto tickStart = std::chrono::steady_clock::now();
            const bool emit = engine.Tick(snap, events, nowMs, fullSync, effectiveCaps, frame);
            const auto elapsed = std::chrono::steady_clock::now() - tickStart;
            if (!suspended) {
                computeStats = computeTimes.Add(std::chrono::duration_cast<std::chrono::microseconds>(elapsed).count());
            }
            if (emit) {
                if (fullSync) lastFullSyncMs = nowMs;
                if (io.Connected() || frame.resetToUserProfile) transport.Submit(frame, io.epoch);
            }
        }

        // Present only acknowledged output, never a queued or failed command.
        const bool outputReady = io.confirmed && io.Connected() && io.Responsive(nowMs);
        const bool audioOwnsPad = usbAudioActive && (audioHaptics->IsPhysicalUsbEndpoint() || io.Connected());
        bsi_ds::hooks::SetRuntimeFlags(cfg, outputAllowed && (outputReady || audioOwnsPad),
                                        sceneAudio && audioOwnsPad, outputAllowed && audioOwnsPad, foreground,
                                        routeChanged || newDevice || focusChanged);
        if (!outputAllowed || !outputReady || suspended) {
            lastLeftTrig = bsi_ds::TriggerCommand::MakeOff();
            lastRightTrig = bsi_ds::TriggerCommand::MakeOff();
            lastLightbar = {0, 0, 0, 0};
        } else {
            const auto& applied = io.applied;
            if (applied.hasLeftTrigger) lastLeftTrig = applied.leftTrigger;
            if (applied.hasRightTrigger) lastRightTrig = applied.rightTrigger;
            if (applied.hasLightbar) lastLightbar = applied.lightbar;
            if (io.lastPulseMs && io.lastPulseMs != seenPulseMs) {
                seenPulseMs = io.lastPulseMs;
                lastHapticFreqHz = applied.haptic.frequencyHz;
                lastHapticIntensity = applied.haptic.useHdPreset ? applied.haptic.hdIntensity
                                     : std::max(applied.haptic.largeMotorLeft, applied.haptic.smallMotorRight);
            }
        }

        // Publish live read-only telemetry (~30 Hz) for BSIDualSenseControl.exe
        if (telemetry.IsOpen() && (nowMs - lastTelemetryMs >= 33)) {
            lastTelemetryMs = nowMs;
            const auto st = bsi_ds::hooks::GetStats();
            bsi_ds::LiveTelemetryData td{};
            td.gamePid = GetCurrentProcessId();
            td.configReloadCount = configReloadCount;
            td.lastUpdateTickMs = nowMs;
            td.modEnabled = cfg.enabled ? 1 : 0;
            td.inGameplay = snap.inGameplay ? 1 : 0;
            td.paused = snap.paused ? 1 : 0;
            td.inMenu = snap.inMenu ? 1 : 0;
            td.inLoading = snap.inLoading ? 1 : 0;
            td.inCinematic = snap.inCinematic ? 1 : 0;
            td.inputLocked = snap.inputLocked ? 1 : 0;
            td.playerAlive = snap.playerAlive ? 1 : 0;

            td.weaponCategory = static_cast<uint8_t>(snap.weapon);
            td.weaponReloading = snap.weaponReloading ? 1 : 0;
            td.weaponFiring = snap.weaponFiring ? 1 : 0;
            td.weaponZoomed = snap.weaponZoomed ? 1 : 0;
            td.ammoInMag = snap.ammoInMag;
            td.maxMagAmmo = snap.maxMagAmmo;
            td.spareAmmo = snap.spareAmmo;
            td.weaponHeatOrCharge = snap.weaponHeatOrCharge;
            std::memcpy(td.weaponArchetype, snap.weaponArchetype, sizeof(td.weaponArchetype));

            td.vigorCategory = static_cast<uint8_t>(snap.vigor);
            td.vigorHasEnoughSalts = snap.vigorHasEnoughSalts ? 1 : 0;
            td.vigorHolding = snap.vigorHolding ? 1 : 0;
            td.vigorFireMode = snap.vigorFireMode;
            td.currentSalts = snap.currentSalts;
            td.maxSalts = snap.maxSalts;
            td.vigorSaltCost = snap.vigorSaltCost;
            td.vigorHoldSeconds = snap.vigorHoldSeconds;
            std::memcpy(td.vigorArchetype, snap.vigorArchetype, sizeof(td.vigorArchetype));

            td.health = snap.health;
            td.maxHealth = snap.maxHealth;
            td.hasShield = snap.hasShield ? 1 : 0;
            td.shieldBroken = snap.shieldBroken ? 1 : 0;
            td.shieldRecharging = snap.shieldRecharging ? 1 : 0;
            td.onSkyline = snap.onSkyline ? 1 : 0;
            td.isFalling = snap.isFalling ? 1 : 0;
            td.rawLeftTrigger = snap.rawLeftTrigger;
            td.rawRightTrigger = snap.rawRightTrigger;
            td.shieldFraction = snap.shieldFraction;
            td.horizontalSpeedUu = snap.horizontalSpeedUu;

            td.serverReachable = effectiveCaps.serverReachable ? 1 : 0;
            td.controllerConnected = effectiveCaps.controllerConnected ? 1 : 0;
            td.connectionKind = static_cast<uint8_t>(effectiveCaps.connection);
            td.supportsAdaptiveTriggers = effectiveCaps.supportsAdaptiveTriggers ? 1 : 0;
            td.supportsLightbar = effectiveCaps.supportsLightbar ? 1 : 0;
            td.supportsRumble = effectiveCaps.supportsRumble ? 1 : 0;
            td.supportsHdHaptics = effectiveCaps.supportsHdHaptics ? 1 : 0;
            td.usesDirectAudioHaptics = usbAudioActive ? 1 : 0;
            td.audioEndpointVolume = audioHaptics->EndpointVolumePercent();
            td.audioEndpointMuted = audioHaptics->IsMutedOrSilent() ? 1 : 0;
            td.menuPulses = menuPulses;
            td.footstepPulses = steps;
            td.lastInteraction = lastInteraction;
            td.interactionPulses = static_cast<uint16_t>(std::min(interactions, 65535u));
            td.ambientUpdates = ambientUpdates;
            td.menuActive = mode == Mode::Menu;
            td.gameAudioRequested = cfg.enableAudioHapticsSupplement;
            td.gameAudioAvailable = captureRequested && gameAudio.Available();
            td.bassLevel = usbAudioActive ? static_cast<uint8_t>(std::max(env.left, env.right) * 100.f) : 0;
            td.rainLevel = usbAudioActive ? static_cast<uint8_t>(env.rain * 100.f) : 0;
            td.lighthouse = snap.lighthouse;
            td.padSource = static_cast<uint8_t>(source);
            td.inputAssigned = assigned;
            td.uncertainBinding = binding.ambiguous;
            td.outputConfirmed = outputReady && outputAllowed && !suspended;
            td.dsxIndex = effectiveCaps.dsxIndex;
            td.failedWrites = io.failedWrites;
            td.expiredPulses = io.expiredPulses;
            td.batteryLevel = effectiveCaps.batteryLevel;
            CopyStr(td.backendName, effectiveCaps.backendName);
            CopyStr(td.deviceType, effectiveCaps.deviceType);
            CopyStr(td.audioEndpoint, audioHaptics->EndpointName());

            td.leftTriggerMode = static_cast<uint8_t>(lastLeftTrig.mode);
            td.leftTriggerParamCount = lastLeftTrig.paramCount;
            for (int i = 0; i < 11; ++i) td.leftTriggerParams[i] = lastLeftTrig.params[i];
            td.rightTriggerMode = static_cast<uint8_t>(lastRightTrig.mode);
            td.rightTriggerParamCount = lastRightTrig.paramCount;
            for (int i = 0; i < 11; ++i) td.rightTriggerParams[i] = lastRightTrig.params[i];

            td.lightbarR = lastLightbar.r;
            td.lightbarG = lastLightbar.g;
            td.lightbarB = lastLightbar.b;
            td.lightbarBrightness = lastLightbar.brightness;

            td.lastEventType = lastEventType;
            td.lastHapticFreqHz = lastHapticFreqHz;
            td.lastHapticIntensity = lastHapticIntensity;
            td.lastEventTickMs = lastEventTickMs;

            td.buildVerified = st.buildVerified ? 1 : 0;
            td.inputBridgeConnected = st.inputBridgeConnected ? 1 : 0;
            td.psButtonIconsActive = st.psButtonIconsActive ? 1 : 0;
            td.hooksInstalled = st.installedCount;
            td.hooksFailed = st.failedCount;
            td.viewPointCalls = st.viewPointCalls;
            td.weaponFireEvents = st.weaponFireEvents;
            td.vigorCastEvents = st.vigorCastEvents;
            td.reloadEvents = st.reloadEvents;
            td.shieldEvents = st.shieldEvents;
            td.meleeEvents = st.meleeEvents;
            td.skylineEvents = st.skylineEvents;
            td.xinputGetCalls = st.xinputGetCalls;
            td.xinputSetCalls = st.xinputSetCalls;
            td.vanillaRumbleSuppressed = st.vanillaRumbleSuppressed;
            td.droppedEvents = st.droppedEvents;
            td.coalescedEvents = st.coalescedEvents;
            td.filteredEvents = filteredEvents;
            td.feedbackTick = computeStats;
            td.queueToAck = io.queueToAck;
            td.backendWrite = io.backendWrite;
            td.eventToAck = io.eventToAck;
            td.eventToBuffer = audioHaptics->EventToBuffer();

            telemetry.Publish(td);
        }

        // Report state transitions separately from 30s throughput totals. A bridge
        // handle alone does not identify the player. No input values or device IDs.
        const auto phase = bsi_ds::hooks::detail::SampleName(snap);
        const bool changedGate = !loggedPhase || std::strcmp(phase, loggedPhase) != 0 ||
            source != loggedSource || assigned != loggedAssigned || usbAudioActive != loggedAudio ||
            cfg.enabled != loggedEnabled || io.Connected() != loggedConnected || outputReady != loggedReady;
        if (!lastStateLog || (changedGate && nowMs - lastStateLog >= 350) || nowMs - lastStateLog >= 10000) {
            const auto st = bsi_ds::hooks::GetStats();
            bsi_ds::log::Info("Gate: phase=%s input=%s assigned=%d nativeOptIn=%d enabled=%d active=%d "
                              "connected=%d confirmed=%d audio=%d muted=%d audioVol=%u%% writesFailed=%u "
                              "views=%u published=%u playing=%u stage=%s rumbleNonzero=%u translated=%u scenePulses=%u "
                              "paused=%d loading=%d cinematic=%d locked=%d alive=%d detailedMelee=%d "
                              "bridgeReads=%u nativeReads=%u missingReads=%u lastInputError=%u",
                              phase, bsi_ds::hooks::detail::InputName(source), assigned, cfg.nativeSlotIsDualSense,
                              cfg.enabled, outputAllowed && !suspended, io.Connected(), outputReady, usbAudioActive,
                              audioHaptics->IsMutedOrSilent(), static_cast<unsigned>(audioHaptics->EndpointVolumePercent()),
                              io.failedWrites, st.viewPointCalls, st.samplesPublished,
                              st.playingSamples, st.sampleStage, st.nonzeroRumble, st.translatedRumble, scenePulses,
                              snap.paused, snap.inLoading, snap.inCinematic, snap.inputLocked, snap.playerAlive,
                              detailedMeleeAtStart, st.bridgeReads, st.nativeReads, st.missingReads, st.lastInputError);
            bsi_ds::log::Info("Touch: menu=%u steps=%u ambient=%u lighthouse=%d openingRain=%d "
                              "gameAudio=%d requested=%d available=%d lowPeak=%u rainPeak=%u "
                              "playerStepFx=%u syncedSteps=%u estimatedSteps=%u stickSelections=%u interactions=%u",
                              menuPulses, steps, ambientUpdates, snap.lighthouse, !useScene && opening > 0,
                              cfg.enableAudioHapticsSupplement, captureRequested, gameAudio.Available(),
                              static_cast<unsigned>(bassPeak), static_cast<unsigned>(rainPeak),
                              st.playerStepEffects, syncedSteps, steps - syncedSteps, stickChanges, interactions);
            if (interactions) {
                using K = bsi_ds::InteractionKind;
                const auto count = [&](K kind) { return actionCounts[static_cast<int>(kind)]; };
                bsi_ds::log::Info("Actions: use=%u open=%u item=%u coins=%u heal=%u salts=%u ammo=%u "
                                  "weapon=%u vigor=%u zoomIn=%u zoomOut=%u jump=%u crouch=%u stand=%u "
                                  "railSwap=%u reverse=%u shieldFull=%u",
                                  count(K::Use), count(K::Container), count(K::Pickup), count(K::Coins),
                                  count(K::Health), count(K::Salts), count(K::Ammo), count(K::Weapon),
                                  count(K::Vigor), count(K::ZoomIn), count(K::ZoomOut), count(K::Jump),
                                  count(K::Crouch), count(K::Stand), count(K::Transfer), count(K::Reverse),
                                  count(K::ShieldFull));
            }
            bassPeak = rainPeak = 0;
            loggedPhase = phase;
            loggedSource = source;
            loggedAssigned = assigned;
            loggedEnabled = cfg.enabled;
            loggedAudio = usbAudioActive;
            loggedConnected = io.Connected();
            loggedReady = outputReady;
            lastStateLog = nowMs;
        }

        if (nowMs - lastProofMs >= 250) {
            lastProofMs = nowMs;
            bsi_ds::hooks::DrainProof(cfg.enableDiagnosticTrace || cfg.logLevel >= 3);
        }
        // Normal process termination may never call the cooperative
        // shutdown export. Keep a separate, non-resetting tail checkpoint.
        const bool trace = cfg.enableDiagnosticTrace || cfg.logLevel>=3;
        const bool lostView=freshView && !snap.timestampMs;
        freshView=snap.timestampMs!=0;
        const bool suspendedEdge=reportingPlay && suspended;
        reportingPlay=!suspended;
        if (nowMs-lastStatsLogMs>=30000 ||
            (trace && lostView && nowMs-lastStatsLogMs>=1000)) {
            summary(nowMs,io,usbAudioActive,useScene,false);
            checkpointMs=nowMs;
        } else if (trace && (nowMs-checkpointMs>=1000 || suspendedEdge || lostView)) {
            checkpointMs=nowMs;
            const auto& w=world.Stats();
            bsi_ds::log::Info("Tail: from=%llu to=%llu signals=%u overflow=%u rail=%u "
                              "peaks=%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f "
                              "localBlast=%u mergedBlast=%u particle=%u skySamples=%u "
                              "hit=%u head=%u kill=%u door=%u queuedLoss=%u",
                              lastStatsLogMs,nowMs,sceneSignals,sceneOverflow,railUpdates,
                              windPeak,railPeak,motionPeak,impactPeak,particlePeak,machinePeak,cuePeak,
                              w.localBlast,w.mergedBlast,w.particle,w.physical,
                              observed[unsigned(SceneKind::Hit)],observed[unsigned(SceneKind::Head)],
                              observed[unsigned(SceneKind::Kill)]+observed[unsigned(SceneKind::HeadKill)],
                              observed[unsigned(SceneKind::DoorOpen)]+observed[unsigned(SceneKind::DoorClose)],
                              missedValues+missedEvents+missedStops);
        }

        // Events wake immediately. Timeouts maintain continuous effects, hot
        // reload and telemetry even when the game stops delivering callbacks.
        bsi_ds::hooks::WaitForFeedback(outputAllowed ? pipeline.WaitMs(bsi_ds::FeedbackNowMs(),nextInteraction) : 40);
    }

    summary(bsi_ds::FeedbackNowMs(),transport.Snapshot(),audioHaptics->IsActive(),
            sceneAtStart && cfg.enableSceneHaptics,true);
    bsi_ds::log::Info("Worker stopping: resetting DualSense to user profile...");
    telemetry.Close();
    gameAudio.Stop();
    bsi_ds::hooks::Uninstall();
    bsi_ds::hooks::DrainProof(cfg.enableDiagnosticTrace || cfg.logLevel >= 3);
    audioHaptics->SilenceAll();
    audioHaptics->Stop();
    transport.Shutdown();

    const auto st = bsi_ds::hooks::GetStats();
    bsi_ds::log::Info("Final stats: buildVerified=%d hooks=%d/%d vp=%u fire=%u vigor=%u reload=%u shield=%u melee=%u sky=%u xiGet=%u xiSet=%u",
                      st.buildVerified ? 1 : 0, st.installedCount, st.installedCount + st.failedCount,
                      st.viewPointCalls, st.weaponFireEvents, st.vigorCastEvents,
                      st.reloadEvents, st.shieldEvents, st.meleeEvents, st.skylineEvents,
                      st.xinputGetCalls, st.xinputSetCalls);
    bsi_ds::log::Info("BSI-DualSense orderly shutdown complete.");
    return 0;
}

DWORD WINAPI WorkerMain(LPVOID) {
    const DWORD result = RunWorker();
    FreeLibraryAndExitThread(g_selfModule, result);
}

} // namespace

// Optional cooperative teardown for a host unloading the mod explicitly. Call outside
// DllMain while holding a module reference. On timeout the worker still owns its reference.
#pragma comment(linker, "/EXPORT:BSIDS_Shutdown=_BSIDS_Shutdown@4")
extern "C" BOOL WINAPI BSIDS_Shutdown(DWORD timeoutMs) {
    g_stopRequested.store(true);
    return !g_workerThread || WaitForSingleObject(g_workerThread, timeoutMs) == WAIT_OBJECT_0;
}

BOOL WINAPI DllMain(HINSTANCE hInst, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(hInst);
        // Keep a reference until all callbacks, devices and threads are retired.
        if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                                reinterpret_cast<LPCWSTR>(hInst), &g_selfModule)) return FALSE;
        g_workerThread = CreateThread(nullptr, 0, WorkerMain, nullptr, 0, nullptr);
        if (!g_workerThread) return FALSE;
    } else if (reason == DLL_PROCESS_DETACH) {
        // No joins, device operations or crash callbacks under loader lock.
        g_stopRequested.store(true);
        if (g_workerThread) CloseHandle(g_workerThread);
    }
    return TRUE;
}
