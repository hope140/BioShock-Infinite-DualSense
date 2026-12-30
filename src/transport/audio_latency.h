#pragma once

#include "common/event_queue.h"
#include "common/latency_stats.h"

namespace bsi_ds::audio {

enum class Route : unsigned { Fire, Injury, Menu, Step, Interaction, Movement, Vigor, Other, Count };
constexpr size_t kRoutes=static_cast<size_t>(Route::Count);
constexpr const char* routeNames[]{"fire","injury","menu","step","interaction","movement","vigor","other"};
static_assert(std::size(routeNames)==kRoutes);
constexpr Route RouteFor(GameEventType type) {
    using enum GameEventType;
    if (IsNavigation(type)) return Route::Menu;
    if (type==WeaponFired) return Route::Fire;
    if (type==DamageTaken || type==ShieldBreak) return Route::Injury;
    if (type==Footstep) return Route::Step;
    if (type==Interaction) return Route::Interaction;
    if (type==GroundLanding || type==JumpTakeoff || type==SkylineAttach || type==SkylineDetach)
        return Route::Movement;
    if (IsVigorEvent(type)) return Route::Vigor;
    return Route::Other;
}

// Shared event streams do not have to keep all capacity queued. Keep at
// least 1.7 engine periods, with >= 3 ms scheduling margin. One observed
// empty queue after priming restores full capacity for this stream.
class RenderAhead {
    uint32_t capacity_, target_;
    bool running_=false;
public:
    RenderAhead(uint32_t frames, uint32_t period, uint32_t rate) : capacity_(frames),target_(frames) {
        if (period && period<=frames && rate && rate<=384000 && period<=rate) {
            const auto margin=std::max((period*7u+9u)/10u,(rate*3u+999u)/1000u);
            target_=std::min(frames,period+margin);
        }
    }
    uint32_t Target() const { return target_; }
    uint32_t Request(uint32_t padding) {
        if (!padding && running_) target_=capacity_;
        running_=true;
        return padding<target_ ? target_-padding : 0;
    }
};

struct RenderReport {
    struct Delay { LatencySummary total, before, render; };
    std::array<Delay,kRoutes> routes{};
    uint64_t blocks=0,silent=0,empty=0,frames=0,knee=0,failures=0,stalls=0;
    uint32_t target=0, padding=0, period=0;
    double leftPower=0,rightPower=0;
    float peak=0;
};

// Measured from the oldest admitted event per family per committed
// buffer. Do not let a delayed container action inflate a concurrent shot.
class AudioBatchLatency {
public:
    struct Batch {
        uint64_t firstMs=0,generation=0;
        struct Stamp { uint64_t at=0,submit=0; };
        std::array<Stamp,kRoutes> routes{};
        void Observe(const GameEvent& e,uint64_t submit) {
            if (!e.timestampMs || !HasDiscretePulse(e.type)) return;
            if (!firstMs || e.timestampMs<firstMs) firstMs=e.timestampMs;
            auto& stamp=routes[unsigned(RouteFor(e.type))];
            if (!stamp.at || e.timestampMs<stamp.at) stamp={e.timestampMs,submit};
        }
    };
    void Observe(const GameEvent& e) { pending_.Observe(e,0); }
    Batch Take() {
        const auto result=pending_;
        pending_={};
        pending_.generation=result.generation;
        return result;
    }
    void Commit(const Batch& batch, uint64_t nowMs, bool audibleRelease) {
        if (batch.generation!=pending_.generation || !batch.firstMs || !audibleRelease || batch.firstMs>nowMs) return;
        summary_=window_.Add((nowMs-batch.firstMs)*1000);
        for (size_t i=0;i<kRoutes;++i) {
            const auto& t=batch.routes[i];
            if (!t.at || t.at>nowMs) continue;
            auto& r=report_.routes[i];
            r.total=routes_[i].total.Add((nowMs-t.at)*1000);
            if (t.submit>=t.at && t.submit<=nowMs) {
                r.before=routes_[i].before.Add((t.submit-t.at)*1000);
                r.render=routes_[i].render.Add((nowMs-t.submit)*1000);
            }
        }
    }
    void Cancel() { const auto g=pending_.generation+1; pending_={}; pending_.generation=g; }
    void Clear() { Cancel(); window_.Clear(); summary_={}; routes_={}; report_.routes={}; }
    LatencySummary Summary() const { return summary_; }
    RenderReport& Report() { return report_; }
    RenderReport ReadReport() const { return report_; }
private:
    struct Windows { LatencyWindow total,before,render; };
    std::array<Windows,kRoutes> routes_{};
    Batch pending_{};
    RenderReport report_{};
    LatencyWindow window_{};
    LatencySummary summary_{};
};

} // namespace bsi_ds::audio
