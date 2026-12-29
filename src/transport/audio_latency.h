#pragma once

#include "common/event_queue.h"
#include "common/latency_stats.h"

namespace bsi_ds::audio {

// One measurement per non-silent WASAPI buffer containing new discrete
// events, timed from the oldest one. Protected by the mixer's existing lock.
class AudioBatchLatency {
public:
    struct Batch { uint64_t firstMs; uint64_t generation; };

    void Observe(const GameEvent& event) {
        if (!event.timestampMs || !HasDiscretePulse(event.type)) return;
        if (!firstMs_ || firstMs_ > event.timestampMs) firstMs_ = event.timestampMs;
    }
    Batch Take() {
        const Batch batch{firstMs_, generation_};
        firstMs_ = 0;
        return batch;
    }
    void Commit(Batch batch, uint64_t nowMs, bool audibleRelease) {
        if (batch.generation != generation_ || !batch.firstMs || !audibleRelease || batch.firstMs > nowMs) return;
        summary_ = window_.Add((nowMs - batch.firstMs) * 1000);
    }
    void Cancel() { firstMs_ = 0; ++generation_; }
    void Clear() { Cancel(); window_.Clear(); summary_ = {}; }
    LatencySummary Summary() const { return summary_; }

private:
    LatencyWindow window_{};
    LatencySummary summary_{};
    uint64_t firstMs_ = 0;
    uint64_t generation_ = 0;
};

} // namespace bsi_ds::audio
