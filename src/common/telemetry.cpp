#include "common/telemetry.h"

#include <windows.h>

#include <cstring>

namespace bsi_ds {
namespace {

// V1.0 v4 publishers zero this reserved word. Keep both the mapping name
// and byte layout compatible, including a real 0% reading from newer DLLs.
constexpr uint32_t kHasEndpointVolume = 1u;

struct TelemetrySharedBlock {
    uint32_t magic;
    uint32_t version;
    volatile LONG seq; // even = consistent, odd = writer updating
    uint32_t features;
    LiveTelemetryData data;
};

} // namespace

TelemetryPublisher::~TelemetryPublisher() {
    Close();
}

bool TelemetryPublisher::Open(const wchar_t* shmName) {
    Close();
    const wchar_t* name = (shmName && shmName[0]) ? shmName : kDefaultTelemetryShmName;
    HANDLE hMap = CreateFileMappingW(INVALID_HANDLE_VALUE,
                                     nullptr,
                                     PAGE_READWRITE,
                                     0,
                                     static_cast<DWORD>(sizeof(TelemetrySharedBlock)),
                                     name);
    if (!hMap) return false;

    void* view = MapViewOfFile(hMap, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(TelemetrySharedBlock));
    if (!view) {
        CloseHandle(hMap);
        return false;
    }

    auto* blk = static_cast<TelemetrySharedBlock*>(view);
    std::memset(blk, 0, sizeof(TelemetrySharedBlock));
    blk->magic = kTelemetryMagic;
    blk->version = kTelemetryVersion;
    MemoryBarrier();

    mapping_ = hMap;
    view_ = view;
    return true;
}

void TelemetryPublisher::Publish(const LiveTelemetryData& data) {
    if (!view_) return;
    auto* blk = static_cast<TelemetrySharedBlock*>(view_);
    InterlockedIncrement(&blk->seq); // now odd (writing)
    blk->features = kHasEndpointVolume;
    blk->data = data;
    MemoryBarrier();
    InterlockedIncrement(&blk->seq); // now even (published)
}

void TelemetryPublisher::Close() {
    if (view_) {
        LiveTelemetryData empty{};
        Publish(empty);
        UnmapViewOfFile(view_);
        view_ = nullptr;
    }
    if (mapping_) {
        CloseHandle(static_cast<HANDLE>(mapping_));
        mapping_ = nullptr;
    }
}

TelemetryReader::~TelemetryReader() {
    Close();
}

bool TelemetryReader::TryConnect(const wchar_t* shmName) {
    if (view_) return true;
    const wchar_t* name = (shmName && shmName[0]) ? shmName : kDefaultTelemetryShmName;
    HANDLE hMap = OpenFileMappingW(FILE_MAP_READ, FALSE, name);
    if (!hMap) return false;

    const void* view = MapViewOfFile(hMap, FILE_MAP_READ, 0, 0, sizeof(TelemetrySharedBlock));
    if (!view) {
        CloseHandle(hMap);
        return false;
    }

    const auto* blk = static_cast<const TelemetrySharedBlock*>(view);
    if (blk->magic != kTelemetryMagic || blk->version != kTelemetryVersion) {
        UnmapViewOfFile(view);
        CloseHandle(hMap);
        return false;
    }

    mapping_ = hMap;
    view_ = view;
    return true;
}

bool TelemetryReader::Read(LiveTelemetryData& outData) {
    if (!view_) return false;
    const auto* blk = static_cast<const TelemetrySharedBlock*>(view_);
    if (blk->magic != kTelemetryMagic || blk->version != kTelemetryVersion) return false;

    for (int attempt = 0; attempt < 8; ++attempt) {
        const LONG s1 = *static_cast<const volatile LONG*>(&blk->seq);
        MemoryBarrier();
        if (s1 <= 0 || (s1 & 1) != 0) {
            YieldProcessor();
            continue;
        }
        LiveTelemetryData tmp = blk->data;
        if (!(blk->features & kHasEndpointVolume)) {
            tmp.audioEndpointVolume = 255;
            tmp.audioEndpointMuted = 0;
        }
        MemoryBarrier();
        const LONG s2 = *static_cast<const volatile LONG*>(&blk->seq);
        if (s1 == s2) {
            outData = tmp;
            return true;
        }
    }
    return false;
}

void TelemetryReader::Close() {
    if (view_) {
        UnmapViewOfFile(view_);
        view_ = nullptr;
    }
    if (mapping_) {
        CloseHandle(static_cast<HANDLE>(mapping_));
        mapping_ = nullptr;
    }
}

} // namespace bsi_ds
