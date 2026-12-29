#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>

#include "transport/dsx_udp_backend.h"
#include "transport/dsx_protocol.h"

#include <cstring>

namespace bsi_ds {

DsxUdpBackend::DsxUdpBackend(int controllerIndex, uint16_t portOverride, const std::string& host)
    : controllerIndex_(controllerIndex), portOverride_(portOverride), host_(host) {
    port_ = (portOverride_ != 0) ? portOverride_ : DiscoverDsxUdpPort();
}

DsxUdpBackend::~DsxUdpBackend() {
    Shutdown();
}

bool DsxUdpBackend::EnsureSocket() {
    if (sock_ != INVALID_SOCKET) return true;
    if (!wsaInit_) {
        WSADATA wsa{};
        if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return false;
        wsaInit_ = true;
    }
    SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == INVALID_SOCKET) return false;

    DWORD tv = static_cast<DWORD>(timeoutMs_);
    if (setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&tv), sizeof(tv)) ||
        setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&tv), sizeof(tv))) {
        closesocket(s);
        return false;
    }
    sock_ = static_cast<uintptr_t>(s);
    return true;
}

bool DsxUdpBackend::ExchangeJson(const std::string& reqJson, BackendCapabilities& outCaps, bool refreshPort) {
    outCaps = {};
    outCaps.backendName = Name();
    if (portOverride_ == 0 && (refreshPort || port_ == 0)) {
        port_ = DiscoverDsxUdpPort();
    }
    if (!EnsureSocket()) return false;

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port_);
    if (inet_pton(AF_INET, host_.c_str(), &addr.sin_addr) != 1) return false;

    SOCKET s = static_cast<SOCKET>(sock_);
    // Drain any stale queued responses so our reply corresponds to this request
    u_long avail = 0;
    char drainBuf[2048];
    while (ioctlsocket(s, FIONREAD, &avail) == 0 && avail > 0) {
        sockaddr_in dummy{};
        int dummyLen = sizeof(dummy);
        if (recvfrom(s, drainBuf, sizeof(drainBuf), 0, reinterpret_cast<sockaddr*>(&dummy), &dummyLen) <= 0) break;
    }

    int sent = sendto(s, reqJson.data(), static_cast<int>(reqJson.size()), 0,
                      reinterpret_cast<const sockaddr*>(&addr), sizeof(addr));
    if (sent != static_cast<int>(reqJson.size())) {
        outCaps.serverReachable = false;
        return false;
    }

    char recvBuf[8192];
    sockaddr_in from{};
    int fromLen = sizeof(from);
    int recvd = recvfrom(s, recvBuf, static_cast<int>(sizeof(recvBuf) - 1), 0,
                         reinterpret_cast<sockaddr*>(&from), &fromLen);
    if (recvd <= 0) {
        // A reply arriving after the receive deadline must not acknowledge the next write.
        closesocket(s);
        sock_ = INVALID_SOCKET;
        outCaps.serverReachable = false;
        if (portOverride_ == 0) {
            port_ = DiscoverDsxUdpPort(); // Refresh cached port after a timeout/failure
        }
        return false;
    }
    if (from.sin_family != AF_INET || from.sin_port != addr.sin_port ||
        from.sin_addr.s_addr != addr.sin_addr.s_addr) return false;
    const int index = refreshPort || resolvedIndex_ < 0 ? controllerIndex_ : resolvedIndex_;
    const bool ok = ParseDsxResponseJson(std::string(recvBuf, static_cast<size_t>(recvd)),
                                         index, outCaps, resolvedIndex_, resolvedMac_);
    outCaps.serverReachable = true; // Server answered even when no instruction was accepted.
    if (!ok) outCaps.controllerConnected = false;
    return ok;
}

bool DsxUdpBackend::ProbeStatus(BackendCapabilities& outCaps) {
    const bool ok = ExchangeJson(BuildDsxStatusJson(), outCaps, true);
    if (ok && outCaps.controllerConnected) {
        resolvedIndex_ = outCaps.dsxIndex;
        resolvedMac_ = outCaps.dsxMac;
    }
    return ok;
}

bool DsxUdpBackend::ApplyFrame(const ControllerOutputFrame& frame, BackendCapabilities& outCaps) {
    const std::string json = BuildDsxPacketJson(frame, resolvedIndex_ < 0 ? controllerIndex_ : resolvedIndex_);
    return ExchangeJson(json, outCaps, false) && outCaps.controllerConnected && outCaps.compatibleDevice;
}

ResetTarget DsxUdpBackend::OutputTarget(const BackendCapabilities& caps) const {
    return DsxOutputTarget(caps, ResetBackend::DsxUdp, 0, port_);
}

bool DsxUdpBackend::ResetToDefault() {
    ControllerOutputFrame frame;
    frame.resetToUserProfile = true;
    BackendCapabilities caps;
    return ApplyFrame(frame, caps);
}

void DsxUdpBackend::DetachWithoutReset() {
    Shutdown();
}

void DsxUdpBackend::Shutdown() {
    if (sock_ != INVALID_SOCKET) {
        closesocket(static_cast<SOCKET>(sock_));
        sock_ = INVALID_SOCKET;
    }
    if (wsaInit_) {
        WSACleanup();
        wsaInit_ = false;
    }
}

} // namespace bsi_ds
