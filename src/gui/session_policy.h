#pragma once

#include "common/game_state.h"
#include "transport/controller_backend.h"

#include <algorithm>
#include <cstdint>
#include <string>

namespace bsi_gui {

// A pulse must not inherit continuous sources from the visual preview.
inline bsi_ds::GameStateSnapshot PulseSnapshot(bsi_ds::GameStateSnapshot state) {
    state.weaponFiring = false;
    state.vigorHolding = false;
    state.vigorFireMode = 0;
    state.vigorHoldSeconds = 0;
    state.onSkyline = false;
    state.horizontalSpeedUu = 0;
    state.health = state.maxHealth;
    return state;
}

inline bsi_ds::ControllerOutputFrame PulseOnly(const bsi_ds::ControllerOutputFrame& frame) {
    bsi_ds::ControllerOutputFrame pulse{};
    pulse.hasHapticPulse = frame.hasHapticPulse;
    pulse.haptic = frame.haptic;
    pulse.hapticEventMs = frame.hapticEventMs;
    return pulse;
}

struct OutputDeadline {
    uint64_t stopAtMs = 0;
    bool live = false;
    bool controller = false;

    void Arm(uint64_t nowMs, bool continuous, bool sentToController, int durationMs = 0) {
        live = continuous;
        controller |= sentToController;
        // The mixer has finite voices. Let their tails play before the safety reset.
        const int timeoutMs = live ? 500 : (sentToController ? std::clamp(durationMs, 20, 5000) : 1000);
        stopAtMs = nowMs + timeoutMs;
    }

    bool Expired(uint64_t nowMs) const { return stopAtMs && nowMs >= stopAtMs; }
};

// Launching Steam can take several seconds after the launcher task returns.
class LaunchWait {
public:
    void Begin() { waiting_ = true; expiresMs_ = 0; }
    void Finish(bool success, uint64_t nowMs) {
        if (!success) waiting_ = false;
        if (waiting_) expiresMs_ = nowMs + 60000;
    }
    bool Pending(bool gameRunning, uint64_t nowMs) {
        if (gameRunning || (expiresMs_ && nowMs >= expiresMs_)) waiting_ = false;
        return waiting_;
    }

private:
    bool waiting_ = false;
    uint64_t expiresMs_ = 0;
};

inline std::wstring GameConfigPath(const std::wstring& dir) {
    if (dir.empty()) return {};
    return dir + ((dir.back() == L'\\' || dir.back() == L'/') ? L"" : L"\\") + L"bsi_dualsense.ini";
}

inline bool CanSaveConfig(const std::wstring& loadedPath, const std::wstring& gameDir, bool gameValid,
                          const std::wstring& repoIni, bool syncTemplate) {
    if (loadedPath.empty()) return false;
    return gameValid ? loadedPath == GameConfigPath(gameDir) : syncTemplate && loadedPath == repoIni;
}

// Quote a single argument for CreateProcessW, including paths ending in a backslash.
inline std::wstring QuoteArgument(const std::wstring& arg) {
    std::wstring result = L"\"";
    size_t slashes = 0;
    for (wchar_t c : arg) {
        if (c == L'\\') {
            ++slashes;
            continue;
        }
        result.append(c == L'"' ? slashes * 2 + 1 : slashes, L'\\');
        result += c;
        slashes = 0;
    }
    result.append(slashes * 2, L'\\');
    return result + L"\"";
}

} // namespace bsi_gui
