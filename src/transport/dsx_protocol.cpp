#include "transport/dsx_protocol.h"

#include <windows.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <sstream>

namespace bsi_ds {
namespace {

void AppendInstructionPrefix(std::ostringstream& oss, bool& first, int typeId) {
    if (!first) oss << ",";
    first = false;
    oss << "{\"type\":" << typeId << ",\"parameters\":[";
}

void AppendTriggerInstruction(std::ostringstream& oss,
                              bool& first,
                              int controllerIdx,
                              TriggerSide side,
                              const TriggerCommand& cmd) {
    AppendInstructionPrefix(oss, first, 1); // TriggerUpdate
    oss << controllerIdx << "," << static_cast<int>(side) << "," << static_cast<int>(cmd.mode);
    for (uint8_t i = 0; i < cmd.paramCount; ++i) {
        oss << "," << cmd.params[i];
    }
    oss << "]}";
}

std::string LowerAscii(std::string value) {
    for (char& c : value) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return value;
}

size_t StringEnd(const std::string& json, size_t begin) {
    for (size_t p = begin + 1; p < json.size(); ++p) {
        if (json[p] == '\\') ++p;
        else if (json[p] == '"') return p;
    }
    return std::string::npos;
}

// Only consider direct members of this object. Nested device or diagnostic
// fields are never valid substitutes for the server's own Status or Index.
size_t FindKeyCI(const std::string& json, const char* key, size_t startPos = 0, size_t endPos = std::string::npos) {
    const size_t limit = std::min(endPos, json.size());
    const size_t length = std::char_traits<char>::length(key);
    int depth = 0;
    for (size_t p = startPos; p < limit; ++p) {
        if (json[p] == '{' || json[p] == '[') ++depth;
        else if (json[p] == '}' || json[p] == ']') --depth;
        else if (json[p] == '"') {
            const size_t start = p + 1;
            p = StringEnd(json, p);
            if (p >= limit) break;
            if (depth != 1 || p - start != length || _strnicmp(json.data() + start, key, length) != 0) continue;
            size_t colon = json.find_first_not_of(" \r\n\t", p + 1);
            if (colon >= limit || json[colon] != ':') continue;
            size_t value = json.find_first_not_of(" \r\n\t", colon + 1);
            if (value < limit) return value;
        }
    }
    return std::string::npos;
}

bool ReadBoolField(const std::string& json, const char* key, bool& out, size_t start = 0, size_t end = std::string::npos) {
    size_t p = FindKeyCI(json, key, start, end);
    if (p == std::string::npos) return false;
    const bool yes = json.compare(p, 4, "true") == 0;
    if (!yes && json.compare(p, 5, "false") != 0) return false;
    const size_t next = json.find_first_not_of(" \r\n\t", p + (yes ? 4 : 5));
    if (next >= std::min(end, json.size()) || (json[next] != ',' && json[next] != '}')) return false;
    out = yes;
    return true;
}

bool ReadIntField(const std::string& json, const char* key, int& out, size_t start = 0, size_t end = std::string::npos) {
    size_t p = FindKeyCI(json, key, start, end);
    if (p == std::string::npos) return false;
    int val{};
    const auto limit = json.data() + std::min(json.size(), end);
    auto result = std::from_chars(json.data() + p, limit, val);
    if (result.ec != std::errc{} || result.ptr == limit ||
        (*result.ptr != ',' && *result.ptr != '}' && !std::isspace(static_cast<unsigned char>(*result.ptr)))) return false;
    out = val;
    return true;
}

bool ReadStringField(const std::string& json, const char* key, std::string& out, size_t start = 0, size_t end = std::string::npos) {
    size_t p = FindKeyCI(json, key, start, end);
    if (p == std::string::npos || p >= json.size() || json[p] != '"') return false;
    const size_t q = StringEnd(json, p);
    if (q >= std::min(end, json.size())) return false;
    out = json.substr(p + 1, q - p - 1);
    return true;
}

size_t FindMatchingBracket(const std::string& s, size_t openPos, char openCh, char closeCh) {
    int depth = 0;
    for (size_t i = openPos; i < s.size(); ++i) {
        char c = s[i];
        if (c == '"') {
            i = StringEnd(s, i);
            if (i == std::string::npos) return i;
            continue;
        }
        if (c == openCh) ++depth;
        else if (c == closeCh) {
            --depth;
            if (depth == 0) return i;
        }
    }
    return std::string::npos;
}

} // namespace

std::string BuildDsxStatusJson(const char* modId, uint32_t appId) {
    std::ostringstream oss;
    oss << "{\"ModId\":\"" << (modId ? modId : "bsi-dualsense") << "\""
        << ",\"AppId\":" << appId
        << ",\"Diagnostics\":true"
        << ",\"instructions\":[{\"type\":0,\"parameters\":[]}]}";
    return oss.str();
}

std::string BuildDsxPacketJson(const ControllerOutputFrame& frame,
                               int controllerIndex,
                               const char* modId,
                               uint32_t appId,
                               bool requestDiagnostics) {
    std::ostringstream oss;
    oss << "{\"ModId\":\"" << (modId ? modId : "bsi-dualsense") << "\""
        << ",\"AppId\":" << appId;
    if (requestDiagnostics) oss << ",\"Diagnostics\":true";
    oss << ",\"instructions\":[";

    bool first = true;

    if (frame.resetToUserProfile) {
        // Stop both HD haptics and legacy motors before restoring the profile.
        AppendInstructionPrefix(oss, first, 10); // Haptics Stop
        oss << controllerIndex << ",0]}";
        AppendInstructionPrefix(oss, first, 9); // Rumble Stop
        oss << controllerIndex << ",0,0,1]}";
        AppendInstructionPrefix(oss, first, 7); // ResetToUserSettings
        oss << controllerIndex << "]}";
    } else {
        if (frame.hasLeftTrigger) {
            AppendTriggerInstruction(oss, first, controllerIndex, TriggerSide::Left, frame.leftTrigger);
        }
        if (frame.hasRightTrigger) {
            AppendTriggerInstruction(oss, first, controllerIndex, TriggerSide::Right, frame.rightTrigger);
        }
        if (frame.hasLightbar) {
            AppendInstructionPrefix(oss, first, 2); // RGBUpdate
            oss << controllerIndex << ","
                << static_cast<int>(frame.lightbar.r) << ","
                << static_cast<int>(frame.lightbar.g) << ","
                << static_cast<int>(frame.lightbar.b) << ","
                << static_cast<int>(frame.lightbar.brightness) << "]}";
        }
        if (frame.hasPlayerLed) {
            AppendInstructionPrefix(oss, first, 6); // PlayerLEDNewRevision
            oss << controllerIndex << "," << std::clamp(frame.playerLedMode, 0, 5) << "]}";
        }
        if (frame.stopHaptics) {
            AppendInstructionPrefix(oss, first, 10); // Haptics Stop
            oss << controllerIndex << ",0]}";
            AppendInstructionPrefix(oss, first, 9); // Rumble Stop
            oss << controllerIndex << ",0,0,1]}";
        } else if (frame.hasHapticPulse) {
            const HapticPulseCommand& h = frame.haptic;
            const int dur = std::clamp(h.durationMs, 1, 5000);
            if (h.useHdPreset) {
                AppendInstructionPrefix(oss, first, 10); // Haptics Form 1 (Preset)
                oss << controllerIndex << ",1,"
                    << static_cast<int>(h.waveform) << ","
                    << std::clamp(h.frequencyHz, 20, 500) << ","
                    << std::clamp(h.hdIntensity, 0, 255) << ","
                    << dur << "]}";
            } else {
                AppendInstructionPrefix(oss, first, 9); // Rumble
                oss << controllerIndex << ","
                    << std::clamp(h.largeMotorLeft, 0, 255) << ","
                    << std::clamp(h.smallMotorRight, 0, 255) << ","
                    << dur << "]}";
            }
        } else if (frame.hasAudioRouting && frame.audioRoutingGain > 0) {
            AppendInstructionPrefix(oss, first, 10); // Haptics Form 2 (Audio Routing)
            oss << controllerIndex << ",2,"
                << std::clamp(frame.audioRoutingGain, 1, 100) << ","
                << std::clamp(frame.audioRoutingBand, 0, 2) << "]}";
        }
    }

    if (first) {
        // Never send an empty instructions array; fall back to GetDSXStatus
        AppendInstructionPrefix(oss, first, 0);
        oss << "]}";
    }

    oss << "]}";
    return oss.str();
}

bool ParseDsxResponseJson(const std::string& json,
                          int preferredControllerIndex,
                          BackendCapabilities& outCaps,
                          int previousIndex,
                          const std::string& previousMac) {
    std::string backend = std::move(outCaps.backendName);
    outCaps = {};
    outCaps.backendName = std::move(backend);
    if (preferredControllerIndex < -1 || preferredControllerIndex > 7) return false;
    const size_t begin = json.find_first_not_of(" \r\n\t");
    if (begin == std::string::npos || json[begin] != '{' ||
        FindMatchingBracket(json, begin, '{', '}') != json.find_last_not_of(" \r\n\t")) return false;
    std::string statusStr;
    if (!ReadStringField(json, "Status", statusStr)) return false;

    outCaps.serverReachable = true;
    const std::string status = LowerAscii(statusStr);
    if (status == "nocontroller" || status == "no controller") {
        outCaps.lastDiagnostic = statusStr;
        return true;
    }
    // Retain legacy textual acknowledgements. Explicit failures never count as writes.
    if (status.find_first_not_of(" \t\n\r") == std::string::npos ||
        status.find("error") != std::string::npos || status.find("fail") != std::string::npos ||
        status.find("invalid") != std::string::npos || status.find("reject") != std::string::npos ||
        status.find("denied") != std::string::npos || status.find("unsupported") != std::string::npos ||
        status == "false" || status == "nok" || status == "not ok") {
        outCaps.lastDiagnostic = "DSX status: " + statusStr;
        return false;
    }

    bool rootConn = false;
    const bool rootKnown = ReadBoolField(json, "isControllerConnected", rootConn);
    if (!rootKnown && FindKeyCI(json, "isControllerConnected") != std::string::npos) return false;
    int rootBat = 0;
    if (ReadIntField(json, "BatteryLevel", rootBat)) {
        outCaps.batteryLevel = rootBat;
    }

    const auto devKeyPos = FindKeyCI(json, "Devices");
    if (devKeyPos == std::string::npos) {
        // Legacy responses describe only the default controller, never an explicit slot.
        outCaps.controllerConnected = rootConn && preferredControllerIndex < 0;
        outCaps.dsxConnectedCount = outCaps.controllerConnected ? 1u : 0u;
    } else {
        if (devKeyPos >= json.size() || json[devKeyPos] != '[') return false;
        const auto arrEnd = FindMatchingBracket(json, devKeyPos, '[', ']');
        if (arrEnd == std::string::npos) return false;
        // Examine the complete list. Keep the same controller across reordered
        // status replies, prefer a named DualSense over legacy untyped entries,
        // and never use -1 (broadcast) when multiple devices could receive it.
        struct Entry {
            int index = -1;
            size_t start = 0, end = 0;
            std::string type, mac;
            int rank = -1;
        } selected;
        const auto stickyMac = NormalizeMac(previousMac);
        std::array<bool, 8> used{};
        size_t cur = json.find_first_not_of(" \r\n\t", devKeyPos + 1);
        while (cur < arrEnd) {
            if (json[cur] != '{') return false;
            const size_t close = FindMatchingBracket(json, cur, '{', '}');
            if (close >= arrEnd) return false;
            Entry entry;
            entry.start = cur;
            entry.end = close + 1;
            cur = json.find_first_not_of(" \r\n\t", entry.end);
            if (cur < arrEnd) {
                if (json[cur] != ',') return false;
                cur = json.find_first_not_of(" \r\n\t", cur + 1);
                if (cur >= arrEnd) return false;
            }
            auto has = [&](const char* key) { return FindKeyCI(json, key, entry.start, entry.end) != std::string::npos; };
            bool online = true;
            if (has("IsConnected") && !ReadBoolField(json, "IsConnected", online, entry.start, entry.end)) return false;
            if (!online || (rootKnown && !rootConn)) continue;
            ++outCaps.dsxConnectedCount;
            if (has("Index")) {
                if (!ReadIntField(json, "Index", entry.index, entry.start, entry.end) ||
                    entry.index < 0 || entry.index > 7 || used[entry.index]) {
                    outCaps.lastDiagnostic = "Invalid or duplicate DSX controller index";
                    return false;
                }
                used[entry.index] = true;
            }
            if (preferredControllerIndex >= 0 && preferredControllerIndex != entry.index) continue;

            if (has("DeviceType") && !ReadStringField(json, "DeviceType", entry.type, entry.start, entry.end)) {
                int type = -1;
                if (!ReadIntField(json, "DeviceType", type, entry.start, entry.end)) return false;
                entry.type = type == 0 ? "DUALSENSE" : type == 1 ? "DUALSENSE_EDGE" : "DeviceType#" + std::to_string(type);
            }
            const auto kind = LowerAscii(entry.type);
            const bool supported = kind.starts_with("dualsense") || kind.starts_with("dual sense") || kind == "ps5";
            if (!supported && !kind.empty()) {
                if (preferredControllerIndex >= 0) outCaps.compatibleDevice = false;
                continue;
            }
            ReadStringField(json, "MacAddress", entry.mac, entry.start, entry.end);
            if (entry.mac.size() >= sizeof(ResetTarget::dsxMac)) return false;

            // Reject a completely empty entry even when the global flag is set.
            if (entry.index < 0 && kind.empty() && entry.mac.empty() && !has("ConnectionType")) continue;
            const auto mac = NormalizeMac(entry.mac);
            entry.rank = entry.index < 0 ? 0 : supported ? 2 : 1;
            if (entry.index >= 0 && !stickyMac.empty() && mac == stickyMac) entry.rank = 4;
            else if (entry.index >= 0 && entry.index == previousIndex && stickyMac.empty()) entry.rank = 3;
            if (entry.rank > selected.rank || (entry.rank == selected.rank && entry.index < selected.index)) {
                selected = std::move(entry);
            }
        }
        if (selected.rank >= 0 && (selected.index >= 0 || outCaps.dsxConnectedCount == 1)) {
            outCaps.controllerConnected = true;
            outCaps.dsxIndex = selected.index;
            outCaps.dsxMac = selected.mac;
            // Stabilize identity across DSX surfaces reporting the same MAC in
            // compact, dashed or lower-case form. Keep legacy opaque IDs verbatim.
            const auto normalized = NormalizeMac(outCaps.dsxMac);
            if (!normalized.empty()) {
                outCaps.dsxMac.clear();
                for (size_t i = 0; i < normalized.size(); i += 2) {
                    if (i) outCaps.dsxMac.push_back(':');
                    outCaps.dsxMac.append(normalized, i, 2);
                }
            }
            outCaps.deviceType = selected.type;
            const size_t start = selected.start, end = selected.end;
            ReadIntField(json, "BatteryLevel", outCaps.batteryLevel, start, end);
            ReadBoolField(json, "IsSupportAT", outCaps.supportsAdaptiveTriggers, start, end);
            ReadBoolField(json, "IsSupportLightBar", outCaps.supportsLightbar, start, end);
            ReadBoolField(json, "IsSupportRumble", outCaps.supportsRumble, start, end);
            ReadBoolField(json, "IsSupportHaptics", outCaps.supportsHdHaptics, start, end);
            std::string conn;
            int code = -1;
            if (ReadStringField(json, "ConnectionType", conn, start, end)) {
                conn = LowerAscii(conn);
                if (conn.find("usb") != std::string::npos) outCaps.connection = ConnectionKind::Usb;
                else if (conn.find("blue") != std::string::npos) outCaps.connection = ConnectionKind::Bluetooth;
                else if (conn.find("dongle") != std::string::npos) outCaps.connection = ConnectionKind::Dongle;
            } else if (ReadIntField(json, "ConnectionType", code, start, end)) {
                if (code == 0) outCaps.connection = ConnectionKind::Usb;
                else if (code == 1) outCaps.connection = ConnectionKind::Bluetooth;
                else if (code == 2) outCaps.connection = ConnectionKind::Dongle;
            }
        } else if (outCaps.dsxConnectedCount > 0) {
            outCaps.lastDiagnostic = "No addressable DualSense at the requested DSX slot";
        }
    }

    // Check all diagnostics. A warning before an invalid instruction is common
    // when a frame contains several commands. Older builds return bare strings.
    size_t diagKeyPos = FindKeyCI(json, "Diagnostics");
    if (diagKeyPos != std::string::npos && diagKeyPos < json.size() && json[diagKeyPos] == '[') {
        size_t arrEnd = FindMatchingBracket(json, diagKeyPos, '[', ']');
        if (arrEnd == std::string::npos) return false;
        for (size_t cur = diagKeyPos + 1; cur < arrEnd;) {
            cur = json.find_first_not_of(" \r\n\t,", cur);
            if (cur >= arrEnd) break;
            std::string code, msg, severity;
            if (json[cur] == '{') {
                const size_t end = FindMatchingBracket(json, cur, '{', '}');
                if (end >= arrEnd) return false;
                ReadStringField(json, "Code", code, cur, end + 1);
                ReadStringField(json, "Message", msg, cur, end + 1);
                ReadStringField(json, "Severity", severity, cur, end + 1);
                cur = end + 1;
            } else if (json[cur] == '"') {
                const size_t end = StringEnd(json, cur);
                if (end >= arrEnd) return false;
                code = json.substr(cur + 1, end - cur - 1);
                cur = end + 1;
            } else {
                break;
            }
            const std::string key = LowerAscii(code);
            const std::string detail = code + (msg.empty() ? "" : (": " + msg));
            if (outCaps.lastDiagnostic.empty()) outCaps.lastDiagnostic = detail;
            if (key == "nocontroller" || key == "controllernotfound") {
                outCaps.controllerConnected = false;
                outCaps.connection = ConnectionKind::Disconnected;
            } else if (key.starts_with("invalid") || key.starts_with("error") ||
                       key.ends_with("failed") || LowerAscii(severity) == "error") {
                outCaps.lastDiagnostic = detail;
                outCaps.controllerConnected = false;
                return false;
            }
        }
    }

    return true;
}

ResetTarget DsxOutputTarget(const BackendCapabilities& caps, ResetBackend backend,
                            uint32_t serverPid, uint16_t udpPort) {
    ResetTarget result{};
    if (!caps.controllerConnected || !caps.compatibleDevice ||
        caps.dsxMac.size() >= std::size(result.dsxMac)) return result;
    result.backend = backend;
    result.controllerIndex = caps.dsxIndex;
    result.serverPid = serverPid;
    result.udpPort = udpPort;
    std::copy(caps.dsxMac.begin(), caps.dsxMac.end(), result.dsxMac);
    return result;
}

uint16_t DiscoverDsxUdpPort() {
    wchar_t localAppData[MAX_PATH] = {};
    const auto pathLength = GetEnvironmentVariableW(L"LOCALAPPDATA", localAppData, MAX_PATH);
    if (pathLength && pathLength < MAX_PATH) {
        std::wstring p = std::wstring(localAppData) + L"\\DSX\\DSX_UDP_PortNumber.txt";
        FILE* f = nullptr;
        if (_wfopen_s(&f, p.c_str(), L"r") == 0 && f) {
            char buf[32] = {};
            if (std::fgets(buf, sizeof(buf), f)) {
                int port = std::atoi(buf);
                std::fclose(f);
                if (port >= 1024 && port <= 65535) return static_cast<uint16_t>(port);
            } else {
                std::fclose(f);
            }
        }
    }
    return 6969;
}

} // namespace bsi_ds
