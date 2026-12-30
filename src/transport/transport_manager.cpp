#include "transport/transport_manager.h"
#include "common/logger.h"

#include <windows.h>
#include <tlhelp32.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <string>

namespace bsi_ds {
namespace {

constexpr uint64_t kConnectedProbeIntervalMs = 2000;
constexpr uint64_t kLiveConnectedProbeIntervalMs = 8000;
constexpr uint64_t kDisconnectedProbeIntervalMs = 1200;
constexpr uint64_t kDsxReclaimCheckMs = 3000;
constexpr uint64_t kDsxProfileCacheTtlMs = 15000;

const char* ConnName(ConnectionKind k) {
    switch (k) {
        case ConnectionKind::Usb: return "USB";
        case ConnectionKind::Bluetooth: return "Bluetooth";
        case ConnectionKind::Dongle: return "Dongle";
        default: return "Disconnected";
    }
}

std::string ReadWholeFileLimited(const std::wstring& path) {
    FILE* f = nullptr;
    if (_wfopen_s(&f, path.c_str(), L"rb") != 0 || !f) return {};
    std::string out;
    char buf[4096];
    size_t n = 0;
    while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0) {
        out.append(buf, n);
        if (out.size() > 512 * 1024) break;
    }
    std::fclose(f);
    return out;
}

std::wstring FindRunningDsxDirectory() {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return {};
    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    DWORD dsxPid = 0;
    if (Process32FirstW(snap, &pe)) {
        do {
            if (_wcsicmp(pe.szExeFile, L"DSX.exe") == 0) {
                dsxPid = pe.th32ProcessID;
                break;
            }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    if (dsxPid == 0) return {};

    HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, dsxPid);
    if (!proc) return {};
    wchar_t img[MAX_PATH * 2] = {};
    DWORD len = MAX_PATH * 2;
    std::wstring dir;
    if (QueryFullProcessImageNameW(proc, 0, img, &len)) {
        std::wstring full(img, len);
        const size_t slash = full.find_last_of(L"\\/");
        if (slash != std::wstring::npos) dir = full.substr(0, slash);
    }
    CloseHandle(proc);
    return dir;
}

bool ExtractJsonStringValue(const std::string& json, const char* key, std::string& outVal) {
    const std::string needle = std::string("\"") + key + "\"";
    const size_t pos = json.find(needle);
    if (pos == std::string::npos) return false;
    const size_t colon = json.find(':', pos + needle.size());
    if (colon == std::string::npos) return false;
    const size_t q1 = json.find('"', colon + 1);
    if (q1 == std::string::npos) return false;
    const size_t q2 = json.find('"', q1 + 1);
    if (q2 == std::string::npos) return false;
    outVal = json.substr(q1 + 1, q2 - q1 - 1);
    return true;
}

bool ExtractJsonBoolValue(const std::string& json, const char* key, bool& outVal) {
    const std::string needle = std::string("\"") + key + "\"";
    const size_t pos = json.find(needle);
    if (pos == std::string::npos) return false;
    const size_t colon = json.find(':', pos + needle.size());
    if (colon == std::string::npos) return false;
    size_t p = colon + 1;
    while (p < json.size() && (json[p] == ' ' || json[p] == '\t' || json[p] == '\r' || json[p] == '\n')) ++p;
    if (json.compare(p, 4, "true") == 0) { outVal = true; return true; }
    if (json.compare(p, 5, "false") == 0) { outVal = false; return true; }
    return false;
}

// Detects DSX+ Virtual DualSense native passthrough profiles (e.g. "Wireless Native Default"
// where ActiveVirtualDevice="DUALSENSE", UseGameFeedbackPassthrough=true, UseDualSenseTriggers=true,
// and SendOutputData=false). In that mode DSX suppresses UDP trigger output and forwards native
// Sony USB 0x02 HID output reports written to the Virtual USB DualSense straight to the controller.
bool IsDsxProfileUsingNativeVirtualPassthrough() {
    const std::wstring dsxDir = FindRunningDsxDirectory();
    if (dsxDir.empty()) return false;

    const std::string devInfo = ReadWholeFileLimited(dsxDir + L"\\DSX_Savefile\\Configuration Files\\Devices Info\\DevicesInfoList.json");
    if (devInfo.empty()) return false;

    std::string profileName;
    // This old file format does not reliably map profiles to DSX slots.
    // Never use an arbitrary first entry from a multi-controller profile list.
    if (devInfo.find("\"profile_name\"") != devInfo.rfind("\"profile_name\"") ||
        !ExtractJsonStringValue(devInfo, "profile_name", profileName) || profileName.empty() ||
        profileName.find_first_of("\\/:") != std::string::npos || profileName.find('\0') != std::string::npos) {
        return false;
    }

    const int wLen = MultiByteToWideChar(CP_UTF8, 0, profileName.data(), static_cast<int>(profileName.size()), nullptr, 0);
    if (wLen <= 0) return false;
    std::wstring wProfile(static_cast<size_t>(wLen), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, profileName.data(), static_cast<int>(profileName.size()), wProfile.data(), wLen);

    const std::string profJson = ReadWholeFileLimited(dsxDir + L"\\DSX_Savefile\\Configuration Files\\Controller Profiles\\" + wProfile + L".dsx");
    if (profJson.empty()) return false;

    std::string virtDev;
    bool sendOut = true;
    bool passthrough = false;
    bool useTriggers = false;
    ExtractJsonStringValue(profJson, "ActiveVirtualDevice", virtDev);
    ExtractJsonBoolValue(profJson, "SendOutputData", sendOut);
    ExtractJsonBoolValue(profJson, "UseGameFeedbackPassthrough", passthrough);
    ExtractJsonBoolValue(profJson, "UseDualSenseTriggers", useTriggers);

    return (virtDev == "DUALSENSE") && passthrough && useTriggers && !sendOut;
}

bool IsDsxProfileUsingNativeVirtualPassthroughCached(uint64_t nowMs) {
    static uint64_t sLastCheckMs = 0;
    static bool sCachedResult = false;
    if (sLastCheckMs != 0 && nowMs >= sLastCheckMs && (nowMs - sLastCheckMs) < kDsxProfileCacheTtlMs) {
        return sCachedResult;
    }
    sCachedResult = IsDsxProfileUsingNativeVirtualPassthrough();
    sLastCheckMs = nowMs ? nowMs : 1;
    return sCachedResult;
}

} // namespace

TransportManager::TransportManager(const ModConfig& cfg) : cfg_(cfg) {
    pipeBackend_ = std::make_unique<DsxPipeBackend>(cfg_.dsxControllerIndex);
    udpBackend_ = std::make_unique<DsxUdpBackend>(cfg_.dsxControllerIndex, cfg_.dsxUdpPortOverride);
    hidBackend_ = std::make_unique<DualSenseHidBackend>();
}

TransportManager::TransportManager(const ModConfig& cfg,
                                   std::unique_ptr<IControllerBackend> primaryOverride,
                                   std::unique_ptr<IControllerBackend> fallbackOverride,
                                   std::vector<DeviceBinding> simulatedDevices)
    : cfg_(cfg), usingTestOverrides_(true), simulatedDevices_(std::move(simulatedDevices)),
      udpBackend_(std::move(primaryOverride)), hidBackend_(std::move(fallbackOverride)) {}

TransportManager::~TransportManager() {
    if (!detached_) {
        Shutdown();
    }
}

void TransportManager::UpdateConfig(const ModConfig& cfg) {
    const bool transportChanged =
        cfg_.transportMode != cfg.transportMode ||
        cfg_.directHidFallback != cfg.directHidFallback ||
        cfg_.dsxControllerIndex != cfg.dsxControllerIndex ||
        cfg_.preferredDevice != cfg.preferredDevice ||
        cfg_.dsxUdpPortOverride != cfg.dsxUdpPortOverride;
    cfg_ = cfg;
    if (transportChanged) {
        ++generation_;
        RetireOwner();
        active_ = nullptr;
        if (!usingTestOverrides_) {
            if (pipeBackend_) pipeBackend_->Shutdown();
            if (udpBackend_) udpBackend_->Shutdown();
            if (hidBackend_) hidBackend_->Shutdown();
            pipeBackend_ = std::make_unique<DsxPipeBackend>(cfg_.dsxControllerIndex);
            udpBackend_ = std::make_unique<DsxUdpBackend>(cfg_.dsxControllerIndex, cfg_.dsxUdpPortOverride);
            hidBackend_ = std::make_unique<DualSenseHidBackend>();
        }
        caps_ = BackendCapabilities{};
        syncPending_ = false;
        lastProbeMs_ = 0;
        lastDsxCheckMs_ = 0;
        retryVirtualAfterMs_ = 0;
        detached_ = false;
        usingDsxVirtualHid_ = false;
    }
}

void TransportManager::LogTransition(const BackendCapabilities& prev, const BackendCapabilities& cur) {
    if (prev.backendName != cur.backendName ||
        prev.controllerConnected != cur.controllerConnected ||
        prev.connection != cur.connection || prev.dsxIndex != cur.dsxIndex ||
        prev.binding != cur.binding ||
        prev.supportsHdHaptics != cur.supportsHdHaptics) {
        log::Info("Transport: backend=%s reachable=%d connected=%d conn=%s dev=%s slot=%d bound=%d ambiguous=%d AT=%d HD=%d Rumble=%d RGB=%d bat=%d%%",
                  cur.backendName.empty() ? "none" : cur.backendName.c_str(),
                  cur.serverReachable ? 1 : 0,
                  cur.controllerConnected ? 1 : 0,
                  ConnName(cur.connection),
                  cur.deviceType.empty() ? "-" : cur.deviceType.c_str(),
                  cur.dsxIndex, !cur.binding.hidPath.empty(), cur.binding.ambiguous,
                  cur.supportsAdaptiveTriggers ? 1 : 0,
                  cur.supportsHdHaptics ? 1 : 0,
                  cur.supportsRumble ? 1 : 0,
                  cur.supportsLightbar ? 1 : 0,
                  cur.batteryLevel);
    }
    if (!cur.lastDiagnostic.empty() && cur.lastDiagnostic != lastLoggedDiag_) {
        // Don't spam benign NoController while waiting for plug-in
        if (cur.lastDiagnostic.find("NoController") == std::string::npos) {
            log::Info("Transport diagnostic [%s]: %s", cur.backendName.c_str(), cur.lastDiagnostic.c_str());
        }
        lastLoggedDiag_ = cur.lastDiagnostic;
    }
}

bool TransportManager::ProbeHid(const DeviceBinding& binding, BackendCapabilities& out) {
    if (!hidBackend_ || binding.ambiguous) return false;
    const bool mock = usingTestOverrides_ && simulatedDevices_.empty();
    if (!mock && (binding.hidPath.empty() || binding.outputLength != (binding.bluetooth ? 78 : 48))) return false;
    if (owner_ == hidBackend_.get() && resetTarget_.backend == ResetBackend::Hid &&
        MakeHidResetTarget(binding) != resetTarget_) {
        RetireOwner(); // a reused path can now belong to a different device
    }
    hidBackend_->SetBinding(binding);
    if (!hidBackend_->ProbeStatus(out) || !out.controllerConnected || !out.compatibleDevice) return false;
    if (!mock && out.binding.hidPath != binding.hidPath) return false;
    return true;
}

void TransportManager::BindDsx(BackendCapabilities& probe,
                               const std::vector<DeviceBinding>& devices, uint64_t nowMs) {
    DeviceBinding request{};
    request.dsxIndex = probe.dsxIndex;
    request.bluetooth = probe.connection == ConnectionKind::Bluetooth;
    request.mac = NormalizeMac(probe.dsxMac);
    request.multiple = probe.dsxConnectedCount > 1 || devices.size() > 1;
    request.ambiguous = true;
    probe.binding = request;
    if (!probe.controllerConnected || !probe.compatibleDevice) return;
    request.ambiguous = false;

    // A physical USB pad is never evidence of DSX virtual passthrough.
    // A lone unnumbered virtual endpoint is safe only with one DSX device.
    const bool single = probe.dsxConnectedCount == 1;
    const auto virt = SelectDualSense(devices, request, true, single);
    if (!virt.ambiguous && !virt.hidPath.empty()) {
        const bool preferVirtual = request.bluetooth || (single && !usingTestOverrides_ &&
                                                       IsDsxProfileUsingNativeVirtualPassthroughCached(nowMs));
        if (preferVirtual) {
            probe.binding = virt;
            if (cfg_.transportMode == TransportMode::Auto && nowMs >= retryVirtualAfterMs_) {
                BackendCapabilities hid{};
                if (ProbeHid(virt, hid) && hid.connection == ConnectionKind::Usb) {
                    active_ = hidBackend_.get();
                    usingDsxVirtualHid_ = true;
                    probe.backendName = "DSX-VirtualHID";
                    probe.supportsAdaptiveTriggers = hid.supportsAdaptiveTriggers;
                    probe.supportsLightbar = hid.supportsLightbar;
                    probe.supportsRumble = hid.supportsRumble;
                } else {
                    retryVirtualAfterMs_ = nowMs + kDsxReclaimCheckMs;
                    if (hidBackend_ && owner_ != hidBackend_.get()) hidBackend_->Shutdown();
                }
            }
            return;
        }
    }

    std::vector<DeviceBinding> physical;
    for (const auto& candidate : devices) {
        if (candidate.virtualHid) continue;
        if (probe.connection == ConnectionKind::Bluetooth && !candidate.bluetooth) continue;
        if (probe.connection == ConnectionKind::Usb && candidate.bluetooth) continue;
        physical.push_back(candidate);
    }
    if (request.mac.empty() && !single) return;
    // Permit a single legacy, unnumbered physical interface of the same bus,
    // but never override a known MAC that disagrees with the DSX device.
    if (single && devices.size() == 1 && physical.size() == 1 && physical.front().mac.empty() &&
        (probe.connection == ConnectionKind::Bluetooth || probe.connection == ConnectionKind::Usb)) {
        request.mac.clear();
    }
    const auto selected = SelectDualSense(physical, request);
    if (!selected.ambiguous && !selected.hidPath.empty()) probe.binding = selected;
}

IControllerBackend* TransportManager::SelectActiveBackend(uint64_t nowMs, const Discovery* survey) {
    const auto prev = caps_;
    auto* last = active_;
    const bool direct = cfg_.transportMode == TransportMode::DirectHid;
    const bool automatic = cfg_.transportMode == TransportMode::Auto;
    const bool retryDsx = !direct && (!survey || survey->checkDsx) &&
                                      (last != hidBackend_.get() || usingDsxVirtualHid_ ||
                                       !last || nowMs - lastDsxCheckMs_ >= kDsxReclaimCheckMs);
    const auto initial = (survey || usingTestOverrides_) ? std::vector<DeviceBinding>{} : EnumerateDualSenseDevices();
    const auto& devices = survey ? survey->devices : usingTestOverrides_ ? simulatedDevices_ : initial;
    active_ = nullptr;
    usingDsxVirtualHid_ = false;
    caps_ = {};

    bool reachable = false;
    auto probeDsx = [&](IControllerBackend* backend) {
        if (!backend) return false;
        BackendCapabilities probe{};
        const bool ok = backend->ProbeStatus(probe);
        if (!probe.serverReachable) return false;
        reachable = true;
        if (!ok) {
            caps_ = probe;
            caps_.controllerConnected = false;
            caps_.binding.ambiguous = true;
            return false;
        }
        active_ = backend;
        if (cfg_.dsxControllerIndex >= 0 && probe.dsxIndex != cfg_.dsxControllerIndex) {
            probe.controllerConnected = false;
            probe.lastDiagnostic = "Requested DSX slot is not connected";
        }
        BindDsx(probe, devices, nowMs);
        caps_ = std::move(probe);
        return true;
    };

    if (retryDsx) {
        lastDsxCheckMs_ = nowMs;
        // Stick to a responsive transport. In particular, do not switch a
        // stable UDP session whenever the pipe becomes briefly available.
        const bool allowPipe = cfg_.transportMode != TransportMode::DsxUdp;
        const bool udpFirst = last && last == udpBackend_.get();
        if (udpFirst) {
            if (!probeDsx(udpBackend_.get()) && allowPipe) probeDsx(pipeBackend_.get());
        } else {
            if (!allowPipe || !probeDsx(pipeBackend_.get())) probeDsx(udpBackend_.get());
        }
    }

    // With DSX offline, a unique read-only HID can still supply input even
    // when HID writes are disabled. Never substitute for a missing DSX slot.
    const bool allowRead = !reachable && (cfg_.dsxControllerIndex < 0 || !cfg_.preferredDevice.empty());
    const bool allowWrite = direct || (automatic && cfg_.directHidFallback);
    if (!active_ && (direct || allowRead)) {
        auto request = ParseDevicePreference(cfg_.preferredDevice);
        if (cfg_.preferredDevice.empty() && last == hidBackend_.get() && !prev.binding.hidPath.empty()) {
            // Adding another pad must not steal a working direct route.
            request.hidPath = prev.binding.hidPath;
            request.containerId = prev.binding.containerId;
            request.mac = prev.binding.mac;
        }
        auto selected = SelectDualSense(devices, request);
        BackendCapabilities probe{};
        if (allowWrite && ProbeHid(selected, probe)) {
            active_ = hidBackend_.get();
            caps_ = std::move(probe);
        } else {
            caps_.binding = std::move(selected); // A read-only input interface may still work.
            if (caps_.binding.ambiguous) caps_.lastDiagnostic = "No unique matching DualSense HID";
        }
    } else if (!active_) {
        caps_.binding.ambiguous = true;
    }

    if (!last && active_ && owner_ && owner_ != active_) {
        // A failed write cleared active_ but did not relinquish ownership.
        // Try to release that exact target before the first write on a new route.
        RetireOwner();
    }
    if (last && last != active_) {
        if (owner_ == last) RetireOwner();
        last->Shutdown();
    }
    LogTransition(prev, caps_);
    return active_;
}

bool TransportManager::PollConnection(uint64_t nowMs) {
    if (active_) {
        active_->TickTimers(nowMs);
        // A timed stop can fail without a normal ApplyFrame call. The HID
        // backend drops the failed handle; do not keep advertising a live route.
        if (owner_ == active_ && resetTarget_.backend == ResetBackend::Hid &&
            SelectedTarget().backend == ResetBackend::None) {
            caps_.controllerConnected = false;
            lastProbeMs_ = 0;
        }
    }
    const uint64_t connectedInterval = usingTestOverrides_ ? kConnectedProbeIntervalMs : kLiveConnectedProbeIntervalMs;
    const uint64_t interval = IsDualSenseActive() ? connectedInterval : kDisconnectedProbeIntervalMs;
    if (lastProbeMs_ && nowMs - lastProbeMs_ < interval) return NeedsSync();

    // Slow HID enumeration and discovery of a previously absent DSX server
    // must not delay a live pad's writes or motor stop. No live handle crosses
    // threads. The owner still validates a candidate before switching to it.
    Discovery ready;
    const bool background = !usingTestOverrides_ && IsDualSenseActive();
    if (background) {
        try {
            if (!discovery_.valid()) {
                const bool reclaim = active_ == hidBackend_.get() && !usingDsxVirtualHid_ &&
                                     cfg_.transportMode == TransportMode::Auto;
                discovery_ = std::async(std::launch::async, [reclaim, cfg = cfg_, serial = generation_] {
                    Discovery result{EnumerateDualSenseDevices(), true, serial};
                    if (reclaim) {
                        BackendCapabilities status{};
                        DsxPipeBackend pipe(cfg.dsxControllerIndex);
                        pipe.ProbeStatus(status);
                        if (!status.serverReachable) {
                            DsxUdpBackend udp(cfg.dsxControllerIndex, cfg.dsxUdpPortOverride);
                            udp.ProbeStatus(status);
                        }
                        result.checkDsx = status.serverReachable;
                    }
                    return result;
                });
                return NeedsSync();
            }
            if (discovery_.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready)
                return NeedsSync();
            ready = discovery_.get();
            if (ready.generation != generation_) return NeedsSync();
        } catch (...) {
            lastProbeMs_ = nowMs;
            log::Error("Background discovery failed. Keeping the active route until the next probe.");
            return NeedsSync();
        }
    } else {
        ++generation_; // A reconnect invalidates an outstanding scan.
    }
    lastProbeMs_ = nowMs;
    RetryRetired(false);
    auto* previous = active_;
    const auto original = caps_;
    const auto previousTarget = SelectedTarget();
    SelectActiveBackend(nowMs, background ? &ready : nullptr);
    if (IsDualSenseActive() && active_ &&
        (!original.controllerConnected || !original.compatibleDevice || previous != active_ ||
         original.connection != caps_.connection || original.backendName != caps_.backendName ||
         original.dsxIndex != caps_.dsxIndex || original.dsxMac != caps_.dsxMac ||
         original.binding != caps_.binding || previousTarget != SelectedTarget())) {
        syncPending_ = true;
    }
    return NeedsSync();
}

bool TransportManager::SendFrame(const ControllerOutputFrame& frame, uint64_t nowMs) {
    if (frame.resetToUserProfile) {
        if (ResetController()) return true;
        // Keep ownership for recovery. Avoid hammering a failed backend on every tick.
        if (owner_ && owner_ == active_) caps_.controllerConnected = false;
        return false;
    }
    if (!frame.hasLeftTrigger && !frame.hasRightTrigger && !frame.hasHapticPulse &&
        !frame.hasPlayerLed && !frame.hasLightbar && !frame.stopHaptics &&
        !(frame.hasAudioRouting && frame.audioRoutingGain > 0)) return false;
    if (!active_) {
        if (lastProbeMs_ && nowMs - lastProbeMs_ < kDisconnectedProbeIntervalMs) return false;
        SelectActiveBackend(nowMs);
        if (!active_) return false;
    }
    if (!IsDualSenseActive()) return false;

    const BackendCapabilities prev = caps_;
    const auto intended = SelectedTarget();
    BackendCapabilities next{};
    if (!active_->ApplyFrame(frame, next) || !next.controllerConnected || !next.compatibleDevice ||
        intended != active_->OutputTarget(next)) {
        // Backend dropped (e.g., DSX restarted or USB unplugged); clear connection and retry on next poll
        if (usingDsxVirtualHid_) retryVirtualAfterMs_ = nowMs + kDsxReclaimCheckMs;
        caps_ = next;
        caps_.binding = prev.binding;
        caps_.controllerConnected = false;
        syncPending_ = true;
        active_ = nullptr;
        usingDsxVirtualHid_ = false;
        LogTransition(prev, caps_);
        return false;
    }

    if (usingDsxVirtualHid_) {
        caps_.controllerConnected = next.controllerConnected;
        caps_.serverReachable = true;
        caps_.backendName = "DSX-VirtualHID";
    } else {
        caps_ = next;
        caps_.binding = prev.binding;
    }
    // A DSX server may replace a slot in place without a transport change.
    // Its new occupant must never receive the former occupant's reset.
    if (owner_ && resetTarget_ != intended) {
        if (resetTarget_.backend != ResetBackend::None) {
            retired_.push_back({resetTarget_, usingTestOverrides_ ? owner_ : nullptr});
        }
    }
    owner_ = active_;
    resetTarget_ = intended;
    std::erase_if(retired_, [&](const auto& record) { return record.target == intended; });
    syncPending_ = false;
    LogTransition(prev, caps_);
    return true;
}

void TransportManager::RetireOwner() {
    if (!owner_ || ResetController() || ResetController()) return;
    // Both attempts re-check identity. Keep failed releases separate from the
    // next successful write, preserving the last known target for the watchdog.
    if (resetTarget_.backend != ResetBackend::None) {
        retired_.push_back({resetTarget_, usingTestOverrides_ ? owner_ : nullptr});
        log::Info("Transport: prior output pending a verified reset.");
    }
    owner_ = nullptr;
}

void TransportManager::RetryRetired(bool closing) {
    // A new route may drive the same physical pad over another transport.
    // Only retry during an idle interval. Never reuse the active backend's
    // current index or open an unqualified target for recovery.
    if (retired_.empty() || owner_ || detached_ || (!closing && active_)) return;
    auto retry = [&](const RetiredOutput& entry) {
        const auto& target = entry.target;
        if (usingTestOverrides_) {
            return entry.simulated && ResetMatchingTarget(*entry.simulated, target);
        }
        switch (target.backend) {
            case ResetBackend::Hid: {
                if (!target.hidPath[0]) return false;
                DualSenseHidBackend hid;
                return ResetMatchingTarget(hid, target);
            }
            case ResetBackend::DsxUdp: {
                if (!target.udpPort || !target.dsxMac[0]) return false;
                DsxUdpBackend udp(target.controllerIndex, target.udpPort);
                return ResetMatchingTarget(udp, target);
            }
            case ResetBackend::DsxPipe: {
                if (!target.serverPid || !target.dsxMac[0]) return false;
                DsxPipeBackend pipe(target.controllerIndex);
                return ResetMatchingTarget(pipe, target);
            }
            default: return false;
        }
    };
    // Limit retries for unplugged controllers and never block every poll on one.
    for (auto it = retired_.begin(); it != retired_.end();) {
        const bool released = retry(*it);
        if (released && it->target == resetTarget_) resetTarget_ = {};
        if (released || closing || ++it->retries >= 2) it = retired_.erase(it);
        else ++it;
    }
}

bool TransportManager::ResetController() {
    syncPending_ = false;
    if (!owner_) return resetTarget_.backend == ResetBackend::None;
    // Test-only backends may lack hardware identifiers.
    const bool ok = usingTestOverrides_ && resetTarget_.backend == ResetBackend::None
                        ? owner_->ResetToDefault()
                        : ResetMatchingTarget(*owner_, resetTarget_);
    if (!ok) return false;
    owner_ = nullptr;
    resetTarget_ = {};
    return true;
}

void TransportManager::Shutdown() {
    if (!detached_) {
        ResetController();
        RetryRetired(true);
    }
    if (pipeBackend_) pipeBackend_->Shutdown();
    if (udpBackend_) udpBackend_->Shutdown();
    if (hidBackend_) hidBackend_->Shutdown();
    active_ = nullptr;
    owner_ = nullptr;
    usingDsxVirtualHid_ = false;
    caps_ = BackendCapabilities{};
    syncPending_ = false;
}

void TransportManager::DetachWithoutReset() {
    detached_ = true;
    retired_.clear();
    if (pipeBackend_) pipeBackend_->DetachWithoutReset();
    if (udpBackend_) udpBackend_->DetachWithoutReset();
    if (hidBackend_) hidBackend_->DetachWithoutReset();
    active_ = nullptr;
    owner_ = nullptr;
    resetTarget_ = {};
    usingDsxVirtualHid_ = false;
    caps_ = BackendCapabilities{};
    syncPending_ = false;
}

} // namespace bsi_ds
