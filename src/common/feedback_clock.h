#pragma once

#include <chrono>
#include <cstdint>

namespace bsi_ds {

// A single steady timebase for producers, the worker, the GUI and both output
// paths. Preserve the millisecond protocol and existing duration thresholds.
inline uint64_t FeedbackNowUs() noexcept {
    using namespace std::chrono;
    return static_cast<uint64_t>(duration_cast<microseconds>(steady_clock::now().time_since_epoch()).count());
}

inline uint64_t FeedbackNowMs() noexcept { return FeedbackNowUs() / 1000; }

} // namespace bsi_ds
