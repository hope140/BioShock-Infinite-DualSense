#pragma once

#include "transport/controller_backend.h"

#include <cstdint>
#include <string>

namespace bsi_ds {

// Serializes a ControllerOutputFrame into a DSX v3 Mod System JSON packet.
std::string BuildDsxPacketJson(const ControllerOutputFrame& frame,
                               int controllerIndex,
                               const char* modId = "bsi-dualsense",
                               uint32_t appId = 8870,
                               bool requestDiagnostics = true);

// Serializes a read-only GetDSXStatus packet.
std::string BuildDsxStatusJson(const char* modId = "bsi-dualsense",
                               uint32_t appId = 8870);

// Parses a DSX v3 JSON ServerResponse into BackendCapabilities.
bool ParseDsxResponseJson(const std::string& json,
                          int preferredControllerIndex,
                          BackendCapabilities& outCaps,
                          int previousIndex = -1,
                          const std::string& previousMac = {});

ResetTarget DsxOutputTarget(const BackendCapabilities& caps, ResetBackend backend,
                            uint32_t serverPid, uint16_t udpPort);

// Reads %LOCALAPPDATA%\DSX\DSX_UDP_PortNumber.txt or returns 6969.
uint16_t DiscoverDsxUdpPort();

} // namespace bsi_ds
