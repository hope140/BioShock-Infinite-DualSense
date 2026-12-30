#pragma once

#include <cstdint>
#include <string>

namespace bsi_ds {

enum class TransportMode {
    Auto = 0,
    DsxUdp = 1,
    DsxPipe = 2,
    DirectHid = 3,
};

enum class HapticsMode {
    Auto = 0,
    HdPreset = 1,
    RumbleOnly = 2,
};

enum class UsbAudioHapticsMode {
    Off = 0,
    Auto = 1,   // Prefer physical USB, then a compatible virtual four-channel endpoint.
    Force = 2,  // Currently uses the same endpoint selection as Auto.
};

struct ModConfig {
    // [General]
    bool enabled = true;
    int logLevel = 2; // 0=off, 1=error, 2=info, 3=debug
    bool enableWatchdog = true;

    // [Transport]
    TransportMode transportMode = TransportMode::Auto;
    bool directHidFallback = true;
    int dsxControllerIndex = -1; // -1 = DSX selected controller
    std::string preferredDevice; // Direct HID only: normalized MAC or container GUID. Empty selects automatically.
    bool nativeSlotIsDualSense = false; // Explicit association for a virtual XInput player 0.
    uint16_t dsxUdpPortOverride = 0; // 0 = auto read DSX_UDP_PortNumber.txt (fallback 6969)

    // [Intensity] — Defaults match the "Native Immersion (原生沉浸)" preset
    float masterIntensity = 0.85f;
    float weaponTriggerIntensity = 0.82f;
    float vigorTriggerIntensity = 0.80f;
    float hapticsIntensity = 0.80f;
    int maxTriggerForce = 6; // 1..8 anti-fatigue cap

    // [Input]
    bool enableDualSenseXInputBridge = true;
    bool touchpadClickAsBack = true;
    bool touchpadSplitClick = false; // Optional: left half=Back, right half=Start on physical click
    int stickDeadzone = 0; // 0..12000 (0 = game native deadzone)

    // [Features]
    bool enableWeaponTriggers = true;
    bool enableVigorTriggers = true;
    bool enableHaptics = true;
    bool enableLightbar = true;
    int lightbarBrightness = 165; // 0..255
    bool enablePlayerLed = false;
    bool enablePsButtonIcons = true;
    bool enableDetailedMelee = true; // Static build-verified startup hooks (zero runtime SuspendThread).
    bool suppressVanillaRumble = true;
    bool translateAmbientRumble = true;
    HapticsMode hapticsMode = HapticsMode::Auto;
    UsbAudioHapticsMode usbAudioHaptics = UsbAudioHapticsMode::Auto;
    bool enableMenuHaptics = true;
    int menuHapticsGain = 36;
    bool enableFootsteps = true;
    int footstepGain = 78;
    bool enableInteractions = true;
    int interactionGain = 60;
    int ambientHapticsGain = 46;
    bool enableSceneHaptics = false;
    int sceneHapticsGain = 50;
    bool enableRainHaptics = true;
    int rainHapticsGain = 50;
    bool enableAudioHapticsSupplement = false;
    int audioHapticsGain = 28; // 1..100
    bool enableControllerSpeaker = false; // Optional: isolated ch0/ch1 USB speaker mechanical accents
    int controllerSpeakerGain = 35; // 0..100
    bool enableDiagnosticTrace = false; // Optional debug trace for surfaces/triggers/damage

    // Helpers
    int scaleTriggerForce(int baseForce, bool isWeapon) const;
    int scaleHapticIntensity(int baseIntensity) const;
    bool operator==(const ModConfig&) const = default;
};

// Complete non-leaky feel presets:
//   0 = Gentle Comfort (轻柔舒适)
//   1 = Native Immersion (原生沉浸 · 推荐)
//   2 = Strong Impact (强烈冲击)
//   3 = Custom (自定义 — returned by DetectFeelPreset when parameters diverge)
void ApplyFeelPreset(ModConfig& cfg, int presetIndex);
int DetectFeelPreset(const ModConfig& cfg);

const char* TransportModeToString(TransportMode mode);
const char* HapticsModeToString(HapticsMode mode);
const char* UsbAudioHapticsModeToString(UsbAudioHapticsMode mode);

// Read into a fresh config, leaving outCfg unchanged on missing, empty or unreadable input.
bool LoadConfigFromFile(const std::wstring& path, ModConfig& outCfg);

// Renders config into INI text; if existingText is provided, updates known keys in-place while preserving comments.
std::string RenderConfigText(const ModConfig& cfg, const std::string& existingText = "");

// Atomically saves config to INI path while preserving existing comments and formatting.
bool SaveConfigToFile(const std::wstring& path, const ModConfig& cfg);

// Parses INI text directly (used by unit tests as well as file loader).
void ParseConfigText(const std::string& text, ModConfig& cfg);

// Locates bsi_dualsense.ini beside the current DLL or in %LOCALAPPDATA%\BSIDualSense.
std::wstring FindDefaultConfigPath(void* moduleHandle);

} // namespace bsi_ds
