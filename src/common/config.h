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

    // [Intensity]
    float masterIntensity = 0.78f;
    float weaponTriggerIntensity = 0.85f;
    float vigorTriggerIntensity = 0.85f;
    float hapticsIntensity = 0.85f;
    int maxTriggerForce = 7; // 1..8 anti-fatigue cap

    // [Input]
    bool enableDualSenseXInputBridge = true;
    bool touchpadClickAsBack = true;
    int stickDeadzone = 0; // 0..12000 (0 = game native deadzone)

    // [Features]
    bool enableWeaponTriggers = true;
    bool enableVigorTriggers = true;
    bool enableHaptics = true;
    bool enableLightbar = true;
    int lightbarBrightness = 165; // 0..255
    bool enablePlayerLed = false;
    bool enablePsButtonIcons = true;
    bool enableDetailedMelee = false; // Optional observers, read once on hook installation.
    bool suppressVanillaRumble = true;
    bool translateAmbientRumble = true;
    HapticsMode hapticsMode = HapticsMode::Auto;
    UsbAudioHapticsMode usbAudioHaptics = UsbAudioHapticsMode::Auto;
    bool enableMenuHaptics = true;
    int menuHapticsGain = 55;
    bool enableFootsteps = true;
    int footstepGain = 48;
    bool enableInteractions = true;
    int interactionGain = 60;
    int ambientHapticsGain = 55;
    bool enableRainHaptics = true;
    int rainHapticsGain = 45;
    bool enableAudioHapticsSupplement = false;
    int audioHapticsGain = 18; // 1..100

    // Helpers
    int scaleTriggerForce(int baseForce, bool isWeapon) const;
    int scaleHapticIntensity(int baseIntensity) const;
    bool operator==(const ModConfig&) const = default;
};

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
