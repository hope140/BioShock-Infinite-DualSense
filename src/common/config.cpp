#include "common/config.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <unordered_map>
#include <vector>

namespace bsi_ds {
namespace {

std::string Trim(const std::string& s) {
    size_t a = 0;
    while (a < s.size() && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    size_t b = s.size();
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
}

std::string ToLower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

bool ParseBool(const std::string& v, bool fallback) {
    const std::string lv = ToLower(Trim(v));
    if (lv == "1" || lv == "true" || lv == "yes" || lv == "on") return true;
    if (lv == "0" || lv == "false" || lv == "no" || lv == "off") return false;
    return fallback;
}

int ParseInt(const std::string& v, int fallback, int lo, int hi) {
    try {
        size_t idx = 0;
        int parsed = std::stoi(Trim(v), &idx);
        if (idx == 0) return fallback;
        return std::clamp(parsed, lo, hi);
    } catch (...) {
        return fallback;
    }
}

float ParseFloat(const std::string& v, float fallback, float lo, float hi) {
    try {
        size_t idx = 0;
        float parsed = std::stof(Trim(v), &idx);
        if (idx == 0 || !std::isfinite(parsed)) return fallback;
        return std::clamp(parsed, lo, hi);
    } catch (...) {
        return fallback;
    }
}

} // namespace

int ModConfig::scaleTriggerForce(int baseForce, bool isWeapon) const {
    if (baseForce <= 0) return 0;
    const float mult = masterIntensity * (isWeapon ? weaponTriggerIntensity : vigorTriggerIntensity);
    if (mult <= 0.001f) return 0;
    int scaled = static_cast<int>(std::lround(static_cast<float>(baseForce) * mult));
    if (scaled < 1 && mult > 0.05f) scaled = 1;
    const int cap = std::clamp(maxTriggerForce, 1, 8);
    return std::clamp(scaled, 0, cap);
}

void ApplyFeelPreset(ModConfig& cfg, int presetIndex) {
    switch (presetIndex) {
        case 0: // 轻柔舒适
            cfg.masterIntensity = 0.65f;
            cfg.weaponTriggerIntensity = 0.70f;
            cfg.vigorTriggerIntensity = 0.70f;
            cfg.hapticsIntensity = 0.70f;
            cfg.maxTriggerForce = 5;
            cfg.menuHapticsGain = 35;
            cfg.footstepGain = 55;
            cfg.interactionGain = 45;
            cfg.ambientHapticsGain = 40;
            cfg.rainHapticsGain = 40;
            break;
        case 2: // 强烈冲击
            cfg.masterIntensity = 1.05f;
            cfg.weaponTriggerIntensity = 1.05f;
            cfg.vigorTriggerIntensity = 1.05f;
            cfg.hapticsIntensity = 1.00f;
            cfg.maxTriggerForce = 8;
            cfg.menuHapticsGain = 55;
            cfg.footstepGain = 90;
            cfg.interactionGain = 75;
            cfg.ambientHapticsGain = 75;
            cfg.rainHapticsGain = 80;
            break;
        case 1: {
            static const ModConfig defaults{};
            cfg.masterIntensity = defaults.masterIntensity;
            cfg.weaponTriggerIntensity = defaults.weaponTriggerIntensity;
            cfg.vigorTriggerIntensity = defaults.vigorTriggerIntensity;
            cfg.hapticsIntensity = defaults.hapticsIntensity;
            cfg.maxTriggerForce = defaults.maxTriggerForce;
            cfg.menuHapticsGain = defaults.menuHapticsGain;
            cfg.footstepGain = defaults.footstepGain;
            cfg.interactionGain = defaults.interactionGain;
            cfg.ambientHapticsGain = defaults.ambientHapticsGain;
            cfg.rainHapticsGain = defaults.rainHapticsGain;
            break;
        }
        default: break; // Custom leaves the user's current values intact.
    }
}

int DetectFeelPreset(const ModConfig& cfg) {
    auto nearF = [](float a, float b) { return std::fabs(a - b) < 0.015f; };
    for (int idx = 0; idx < 3; ++idx) {
        ModConfig ref = cfg;
        ApplyFeelPreset(ref, idx);
        if (nearF(cfg.masterIntensity, ref.masterIntensity) &&
            nearF(cfg.weaponTriggerIntensity, ref.weaponTriggerIntensity) &&
            nearF(cfg.vigorTriggerIntensity, ref.vigorTriggerIntensity) &&
            nearF(cfg.hapticsIntensity, ref.hapticsIntensity) &&
            cfg.maxTriggerForce == ref.maxTriggerForce &&
            cfg.menuHapticsGain == ref.menuHapticsGain &&
            cfg.footstepGain == ref.footstepGain &&
            cfg.interactionGain == ref.interactionGain &&
            cfg.ambientHapticsGain == ref.ambientHapticsGain &&
            cfg.rainHapticsGain == ref.rainHapticsGain) {
            return idx;
        }
    }
    return 3; // 自定义
}

int ModConfig::scaleHapticIntensity(int baseIntensity) const {
    if (baseIntensity <= 0) return 0;
    const float mult = masterIntensity * hapticsIntensity;
    int scaled = static_cast<int>(std::lround(static_cast<float>(baseIntensity) * mult));
    return std::clamp(scaled, 0, 255);
}

const char* TransportModeToString(TransportMode mode) {
    switch (mode) {
        case TransportMode::Auto: return "auto";
        case TransportMode::DsxUdp: return "dsx_udp";
        case TransportMode::DsxPipe: return "dsx_pipe";
        case TransportMode::DirectHid: return "direct_hid";
        default: return "auto";
    }
}

const char* HapticsModeToString(HapticsMode mode) {
    switch (mode) {
        case HapticsMode::Auto: return "auto";
        case HapticsMode::HdPreset: return "hd_preset";
        case HapticsMode::RumbleOnly: return "rumble";
        default: return "auto";
    }
}

const char* UsbAudioHapticsModeToString(UsbAudioHapticsMode mode) {
    switch (mode) {
        case UsbAudioHapticsMode::Off: return "off";
        case UsbAudioHapticsMode::Auto: return "auto";
        case UsbAudioHapticsMode::Force: return "force";
        default: return "auto";
    }
}

static bool ParseConfigEntries(const std::string& text, ModConfig& cfg) {
    bool recognized = false;
    std::istringstream iss(text);
    std::string line;
    bool firstLine = true;
    while (std::getline(iss, line)) {
        if (firstLine) {
            firstLine = false;
            if (line.size() >= 3 && static_cast<unsigned char>(line[0]) == 0xEF &&
                static_cast<unsigned char>(line[1]) == 0xBB &&
                static_cast<unsigned char>(line[2]) == 0xBF) {
                line.erase(0, 3);
            }
        }
        // Strip comments starting with ';' or '#'
        const size_t semi = line.find(';');
        if (semi != std::string::npos) line.erase(semi);
        const size_t hash = line.find('#');
        if (hash != std::string::npos) line.erase(hash);

        line = Trim(line);
        if (line.empty() || line.front() == '[') continue;

        const size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        const std::string key = ToLower(Trim(line.substr(0, eq)));
        const std::string val = Trim(line.substr(eq + 1));

        if (val.empty()) continue;
        if (key == "enabled") cfg.enabled = ParseBool(val, cfg.enabled);
        else if (key == "log_level") cfg.logLevel = ParseInt(val, cfg.logLevel, 0, 3);
        else if (key == "enable_watchdog") cfg.enableWatchdog = ParseBool(val, cfg.enableWatchdog);
        else if (key == "transport_mode") {
            const std::string lv = ToLower(val);
            if (lv == "auto") cfg.transportMode = TransportMode::Auto;
            else if (lv == "dsx_udp") cfg.transportMode = TransportMode::DsxUdp;
            else if (lv == "dsx_pipe") cfg.transportMode = TransportMode::DsxPipe;
            else if (lv == "direct_hid") cfg.transportMode = TransportMode::DirectHid;
        } else if (key == "direct_hid_fallback") {
            cfg.directHidFallback = ParseBool(val, cfg.directHidFallback);
        } else if (key == "dsx_controller_index") {
            cfg.dsxControllerIndex = ParseInt(val, cfg.dsxControllerIndex, -1, 7);
        } else if (key == "preferred_hid") {
            // An invalid non-empty ID must never silently fall back to another controller.
            cfg.preferredDevice = ToLower(val) == "auto" ? "" : val;
        } else if (key == "native_slot_is_dualsense") {
            cfg.nativeSlotIsDualSense = ParseBool(val, cfg.nativeSlotIsDualSense);
        } else if (key == "dsx_udp_port") {
            cfg.dsxUdpPortOverride = static_cast<uint16_t>(ParseInt(val, cfg.dsxUdpPortOverride, 0, 65535));
        } else if (key == "master_intensity") {
            cfg.masterIntensity = ParseFloat(val, cfg.masterIntensity, 0.0f, 1.5f);
        } else if (key == "weapon_trigger_intensity") {
            cfg.weaponTriggerIntensity = ParseFloat(val, cfg.weaponTriggerIntensity, 0.0f, 1.5f);
        } else if (key == "vigor_trigger_intensity") {
            cfg.vigorTriggerIntensity = ParseFloat(val, cfg.vigorTriggerIntensity, 0.0f, 1.5f);
        } else if (key == "haptics_intensity") {
            cfg.hapticsIntensity = ParseFloat(val, cfg.hapticsIntensity, 0.0f, 1.5f);
        } else if (key == "max_trigger_force") {
            cfg.maxTriggerForce = ParseInt(val, cfg.maxTriggerForce, 1, 8);
        } else if (key == "enable_weapon_triggers") {
            cfg.enableWeaponTriggers = ParseBool(val, cfg.enableWeaponTriggers);
        } else if (key == "enable_vigor_triggers") {
            cfg.enableVigorTriggers = ParseBool(val, cfg.enableVigorTriggers);
        } else if (key == "enable_haptics") {
            cfg.enableHaptics = ParseBool(val, cfg.enableHaptics);
        } else if (key == "enable_lightbar") {
            cfg.enableLightbar = ParseBool(val, cfg.enableLightbar);
        } else if (key == "lightbar_brightness") {
            cfg.lightbarBrightness = ParseInt(val, cfg.lightbarBrightness, 0, 255);
        } else if (key == "enable_dualsense_xinput_bridge") {
            cfg.enableDualSenseXInputBridge = ParseBool(val, cfg.enableDualSenseXInputBridge);
        } else if (key == "touchpad_click_as_back") {
            cfg.touchpadClickAsBack = ParseBool(val, cfg.touchpadClickAsBack);
        } else if (key == "touchpad_split_click") {
            cfg.touchpadSplitClick = ParseBool(val, cfg.touchpadSplitClick);
        } else if (key == "stick_deadzone") {
            cfg.stickDeadzone = ParseInt(val, cfg.stickDeadzone, 0, 12000);
        } else if (key == "enable_detailed_melee") {
            cfg.enableDetailedMelee = ParseBool(val, cfg.enableDetailedMelee);
        } else if (key == "enable_ps_button_icons") {
            cfg.enablePsButtonIcons = ParseBool(val, cfg.enablePsButtonIcons);
        } else if (key == "enable_player_led") {
            cfg.enablePlayerLed = ParseBool(val, cfg.enablePlayerLed);
        } else if (key == "suppress_vanilla_rumble") {
            cfg.suppressVanillaRumble = ParseBool(val, cfg.suppressVanillaRumble);
        } else if (key == "translate_ambient_rumble") {
            cfg.translateAmbientRumble = ParseBool(val, cfg.translateAmbientRumble);
        } else if (key == "haptics_mode") {
            const std::string lv = ToLower(val);
            if (lv == "auto") cfg.hapticsMode = HapticsMode::Auto;
            else if (lv == "hd_preset") cfg.hapticsMode = HapticsMode::HdPreset;
            else if (lv == "rumble") cfg.hapticsMode = HapticsMode::RumbleOnly;
        } else if (key == "usb_audio_haptics") {
            const std::string lv = ToLower(val);
            if (lv == "auto") cfg.usbAudioHaptics = UsbAudioHapticsMode::Auto;
            else if (lv == "force" || lv == "1" || lv == "true") cfg.usbAudioHaptics = UsbAudioHapticsMode::Force;
            else if (lv == "off" || lv == "0" || lv == "false") cfg.usbAudioHaptics = UsbAudioHapticsMode::Off;
        } else if (key == "enable_menu_haptics") {
            cfg.enableMenuHaptics = ParseBool(val, cfg.enableMenuHaptics);
        } else if (key == "menu_haptics_gain") {
            cfg.menuHapticsGain = ParseInt(val, cfg.menuHapticsGain, 0, 100);
        } else if (key == "enable_footsteps") {
            cfg.enableFootsteps = ParseBool(val, cfg.enableFootsteps);
        } else if (key == "footstep_gain") {
            cfg.footstepGain = ParseInt(val, cfg.footstepGain, 0, 100);
        } else if (key == "enable_interactions") {
            cfg.enableInteractions = ParseBool(val, cfg.enableInteractions);
        } else if (key == "interaction_gain") {
            cfg.interactionGain = ParseInt(val, cfg.interactionGain, 0, 100);
        } else if (key == "ambient_haptics_gain") {
            cfg.ambientHapticsGain = ParseInt(val, cfg.ambientHapticsGain, 0, 100);
        } else if (key == "enable_scene_haptics") {
            cfg.enableSceneHaptics = ParseBool(val, cfg.enableSceneHaptics);
        } else if (key == "scene_haptics_gain") {
            cfg.sceneHapticsGain = ParseInt(val, cfg.sceneHapticsGain, 0, 100);
        } else if (key == "enable_rain_haptics") {
            cfg.enableRainHaptics = ParseBool(val, cfg.enableRainHaptics);
        } else if (key == "rain_haptics_gain") {
            cfg.rainHapticsGain = ParseInt(val, cfg.rainHapticsGain, 0, 100);
        } else if (key == "enable_audio_haptics_supplement") {
            cfg.enableAudioHapticsSupplement = ParseBool(val, cfg.enableAudioHapticsSupplement);
        } else if (key == "audio_haptics_gain") {
            cfg.audioHapticsGain = ParseInt(val, cfg.audioHapticsGain, 1, 100);
        } else if (key == "enable_controller_speaker") {
            cfg.enableControllerSpeaker = ParseBool(val, cfg.enableControllerSpeaker);
        } else if (key == "controller_speaker_gain") {
            cfg.controllerSpeakerGain = ParseInt(val, cfg.controllerSpeakerGain, 0, 100);
        } else if (key == "enable_diagnostic_trace") {
            cfg.enableDiagnosticTrace = ParseBool(val, cfg.enableDiagnosticTrace);
        } else {
            continue;
        }
        recognized = true;
    }
    return recognized;
}

void ParseConfigText(const std::string& text, ModConfig& cfg) {
    ParseConfigEntries(text, cfg);
}

static bool ReadConfigBytes(const std::wstring& path, std::string& out, bool allowMissing) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE,
                              nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return allowMissing && GetLastError() == ERROR_FILE_NOT_FOUND;
    LARGE_INTEGER size{};
    bool ok = GetFileSizeEx(file, &size) && size.QuadPart >= 0 && size.QuadPart <= 1024 * 1024;
    if (ok) {
        out.resize(static_cast<size_t>(size.QuadPart));
        DWORD count = 0;
        ok = out.empty() || (ReadFile(file, out.data(), static_cast<DWORD>(out.size()), &count, nullptr)
                             && count == out.size());
    }
    CloseHandle(file);
    return ok;
}

bool LoadConfigFromFile(const std::wstring& path, ModConfig& outCfg) {
    std::string content;
    ModConfig candidate{};
    if (path.empty() || !ReadConfigBytes(path, content, false) ||
        !ParseConfigEntries(content, candidate)) return false;
    outCfg = candidate;
    return true;
}

std::string RenderConfigText(const ModConfig& cfg, const std::string& existingText) {
    auto fmtFloat = [](float v) {
        char b[32] = {};
        std::snprintf(b, sizeof(b), "%.2f", std::clamp(v, 0.0f, 1.5f));
        return std::string(b);
    };
    auto fmtBool = [](bool b) { return std::string(b ? "1" : "0"); };

    struct KeyEntry {
        const char* section;
        const char* key;
        std::string value;
    };

    const std::vector<KeyEntry> entries = {
        { "General", "enabled", fmtBool(cfg.enabled) },
        { "General", "log_level", std::to_string(std::clamp(cfg.logLevel, 0, 3)) },
        { "General", "enable_watchdog", fmtBool(cfg.enableWatchdog) },

        { "Transport", "transport_mode", TransportModeToString(cfg.transportMode) },
        { "Transport", "direct_hid_fallback", fmtBool(cfg.directHidFallback) },
        { "Transport", "dsx_controller_index", std::to_string(std::clamp(cfg.dsxControllerIndex, -1, 7)) },
        { "Transport", "preferred_hid", cfg.preferredDevice.empty() ? "auto" : cfg.preferredDevice },
        { "Transport", "native_slot_is_dualsense", fmtBool(cfg.nativeSlotIsDualSense) },
        { "Transport", "dsx_udp_port", std::to_string(cfg.dsxUdpPortOverride) },

        { "Intensity", "master_intensity", fmtFloat(cfg.masterIntensity) },
        { "Intensity", "weapon_trigger_intensity", fmtFloat(cfg.weaponTriggerIntensity) },
        { "Intensity", "vigor_trigger_intensity", fmtFloat(cfg.vigorTriggerIntensity) },
        { "Intensity", "haptics_intensity", fmtFloat(cfg.hapticsIntensity) },
        { "Intensity", "max_trigger_force", std::to_string(std::clamp(cfg.maxTriggerForce, 1, 8)) },

        { "Input", "enable_dualsense_xinput_bridge", fmtBool(cfg.enableDualSenseXInputBridge) },
        { "Input", "touchpad_click_as_back", fmtBool(cfg.touchpadClickAsBack) },
        { "Input", "touchpad_split_click", fmtBool(cfg.touchpadSplitClick) },
        { "Input", "stick_deadzone", std::to_string(std::clamp(cfg.stickDeadzone, 0, 12000)) },

        { "Features", "enable_ps_button_icons", fmtBool(cfg.enablePsButtonIcons) },
        { "Features", "enable_detailed_melee", fmtBool(cfg.enableDetailedMelee) },
        { "Features", "enable_weapon_triggers", fmtBool(cfg.enableWeaponTriggers) },
        { "Features", "enable_vigor_triggers", fmtBool(cfg.enableVigorTriggers) },
        { "Features", "enable_haptics", fmtBool(cfg.enableHaptics) },
        { "Features", "enable_lightbar", fmtBool(cfg.enableLightbar) },
        { "Features", "lightbar_brightness", std::to_string(std::clamp(cfg.lightbarBrightness, 0, 255)) },
        { "Features", "enable_player_led", fmtBool(cfg.enablePlayerLed) },
        { "Features", "suppress_vanilla_rumble", fmtBool(cfg.suppressVanillaRumble) },
        { "Features", "translate_ambient_rumble", fmtBool(cfg.translateAmbientRumble) },
        { "Features", "haptics_mode", HapticsModeToString(cfg.hapticsMode) },
        { "Features", "usb_audio_haptics", UsbAudioHapticsModeToString(cfg.usbAudioHaptics) },
        { "Features", "enable_menu_haptics", fmtBool(cfg.enableMenuHaptics) },
        { "Features", "menu_haptics_gain", std::to_string(std::clamp(cfg.menuHapticsGain, 0, 100)) },
        { "Features", "enable_footsteps", fmtBool(cfg.enableFootsteps) },
        { "Features", "footstep_gain", std::to_string(std::clamp(cfg.footstepGain, 0, 100)) },
        { "Features", "enable_interactions", fmtBool(cfg.enableInteractions) },
        { "Features", "interaction_gain", std::to_string(std::clamp(cfg.interactionGain, 0, 100)) },
        { "Features", "ambient_haptics_gain", std::to_string(std::clamp(cfg.ambientHapticsGain, 0, 100)) },
        { "Features", "enable_scene_haptics", fmtBool(cfg.enableSceneHaptics) },
        { "Features", "scene_haptics_gain", std::to_string(std::clamp(cfg.sceneHapticsGain, 0, 100)) },
        { "Features", "enable_rain_haptics", fmtBool(cfg.enableRainHaptics) },
        { "Features", "rain_haptics_gain", std::to_string(std::clamp(cfg.rainHapticsGain, 0, 100)) },
        { "Features", "enable_audio_haptics_supplement", fmtBool(cfg.enableAudioHapticsSupplement) },
        { "Features", "audio_haptics_gain", std::to_string(std::clamp(cfg.audioHapticsGain, 1, 100)) },
        { "Features", "enable_controller_speaker", fmtBool(cfg.enableControllerSpeaker) },
        { "Features", "controller_speaker_gain", std::to_string(std::clamp(cfg.controllerSpeakerGain, 0, 100)) },
        { "Features", "enable_diagnostic_trace", fmtBool(cfg.enableDiagnosticTrace) },
    };

    if (existingText.empty()) {
        std::ostringstream oss;
        oss << "; ============================================================================\r\n";
        oss << "; BioShock Infinite: Legacy Edition - DualSense Native Enhancement Mod Config\r\n";
        oss << "; ============================================================================\r\n";
        std::string curSec;
        for (const auto& e : entries) {
            if (curSec != e.section) {
                oss << "\r\n[" << e.section << "]\r\n";
                curSec = e.section;
            }
            oss << e.key << " = " << e.value << "\r\n";
        }
        return oss.str();
    }

    const bool useCrlf = (existingText.find("\r\n") != std::string::npos);
    const std::string nl = useCrlf ? "\r\n" : "\n";

    std::unordered_map<std::string, std::string> valMap;
    std::unordered_map<std::string, bool> written;
    for (const auto& e : entries) {
        valMap[e.key] = e.value;
        written[e.key] = false;
    }

    std::vector<std::string> lines;
    {
        std::string src = existingText;
        if (src.size() >= 3 && static_cast<unsigned char>(src[0]) == 0xEF &&
            static_cast<unsigned char>(src[1]) == 0xBB &&
            static_cast<unsigned char>(src[2]) == 0xBF) {
            src.erase(0, 3);
        }
        size_t pos = 0;
        while (pos <= src.size()) {
            size_t end = src.find('\n', pos);
            if (end == std::string::npos) {
                std::string seg = src.substr(pos);
                if (!seg.empty() && seg.back() == '\r') seg.pop_back();
                if (!seg.empty()) lines.push_back(std::move(seg));
                break;
            }
            std::string seg = src.substr(pos, end - pos);
            if (!seg.empty() && seg.back() == '\r') seg.pop_back();
            lines.push_back(std::move(seg));
            pos = end + 1;
        }
    }

    std::unordered_map<std::string, size_t> sectionLastLine;
    std::string currentSection;
    for (size_t i = 0; i < lines.size(); ++i) {
        std::string trimmed = Trim(lines[i]);
        if (trimmed.empty() || trimmed[0] == ';' || trimmed[0] == '#') continue;
        if (trimmed.front() == '[' && trimmed.back() == ']') {
            currentSection = ToLower(Trim(trimmed.substr(1, trimmed.size() - 2)));
            sectionLastLine[currentSection] = i;
            continue;
        }
        const size_t eq = lines[i].find('=');
        if (eq == std::string::npos) continue;
        const std::string rawKey = ToLower(Trim(lines[i].substr(0, eq)));
        auto it = valMap.find(rawKey);
        if (it != valMap.end()) {
            // Preserve any inline comment after the value
            std::string rhs = lines[i].substr(eq + 1);
            std::string inlineComment;
            const size_t semi = rhs.find(';');
            const size_t hash = rhs.find('#');
            const size_t cpos = std::min(semi, hash);
            if (cpos != std::string::npos) {
                inlineComment = " " + Trim(rhs.substr(cpos));
            }
            lines[i] = rawKey + " = " + it->second + inlineComment;
            written[rawKey] = true;
        }
        if (!currentSection.empty()) {
            sectionLastLine[currentSection] = i;
        }
    }

    // Append any missing keys cleanly under their section (or add section at end)
    std::unordered_map<std::string, std::vector<std::string>> missingBySection;
    std::vector<std::string> sectionOrder;
    for (const auto& e : entries) {
        if (!written[e.key]) {
            const std::string secLower = ToLower(e.section);
            if (missingBySection.find(secLower) == missingBySection.end()) {
                sectionOrder.push_back(e.section);
            }
            missingBySection[secLower].push_back(std::string(e.key) + " = " + e.value);
        }
    }

    if (!missingBySection.empty()) {
        std::vector<std::string> rebuilt;
        rebuilt.reserve(lines.size() + 32);
        std::unordered_map<std::string, bool> insertedSec;
        for (size_t i = 0; i < lines.size(); ++i) {
            rebuilt.push_back(lines[i]);
            for (const auto& kv : sectionLastLine) {
                if (kv.second == i && !insertedSec[kv.first]) {
                    auto mit = missingBySection.find(kv.first);
                    if (mit != missingBySection.end()) {
                        for (const auto& ml : mit->second) rebuilt.push_back(ml);
                        insertedSec[kv.first] = true;
                    }
                }
            }
        }
        for (const auto& secName : sectionOrder) {
            const std::string secLower = ToLower(secName);
            if (!insertedSec[secLower]) {
                rebuilt.push_back("");
                rebuilt.push_back("[" + secName + "]");
                for (const auto& ml : missingBySection[secLower]) rebuilt.push_back(ml);
            }
        }
        lines = std::move(rebuilt);
    }

    std::string out;
    out.reserve(existingText.size() + 512);
    for (size_t i = 0; i < lines.size(); ++i) {
        out += lines[i];
        out += nl;
    }
    return out;
}

bool SaveConfigToFile(const std::wstring& path, const ModConfig& cfg) {
    if (path.empty()) return false;

    std::string existing;
    if (!ReadConfigBytes(path, existing, true)) return false;
    const std::string rendered = RenderConfigText(cfg, existing);

    // Write a private sibling and only publish a complete, flushed file. Never truncate the original.
    static std::atomic<unsigned> nextId{};
    const std::wstring tmp = path + L"." + std::to_wstring(GetCurrentProcessId()) + L"." +
                             std::to_wstring(GetTickCount64()) + L"." +
                             std::to_wstring(nextId.fetch_add(1, std::memory_order_relaxed)) + L".tmp";
    const HANDLE file = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                                    FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    DWORD count = 0;
    const bool complete = WriteFile(file, rendered.data(), static_cast<DWORD>(rendered.size()), &count, nullptr)
                          && count == rendered.size() && FlushFileBuffers(file);
    const bool closed = CloseHandle(file) != FALSE;
    if (complete && closed && MoveFileExW(tmp.c_str(), path.c_str(),
                                         MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) return true;
    DeleteFileW(tmp.c_str());
    return false;
}

std::wstring FindDefaultConfigPath(void* moduleHandle) {
    std::vector<wchar_t> modPath(32768);
    HMODULE hm = reinterpret_cast<HMODULE>(moduleHandle);
    const DWORD count = GetModuleFileNameW(hm, modPath.data(), static_cast<DWORD>(modPath.size()));
    if (count && count < modPath.size()) {
        std::wstring dir(modPath.data());
        const size_t slash = dir.find_last_of(L"\\/");
        if (slash != std::wstring::npos) {
            std::wstring candidate = dir.substr(0, slash + 1) + L"bsi_dualsense.ini";
            if (GetFileAttributesW(candidate.c_str()) != INVALID_FILE_ATTRIBUTES) {
                return candidate;
            }
        }
    }
    wchar_t localAppData[MAX_PATH] = {};
    const DWORD envLength = GetEnvironmentVariableW(L"LOCALAPPDATA", localAppData, MAX_PATH);
    if (envLength && envLength < MAX_PATH) {
        std::wstring candidate = std::wstring(localAppData) + L"\\BSIDualSense\\bsi_dualsense.ini";
        if (GetFileAttributesW(candidate.c_str()) != INVALID_FILE_ATTRIBUTES) {
            return candidate;
        }
    }
    if (count && count < modPath.size()) {
        std::wstring dir(modPath.data());
        const size_t slash = dir.find_last_of(L"\\/");
        if (slash != std::wstring::npos) {
            return dir.substr(0, slash + 1) + L"bsi_dualsense.ini";
        }
    }
    return L"bsi_dualsense.ini";
}

} // namespace bsi_ds
