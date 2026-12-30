// Automated Test & Verification Suite for BioShock Infinite: Legacy Edition DualSense Mod
// Covers:
//   1. Config parsing, clamping, and anti-fatigue trigger cap
//   2. Full Base + Vox + Fairground + DLC weapon & vigor archetype classification
//   3. Weapon adaptive triggers (R2): semi-auto, revolver, auto RoF vibration, crank spin-up,
//      shotgun/heater kickback, sniper zoom, RPG/flak, empty mag dry-fire, reload suspension,
//      and real-shot vs trigger-pull discrimination
//   4. Vigor adaptive triggers (L2): Shock Jockey, Devil's Kiss progressive hold, Charge,
//      Return to Sender shield, Undertow, Murder of Crows, Bucking Bronco, Possession,
//      DLC vigors, and insufficient-Salts cancellation
//   5. HD Haptics vs Bluetooth asymmetric rumble fallback, priority arbitration,
//      damage/shield/melee/Sky-Line/landing, and vanilla rumble deduplication
//   6. Dynamic lightbar (vigor color, shield break, damage flash, low-HP pulse) &
//      clean state reset on pause/menu/loading/cinematic/death
//   7. DSX v3 JSON serialization & ServerResponse parsing
//   8. Direct DualSense USB (48B) & Bluetooth (78B + IEEE CRC-32) HID packet encoding
//   9. Mock DSX UDP server integration: USB -> Disconnect -> BT Reconnect auto-sync + fallback
//  10. Live DSX v3.2 output (triggers, lightbar, haptics, rumble, reset)
//  11. Real BSIDualSenseWatchdog.exe crash-recovery test (TerminateProcess -> UDP Reset < 1.5s)
//  12. Performance & stability benchmark (10,000 FeedbackEngine ticks)
//  13. DualSense HID input decoding
//  14. Four-channel DSP and optional WASAPI / input device probes
//  15. Regression tests for event priority, feedback timing, HID and DSP
// --offline skips 10, 11 and the live probes in 14. The UDP mock uses loopback.

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include "transport/device_identity.h"
#include "transport/controller_io.h"
#include "game/game_hooks.h"
#include "game/feedback_state.h"
#include "game/immersion.h"
#include "game/scene.h"
#include "game/interaction_points.h"
#include "game/exploration.h"
#include "game/menu_reader.h"
#include "game/world_sources.h"
#include "game/interactions.h"
#include "transport/game_audio_capture.h"
#include "game/event_capture.h"
#include "common/event_queue.h"
#include "transport/audio_latency.h"
#include "game/patterns.h"
#include "game/watchdog_session.h"
#include "gui/session_policy.h"
#include "gui/live_controller_session.h"
#include "gui/config_guard.h"
#include "gui/diagnostics.h"
#include "bsi_version.h"
#include "common/config.h"
#include "common/feedback_clock.h"
#include "common/feedback_engine.h"
#include "common/game_state.h"
#include "common/logger.h"
#include "common/telemetry.h"
#include "common/weapon_catalog.h"
#include "transport/dsx_protocol.h"
#include "transport/dsx_udp_backend.h"
#include "transport/dualsense_audio_haptics.h"
#include "transport/dualsense_hid_backend.h"
#include "transport/dualsense_input_bridge.h"
#include "transport/transport_manager.h"

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include <utility>

namespace {

int g_passed = 0;
int g_failed = 0;
std::string g_currentSuite;

void CheckImpl(bool cond, const char* expr, int line) {
    if (cond) {
        ++g_passed;
    } else {
        ++g_failed;
        std::printf("  [FAIL] %s (line %d): %s\n", g_currentSuite.c_str(), line, expr);
    }
}

#define CHECK(expr) CheckImpl((expr), #expr, __LINE__)

using namespace bsi_ds;

#include "tests/audio_health.h"
#include "tests/hid_identity.h"
#include "tests/routing.h"
#include "tests/game_stability.h"
#include "tests/gui_stability.h"
#include "tests/config_guard.h"
#include "tests/diagnostics.h"
#include "tests/feedback_state.h"
#include "tests/exploration.h"
#include "tests/menu_reader.h"
#include "tests/interactions.h"
#include "tests/game_audio_capture.h"
#include "tests/immersive_audio.h"
#include "tests/scene.h"
#include "tests/transport_stability.h"

GameStateSnapshot MakeBaseGameplayState(uint64_t ts = 1000) {
    GameStateSnapshot st{};
    st.timestampMs = ts;
    st.inGameplay = true;
    st.paused = false;
    st.inMenu = false;
    st.inLoading = false;
    st.inCinematic = false;
    st.inputLocked = false;
    st.playerAlive = true;
    st.weapon = WeaponCategory::Pistol;
    st.ammoInMag = 12;
    st.maxMagAmmo = 12;
    st.spareAmmo = 48;
    st.vigor = VigorCategory::ShockJockey;
    st.currentSalts = 100;
    st.maxSalts = 100;
    st.vigorSaltCost = 20;
    st.vigorHasEnoughSalts = true;
    st.health = 100.0f;
    st.maxHealth = 100.0f;
    st.hasShield = true;
    st.shieldBroken = false;
    st.shieldFraction = 1.0f;
    return st;
}

BackendCapabilities MakeUsbCaps() {
    BackendCapabilities caps{};
    caps.serverReachable = true;
    caps.controllerConnected = true;
    caps.connection = ConnectionKind::Usb;
    caps.batteryLevel = 90;
    caps.supportsAdaptiveTriggers = true;
    caps.supportsLightbar = true;
    caps.supportsRumble = true;
    caps.supportsHdHaptics = true;
    caps.backendName = "Mock-USB";
    caps.deviceType = "DualSense";
    return caps;
}

BackendCapabilities MakeBtCaps() {
    BackendCapabilities caps = MakeUsbCaps();
    caps.connection = ConnectionKind::Bluetooth;
    caps.supportsHdHaptics = false;
    caps.backendName = "Mock-BT";
    return caps;
}

// ============================================================================
// Mock Local DSX UDP Server (for TransportManager & Watchdog integration tests)
// ============================================================================
class MockDsxUdpServer {
public:
    enum class Mode { UsbDualSense, BtDualSense, NoController, Silent };

    bool Start() {
        WSADATA wsa{};
        WSAStartup(MAKEWORD(2, 2), &wsa);

        sock_ = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        if (sock_ == INVALID_SOCKET) return false;

        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = 0; // ephemeral port

        if (bind(sock_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
            closesocket(sock_);
            sock_ = INVALID_SOCKET;
            return false;
        }

        int len = sizeof(addr);
        getsockname(sock_, reinterpret_cast<sockaddr*>(&addr), &len);
        port_ = ntohs(addr.sin_port);

        running_.store(true);
        thread_ = std::thread([this]() { ServeLoop(); });
        return true;
    }

    void Stop() {
        running_.store(false);
        if (thread_.joinable()) thread_.join();
        if (sock_ != INVALID_SOCKET) {
            closesocket(sock_);
            sock_ = INVALID_SOCKET;
        }
    }

    ~MockDsxUdpServer() { Stop(); }

    uint16_t Port() const { return port_; }
    void SetMode(Mode m) { mode_.store(static_cast<int>(m)); }

    std::vector<std::string> ReceivedPackets() const {
        std::lock_guard<std::mutex> lk(mu_);
        return received_;
    }

    void ClearPackets() {
        std::lock_guard<std::mutex> lk(mu_);
        received_.clear();
    }

private:
    void ServeLoop() {
        char buf[8192];
        while (running_.load()) {
            fd_set rfds;
            FD_ZERO(&rfds);
            FD_SET(sock_, &rfds);
            timeval tv{ 0, 20000 }; // 20ms
            int r = select(0, &rfds, nullptr, nullptr, &tv);
            if (r <= 0) continue;

            sockaddr_in from{};
            int fromLen = sizeof(from);
            int n = recvfrom(sock_, buf, sizeof(buf) - 1, 0,
                             reinterpret_cast<sockaddr*>(&from), &fromLen);
            if (n <= 0) continue;
            buf[n] = '\0';

            {
                std::lock_guard<std::mutex> lk(mu_);
                received_.emplace_back(buf, static_cast<size_t>(n));
            }

            Mode m = static_cast<Mode>(mode_.load());
            if (m == Mode::Silent) continue;

            std::string resp;
            if (m == Mode::UsbDualSense) {
                resp = R"({"Status":"OK","TimeReceived":"12:00:00","isControllerConnected":true,"BatteryLevel":88,"Devices":[{"Index":0,"MacAddress":"AA:BB:CC:DD:EE:01","DeviceType":"DualSense","ConnectionType":"USB","BatteryLevel":88,"IsSupportAT":true,"IsSupportLightBar":true,"IsSupportPlayerLED":true,"IsSupportMicLED":true,"IsSupportHaptics":true}],"Diagnostics":[]})";
            } else if (m == Mode::BtDualSense) {
                resp = R"({"Status":"OK","TimeReceived":"12:00:00","isControllerConnected":true,"BatteryLevel":64,"Devices":[{"Index":0,"MacAddress":"AA:BB:CC:DD:EE:01","DeviceType":"DualSense","ConnectionType":"Bluetooth","BatteryLevel":64,"IsSupportAT":true,"IsSupportLightBar":true,"IsSupportPlayerLED":true,"IsSupportMicLED":true,"IsSupportHaptics":false}],"Diagnostics":[]})";
            } else {
                resp = R"({"Status":"OK","TimeReceived":"12:00:00","isControllerConnected":false,"BatteryLevel":0,"Devices":[],"Diagnostics":["NoController"]})";
            }
            sendto(sock_, resp.c_str(), static_cast<int>(resp.size()), 0,
                   reinterpret_cast<const sockaddr*>(&from), fromLen);
        }
    }

    SOCKET sock_ = INVALID_SOCKET;
    uint16_t port_ = 0;
    std::atomic<bool> running_{ false };
    std::atomic<int> mode_{ static_cast<int>(Mode::UsbDualSense) };
    std::thread thread_;
    mutable std::mutex mu_;
    std::vector<std::string> received_;
};

// Simple in-memory mock fallback backend to verify HID fallback & DSX yield logic
class MockFallbackBackend final : public IControllerBackend {
public:
    const char* Name() const override { return "Mock-HID-Fallback"; }
    bool ProbeStatus(BackendCapabilities& outCaps) override {
        ++probeCount;
        outCaps = MakeBtCaps();
        outCaps.backendName = Name();
        outCaps.controllerConnected = connected;
        outCaps.serverReachable = connected;
        return connected;
    }
    bool ApplyFrame(const ControllerOutputFrame&, BackendCapabilities& outCaps) override {
        ++applyCount;
        return ProbeStatus(outCaps);
    }
    bool ResetToDefault() override {
        ++resetCount;
        return true;
    }
    void Shutdown() override {
        ++shutdownCount;
    }

    bool connected = true;
    int probeCount = 0;
    int applyCount = 0;
    int resetCount = 0;
    int shutdownCount = 0;
};

// ============================================================================
// Suite 1: Config Parsing & Clamping
// ============================================================================
void TestConfig() {
    g_currentSuite = "1. Config Parsing & Clamping";
    std::printf("[SUITE] %s\n", g_currentSuite.c_str());

    ModConfig cfg{};
    CHECK(cfg.enabled == true);
    CHECK(cfg.maxTriggerForce == 6);
    CHECK(cfg.footstepGain == 78 && cfg.menuHapticsGain == 36);
    CHECK(cfg.rainHapticsGain == 50 && cfg.ambientHapticsGain == 46);
    CHECK(!cfg.enableControllerSpeaker && !cfg.enableDiagnosticTrace && !cfg.touchpadSplitClick);

    const std::string ini = R"(
        ; comment line
        [General]
        enabled = 1
        log_level = 3
        enable_watchdog = false

        [Transport]
        transport_mode = dsx_udp
        direct_hid_fallback = 0
        dsx_controller_index = 2
        dsx_udp_port = 7070

        [Intensity]
        master_intensity = 1.25
        weapon_trigger_intensity = 1.00
        vigor_trigger_intensity = 0.50
        haptics_intensity = 0.90
        max_trigger_force = 6

        [Features]
        enable_weapon_triggers = 1
        enable_vigor_triggers = 1
        enable_haptics = 1
        enable_lightbar = 1
        lightbar_brightness = 200
        suppress_vanilla_rumble = 1
        haptics_mode = rumble
    )";

    ParseConfigText(ini, cfg);
    CHECK(cfg.enabled == true);
    CHECK(cfg.logLevel == 3);
    CHECK(cfg.enableWatchdog == false);
    CHECK(cfg.transportMode == TransportMode::DsxUdp);
    CHECK(cfg.directHidFallback == false);
    CHECK(cfg.dsxControllerIndex == 2);
    CHECK(cfg.dsxUdpPortOverride == 7070);
    CHECK(std::fabs(cfg.masterIntensity - 1.25f) < 0.001f);
    CHECK(cfg.maxTriggerForce == 6);
    CHECK(cfg.lightbarBrightness == 200);
    CHECK(cfg.hapticsMode == HapticsMode::RumbleOnly);

    // Anti-fatigue cap must strictly clamp force <= maxTriggerForce (6)
    CHECK(cfg.scaleTriggerForce(8, true) == 6);
    CHECK(cfg.scaleTriggerForce(4, false) >= 1 && cfg.scaleTriggerForce(4, false) <= 6);
    CHECK(cfg.scaleHapticIntensity(255) <= 255);

    // Out-of-bounds values must clamp safely
    ParseConfigText("master_intensity = 99.0\nmax_trigger_force = 99\nlightbar_brightness = 999\n", cfg);
    CHECK(cfg.masterIntensity <= 1.501f);
    CHECK(cfg.maxTriggerForce == 8);
    CHECK(cfg.lightbarBrightness == 255);

    // Comment-preserving INI serialization & atomic file round-trip
    ModConfig edited{};
    edited.enabled = false;
    edited.logLevel = 3;
    edited.transportMode = TransportMode::DsxPipe;
    edited.masterIntensity = 1.10f;
    edited.weaponTriggerIntensity = 0.95f;
    edited.vigorTriggerIntensity = 0.70f;
    edited.hapticsIntensity = 1.20f;
    edited.maxTriggerForce = 6;
    edited.enableDualSenseXInputBridge = false;
    edited.touchpadClickAsBack = false;
    edited.stickDeadzone = 3200;
    CHECK(edited.enableDetailedMelee);
    edited.enableDetailedMelee = false;
    edited.touchpadSplitClick = true;
    edited.enableControllerSpeaker = true;
    edited.controllerSpeakerGain = 42;
    edited.enableDiagnosticTrace = true;
    edited.enablePsButtonIcons = false;
    edited.lightbarBrightness = 120;
    edited.hapticsMode = HapticsMode::HdPreset;
    edited.usbAudioHaptics = UsbAudioHapticsMode::Force;
    edited.enableAudioHapticsSupplement = true;
    edited.audioHapticsGain = 35;
    CHECK(edited.enableFootsteps && edited.enableMenuHaptics && edited.enableRainHaptics);
    edited.enableFootsteps = edited.enableMenuHaptics = edited.enableRainHaptics = false;
    edited.menuHapticsGain = 33;
    edited.footstepGain = 44;
    CHECK(edited.enableInteractions && edited.interactionGain == 60);
    edited.enableInteractions = false;
    edited.interactionGain = 43;
    edited.rainHapticsGain = 21;
    edited.ambientHapticsGain = 0;
    CHECK(!edited.enableSceneHaptics && edited.sceneHapticsGain == 50);
    edited.enableSceneHaptics = true;
    edited.sceneHapticsGain = 77;
    ModConfig range{};
    ParseConfigText("scene_haptics_gain=111\n", range);
    CHECK(range.sceneHapticsGain == 100);
    ParseConfigText("scene_haptics_gain=-1\n", range);
    CHECK(range.sceneHapticsGain == 0);
    ParseConfigText("footstep_gain=-2\nrain_haptics_gain=250\nambient_haptics_gain=-1\nmenu_haptics_gain=340\n", range);
    CHECK(range.footstepGain == 0 && range.menuHapticsGain == 100 && range.rainHapticsGain == 100 && range.ambientHapticsGain == 0);
    CHECK(!range.enableAudioHapticsSupplement);
    ParseConfigText("enable_interactions=off\ninteraction_gain=145\n", range);
    CHECK(!range.enableInteractions && range.interactionGain == 100);

    const std::string templateIni =
        "; Header Comment Kept\r\n"
        "[General]\r\n"
        "; keep me\r\n"
        "enabled = 1 ; inline comment\r\n"
        "log_level = 2\r\n"
        "[Intensity]\r\n"
        "master_intensity = 0.78\r\n";

    const std::string rendered = RenderConfigText(edited, templateIni);
    CHECK(rendered.find("; Header Comment Kept") != std::string::npos);
    CHECK(rendered.find("; keep me") != std::string::npos);
    CHECK(rendered.find("; inline comment") != std::string::npos);

    ModConfig reparsed{};
    ParseConfigText(rendered, reparsed);
    CHECK(reparsed == edited);

    // Atomic file save/load round-trip
    wchar_t tmpDir[MAX_PATH] = {};
    wchar_t tmpFile[MAX_PATH] = {};
    const DWORD len = GetTempPathW(MAX_PATH, tmpDir);
    const bool madeTemp = len > 0 && len < MAX_PATH && GetTempFileNameW(tmpDir, L"bsi", 0, tmpFile) != 0;
    CHECK(madeTemp);
    if (madeTemp) {
        const std::wstring tmpIni(tmpFile);
        ModConfig preserved = edited;
        CHECK(!LoadConfigFromFile(tmpIni, preserved) && preserved == edited);
        CHECK(SaveConfigToFile(tmpIni, edited));
        ModConfig fromDisk{};
        CHECK(LoadConfigFromFile(tmpIni, fromDisk));
        CHECK(fromDisk == edited);
        HANDLE lock = CreateFileW(tmpIni.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                  OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        CHECK(lock != INVALID_HANDLE_VALUE);
        if (lock != INVALID_HANDLE_VALUE) {
            ModConfig changed = edited;
            changed.enabled = !edited.enabled;
            CHECK(!SaveConfigToFile(tmpIni, changed)); // replace denied, no truncating fallback
            CloseHandle(lock);
            CHECK(LoadConfigFromFile(tmpIni, fromDisk) && fromDisk == edited);
            CHECK(SaveConfigToFile(tmpIni, changed));
            CHECK(LoadConfigFromFile(tmpIni, fromDisk) && fromDisk == changed);
        }
        DeleteFileW(tmpIni.c_str());
    }

    // Shared-memory lock-free telemetry round-trip (publisher -> reader)
    const wchar_t* testShm = L"Local\\BSIDualSenseTelemetry_UnitTest";
    TelemetryPublisher pub;
    CHECK(pub.Open(testShm));
    LiveTelemetryData tx{};
    tx.gamePid = 4242;
    tx.configReloadCount = 3;
    tx.modEnabled = 1;
    tx.inGameplay = 1;
    tx.weaponCategory = static_cast<uint8_t>(WeaponCategory::SniperRifle);
    tx.ammoInMag = 4;
    tx.maxMagAmmo = 4;
    tx.vigorCategory = static_cast<uint8_t>(VigorCategory::ShockJockey);
    tx.usesDirectAudioHaptics = 1;
    tx.droppedEvents = 3;
    tx.coalescedEvents = 12;
    tx.filteredEvents = 9;
    tx.eventToBuffer = {2, 12000, 14000, 14000};
    tx.queueToAck = {5, 320, 500, 500};
    tx.rightTriggerMode = static_cast<uint8_t>(TriggerEffectMode::MultiplePositionFeedback);
    tx.rightTriggerParamCount = 10;
    tx.rightTriggerParams[4] = 6;
    pub.Publish(tx);

    TelemetryReader rdr;
    CHECK(rdr.TryConnect(testShm));
    LiveTelemetryData rx{};
    CHECK(rdr.Read(rx));
    CHECK(rx.gamePid == 4242);
    CHECK(rx.configReloadCount == 3);
    CHECK(rx.weaponCategory == static_cast<uint8_t>(WeaponCategory::SniperRifle));
    CHECK(rx.vigorCategory == static_cast<uint8_t>(VigorCategory::ShockJockey));
    CHECK(rx.usesDirectAudioHaptics == 1);
    CHECK(rx.droppedEvents == 3 && rx.coalescedEvents == 12 && rx.filteredEvents == 9);
    CHECK(rx.eventToBuffer.count == 2 && rx.eventToBuffer.p95Us == 14000);
    CHECK(rx.queueToAck.count == 5 && rx.queueToAck.lastUs == 320);
    CHECK(rx.rightTriggerParams[4] == 6);
    tx.audioEndpointVolume = 0;
    tx.audioEndpointMuted = 1;
    pub.Publish(tx);
    CHECK(rdr.Read(rx) && rx.audioEndpointVolume == 0 && rx.audioEndpointMuted == 1);
    tx.audioEndpointMuted = 0;
    pub.Publish(tx);
    // Emulate a V1.0 producer that left the fourth header word and padding zero.
    HANDLE mapping = OpenFileMappingW(FILE_MAP_WRITE, FALSE, testShm);
    CHECK(mapping != nullptr);
    if (mapping) {
        auto* header = static_cast<uint32_t*>(MapViewOfFile(mapping, FILE_MAP_WRITE, 0, 0, 16));
        CHECK(header != nullptr);
        if (header) {
            header[3] = 0;
            CHECK(rdr.Read(rx) && rx.audioEndpointVolume == 255 && !rx.audioEndpointMuted);
            UnmapViewOfFile(header);
        }
        CloseHandle(mapping);
    }
    rdr.Close();
    pub.Close();
}

// ============================================================================
// Suite 2: Full Weapon & Vigor Archetype Catalog
// ============================================================================
void TestCatalog() {
    g_currentSuite = "2. Weapon & Vigor Archetype Catalog";
    std::printf("[SUITE] %s\n", g_currentSuite.c_str());

    // Base + Vox + Fairground + DLC guns
    CHECK(ClassifyWeaponArchetype("Weapon_Pistol_Default") == WeaponCategory::Pistol);
    CHECK(ClassifyWeaponArchetype("Weapon_HandCannon_Player") == WeaponCategory::HandCannon);
    CHECK(ClassifyWeaponArchetype("Weapon_Carbine_Default") == WeaponCategory::Carbine);
    CHECK(ClassifyWeaponArchetype("Weapon_FairgroundCarbine") == WeaponCategory::Carbine);
    CHECK(ClassifyWeaponArchetype("Weapon_Burstgun_Vox") == WeaponCategory::Burstgun);
    CHECK(ClassifyWeaponArchetype("Weapon_MachineGun_Player") == WeaponCategory::MachineGun);
    CHECK(ClassifyWeaponArchetype("Weapon_Repeater_Vox") == WeaponCategory::Repeater);
    CHECK(ClassifyWeaponArchetype("Weapon_Gatling_Founder") == WeaponCategory::CrankGun);
    CHECK(ClassifyWeaponArchetype("Weapon_CrankGun") == WeaponCategory::CrankGun);
    CHECK(ClassifyWeaponArchetype("Weapon_Shotgun_Player") == WeaponCategory::Shotgun);
    CHECK(ClassifyWeaponArchetype("Weapon_FairgroundShotgun") == WeaponCategory::Shotgun);
    CHECK(ClassifyWeaponArchetype("Weapon_Heater_Vox") == WeaponCategory::Heater);
    CHECK(ClassifyWeaponArchetype("Weapon_SniperRifle_Default") == WeaponCategory::SniperRifle);
    CHECK(ClassifyWeaponArchetype("Weapon_RPG_Player") == WeaponCategory::RPG);
    CHECK(ClassifyWeaponArchetype("Weapon_VolleyGun_Flak") == WeaponCategory::VolleyGun);
    CHECK(ClassifyWeaponArchetype("Weapon_HailFire_Vox") == WeaponCategory::HailFire);
    CHECK(ClassifyWeaponArchetype("Weapon_BeamCannon_DLC") == WeaponCategory::RadarRange);
    CHECK(ClassifyWeaponArchetype("Weapon_Crossbow_BaS") == WeaponCategory::Crossbow);
    CHECK(ClassifyWeaponArchetype("Weapon_UnknownModGun") == WeaponCategory::GenericGun);
    CHECK(ClassifyWeaponArchetype("XWeaponDedicatedMelee") == WeaponCategory::None);
    CHECK(ClassifyWeaponArchetype("Plasmid_VoltSwarm") == WeaponCategory::None);

    // Base + DLC vigors (including internal codenames)
    CHECK(ClassifyVigorArchetype("Plasmid_Enrage") == VigorCategory::Possession);
    CHECK(ClassifyVigorArchetype("Plasmid_Mesmerize") == VigorCategory::Possession);
    CHECK(ClassifyVigorArchetype("Plasmid_DevilsKiss") == VigorCategory::DevilsKiss);
    CHECK(ClassifyVigorArchetype("Plasmid_Incinerate") == VigorCategory::DevilsKiss);
    CHECK(ClassifyVigorArchetype("Plasmid_MurderOfCrows") == VigorCategory::MurderOfCrows);
    CHECK(ClassifyVigorArchetype("Plasmid_BuckingBronco") == VigorCategory::BuckingBronco);
    CHECK(ClassifyVigorArchetype("Plasmid_RollingThunder") == VigorCategory::BuckingBronco);
    CHECK(ClassifyVigorArchetype("Plasmid_VoltSwarm") == VigorCategory::ShockJockey);
    CHECK(ClassifyVigorArchetype("Plasmid_ElectricTouch") == VigorCategory::ShockJockey);
    CHECK(ClassifyVigorArchetype("Plasmid_Undertow") == VigorCategory::Undertow);
    CHECK(ClassifyVigorArchetype("Plasmid_RiftTethers") == VigorCategory::Undertow);
    CHECK(ClassifyVigorArchetype("Plasmid_Charge") == VigorCategory::Charge);
    CHECK(ClassifyVigorArchetype("Plasmid_ReturnToSender") == VigorCategory::ReturnToSender);
    CHECK(ClassifyVigorArchetype("Plasmid_Ironside") == VigorCategory::ReturnToSender);
    CHECK(ClassifyVigorArchetype("Plasmid_WinterBolt") == VigorCategory::OldManWinter);
    CHECK(ClassifyVigorArchetype("Plasmid_Frostbite") == VigorCategory::OldManWinter);
    CHECK(ClassifyVigorArchetype("Plasmid_Chameleon") == VigorCategory::PeepingTom);
    CHECK(ClassifyVigorArchetype("Plasmid_CustomVigor") == VigorCategory::GenericVigor);
    CHECK(ClassifyVigorArchetype("Weapon_Pistol_Default") == VigorCategory::None);
}

// ============================================================================
// Suite 3: Weapon Adaptive Triggers (R2) & Firing Discrimination
// ============================================================================
void TestWeaponTriggers() {
    g_currentSuite = "3. Weapon Adaptive Triggers & Real-Shot Discrimination";
    std::printf("[SUITE] %s\n", g_currentSuite.c_str());

    ModConfig cfg{};
    FeedbackEngine engine(cfg);
    BackendCapabilities usb = MakeUsbCaps();

    // Pistol: crisp 2-stage Weapon break
    GameStateSnapshot st = MakeBaseGameplayState(1000);
    st.weapon = WeaponCategory::Pistol;
    ControllerOutputFrame frame{};
    CHECK(engine.Tick(st, {}, 1000, true, usb, frame));
    CHECK(frame.hasRightTrigger);
    CHECK(frame.rightTrigger.mode == TriggerEffectMode::Weapon);
    const int pistolStr = frame.rightTrigger.params[2];

    // Hand Cannon (Revolver): heavier mechanical resistance than Pistol
    st.weapon = WeaponCategory::HandCannon;
    st.timestampMs = 1100;
    CHECK(engine.Tick(st, {}, 1100, false, usb, frame));
    CHECK(frame.hasRightTrigger);
    CHECK(frame.rightTrigger.mode == TriggerEffectMode::Weapon);
    CHECK(frame.rightTrigger.params[2] >= pistolStr);

    // Machine Gun: trigger pulled WITHOUT real WeaponFired -> MUST NOT vibrate!
    st.weapon = WeaponCategory::MachineGun;
    st.rawRightTrigger = 240; // user holds R2 down
    st.weaponFiring = false;
    st.timestampMs = 1200;
    CHECK(engine.Tick(st, {}, 1200, false, usb, frame));
    CHECK(frame.hasRightTrigger);
    CHECK(frame.rightTrigger.mode == TriggerEffectMode::Weapon); // wall, NOT Vibration

    // Now real WeaponFired arrives -> transitions to RoF-synced Vibration + shot haptic!
    GameEvent shotEv{};
    shotEv.type = GameEventType::WeaponFired;
    shotEv.weapon = WeaponCategory::MachineGun;
    shotEv.timestampMs = 1250;
    st.weaponFiring = true;
    st.timestampMs = 1250;
    CHECK(engine.Tick(st, { shotEv }, 1250, false, usb, frame));
    CHECK(frame.hasRightTrigger);
    CHECK(frame.rightTrigger.mode == TriggerEffectMode::Vibration);
    CHECK(frame.hasHapticPulse);
    CHECK(frame.haptic.useHdPreset == true);

    // Stop firing (wait > 200ms with no real shot) -> returns to crisp pre-shot Weapon wall
    st.weaponFiring = false;
    st.timestampMs = 1550;
    CHECK(engine.Tick(st, {}, 1550, false, usb, frame));
    CHECK(frame.hasRightTrigger);
    CHECK(frame.rightTrigger.mode == TriggerEffectMode::Weapon);

    // Empty magazine -> mechanical dry-fire feel (NO vibration!) + dry-fire haptic on pull
    st.ammoInMag = 0;
    st.weaponFiring = false;
    GameEvent dryEv{};
    dryEv.type = GameEventType::WeaponDryFire;
    dryEv.weapon = WeaponCategory::MachineGun;
    dryEv.timestampMs = 1650;
    st.timestampMs = 1650;
    CHECK(engine.Tick(st, { dryEv }, 1650, false, usb, frame));
    CHECK(frame.hasRightTrigger);
    CHECK(frame.rightTrigger.mode != TriggerEffectMode::Vibration);
    CHECK(frame.hasHapticPulse); // crisp empty mechanical click

    // Reloading -> suspends R2 resistance completely (Off) + emits reload haptics
    st.weaponReloading = true;
    GameEvent relStart{};
    relStart.type = GameEventType::ReloadStart;
    relStart.weapon = WeaponCategory::MachineGun;
    relStart.timestampMs = 1800;
    st.timestampMs = 1800;
    CHECK(engine.Tick(st, { relStart }, 1800, false, usb, frame));
    CHECK(frame.hasRightTrigger);
    CHECK(frame.rightTrigger.mode == TriggerEffectMode::Off);
    CHECK(frame.hasHapticPulse);

    // Reload ammo insertion click
    GameEvent relInsert{};
    relInsert.type = GameEventType::ReloadAmmoInsert;
    relInsert.weapon = WeaponCategory::MachineGun;
    relInsert.timestampMs = 2100;
    st.timestampMs = 2100;
    CHECK(engine.Tick(st, { relInsert }, 2100, false, usb, frame));
    CHECK(frame.hasHapticPulse);

    // Reload ends & mag refilled -> R2 resistance smoothly restored
    st.weaponReloading = false;
    st.ammoInMag = 35;
    GameEvent relEnd{};
    relEnd.type = GameEventType::ReloadEnd;
    relEnd.weapon = WeaponCategory::MachineGun;
    relEnd.timestampMs = 2400;
    st.timestampMs = 2400;
    CHECK(engine.Tick(st, { relEnd }, 2400, false, usb, frame));
    CHECK(frame.hasRightTrigger);
    CHECK(frame.rightTrigger.mode == TriggerEffectMode::Weapon);

    // Shotgun: heavy resistance + transient recoil kickback right after real shot
    st.weapon = WeaponCategory::Shotgun;
    st.ammoInMag = 4;
    st.timestampMs = 2600;
    CHECK(engine.Tick(st, {}, 2600, false, usb, frame));
    CHECK(frame.rightTrigger.mode == TriggerEffectMode::Weapon);

    GameEvent sgShot{};
    sgShot.type = GameEventType::WeaponFired;
    sgShot.weapon = WeaponCategory::Shotgun;
    sgShot.timestampMs = 2700;
    st.timestampMs = 2700;
    CHECK(engine.Tick(st, { sgShot }, 2700, false, usb, frame));
    CHECK(frame.hasRightTrigger);
    CHECK(frame.rightTrigger.mode == TriggerEffectMode::Vibration); // heavy transient kickback pulse
    CHECK(frame.hasHapticPulse);

    // Sniper Rifle: true two-stage precision take-up + crisp break shelf, tighter when zoomed
    st.weapon = WeaponCategory::SniperRifle;
    st.weaponZoomed = false;
    st.timestampMs = 3000;
    TriggerCommand hipSniper = BuildWeaponTrigger(st, false, false, cfg);
    st.weaponZoomed = true;
    TriggerCommand zoomSniper = BuildWeaponTrigger(st, false, false, cfg);
    CHECK(hipSniper.mode == TriggerEffectMode::MultiplePositionFeedback);
    CHECK(zoomSniper.mode == TriggerEffectMode::MultiplePositionFeedback);
    CHECK(zoomSniper != hipSniper);

    // Crank Gun: dynamic spin-up resistance & high-rate vibration
    st.weapon = WeaponCategory::CrankGun;
    st.weaponHeatOrCharge = 0.0f;
    TriggerCommand crankCold = BuildWeaponTrigger(st, false, false, cfg);
    st.weaponHeatOrCharge = 0.85f;
    TriggerCommand crankSpun = BuildWeaponTrigger(st, true, false, cfg);
    CHECK(crankCold.mode == TriggerEffectMode::SlopeFeedback);
    CHECK(crankSpun.mode == TriggerEffectMode::Vibration);

    // RPG: heavy progressive launch resistance
    st.weapon = WeaponCategory::RPG;
    TriggerCommand rpgIdle = BuildWeaponTrigger(st, false, false, cfg);
    CHECK(rpgIdle.mode == TriggerEffectMode::SlopeFeedback);
}

// ============================================================================
// Suite 4: Vigor Adaptive Triggers (L2) & Salts Gating
// ============================================================================
void TestVigorTriggers() {
    g_currentSuite = "4. Vigor Adaptive Triggers & Salts Gating";
    std::printf("[SUITE] %s\n", g_currentSuite.c_str());

    ModConfig cfg{};
    GameStateSnapshot st = MakeBaseGameplayState(4000);

    // Shock Jockey: crisp fast high-freq electric pulse when holding
    st.vigor = VigorCategory::ShockJockey;
    st.vigorHolding = true;
    st.vigorHoldSeconds = 0.4f;
    TriggerCommand shockHold = BuildVigorTrigger(st, cfg);
    CHECK(shockHold.mode == TriggerEffectMode::Vibration);
    CHECK(shockHold.params[2] >= 25); // high frequency electric buzz

    // Devil's Kiss: progressive flame resistance increasing with hold time
    st.vigor = VigorCategory::DevilsKiss;
    st.vigorHolding = true;
    st.vigorHoldSeconds = 0.05f;
    TriggerCommand fireEarly = BuildVigorTrigger(st, cfg);
    st.vigorHoldSeconds = 1.20f;
    TriggerCommand fireCharged = BuildVigorTrigger(st, cfg);
    CHECK(fireEarly != fireCharged);

    // Charge: kinetic spring tension when locking on
    st.vigor = VigorCategory::Charge;
    st.vigorHolding = true;
    st.vigorHoldSeconds = 0.7f;
    TriggerCommand chargeHold = BuildVigorTrigger(st, cfg);
    CHECK(chargeHold.mode == TriggerEffectMode::SlopeFeedback);

    // Return to Sender: sustained magnetic shield resistance while holding
    st.vigor = VigorCategory::ReturnToSender;
    st.vigorHolding = true;
    st.vigorHoldSeconds = 0.8f;
    TriggerCommand rtsShield = BuildVigorTrigger(st, cfg);
    CHECK(rtsShield.mode == TriggerEffectMode::Feedback);

    // Undertow: distinct water push/pull resistance
    st.vigor = VigorCategory::Undertow;
    st.vigorHolding = true;
    TriggerCommand undertowHold = BuildVigorTrigger(st, cfg);
    CHECK(undertowHold.mode == TriggerEffectMode::SlopeFeedback ||
          undertowHold.mode == TriggerEffectMode::Vibration);

    // Murder of Crows: staccato flutter
    st.vigor = VigorCategory::MurderOfCrows;
    st.vigorHolding = true;
    TriggerCommand crowsHold = BuildVigorTrigger(st, cfg);
    CHECK(crowsHold.mode == TriggerEffectMode::Vibration);

    // Insufficient Salts -> MUST cancel normal vigor resistance (Off)
    st.vigorHasEnoughSalts = false;
    st.currentSalts = 5;
    st.vigorSaltCost = 25;
    st.vigorHolding = true;
    TriggerCommand noSalts = BuildVigorTrigger(st, cfg);
    CHECK(noSalts.mode == TriggerEffectMode::Off);

    // Verify FeedbackEngine emits distinct no-salts tactile warning
    FeedbackEngine engine(cfg);
    BackendCapabilities usb = MakeUsbCaps();
    ControllerOutputFrame frame{};
    GameEvent noSaltsEv{};
    noSaltsEv.type = GameEventType::VigorNoSalts;
    noSaltsEv.vigor = VigorCategory::ShockJockey;
    noSaltsEv.timestampMs = 4200;
    st.timestampMs = 4200;
    CHECK(engine.Tick(st, { noSaltsEv }, 4200, true, usb, frame));
    CHECK(frame.leftTrigger.mode == TriggerEffectMode::Off);
    CHECK(frame.hasHapticPulse);
}

// ============================================================================
// Suite 5: HD Haptics, BT Fallback, Events & Vanilla Rumble Deduplication
// ============================================================================
void TestHapticsAndDeduplication() {
    g_currentSuite = "5. HD Haptics, BT Fallback & Vanilla Rumble Dedup";
    std::printf("[SUITE] %s\n", g_currentSuite.c_str());

    ModConfig cfg{};
    FeedbackEngine engine(cfg);
    BackendCapabilities usb = MakeUsbCaps();
    BackendCapabilities bt = MakeBtCaps();
    ControllerOutputFrame frame{};
    GameStateSnapshot st = MakeBaseGameplayState(5000);

    // Left-hand Vigor vs Right-hand Gun separation in asymmetric rumble channels
    HapticPulseCommand gunHaptic = BuildWeaponShotHaptic(WeaponCategory::HandCannon, cfg);
    HapticPulseCommand vigorHaptic = BuildVigorCastHaptic(VigorCategory::ShockJockey, false, cfg);
    CHECK(gunHaptic.smallMotorRight > 0);
    CHECK(vigorHaptic.largeMotorLeft >= vigorHaptic.smallMotorRight); // left-hand emphasis for vigors

    // USB uses HD preset; Bluetooth automatically degrades to asymmetric Rumble (useHdPreset == false)
    GameEvent shot{};
    shot.type = GameEventType::WeaponFired;
    shot.weapon = WeaponCategory::Shotgun;
    shot.timestampMs = 5000;
    CHECK(engine.Tick(st, { shot }, 5000, true, usb, frame));
    CHECK(frame.hasHapticPulse);
    CHECK(frame.haptic.useHdPreset == true);

    shot.timestampMs = 5300;
    st.timestampMs = 5300;
    CHECK(engine.Tick(st, { shot }, 5300, false, bt, frame));
    CHECK(frame.hasHapticPulse);
    CHECK(frame.haptic.useHdPreset == false); // cleanly adapted for Bluetooth!

    // Vanilla rumble deduplication: ambient vanilla rumble right after a real weapon shot MUST be suppressed
    GameEvent vanillaAmb{};
    vanillaAmb.type = GameEventType::VanillaRumbleAmbient;
    vanillaAmb.param1 = 0.7f;
    vanillaAmb.param2 = 0.7f;
    vanillaAmb.timestampMs = 5380; // only 80ms after real shot!
    st.timestampMs = 5380;
    engine.Tick(st, { vanillaAmb }, 5380, false, usb, frame);
    CHECK(!frame.hasHapticPulse); // NO double-stacking!

    // Unattributed environmental explosion (> 400ms after last game event) MUST translate cleanly
    vanillaAmb.timestampMs = 6000;
    st.timestampMs = 6000;
    CHECK(engine.Tick(st, { vanillaAmb }, 6000, false, usb, frame));
    CHECK(frame.hasHapticPulse);

    // Shield break crisp high-priority shockwave overrides simultaneous lower-priority ambient rumble
    GameEvent shieldBrk{};
    shieldBrk.type = GameEventType::ShieldBreak;
    shieldBrk.timestampMs = 6500;
    vanillaAmb.timestampMs = 6500;
    st.shieldBroken = true;
    st.shieldFraction = 0.0f;
    st.timestampMs = 6500;
    CHECK(engine.Tick(st, { vanillaAmb, shieldBrk }, 6500, false, usb, frame));
    CHECK(frame.hasHapticPulse);
    CHECK(frame.haptic.priority >= 90);

    // Melee swing vs hit vs miss vs execution produce distinct haptic signatures
    GameEvent mSwing{ GameEventType::MeleeSwing, 7000 };
    GameEvent mHit{ GameEventType::MeleeHit, 7300 };
    GameEvent mMiss{ GameEventType::MeleeMiss, 7600 };
    GameEvent mExec{ GameEventType::MeleeExecution, 7900 };
    ControllerOutputFrame fSwing{}, fHit{}, fMiss{}, fExec{};
    st.timestampMs = 7000; engine.Tick(st, { mSwing }, 7000, false, usb, fSwing);
    st.timestampMs = 7300; engine.Tick(st, { mHit }, 7300, false, usb, fHit);
    st.timestampMs = 7600; engine.Tick(st, { mMiss }, 7600, false, usb, fMiss);
    st.timestampMs = 7900; engine.Tick(st, { mExec }, 7900, false, usb, fExec);
    CHECK(fSwing.hasHapticPulse && fHit.hasHapticPulse && fMiss.hasHapticPulse && fExec.hasHapticPulse);
    CHECK(fHit.haptic.hdIntensity > fMiss.haptic.hdIntensity);
    CHECK(fExec.haptic.hdIntensity >= fHit.haptic.hdIntensity);

    // Sky-Line attach + continuous speed-modulated rail vibration + detach + ground landing
    GameEvent skyAttach{ GameEventType::SkylineAttach, 8300 };
    st.onSkyline = true;
    st.horizontalSpeedUu = 650.0f;
    st.timestampMs = 8300;
    CHECK(engine.Tick(st, { skyAttach }, 8300, false, usb, frame));
    CHECK(frame.hasHapticPulse);

    // Continuous rail buzz while riding
    st.timestampMs = 8600;
    CHECK(engine.Tick(st, {}, 8600, false, usb, frame));
    CHECK(frame.hasHapticPulse);

    // Ground landing impact scaled by fall intensity
    st.onSkyline = false;
    st.horizontalSpeedUu = 0.0f;
    GameEvent land{ GameEventType::GroundLanding, 9000 };
    land.param1 = 0.85f;
    st.timestampMs = 9000;
    CHECK(engine.Tick(st, { land }, 9000, false, usb, frame));
    CHECK(frame.hasHapticPulse);
}

// ============================================================================
// Suite 6: Lightbar & Clean State Recovery (Pause / Menu / Cinematic / Death)
// ============================================================================
void TestLightbarAndRecovery() {
    g_currentSuite = "6. Lightbar & Clean Pause/Cutscene/Exit Recovery";
    std::printf("[SUITE] %s\n", g_currentSuite.c_str());

    ModConfig cfg{};
    FeedbackEngine engine(cfg);
    BackendCapabilities usb = MakeUsbCaps();
    ControllerOutputFrame frame{};
    GameStateSnapshot st = MakeBaseGameplayState(10000);

    // Vigor color changes lightbar hue
    st.vigor = VigorCategory::DevilsKiss;
    CHECK(engine.Tick(st, {}, 10000, true, usb, frame));
    CHECK(frame.hasLightbar);
    LightbarCommand fireColor = frame.lightbar;

    st.vigor = VigorCategory::ShockJockey;
    st.timestampMs = 10100;
    CHECK(engine.Tick(st, {}, 10100, false, usb, frame));
    CHECK(frame.hasLightbar);
    CHECK(frame.lightbar != fireColor);

    // Low HP switches to warm red pulsing alert
    st.health = 18.0f;
    st.maxHealth = 100.0f;
    st.timestampMs = 10400;
    CHECK(engine.Tick(st, {}, 10400, false, usb, frame));
    CHECK(frame.hasLightbar);
    CHECK(frame.lightbar.r > frame.lightbar.b);

    // Pause -> IMMEDIATELY resets triggers & lightbar to user default!
    st.paused = true;
    st.timestampMs = 10500;
    CHECK(engine.Tick(st, {}, 10500, false, usb, frame));
    CHECK(frame.resetToUserProfile == true);
    CHECK(frame.leftTrigger.mode == TriggerEffectMode::Off);
    CHECK(frame.rightTrigger.mode == TriggerEffectMode::Off);
    CHECK(frame.stopHaptics == true);

    // Staying paused emits nothing redundant
    st.timestampMs = 10600;
    CHECK(!engine.Tick(st, {}, 10600, false, usb, frame));

    // Resume from pause -> automatically restores active weapon & vigor triggers + lightbar!
    st.paused = false;
    st.health = 100.0f;
    st.timestampMs = 10700;
    CHECK(engine.Tick(st, {}, 10700, false, usb, frame));
    CHECK(!frame.resetToUserProfile);
    CHECK(frame.hasLeftTrigger && frame.hasRightTrigger && frame.hasLightbar);

    // Entering cinematic -> cleanly resets
    st.inCinematic = true;
    st.timestampMs = 10800;
    CHECK(engine.Tick(st, {}, 10800, false, usb, frame));
    CHECK(frame.resetToUserProfile == true);
}

// ============================================================================
// Suite 7: DSX v3 Protocol Serialization & Response Parsing
// ============================================================================
void TestDsxProtocol() {
    g_currentSuite = "7. DSX v3 Protocol Serialization & Parsing";
    std::printf("[SUITE] %s\n", g_currentSuite.c_str());

    ControllerOutputFrame frame{};
    frame.hasRightTrigger = true;
    frame.rightTrigger = TriggerCommand::MakeWeapon(3, 6, 5);
    frame.hasLeftTrigger = true;
    frame.leftTrigger = TriggerCommand::MakeVibration(2, 4, 30);
    frame.hasLightbar = true;
    frame.lightbar = { 255, 80, 20, 165 };
    frame.hasHapticPulse = true;
    frame.haptic.useHdPreset = true;
    frame.haptic.waveform = HapticWaveform::Sawtooth;
    frame.haptic.frequencyHz = 110;
    frame.haptic.hdIntensity = 180;
    frame.haptic.durationMs = 85;

    std::string json = BuildDsxPacketJson(frame, -1, "bsi-dualsense", 8870, true);
    CHECK(json.find("\"AppId\":8870") != std::string::npos);
    CHECK(json.find("\"ModId\":\"bsi-dualsense\"") != std::string::npos);
    CHECK(json.find("\"type\":1") != std::string::npos);  // TriggerUpdate
    CHECK(json.find("\"type\":2") != std::string::npos);  // RGBUpdate
    CHECK(json.find("\"type\":10") != std::string::npos); // Haptics Preset

    // Bluetooth rumble fallback serializes Type 9 (Mod Rumble)
    frame.haptic.useHdPreset = false;
    frame.haptic.largeMotorLeft = 140;
    frame.haptic.smallMotorRight = 200;
    std::string rumbleJson = BuildDsxPacketJson(frame, 0, "bsi-dualsense", 8870, true);
    CHECK(rumbleJson.find("\"type\":9") != std::string::npos);

    // Reset frame serializes Type 7 (ResetToUserSettings)
    ControllerOutputFrame resetFrame{};
    resetFrame.resetToUserProfile = true;
    std::string resetJson = BuildDsxPacketJson(resetFrame, -1);
    CHECK(resetJson.find("\"type\":7") != std::string::npos);

    // Response parsing (USB vs BT vs NoController)
    BackendCapabilities caps{};
    const std::string usbResp = R"({"Status":"OK","isControllerConnected":true,"BatteryLevel":95,"Devices":[{"Index":0,"DeviceType":"DualSense","ConnectionType":"USB","BatteryLevel":95,"IsSupportAT":true,"IsSupportLightBar":true,"IsSupportHaptics":true}],"Diagnostics":[]})";
    CHECK(ParseDsxResponseJson(usbResp, -1, caps));
    CHECK(caps.serverReachable && caps.controllerConnected);
    CHECK(caps.connection == ConnectionKind::Usb);
    CHECK(caps.supportsHdHaptics == true);
    CHECK(caps.batteryLevel == 95);

    const std::string btResp = R"({"Status":"OK","isControllerConnected":true,"BatteryLevel":50,"Devices":[{"Index":0,"DeviceType":"DualSense","ConnectionType":"Bluetooth","BatteryLevel":50,"IsSupportAT":true,"IsSupportLightBar":true,"IsSupportHaptics":false}],"Diagnostics":[]})";
    CHECK(ParseDsxResponseJson(btResp, -1, caps));
    CHECK(caps.connection == ConnectionKind::Bluetooth);
    CHECK(caps.supportsHdHaptics == false);

    const std::string noCtrlResp = R"({"Status":"OK","isControllerConnected":false,"BatteryLevel":0,"Devices":[],"Diagnostics":["NoController"]})";
    CHECK(ParseDsxResponseJson(noCtrlResp, -1, caps));
    CHECK(caps.serverReachable == true);
    CHECK(caps.controllerConnected == false);
}

// ============================================================================
// Suite 8: Direct DualSense HID Packet Encoding (USB 48B + BT 78B CRC-32)
// ============================================================================
void TestDirectHidEncoding() {
    g_currentSuite = "8. Direct DualSense HID Encoding (USB + BT CRC-32)";
    std::printf("[SUITE] %s\n", g_currentSuite.c_str());

    TriggerCommand left = TriggerCommand::MakeVibration(2, 5, 28);
    TriggerCommand right = TriggerCommand::MakeWeapon(3, 6, 6);
    LightbarCommand lb{ 60, 180, 255, 255 };

    uint8_t usbRep[48] = {};
    BuildDualSenseUsbReport(left, right, lb, true, 120, 200, usbRep);
    CHECK(usbRep[0] == 0x02);
    CHECK((usbRep[1] & 0x0F) == 0x0F); // motors + L/R triggers enabled
    CHECK(usbRep[3] == 200);           // right motor
    CHECK(usbRep[4] == 120);           // left motor
    CHECK(usbRep[11] == 0x25);         // right trigger Sony native Weapon mode (0x25)
    CHECK(usbRep[22] == 0x26);         // left trigger Sony native 10-zone Vibration mode (0x26)
    CHECK(usbRep[22 + 9] == 28);       // vibration frequency Hz in byte 9
    CHECK(usbRep[45] == 60 && usbRep[46] == 180 && usbRep[47] == 255);

    // Triggers-only report (includeRumbleFlags=false, motors=0) must NOT set compat-rumble bits 0x01|0x02
    // so 48kHz USB / DSX+ Virtual DualSense voice-coil audio haptics are never muted!
    uint8_t usbTrigOnly[48] = {};
    BuildDualSenseUsbReport(left, right, lb, true, 0, 0, usbTrigOnly, -1, false);
    CHECK(usbTrigOnly[0] == 0x02);
    CHECK(usbTrigOnly[1] == 0x0C);
    CHECK(usbTrigOnly[11] == 0x25);
    CHECK(usbTrigOnly[22] == 0x26);

    // Verify Sony native 10-zone 0x21 SlopeFeedback & MultiplePositionFeedback (Sniper 2-stage)
    uint8_t slopeBlock[11] = {};
    EncodeDualSenseTriggerBlock(TriggerCommand::MakeSlopeFeedback(1, 8, 2, 7), slopeBlock);
    CHECK(slopeBlock[0] == 0x21);
    CHECK((slopeBlock[1] & 0x02) != 0); // zone 1 active

    uint8_t sniperBlock[11] = {};
    EncodeDualSenseTriggerBlock(TriggerCommand::MakeMultiPosFeedback({0, 2, 2, 4, 7, 7, 1, 0, 0, 0}), sniperBlock);
    CHECK(sniperBlock[0] == 0x21);
    CHECK(sniperBlock[1] == 0x7E); // zones 1..6 active (bits 1..6 = 0b01111110)

    uint8_t offBlock[11] = {};
    EncodeDualSenseTriggerBlock(TriggerCommand::MakeOff(), offBlock);
    CHECK(offBlock[0] == 0x05);

    uint8_t btRep[78] = {};
    BuildDualSenseBtReport(left, right, lb, true, 120, 200, btRep);
    CHECK(btRep[0] == 0x31);
    CHECK(btRep[1] == 0x02);
    // Verify IEEE CRC-32 (seed 0xA2 over bytes 0..73) matches trailing LE uint32 at 74..77
    uint32_t expectedCrc = DualSenseCrc32(btRep, 74, 0xA2);
    uint32_t storedCrc = static_cast<uint32_t>(btRep[74]) |
                         (static_cast<uint32_t>(btRep[75]) << 8) |
                         (static_cast<uint32_t>(btRep[76]) << 16) |
                         (static_cast<uint32_t>(btRep[77]) << 24);
    CHECK(expectedCrc == storedCrc);
    CHECK(storedCrc != 0);
}

// ============================================================================
// Suite 9: Mock DSX UDP Integration + Hot-Plug Reconnect + Fallback Yield
// ============================================================================
void TestTransportHotPlugAndFallback() {
    g_currentSuite = "9. TransportManager Hot-Plug Reconnect & Fallback";
    std::printf("[SUITE] %s\n", g_currentSuite.c_str());

    MockDsxUdpServer server;
    const bool mockReady = server.Start() && server.Port() != 0;
    CHECK(mockReady);
    if (!mockReady) return; // Port zero would resolve to the user's actual DSX server.

    ModConfig cfg{};
    cfg.transportMode = TransportMode::Auto;
    cfg.directHidFallback = true;

    auto mockUdp = std::make_unique<DsxUdpBackend>(-1, server.Port());
    mockUdp->SetTimeoutMs(100);
    auto mockHidRaw = new MockFallbackBackend();
    std::unique_ptr<IControllerBackend> mockHid(mockHidRaw);

    TransportManager tm(cfg, std::move(mockUdp), std::move(mockHid));

    // Phase A: USB DualSense connected via DSX -> fallback MUST NOT be touched
    server.SetMode(MockDsxUdpServer::Mode::UsbDualSense);
    bool reconnected = tm.PollConnection(1000);
    CHECK(reconnected == true);
    CHECK(tm.IsDualSenseActive() == true);
    CHECK(tm.Capabilities().connection == ConnectionKind::Usb);
    CHECK(tm.Capabilities().supportsHdHaptics == true);
    CHECK(mockHidRaw->applyCount == 0);

    ControllerOutputFrame f{};
    f.hasRightTrigger = true;
    f.rightTrigger = TriggerCommand::MakeWeapon(3, 6, 5);
    CHECK(tm.SendFrame(f, 1050));

    // Phase B: Controller physically unplugged -> IsDualSenseActive becomes false cleanly
    server.SetMode(MockDsxUdpServer::Mode::NoController);
    reconnected = tm.PollConnection(3000);
    CHECK(reconnected == false);
    CHECK(tm.IsDualSenseActive() == false);

    // Phase C: Controller reconnected over Bluetooth -> PollConnection fires justReconnected=true!
    server.SetMode(MockDsxUdpServer::Mode::BtDualSense);
    reconnected = tm.PollConnection(5000);
    CHECK(reconnected == true);
    CHECK(tm.IsDualSenseActive() == true);
    CHECK(tm.Capabilities().connection == ConnectionKind::Bluetooth);
    CHECK(tm.Capabilities().supportsHdHaptics == false);

    // Phase D: DSX goes completely offline -> fallback activates cleanly
    server.SetMode(MockDsxUdpServer::Mode::Silent);
    tm.PollConnection(9000);
    CHECK(tm.IsDualSenseActive() == true);
    CHECK(tm.Capabilities().backendName == "Mock-HID-Fallback");
    CHECK(tm.SendFrame(f, 9050));
    CHECK(mockHidRaw->applyCount >= 1);

    // Phase E: DSX returns online -> TransportManager shuts down fallback & returns to DSX!
    server.SetMode(MockDsxUdpServer::Mode::UsbDualSense);
    tm.PollConnection(16000);
    CHECK(tm.Capabilities().connection == ConnectionKind::Usb);
    CHECK(mockHidRaw->shutdownCount >= 1);

    tm.ResetController();
    tm.Shutdown();
    server.Stop();
}

// ============================================================================
// Suite 10: Live Local DSX v3.2.0.15 Real Server Verification
// ============================================================================
void TestLiveLocalDsx() {
    g_currentSuite = "10. Live Local DSX v3.2 Server Protocol Verification";
    std::printf("[SUITE] %s\n", g_currentSuite.c_str());

    uint16_t port = DiscoverDsxUdpPort();
    std::printf("  Discovered local DSX UDP port: %u\n", static_cast<unsigned>(port));

    DsxUdpBackend liveUdp(-1, port);
    liveUdp.SetTimeoutMs(250);
    BackendCapabilities caps{};
    bool ok = liveUdp.ProbeStatus(caps);
    CHECK(ok);
    CHECK(caps.serverReachable);

    std::printf("  Live DSX status: reachable=%d connected=%d device=%s conn=%d haptics=%d diag='%s'\n",
                caps.serverReachable ? 1 : 0,
                caps.controllerConnected ? 1 : 0,
                caps.deviceType.c_str(),
                static_cast<int>(caps.connection),
                caps.supportsHdHaptics ? 1 : 0,
                caps.lastDiagnostic.c_str());

    const bool single = ok && caps.controllerConnected && caps.compatibleDevice &&
                        caps.dsxConnectedCount == 1 && caps.dsxIndex >= 0;
    CHECK(single);
    if (!single) {
        std::printf("  [SKIP] Connect exactly one identified DualSense in DSX. No output sent.\n");
        return;
    }
    const auto target = liveUdp.OutputTarget(caps);

    // Send a full multi-instruction packet (Trigger + Lightbar + HD Haptics) and verify DSX accepts schema cleanly
    ControllerOutputFrame frame{};
    frame.hasRightTrigger = true;
    frame.rightTrigger = TriggerCommand::MakeWeapon(3, 6, 5);
    frame.hasLeftTrigger = true;
    frame.leftTrigger = TriggerCommand::MakeVibration(2, 4, 28);
    frame.hasLightbar = true;
    frame.lightbar = { 70, 170, 255, 165 };
    frame.hasHapticPulse = true;
    frame.haptic.useHdPreset = true;
    frame.haptic.waveform = HapticWaveform::Sawtooth;
    frame.haptic.frequencyHz = 95;
    frame.haptic.hdIntensity = 150;
    frame.haptic.durationMs = 60;

    BackendCapabilities applyCaps{};
    CHECK(liveUdp.ApplyFrame(frame, applyCaps));
    CHECK(applyCaps.lastDiagnostic.find("InvalidParameter") == std::string::npos);
    CHECK(applyCaps.lastDiagnostic.find("InvalidInstruction") == std::string::npos);

    // Also validate Type 9 Rumble packet
    frame.hasLeftTrigger = false;
    frame.hasRightTrigger = false;
    frame.hasLightbar = false;
    frame.haptic.useHdPreset = false;
    frame.haptic.largeMotorLeft = 100;
    frame.haptic.smallMotorRight = 140;
    Sleep(30);
    BackendCapabilities latest{};
    const bool sameDevice = liveUdp.ProbeStatus(latest) && latest.dsxConnectedCount == 1 &&
                            liveUdp.OutputTarget(latest) == target;
    CHECK(sameDevice && liveUdp.ApplyFrame(frame, applyCaps));
    CHECK(applyCaps.lastDiagnostic.find("InvalidParameter") == std::string::npos);
    CHECK(applyCaps.lastDiagnostic.find("InvalidInstruction") == std::string::npos);

    // Always restore user profile afterward!
    CHECK(ResetMatchingTarget(liveUdp, target));
}

// ============================================================================
// Suite 11: Real BSIDualSenseWatchdog.exe Crash-Recovery Verification
// ============================================================================
void TestRealWatchdogCrashRecovery() {
    g_currentSuite = "11. Real Watchdog Crash-Recovery (TerminateProcess)";
    std::printf("[SUITE] %s\n", g_currentSuite.c_str());

    // Locate BSIDualSenseWatchdog.exe beside this test executable
    wchar_t selfPath[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, selfPath, MAX_PATH);
    std::wstring dir(selfPath);
    size_t slash = dir.find_last_of(L"\\/");
    if (slash != std::wstring::npos) dir.resize(slash + 1);
    std::wstring watchdogPath = dir + L"BSIDualSenseWatchdog.exe";

    DWORD attr = GetFileAttributesW(watchdogPath.c_str());
    CHECK(attr != INVALID_FILE_ATTRIBUTES);
    if (attr == INVALID_FILE_ATTRIBUTES) return;

    MockDsxUdpServer server;
    const bool mockReady = server.Start() && server.Port() != 0;
    CHECK(mockReady);
    if (!mockReady) return;
    server.SetMode(MockDsxUdpServer::Mode::UsbDualSense);

    // 1) Spawn dummy target process (this exe with --sleep-dummy)
    std::wstring dummyCmd = std::wstring(L"\"") + selfPath + L"\" --sleep-dummy";
    STARTUPINFOW siDummy{};
    siDummy.cb = sizeof(siDummy);
    PROCESS_INFORMATION piDummy{};
    BOOL okDummy = CreateProcessW(nullptr, dummyCmd.data(), nullptr, nullptr, FALSE,
                                  CREATE_NO_WINDOW, nullptr, nullptr, &siDummy, &piDummy);
    CHECK(okDummy != FALSE);
    if (!okDummy) {
        server.Stop();
        return;
    }

    // 2) Spawn real BSIDualSenseWatchdog.exe watching dummyPid on mock UDP port
    std::wstring wdCmd = L"\"" + watchdogPath + L"\" " +
                         std::to_wstring(piDummy.dwProcessId) + L" -1 " +
                         std::to_wstring(server.Port());
    STARTUPINFOW siWd{};
    siWd.cb = sizeof(siWd);
    PROCESS_INFORMATION piWd{};
    BOOL okWd = CreateProcessW(nullptr, wdCmd.data(), nullptr, nullptr, FALSE,
                               CREATE_NO_WINDOW, nullptr, nullptr, &siWd, &piWd);
    CHECK(okWd != FALSE);
    if (!okWd) {
        TerminateProcess(piDummy.hProcess, 1);
        CloseHandle(piDummy.hThread);
        CloseHandle(piDummy.hProcess);
        server.Stop();
        return;
    }

    // Wait briefly so watchdog enters WaitForSingleObject on dummy process
    Sleep(120);
    server.ClearPackets();

    // 3) Simulate abrupt hard game crash via TerminateProcess!
    auto tCrash = std::chrono::steady_clock::now();
    TerminateProcess(piDummy.hProcess, 99);
    WaitForSingleObject(piDummy.hProcess, 2000);
    CloseHandle(piDummy.hThread);
    CloseHandle(piDummy.hProcess);

    // 4) Wait for watchdog to detect crash, send ResetToUserSettings, and exit cleanly
    DWORD waitRes = WaitForSingleObject(piWd.hProcess, 3000);
    auto tDone = std::chrono::steady_clock::now();
    auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(tDone - tCrash).count();

    DWORD wdExitCode = 999;
    GetExitCodeProcess(piWd.hProcess, &wdExitCode);
    CloseHandle(piWd.hThread);
    CloseHandle(piWd.hProcess);

    CHECK(waitRes == WAIT_OBJECT_0);
    CHECK(wdExitCode == 0);
    CHECK(elapsedMs < 1500);

    bool gotReset = false;
    for (const auto& pkt : server.ReceivedPackets()) {
        if (pkt.find("\"type\":7") != std::string::npos) {
            gotReset = true;
            break;
        }
    }
    CHECK(gotReset);
    std::printf("  Watchdog reset received in %lld ms (exitCode=%lu, packets=%zu)\n",
                static_cast<long long>(elapsedMs),
                static_cast<unsigned long>(wdExitCode),
                server.ReceivedPackets().size());

    server.Stop();
}

// ============================================================================
// Suite 12: Performance & Stability Benchmark (10,000 Ticks)
// ============================================================================
void TestPerformanceBenchmark() {
    g_currentSuite = "12. Performance & Stability Benchmark (10,000 ticks)";
    std::printf("[SUITE] %s\n", g_currentSuite.c_str());

    ModConfig cfg{};
    FeedbackEngine engine(cfg);
    BackendCapabilities usb = MakeUsbCaps();
    GameStateSnapshot st = MakeBaseGameplayState(20000);
    ControllerOutputFrame frame{};

    constexpr int kIterations = 10000;
    std::vector<GameEvent> evs;
    evs.reserve(4);

    auto t0 = std::chrono::steady_clock::now();
    int framesEmitted = 0;
    for (int i = 0; i < kIterations; ++i) {
        uint64_t now = 20000 + static_cast<uint64_t>(i) * 10; // simulated 100Hz gameplay for 100 seconds
        st.timestampMs = now;
        st.weapon = static_cast<WeaponCategory>(1 + (i / 200) % 12);
        st.vigor = static_cast<VigorCategory>(1 + (i / 300) % 10);
        st.onSkyline = ((i % 400) < 80);
        st.horizontalSpeedUu = st.onSkyline ? 720.0f : 0.0f;
        st.health = (i % 500 < 50) ? 20.0f : 100.0f;
        evs.clear();
        if (i % 15 == 0) {
            GameEvent e{};
            e.type = GameEventType::WeaponFired;
            e.weapon = st.weapon;
            e.timestampMs = now;
            evs.push_back(e);
        }
        if (i % 90 == 0) {
            GameEvent e{};
            e.type = GameEventType::VigorCast;
            e.vigor = st.vigor;
            e.timestampMs = now;
            evs.push_back(e);
        }
        if (engine.Tick(st, evs, now, i == 0, usb, frame)) {
            ++framesEmitted;
        }
    }
    auto t1 = std::chrono::steady_clock::now();
    double totalMs = std::chrono::duration<double, std::milli>(t1 - t0).count();
    double avgUs = (totalMs * 1000.0) / kIterations;

    std::printf("  10,000 ticks completed in %.2f ms (avg %.2f us/tick, %d frames emitted)\n",
                totalMs, avgUs, framesEmitted);
    CHECK(avgUs < 50.0); // must be well under 50 microseconds per tick
    CHECK(framesEmitted > 100);
}

// ============================================================================
// Suite 13: Native DualSense -> XInput Input Bridge Parser (USB/DSX Virtual + BT)
// ============================================================================
void TestDualSenseInputBridge() {
    g_currentSuite = "13. DualSense -> XInput Input Bridge Parser";
    std::printf("[SUITE] %s\n", g_currentSuite.c_str());

    // 1. USB / DSX Wireless Native Virtual DualSense 64-byte report (ReportID 0x01)
    uint8_t usbRep[64] = {};
    usbRep[0] = 0x01;
    usbRep[1] = 255;  // LX full right
    usbRep[2] = 0;    // LY full up -> XInput +32767 (Y inverted)
    usbRep[3] = 0;    // RX full left -> -32768
    usbRep[4] = 255;  // RY full down -> -32767
    usbRep[5] = 210;  // L2
    usbRep[6] = 175;  // R2
    usbRep[8] = 0x01 | 0x20 | 0x80; // Hat NE (Up+Right) + Cross (A) + Triangle (Y)
    usbRep[9] = 0x01 | 0x02 | 0x20 | 0x40; // L1 + R1 + Options (Start) + L3
    usbRep[10] = 0x02; // Touchpad click -> Back

    BridgedXInputGamepad pad{};
    CHECK(ParseDualSenseInputReport(usbRep, sizeof(usbRep), true, 0, pad));
    CHECK(pad.sThumbLX == 32767);
    CHECK(pad.sThumbLY == 32767);
    CHECK(pad.sThumbRX == -32768);
    CHECK(pad.sThumbRY <= -32766);
    CHECK(pad.bLeftTrigger == 210);
    CHECK(pad.bRightTrigger == 175);
    CHECK((pad.wButtons & 0x0001) != 0); // DPad Up
    CHECK((pad.wButtons & 0x0008) != 0); // DPad Right
    CHECK((pad.wButtons & 0x1000) != 0); // Cross -> A
    CHECK((pad.wButtons & 0x8000) != 0); // Triangle -> Y
    CHECK((pad.wButtons & 0x0100) != 0); // L1 -> LB
    CHECK((pad.wButtons & 0x0200) != 0); // R1 -> RB
    CHECK((pad.wButtons & 0x0010) != 0); // Options -> Start
    CHECK((pad.wButtons & 0x0040) != 0); // L3
    CHECK((pad.wButtons & 0x0020) != 0); // Touchpad Click -> Back

    // Touchpad click disabled -> Back should NOT trigger
    CHECK(ParseDualSenseInputReport(usbRep, sizeof(usbRep), false, 0, pad));
    CHECK((pad.wButtons & 0x0020) == 0);

    // 2. Bluetooth extended 78-byte report (ReportID 0x31, payload shifted +1)
    uint8_t btRep[78] = {};
    btRep[0] = 0x31;
    btRep[1] = 0x00;
    btRep[2] = 128; // LX center
    btRep[3] = 128; // LY center
    btRep[4] = 132; // tiny drift inside deadzone
    btRep[5] = 128;
    btRep[6] = 255; // L2 full
    btRep[7] = 0;   // R2
    btRep[9] = 0x04 | 0x10 | 0x40; // Hat Down + Square (X) + Circle (B)
    btRep[10] = 0x10 | 0x80;       // Create (Back) + R3
    CHECK(ParseDualSenseInputReport(btRep, sizeof(btRep), true, 2500, pad));
    CHECK(pad.sThumbLX == 0 && pad.sThumbLY == 0);
    CHECK(pad.sThumbRX == 0); // deadzone suppressed small drift
    CHECK(pad.bLeftTrigger == 255 && pad.bRightTrigger == 0);
    CHECK((pad.wButtons & 0x0002) != 0); // DPad Down
    CHECK((pad.wButtons & 0x4000) != 0); // Square -> X
    CHECK((pad.wButtons & 0x2000) != 0); // Circle -> B
    CHECK((pad.wButtons & 0x0020) != 0); // Create -> Back
    CHECK((pad.wButtons & 0x0080) != 0); // R3

    // 3. Bluetooth legacy short 10-byte report (ReportID 0x01, len == 10)
    uint8_t shortRep[10] = { 0x01, 128, 128, 128, 128, 0x06 | 0x20, 0x02, 0x00, 100, 200 };
    CHECK(ParseDualSenseInputReport(shortRep, sizeof(shortRep), true, 0, pad));
    CHECK((pad.wButtons & 0x0004) != 0); // DPad Left
    CHECK((pad.wButtons & 0x1000) != 0); // Cross -> A
    CHECK((pad.wButtons & 0x0200) != 0); // R1 -> RB
    CHECK(pad.bLeftTrigger == 100 && pad.bRightTrigger == 200);
}

// ============================================================================
// Suite 14: Native USB 4-Ch WASAPI Voice-Coil Synth & Hybrid Routing
// ============================================================================
void TestUsbAudioHapticsSynth(bool offline) {
    g_currentSuite = "14. USB 4-Ch Voice-Coil HD Synth & Hybrid Non-Overlap";
    std::printf("[SUITE] %s\n", g_currentSuite.c_str());

    DualSenseHapticSynth synth;
    std::vector<float> buf(4800 * 4, 0.0f); // 100 ms @ 48 kHz

    auto rmsLR = [&](size_t frames, double& outL, double& outR, float& maxSpeaker) {
        double sumL = 0.0, sumR = 0.0;
        maxSpeaker = 0.0f;
        for (size_t i = 0; i < frames; ++i) {
            maxSpeaker = std::max(maxSpeaker, std::fabs(buf[i * 4 + 0]));
            maxSpeaker = std::max(maxSpeaker, std::fabs(buf[i * 4 + 1]));
            const double l = buf[i * 4 + 2];
            const double r = buf[i * 4 + 3];
            CHECK(std::isfinite(l) && std::isfinite(r) && std::fabs(l) <= 1.0001 && std::fabs(r) <= 1.0001);
            sumL += l * l;
            sumR += r * r;
        }
        outL = std::sqrt(sumL / static_cast<double>(frames));
        outR = std::sqrt(sumR / static_cast<double>(frames));
    };

    // 1. Right-hand Gunshot -> Right Grip (ch3) stronger than Left Grip (ch2), Speakers strictly silent!
    GameEvent shot{};
    shot.type = GameEventType::WeaponFired;
    shot.weapon = WeaponCategory::HandCannon;
    shot.timestampMs = 1000;
    synth.TriggerEvent(shot, 0.85f);
    float peak = synth.Render4Ch(buf.data(), 4800, 48000.0f);
    CHECK(peak > 0.25f);
    double rL = 0.0, rR = 0.0;
    float spk = 1.0f;
    rmsLR(4800, rL, rR, spk);
    CHECK(spk == 0.0f);       // Speaker L/R strictly 0.0f!
    CHECK(rR > rL * 1.4);     // Right grip dominates gunshots!

    // 2. Left-hand Vigor Cast -> Left Grip (ch2) stronger than Right Grip (ch3), Speakers silent!
    synth.Reset();
    GameEvent vig{};
    vig.type = GameEventType::VigorCast;
    vig.vigor = VigorCategory::ShockJockey;
    vig.timestampMs = 2000;
    synth.TriggerEvent(vig, 0.85f);
    synth.Render4Ch(buf.data(), 4800, 48000.0f);
    rmsLR(4800, rL, rR, spk);
    CHECK(spk == 0.0f);
    CHECK(rL > rR * 2.0);     // Left grip dominates vigors!

    // 3. Polyphonic multi-event mixing: Sky-Line + Vigor + Shotgun + Shield Break simultaneously!
    synth.Reset();
    GameStateSnapshot st = MakeBaseGameplayState(3000);
    st.onSkyline = true;
    st.horizontalSpeedUu = 750.0f;
    synth.UpdateContinuous(st, 0.85f, 3000);
    GameEvent sg{ GameEventType::WeaponFired, 3000, WeaponCategory::Shotgun };
    GameEvent brk{ GameEventType::ShieldBreak, 3000 };
    synth.TriggerEvent(sg, 0.85f);
    synth.TriggerEvent(vig, 0.85f);
    synth.TriggerEvent(brk, 0.85f);
    CHECK(synth.ActiveVoiceCount() >= 4); // Shotgun(1) + Vigor(1) + ShieldBreak(2) all live together!
    float mixPeak = synth.Render4Ch(buf.data(), 4800, 48000.0f);
    CHECK(mixPeak > 0.5f && mixPeak <= 1.0f);

    // 4. Hybrid non-double-stacking: when usesDirectAudioHaptics == true, FeedbackEngine suppresses DSX Type 9/10
    ModConfig cfg{};
    FeedbackEngine engine(cfg);
    BackendCapabilities hybridCaps = MakeUsbCaps();
    hybridCaps.usesDirectAudioHaptics = true;
    ControllerOutputFrame frame{};
    CHECK(engine.Tick(st, { sg, brk }, 3000, true, hybridCaps, frame));
    CHECK(frame.hasRightTrigger && frame.hasLeftTrigger && frame.hasLightbar);
    CHECK(!frame.hasHapticPulse); // ZERO duplicate DSX Type 9/10!

    // 5. Real-time DSP performance: render 1 full second (48,000 4ch frames) under 40ms
    std::vector<float> oneSec(48000 * 4, 0.0f);
    synth.TriggerEvent(sg, 0.85f);
    synth.TriggerEvent(brk, 0.85f);
    auto t0 = std::chrono::steady_clock::now();
    synth.Render4Ch(oneSec.data(), 48000, 48000.0f);
    auto t1 = std::chrono::steady_clock::now();
    double renderMs = std::chrono::duration<double, std::milli>(t1 - t0).count();
    std::printf("  1.0s of 48kHz 4-ch polyphonic HD audio rendered in %.2f ms\n", renderMs);
    CHECK(renderMs < 40.0);

    if (offline) {
        std::printf("  [SKIP] WASAPI endpoint and HID reader probes (--offline)\n");
        return;
    }

    // 6. Live WASAPI endpoint safety & hardware probe:
    //    - If a DualSense 4-ch endpoint (USB or DSX+ Virtual DualSense) is present, it MUST match DualSense!
    //    - It must NEVER latch onto regular PC speakers or headphones.
    DualSenseAudioHaptics probe;
    probe.Start(UsbAudioHapticsMode::Auto);
    Sleep(300);
    const std::string ep = probe.EndpointName();
    std::printf("  Local WASAPI safety probe: active=%d endpoint='%s'\n",
                probe.IsActive() ? 1 : 0, ep.c_str());
    if (probe.IsActive()) {
        const bool isDualSenseEp = (ep.find("DualSense") != std::string::npos) ||
                                   (ep.find("Wireless Controller") != std::string::npos);
        CHECK(isDualSenseEp);
    }
    probe.Stop();

    // 7. Live read-only DualSenseInputBridge hardware probe (zero interference with DSX!)
    DualSenseInputBridge liveBridge;
    liveBridge.Start(true, 0);
    Sleep(300);
    BridgedXInputState livePad{};
    const bool liveGot = liveBridge.GetState(livePad);
    std::printf("  Live DualSense Input Bridge probe: connected=%d gotState=%d reports=%llu L2=%u R2=%u\n",
                liveBridge.IsConnected() ? 1 : 0,
                liveGot ? 1 : 0,
                static_cast<unsigned long long>(liveBridge.ReportsRead()),
                static_cast<unsigned>(livePad.Gamepad.bLeftTrigger),
                static_cast<unsigned>(livePad.Gamepad.bRightTrigger));
    if (liveBridge.IsConnected()) {
        CHECK(liveGot);
    }
    liveBridge.Stop();
}

// ============================================================================
// Suite 15: Regression Tests (Rate-Limit, Dedup, BT 78B Input, DSP Smoothness)
// ============================================================================
void TestAuditFixRegressions() {
    g_currentSuite = "15. Audit Fix Regressions (Lightbar, Dedup, BT78B, DSP)";
    std::printf("[SUITE] %s\n", g_currentSuite.c_str());

    // 1. Low-HP breathing lightbar MUST be rate-limited (~18 Hz, NOT 100-125 Hz flood!)
    {
        ModConfig cfg{};
        FeedbackEngine engine(cfg);
        BackendCapabilities usb = MakeUsbCaps();
        GameStateSnapshot st = MakeBaseGameplayState(30000);
        st.health = 15.0f;
        st.maxHealth = 100.0f;
        ControllerOutputFrame frame{};
        int lbUpdates = 0;
        for (int i = 0; i < 100; ++i) {
            const uint64_t now = 30000 + static_cast<uint64_t>(i) * 10; // 1.0s at 100 Hz
            st.timestampMs = now;
            if (engine.Tick(st, {}, now, i == 0, usb, frame) && frame.hasLightbar) {
                ++lbUpdates;
            }
        }
        CHECK(lbUpdates >= 10 && lbUpdates <= 25); // ~18 Hz instead of ~100 Hz!
    }

    // 2. lightbar_brightness == 0 MUST keep lightbar strictly off even on damage/shield-break/low-HP
    {
        ModConfig cfg{};
        cfg.lightbarBrightness = 0;
        FeedbackEngine engine(cfg);
        BackendCapabilities usb = MakeUsbCaps();
        GameStateSnapshot st = MakeBaseGameplayState(31000);
        st.health = 12.0f;
        st.maxHealth = 100.0f;
        GameEvent brk{ GameEventType::ShieldBreak, 31000 };
        ControllerOutputFrame frame{};
        CHECK(engine.Tick(st, { brk }, 31000, true, usb, frame));
        CHECK(frame.hasLightbar);
        CHECK(frame.lightbar.brightness == 0 && frame.lightbar.r == 0 && frame.lightbar.g == 0 && frame.lightbar.b == 0);
    }

    // 3. Hot-disabling enableLightbar / enablePlayerLed / enableAudioHapticsSupplement sends clean off/stop
    {
        ModConfig cfg{};
        cfg.enableLightbar = true;
        cfg.enablePlayerLed = true;
        cfg.enableAudioHapticsSupplement = true;
        cfg.transportMode = TransportMode::DsxUdp;
        FeedbackEngine engine(cfg);
        BackendCapabilities usb = MakeUsbCaps();
        GameStateSnapshot st = MakeBaseGameplayState(32000);
        ControllerOutputFrame frame{};
        CHECK(engine.Tick(st, {}, 31900, true, usb, frame));
        CHECK(!frame.hasAudioRouting); // HID has no DSX routing protocol.
        usb.backendName = "DSX-UDP";
        CHECK(engine.Tick(st, {}, 32000, true, usb, frame));
        CHECK(frame.hasLightbar && frame.hasPlayerLed && frame.hasAudioRouting);

        cfg.audioHapticsGain = 92;
        engine.UpdateConfig(cfg);
        CHECK(engine.Tick(st, {}, 32025, false, usb, frame));
        CHECK(frame.hasAudioRouting && frame.audioRoutingGain == 92);
        cfg.enableLightbar = false;
        cfg.enablePlayerLed = false;
        cfg.enableAudioHapticsSupplement = false;
        engine.UpdateConfig(cfg);
        CHECK(engine.Tick(st, {}, 32050, false, usb, frame));
        CHECK(frame.hasLightbar && frame.lightbar.brightness == 0);
        CHECK(frame.hasPlayerLed && frame.playerLedMode == 5);
        CHECK(frame.stopHaptics);
    }

    // 4. VanillaRumbleAmbient BEFORE WeaponFired in same tick MUST NOT override WeaponFired!
    {
        ModConfig cfg{};
        FeedbackEngine engine(cfg);
        BackendCapabilities usb = MakeUsbCaps();
        GameStateSnapshot st = MakeBaseGameplayState(33000);
        st.weapon = WeaponCategory::Pistol;
        ControllerOutputFrame frame{};
        engine.Tick(st, {}, 33000, true, usb, frame);

        GameEvent amb{ GameEventType::VanillaRumbleAmbient, 34000 };
        amb.param1 = 0.95f;
        amb.param2 = 0.95f;
        GameEvent shot{ GameEventType::WeaponFired, 34000, WeaponCategory::Pistol };
        CHECK(engine.Tick(st, { amb, shot }, 34000, false, usb, frame));
        CHECK(frame.hasHapticPulse);
        CHECK(frame.haptic.waveform == HapticWaveform::Triangle); // Pistol shot won, NOT ambient PinkNoise!
        CHECK(frame.haptic.priority == 72);
    }

    // 5. MeleeSwing + MeleeMiss in same tick -> MeleeMiss wins cleanly
    {
        ModConfig cfg{};
        FeedbackEngine engine(cfg);
        BackendCapabilities usb = MakeUsbCaps();
        GameStateSnapshot st = MakeBaseGameplayState(35000);
        ControllerOutputFrame frame{};
        engine.Tick(st, {}, 35000, true, usb, frame);
        GameEvent sw{ GameEventType::MeleeSwing, 35500 };
        GameEvent ms{ GameEventType::MeleeMiss, 35500 };
        CHECK(engine.Tick(st, { sw, ms }, 35500, false, usb, frame));
        CHECK(frame.hasHapticPulse);
        CHECK(frame.haptic.waveform == HapticWaveform::Triangle); // MeleeMiss, not Sine Swing
    }

    // 6. Auto-fire instant stop when finger releases R2 (< 25) + Sky-Line L2 brake tension
    {
        ModConfig cfg{};
        FeedbackEngine engine(cfg);
        BackendCapabilities usb = MakeUsbCaps();
        GameStateSnapshot st = MakeBaseGameplayState(36000);
        st.weapon = WeaponCategory::MachineGun;
        st.rawRightTrigger = 220;
        GameEvent shot{ GameEventType::WeaponFired, 36000, WeaponCategory::MachineGun };
        ControllerOutputFrame frame{};
        CHECK(engine.Tick(st, { shot }, 36000, true, usb, frame));
        CHECK(frame.rightTrigger.mode == TriggerEffectMode::Vibration);

        // Finger lifts off R2 just 20ms later -> immediate stop without waiting 200ms!
        st.rawRightTrigger = 0;
        CHECK(engine.Tick(st, {}, 36020, false, usb, frame));
        CHECK(frame.hasRightTrigger);
        CHECK(frame.rightTrigger.mode == TriggerEffectMode::Weapon);

        // Sky-Line L2 switches to light smooth brake tension
        st.onSkyline = true;
        TriggerCommand skyL = BuildVigorTrigger(st, cfg);
        CHECK(skyL.mode == TriggerEffectMode::Feedback);
    }

    // 7. Windows-padded 78-byte Bluetooth legacy 0x01 report MUST parse as BT short layout (not USB 64B!)
    {
        uint8_t paddedBt01[78] = {};
        paddedBt01[0] = 0x01;
        paddedBt01[1] = 128; // LX
        paddedBt01[2] = 128; // LY
        paddedBt01[3] = 128; // RX
        paddedBt01[4] = 128; // RY
        paddedBt01[5] = 0x08 | 0x20; // Neutral Hat + Cross (A)
        paddedBt01[6] = 0x02;        // R1 -> RB
        paddedBt01[7] = 0x00;
        paddedBt01[8] = 140;         // L2
        paddedBt01[9] = 230;         // R2
        BridgedXInputGamepad pad{};
        CHECK(ParseDualSenseInputReport(paddedBt01, sizeof(paddedBt01), true, 0, pad, true));
        CHECK((pad.wButtons & 0x1000) != 0); // Cross -> A
        CHECK((pad.wButtons & 0x0200) != 0); // R1 -> RB
        CHECK((pad.wButtons & 0x0010) == 0); // NOT wrongly triggering Start from R2 byte!
        CHECK(pad.bLeftTrigger == 140);
        CHECK(pad.bRightTrigger == 230);
    }

    // 8. Radial stick deadzone preserves diagonal aiming smoothly
    {
        uint8_t usbRep[64] = {};
        usbRep[0] = 0x01;
        usbRep[1] = 192; // ~+50% X
        usbRep[2] = 64;  // ~+50% Y (inverted)
        usbRep[3] = 128;
        usbRep[4] = 128;
        usbRep[8] = 0x08;
        BridgedXInputGamepad pad{};
        CHECK(ParseDualSenseInputReport(usbRep, sizeof(usbRep), true, 3000, pad, false));
        CHECK(pad.sThumbLX > 10000 && pad.sThumbLY > 10000);
        CHECK(std::abs(pad.sThumbLX - pad.sThumbLY) < 600);
    }

    // 9. Direct HID Player LED encoding
    {
        uint8_t usbRep[48] = {};
        BuildDualSenseUsbReport(TriggerCommand::MakeOff(), TriggerCommand::MakeOff(),
                                LightbarCommand{0, 0, 255, 165}, true, 0, 0, usbRep, 4);
        CHECK((usbRep[2] & 0x10) != 0); // player LED valid flag
        CHECK(usbRep[44] == 0x1F);      // 5 LEDs mask
    }

    // 10. Audio DSP: same-ms VanillaRumbleAmbient suppressed & C0-continuous attack->decay envelope
    {
        DualSenseHapticSynth synth;
        GameEvent shot{ GameEventType::WeaponFired, 5000, WeaponCategory::Pistol };
        GameEvent sameMsAmb{ GameEventType::VanillaRumbleAmbient, 5000 };
        sameMsAmb.param1 = 0.9f;
        sameMsAmb.param2 = 0.9f;
        synth.TriggerEvent(shot, 0.85f);
        const int voicesAfterShot = synth.ActiveVoiceCount();
        synth.TriggerEvent(sameMsAmb, 0.85f);
        CHECK(synth.ActiveVoiceCount() == voicesAfterShot); // same-ms ambient strictly ignored!

        // Verify ShieldRechargeStart (25ms attack) has NO sample-to-sample discontinuity cliff
        synth.Reset();
        GameEvent rech{ GameEventType::ShieldRechargeStart, 6000 };
        synth.TriggerEvent(rech, 1.0f);
        std::vector<float> buf(2400 * 4, 0.0f); // 50ms @ 48kHz (crosses 25ms attack boundary)
        synth.Render4Ch(buf.data(), 2400, 48000.0f);
        float maxStep = 0.0f;
        for (size_t i = 1; i < 2400; ++i) {
            maxStep = std::max(maxStep, std::fabs(buf[i * 4 + 2] - buf[(i - 1) * 4 + 2]));
        }
        CHECK(maxStep < 0.04f); // smooth 78-162 Hz sine, zero cliff jump!
    }
}

#include "tests/latency_stats.h"
#include "tests/event_pipeline.h"
#include "tests/timeline.h"
#include "tests/scene_lifetime.h"
#include "tests/source_proof.h"
#include "tests/lookup_budget.h"
#include "tests/feel_mix.h"
#include "tests/live_regression.h"
#include "tests/world_detail.h"
#include "tests/event_capture.h"
#include "tests/controller_io.h"
#include "tests/session_stability.h"
#include "tests/native_upgrades.h"

} // namespace

#include "tests/showcase.h"

int main(int argc, char** argv) {
    if (argc == 2 && std::strcmp(argv[1],"--offline-session")==0) return ReplaySession();
    if (argc == 2 && std::strcmp(argv[1], "--offline-exit-host") == 0)
        return RunExitHost();
    if (argc >= 2 && std::strcmp(argv[1], "--sleep-dummy") == 0) {
        Sleep(30000);
        return 0;
    }

    if (argc == 2 && std::strcmp(argv[1], "--offline-process") == 0) {
        TestIsolatedProcesses();
        std::printf("Process checks: %d passed, %d failed\n", g_passed, g_failed);
        return g_failed ? 1 : 0;
    }
    const bool offline = argc == 1 || (argc == 2 && std::strcmp(argv[1], "--offline") == 0);
    if (!offline && (argc != 2 || std::strcmp(argv[1], "--hardware") != 0)) {
        std::fprintf(stderr, "Usage: bsi_dualsense_tests.exe [--offline | --offline-session | --hardware]\n");
        return 2;
    }

    // Disable file logger noise during unit tests
    bsi_ds::log::SetLevel(0);

    std::printf("==================================================================\n");
    std::printf(" BioShock Infinite DualSense V" BSI_VERSION " - %s\n", offline ? "Offline checks" : "Hardware checks");
    std::printf("==================================================================\n");

    TestConfig();
    TestCatalog();
    TestWeaponTriggers();
    TestVigorTriggers();
    TestHapticsAndDeduplication();
    TestLightbarAndRecovery();
    TestDsxProtocol();
    TestDirectHidEncoding();
    TestTransportHotPlugAndFallback();
    if (offline) {
        std::printf("[SKIP] 10. Live DSX output and 11. Watchdog process test (--offline)\n");
    } else {
        TestLiveLocalDsx();
        TestRealWatchdogCrashRecovery();
    }
    TestPerformanceBenchmark();
    TestDualSenseInputBridge();
    TestUsbAudioHapticsSynth(offline);
    TestAuditFixRegressions();
    g_currentSuite = "Game sample, host check and guarded memory";
    std::printf("[SUITE] %s\n", g_currentSuite.c_str());
    TestGameStability();
    g_currentSuite = "GUI pulse isolation, deadlines, launch and config targets";
    std::printf("[SUITE] %s\n", g_currentSuite.c_str());
    TestGuiStability();
    bsi_gui::ShowcaseTest::Run();
    TestConfigGuard();
    TestDiagnostics();
    TestSceneFeedback();
    TestExploration();
    TestMenuMetadata();
    TestStepSync();
    TestInteractions();
    TestGameAudioCapture();
    TestImmersiveAudio();
    TestSceneSignals();
    TestMovingStructures();
    TestSceneRegressions();
    TestSampleReadCost();
    TestTransportStability();
    TestHidIdentity();
    TestRouting();
    TestAudioHealth();
    TestControllerIo();
    TestLatencyStats();
    TestEventCapture();
    TestEventPipeline();
    TestTimeline();
    TestSceneTimeline();
    TestWorldTransitions();
    TestSourceProof();
    TestActionOwnership();
    TestRideAndSpace();
    TestWorldDetail();
    TestRenderAccounting();
    TestGuardedSampleCost();
    TestFeelMix();
    TestSustainedControls();
#if defined(BSI_NAME_FIXTURE)
    TestLookupBudget();
#endif
    TestNativeUpgrades();

    std::printf("==================================================================\n");
    std::printf(" SUMMARY: %d passed, %d failed\n", g_passed, g_failed);
    std::printf("==================================================================\n");
    return (g_failed == 0) ? 0 : 1;
}
