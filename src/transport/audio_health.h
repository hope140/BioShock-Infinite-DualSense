#pragma once

#include "transport/device_identity.h"

#include <algorithm>
#include <cstdint>
#include <cwctype>
#include <string>

namespace bsi_ds::audio {

struct EndpointIdentity {
    std::wstring containerId;
    std::string mac;
    bool physicalUsb = false;
    bool virtualDevice = false;
};

inline bool SameContainer(const std::wstring& a, const std::wstring& b) {
    return !a.empty() && a.size() == b.size() &&
           std::equal(a.begin(), a.end(), b.begin(), [](wchar_t x, wchar_t y) {
               return std::towupper(x) == std::towupper(y);
           });
}

// DSX may present Sony USB identifiers even though the parent bus is virtual.
// Trust the adapter device tree over the endpoint display name or report type.
inline EndpointIdentity IdentifyAdapter(const DeviceBinding& adapter, const std::wstring& fallbackContainer,
                                        bool sonyUsb, bool virtualBus) {
    EndpointIdentity id{};
    id.containerId = adapter.containerId.empty() ? fallbackContainer : adapter.containerId;
    id.mac = adapter.mac;
    id.virtualDevice = adapter.virtualHid || virtualBus;
    id.physicalUsb = sonyUsb && !id.virtualDevice;
    return id;
}

// Endpoint order varies after hot-plug. Do not resolve a tie by picking the first
// Windows device. DSX's virtual audio and virtual HID can have different containers.
inline int MatchScore(const DeviceBinding& pad, const EndpointIdentity& endpoint) {
    if (pad.ambiguous) return 0;
    const bool sameContainer = SameContainer(pad.containerId, endpoint.containerId);
    const bool remote = pad.bluetooth || pad.virtualHid;
    if (remote && endpoint.physicalUsb && !sameContainer) return 0;
    if (!pad.mac.empty() && !endpoint.mac.empty() && pad.mac != endpoint.mac) return 0;
    if (sameContainer) return 4;
    if (pad.multiple) return 0;
    if (!pad.mac.empty() && pad.mac == endpoint.mac) return 3;
    if (remote) return endpoint.virtualDevice ? 1 : 0;
    if (!pad.containerId.empty() && !endpoint.containerId.empty()) return 0;
    // Unbound hardware probes and a single USB pad can use a unique physical
    // endpoint if Windows omits the container. Never claim a leftover virtual pad.
    return endpoint.physicalUsb ? 2 : 0;
}

struct EndpointChoice {
    int best = 0;
    bool ambiguous = false;

    bool Consider(int score) {
        if (!score || score < best) return false;
        if (score == best) {
            ambiguous = true;
            return false;
        }
        best = score;
        ambiguous = false;
        return true;
    }
    bool Unique() const { return best > 0 && !ambiguous; }
};

// One instance per WASAPI stream. Only releases after Start count as progress.
// Deliberate silence also advances the stream while a muted endpoint is monitored.
class StreamHealth {
public:
    static constexpr uint64_t kStallMs = 250;
    static constexpr unsigned kResumeWrites = 3;

    explicit StreamHealth(uint64_t now) : lastProgress_(now) {}

    static bool Fresh(uint64_t now, uint64_t at) {
        return now >= at && now - at < kStallMs;
    }

    bool Stalled(uint64_t now) const { return !Fresh(now, lastProgress_); }
    bool Ready() const { return writes_ == kResumeWrites; }

    void Mute() { writes_ = 0; }

    bool Commit(uint64_t now, bool released, bool audible) {
        if (!released || Stalled(now)) {
            writes_ = 0;
            return false;
        }
        lastProgress_ = now;
        if (!audible) Mute();
        else if (writes_ < kResumeWrites) ++writes_;
        return true;
    }

private:
    uint64_t lastProgress_;
    unsigned writes_ = 0;
};

} // namespace bsi_ds::audio
