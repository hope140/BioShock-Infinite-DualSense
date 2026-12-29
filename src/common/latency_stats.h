#pragma once

#include <algorithm>
#include <array>
#include <cstdint>

namespace bsi_ds {

// Copy only these summaries into snapshots. Zero microseconds is a real
// measurement; count == 0 means the route has not produced a sample yet.
struct LatencySummary {
    uint32_t count = 0;
    uint32_t lastUs = 0;
    uint32_t p95Us = 0;
    uint32_t maxUs = 0;
};

// Single-writer, fixed storage. A sorted copy of the ring supports exact
// nearest-rank percentiles with bounded shifts and no allocation or sorting
// when the GUI and feedback threads read their snapshots.
class LatencyWindow {
public:
    static constexpr uint32_t kCapacity = 128;

    void Clear() noexcept { next_ = count_ = 0; }

    LatencySummary Add(uint64_t elapsedUs) noexcept {
        const auto sample = static_cast<uint32_t>((std::min<uint64_t>)(elapsedUs, UINT32_MAX));
        auto end = sorted_.begin() + count_;
        if (count_ == kCapacity) {
            const auto old = std::lower_bound(sorted_.begin(), end, samples_[next_]);
            std::move(old + 1, end, old);
            --end;
        } else {
            ++count_;
        }
        samples_[next_] = sample;
        next_ = (next_ + 1) % kCapacity;
        const auto at = std::lower_bound(sorted_.begin(), end, sample);
        std::move_backward(at, end, end + 1);
        *at = sample;
        const uint32_t rank = (95 * count_ + 99) / 100;
        return {count_, sample, sorted_[rank - 1], sorted_[count_ - 1]};
    }

private:
    std::array<uint32_t, kCapacity> samples_{};
    std::array<uint32_t, kCapacity> sorted_{};
    uint32_t next_ = 0, count_ = 0;
};

} // namespace bsi_ds
