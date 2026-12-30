#pragma once

#include "game/immersion.h"
#include "game/encounters.h"

#include <algorithm>
#include <atomic>
#include <array>
#include <cmath>
#include <cstdint>

namespace bsi_ds::scene {

// Only IDs associated with these specific resource properties are admitted.
// The Wwise object ID is session-local. Never identify the player by a fixed ID.
struct View {
    float x = 0, y = 0, z = 0;
    int32_t yaw = 0;
    bool valid = false;
};

constexpr Kind Parameter(uint32_t id) {
    switch (id) {
        case 2068227505u: return Kind::WindIntensity;
        case 4244623852u: return Kind::WindVolume;
        case 2084992206u: return Kind::WindSide;
        case 2252768280u: return Kind::WindFront;
        case 2013850633u: return Kind::WindBlock;
        case 228912521u: return Kind::Throttle;
        default: return Kind::None;
    }
}

inline constexpr LoopID loops[] = {
    {Kind::Traverse, 3951177568u, 1001976010u},
    {Kind::Accelerate, 962897295u, 1534118757u},
    {Kind::Brake, 3907920083u, 2606938141u},
    {Kind::Uphill, 47968393u, 1949384755u},
    {Kind::Downhill, 4285824529u, 1537367439u},
    {Kind::Air, 3530127704u, 1692247162u},
    {Kind::Electric, 1308405650u, 212245708u}
};
constexpr Signal Posted(uint32_t id, uint32_t object, uint32_t instance) {
    if (!instance) return {};
    for (const auto& loop : loops) {
        if (id == loop.play) return {loop.kind, object, instance};
        // A stop event's playing ID belongs to the stop itself.
        if (id == loop.stop) return {loop.kind, object, 0, 0, 0, 0, 0, true};
    }
    switch (id) {
        case 1879507491u: return {Kind::Water, object, instance};
        case 1035816334u: return {Kind::Glass, object, instance};
        case 268739078u: case 2224146535u: case 3498771810u: case 4293632564u:
            return {Kind::Metal, object, instance};
        case 3521140193u: return {Kind::Blast, object, instance};
        default: return EncounterPosted(id, object, instance);
    }
}

inline bool IsStop(const Signal& s) {
    return s.stop || s.kind == Kind::StopObject || s.kind == Kind::StopInstance;
}

inline bool Continuous(const Signal& s) {
    return !IsStop(s) && (s.kind == Kind::Position || s.kind == Kind::Obstruction ||
           (s.kind >= Kind::WindIntensity && s.kind <= Kind::Throttle) ||
           s.kind == Kind::Rain || s.kind == Kind::NativeLoop);
}

// A batch can always receive a result even when all spatial slots are full.
// Latest samples win per (kind, object). Only the worker merges these.
struct Batch {
    std::array<Signal, 256> items{};
    std::array<Signal, 512> values{};
    std::array<uint16_t, 1024> index{};
    size_t count = 0, valueCount = 0;
    unsigned missedValues = 0, missedEvents = 0, missedStops = 0;
    bool overflow = false;
    void Push(Signal s) {
        if (s.kind == Kind::None) return;
        if (Continuous(s)) {
            const unsigned hash = (s.object * 2654435761u) ^ (unsigned(s.kind)*2246822519u);
            for (unsigned i = 0; i < 8; ++i) {
                auto& n = index[((hash >> 22) + i) % index.size()];
                if (!n && valueCount < values.size()) n = static_cast<uint16_t>(++valueCount);
                if (!n) break;
                auto& old = values[n-1];
                if (old.kind == Kind::None || (old.kind == s.kind && old.object == s.object)) {
                    if (s.ms > old.ms || (s.ms == old.ms && s.sequence-old.sequence < 0x80000000u))
                        old = s;
                    return;
                }
            }
            ++missedValues;
            return;
        }
        if (count == items.size()) {
            overflow = true;
            if (IsStop(s)) ++missedStops; else ++missedEvents;
            return;
        }
        items[count++] = s;
    }
    void Clear() {
        if (valueCount) {
            index.fill(0);
            std::fill_n(values.begin(), valueCount, Signal{});
        }
        count = valueCount = missedValues = missedEvents = missedStops = 0;
        overflow = false;
    }
};

// Single consumer, concurrent producers. Reserve tickets before publishing.
// The consumer never waits on an interrupted writer or sees a torn Signal.
// Reserve the last 64 tickets for stops, in order with their starts.
template<unsigned N>
class Inbox {
    struct Slot { Signal data{}; std::atomic<bool> ready{false}; };
    std::array<Slot,N> slots_{};
    std::atomic<uint32_t> read_{0}, write_{0};
public:
    bool Offer(const Signal& s, unsigned reserve) {
        auto w = write_.load(std::memory_order_relaxed);
        for (unsigned i = 0; i < 12; ++i) {
            const auto used = w - read_.load(std::memory_order_acquire);
            if (used > N) { w = write_.load(std::memory_order_relaxed); continue; }
            if (used >= N - reserve) return false;
            if (!write_.compare_exchange_weak(w, w+1, std::memory_order_relaxed)) continue;
            auto& slot = slots_[w % N];
            slot.data = s;
            slot.ready.store(true, std::memory_order_release);
            return true;
        }
        return false;
    }
    void Drain(Batch& out) {
        auto r = read_.load(std::memory_order_relaxed);
        const auto end = write_.load(std::memory_order_acquire);
        for (; r != end; ++r) {
            auto& slot = slots_[r % N];
            if (!slot.ready.load(std::memory_order_acquire)) break;
            out.Push(slot.data);
            slot.ready.store(false, std::memory_order_relaxed);
        }
        read_.store(r, std::memory_order_release);
    }
};

// Coalesce before admission. Repeated updates to one object use one cell,
// independent of the event queue. Consumer and producers only touch a
// payload after acquiring the cell. A busy cell can never stall a callback.
class LatestSamples {
    struct Cell {
        std::atomic<uint32_t> tag{0}; // 0 empty, 1 owned, otherwise a hash tag
        Signal value{};
    };
    std::array<Cell,1024> cells_{};
    std::atomic<uint32_t> serial_{0};
public:
    bool Offer(Signal s) {
        s.sequence = serial_.fetch_add(1,std::memory_order_relaxed);
        const uint32_t hash = (s.object*2654435761u) ^ (unsigned(s.kind)*2246822519u);
        const uint32_t key = hash | 2u;
        for (unsigned i=0; i<12; ++i) {
            auto& cell = cells_[((hash >> 22)+i)%cells_.size()];
            auto tag = cell.tag.load(std::memory_order_relaxed);
            if (tag && tag != key) continue;
            if (!cell.tag.compare_exchange_strong(tag,1,std::memory_order_acquire)) continue;
            if (tag && (cell.value.object != s.object || cell.value.kind != s.kind)) {
                cell.tag.store(tag,std::memory_order_release);
                continue;
            }
            if (!tag || s.ms > cell.value.ms ||
                (s.ms == cell.value.ms && s.sequence-cell.value.sequence < 0x80000000u))
                cell.value = s;
            cell.tag.store(key,std::memory_order_release);
            return true;
        }
        return false;
    }
    void Drain(Batch& out) {
        for (auto& cell : cells_) {
            auto tag = cell.tag.load(std::memory_order_relaxed);
            if (tag < 2 || !cell.tag.compare_exchange_strong(tag,1,std::memory_order_acquire)) continue;
            const auto value = cell.value;
            cell.tag.store(0,std::memory_order_release);
            out.Push(value);
        }
    }
};

class Mailbox {
    LatestSamples samples_;
    Inbox<256> events_;
    std::atomic<unsigned> values_{0}, actions_{0}, stops_{0};
public:
    void Push(const Signal& s) {
        if (Continuous(s)) {
            if (!samples_.Offer(s)) ++values_;
        } else if (!events_.Offer(s, IsStop(s) ? 0 : 64)) {
            if (IsStop(s)) ++stops_; else ++actions_;
        }
    }
    void Drain(Batch& out) {
        out.Clear();
        samples_.Drain(out);
        events_.Drain(out);
        out.missedValues += values_.exchange(0);
        out.missedEvents += actions_.exchange(0);
        out.missedStops += stops_.exchange(0);
        out.overflow = out.missedEvents || out.missedStops;
    }
};

struct Control {
    uint64_t ms = 0;
    uint32_t object = 0;
    float value = 0;
    bool Matches(uint64_t now, uint32_t source) const {
        return Fresh(now, ms, 1500) && object == source;
    }
};

class Tracker {
    struct Location {
        uint32_t object = 0;
        uint64_t positionMs = 0, occlusionMs = 0;
        float x = 0, y = 0, z = 0, blocked = 0;
    };
    struct Playing {
        uint32_t object = 0, instance = 0;
        uint64_t ms = 0;
    };
    std::array<Location, 256> locations_{};
    static_assert(std::size(loops) == unsigned(Kind::Electric) - unsigned(Kind::Traverse) + 1);
    std::array<Playing, std::size(loops)> rail_{};
    Control intensity_, volume_, side_, front_, blocking_, throttle_;
    Playing impact_{};
    Encounters encounters_;
    SceneTexture pulse_{};
    bool active_ = false;
    bool riding_ = false, paused_ = false;
    Signal pendingRail_{};
    uint64_t lastMs_ = 0;
    View lastView_{};

    static float Distance2(const View& a, const View& b) {
        const float x = a.x - b.x, y = a.y - b.y, z = a.z - b.z;
        return x*x + y*y + z*z;
    }
    Location& Slot(uint32_t object) {
        const auto start = ((object * 2654435761u) >> 26) * 4;
        auto* oldest = &locations_[start];
        for (unsigned i = 0; i < 4; ++i) {
            auto& slot = locations_[start+i];
            if (slot.object == object && (slot.positionMs || slot.occlusionMs)) return slot;
            if (std::max(slot.positionMs,slot.occlusionMs) <
                std::max(oldest->positionMs,oldest->occlusionMs)) oldest = &slot;
        }
        return *oldest;
    }

    void Impact(const Signal& s, const View& camera) {
        const auto& src = Slot(s.object);
        if (!camera.valid || !s.instance || s.object == globalObject || src.object != s.object ||
            !Fresh(lastMs_, src.positionMs, 250) ||
            (impact_.object == s.object && impact_.instance == s.instance &&
             Fresh(s.ms, impact_.ms, 175))) return;
        const float dx = src.x - camera.x, dy = src.y - camera.y, dz = src.z - camera.z;
        const float dist = std::sqrt(dx*dx + dy*dy + dz*dz);
        const bool blast = s.kind == Kind::Blast;
        const float reach = blast ? 2400.f : 850.f;
        if (!std::isfinite(dist) || dist >= reach) return;
        const float yaw = float(camera.yaw & 65535) * (6.28318530718f / 65536.f);
        const float pan = (dy*std::cos(yaw) - dx*std::sin(yaw)) / std::max(60.f, dist);
        const float blocked = Fresh(lastMs_, src.occlusionMs, 250) ? src.blocked : 0;
        const float amp = (blast ? 1.f : .58f) * (1 - dist / reach) * (1 - blocked);
        if (amp <= 0) return;
        // Only the strongest recent contact is retained. No backlog of late hits.
        if (Fresh(s.ms, impact_.ms, 45) && amp <= std::max(pulse_.impactLeft, pulse_.impactRight)) return;
        impact_ = {s.object, s.instance, s.ms};
        pulse_.impactLeft = amp * (1 - .8f * std::max(0.f, pan));
        pulse_.impactRight = amp * (1 + .8f * std::min(0.f, pan));
        pulse_.impactHz = blast ? 42.f : s.kind == Kind::Glass ? 205.f : s.kind == Kind::Water ? 93.f : 148.f;
    }

    float SceneGain(const Signal& s, const View& camera, bool* located = nullptr) {
        if (s.kind >= Kind::Catch || s.kind == Kind::Rain || s.kind == Kind::NativeLoop) return 1;
        const auto& src = Slot(s.object);
        // Scripted 2D sound often has no emitter. Do not invent a direction.
        const bool match = src.object == s.object;
        const float obscured = match && Fresh(lastMs_, src.occlusionMs, 250) ? src.blocked : 0;
        if (!camera.valid || !match || !Fresh(lastMs_, src.positionMs, 250))
            return located && *located ? 0.f : .55f * (1.f-obscured);
        if (located) *located = true;
        const float distance = std::sqrt(Distance2(camera, {src.x,src.y,src.z}));
        const bool distant = s.kind == Kind::Collapse || s.kind == Kind::Explosion || s.kind == Kind::Lightning;
        const float reach = distant ? 4500.f : 2000.f;
        return std::max(0.f, 1.f-distance/reach) * (1.f-obscured);
    }

    void Accept(const Signal& s, const View& camera, bool riding) {
        if (pendingRail_.ms && IsStop(s) &&
            ((s.kind == Kind::StopInstance && s.instance == pendingRail_.instance) ||
             ((s.kind == Kind::StopObject || s.kind == Kind::Traverse) &&
              (s.object == globalObject || s.object == pendingRail_.object) &&
              (!s.instance || s.instance == pendingRail_.instance)))) pendingRail_ = {};
        if ((s.kind >= Kind::Rain && s.kind <= Kind::Deck) || s.kind > Kind::Blast) {
            encounters_.Accept(s, SceneGain(s, camera));
            return;
        }
        if (s.kind == Kind::StopObject || s.kind == Kind::StopInstance) {
            encounters_.Accept(s);
            const bool all = s.kind == Kind::StopObject && s.object == globalObject;
            auto stops = [&](const Playing& p) {
                return s.kind == Kind::StopInstance ? p.instance == s.instance : all || p.object == s.object;
            };
            for (auto& l : rail_) if (stops(l)) l = {};
            if (stops(impact_)) impact_ = {};
            if (s.kind == Kind::StopObject) {
                if (all) locations_ = {};
                else if (Slot(s.object).object == s.object) Slot(s.object) = {};
                for (Control* c : {&intensity_, &volume_, &side_, &front_, &blocking_, &throttle_})
                    if (all || c->object == s.object) *c = {};
            }
            return;
        }
        if (s.kind >= Kind::Traverse && s.kind <= Kind::Electric) {
            if (!riding) return;
            auto& loop = rail_[unsigned(s.kind) - unsigned(Kind::Traverse)];
            if (!s.stop) {
                if (!s.instance || s.object == globalObject) return;
                if (s.kind == Kind::Traverse && loop.instance != s.instance) {
                    rail_ = {};
                    throttle_ = {};
                }
                loop = {s.object, s.instance, s.ms};
            }
            else if ((loop.object == s.object || s.object == globalObject) &&
                     (!s.instance || loop.instance == s.instance)) loop = {};
            return;
        }
        if (s.kind >= Kind::Water) {
            if (!s.stop) Impact(s, camera);
            else if ((s.instance && impact_.instance == s.instance) ||
                     (!s.instance && (s.object == impact_.object || s.object == globalObject))) impact_ = {};
            return;
        }
        if (!std::isfinite(s.x) || !std::isfinite(s.y) || !std::isfinite(s.z)) return;
        const auto unit = std::clamp(s.x, 0.f, 1.f);
        const auto axis = std::clamp(s.x, -1.f, 1.f);
        switch (s.kind) {
            case Kind::WindIntensity: intensity_ = {s.ms, s.object, unit}; break;
            case Kind::WindVolume: volume_ = {s.ms, s.object, unit}; break;
            case Kind::WindSide: side_ = {s.ms, s.object, axis}; break;
            case Kind::WindFront: front_ = {s.ms, s.object, axis}; break;
            case Kind::WindBlock: blocking_ = {s.ms, s.object, unit}; break;
            case Kind::Throttle: if (riding) throttle_ = {s.ms, s.object, axis}; break;
            case Kind::Position: case Kind::Obstruction: {
                if (s.object == globalObject) break;
                auto& src = Slot(s.object);
                if (src.object != s.object) src = {s.object};
                if (s.kind == Kind::Position) {
                    if (s.ms < src.positionMs) break;
                    // Wwise (Y,Z,X) -> UE (X,Y,Z), checked against camera samples.
                    src.x = s.z; src.y = s.x; src.z = s.y; src.positionMs = s.ms;
                } else {
                    if (s.ms < src.occlusionMs) break;
                    src.occlusionMs = s.ms;
                    src.blocked = std::clamp(std::max(s.x, s.y), 0.f, 1.f);
                }
                break;
            }
            default: break;
        }
    }

public:
    void Reset() { *this = {}; }
    SceneTexture Update(const Batch& batch, const View& camera, const GameStateSnapshot& state,
                        immersion::Mode mode, uint64_t now, float gain, bool discontinuity = false) {
        const bool playing = mode == immersion::Mode::Gameplay;
        const bool frozenPause = mode == immersion::Mode::Menu && !state.timestampMs &&
                                 state.worldEpoch && paused_;
        const bool pause = (mode == immersion::Mode::Menu || mode == immersion::Mode::Silent) &&
                           state.paused && (state.playerAlive || frozenPause) && !state.inLoading;
        if (discontinuity || (lastMs_ && !Fresh(now, lastMs_, 250)) ||
            (camera.valid && lastView_.valid && Distance2(camera, lastView_) > 2500.f * 2500.f) ||
            (!playing && !pause && mode != immersion::Mode::Scripted) || !std::isfinite(gain) || gain <= 0) {
            if (active_) Reset();
            return {};
        }
        active_ = true;
        lastMs_ = now;
        lastView_ = camera;
        if (pause) {
            if (!paused_) {
                encounters_.SilenceTransient();
                impact_ = {};
                pendingRail_ = {};
                intensity_ = volume_ = side_ = front_ = blocking_ = {};
            }
            paused_ = true;
            for (size_t i=0; i<batch.count; ++i)
                if (IsStop(batch.items[i])) Accept(batch.items[i],camera,false);
            if (batch.missedStops) { encounters_.StopLoops(); rail_ = {}; }
            return {};
        }
        paused_ = false;
        const bool riding = playing && state.onSkyline;
        if (!riding) { rail_ = {}; throttle_ = {}; }
        if (!playing || !Fresh(now,pendingRail_.ms,80)) pendingRail_ = {};
        if (riding && pendingRail_.ms) {
            Accept(pendingRail_,camera,true);
            pendingRail_ = {};
        }
        for (size_t i=0; i<batch.valueCount; ++i) {
            const auto& s = batch.values[i];
            if (Fresh(now,s.ms,120)) Accept(s,camera,riding);
        }
        for (size_t i = 0; i < batch.count; ++i) {
            const auto& s = batch.items[i];
            // A late start is obsolete. A stop still has to retire its owner.
            if (playing && !riding && !riding_ && s.kind == Kind::Traverse && !s.stop &&
                state.timestampMs && s.ms >= state.timestampMs && Fresh(now,s.ms,80)) pendingRail_ = s;
            if (IsStop(s) || Fresh(now, s.ms, 120)) Accept(s, camera, riding);
        }
        riding_ = riding;
        if (batch.missedStops || (batch.overflow && batch.count == batch.items.size())) {
            encounters_.StopLoops();
            rail_ = {};
            pendingRail_ = {};
        }
        gain = std::min(1.f, gain);
        SceneTexture result{};
        encounters_.Mix(result, now, gain, [&](Signal& loop) {
            return SceneGain(loop, camera, &loop.located);
        });
        const auto obj = intensity_.object;
        if (intensity_.Matches(now, obj) && volume_.Matches(now, obj)) {
            const float block = blocking_.Matches(now, obj) ? blocking_.value : 0;
            const float side = side_.Matches(now, obj) ? side_.value : 0;
            const float front = front_.Matches(now, obj) ? std::abs(front_.value) : 0;
            const float wind = gain * std::sqrt(intensity_.value * volume_.value) * (1 - block) * (.85f+.15f*front);
            result.windLeft = wind * (1 - .8f * std::max(0.f, side));
            result.windRight = wind * (1 + .8f * std::min(0.f, side));
        }
        const uint64_t duration = pulse_.impactHz == 42.f ? 175 : 75;
        if (Fresh(now, impact_.ms, duration)) {
            const float t = float(now - std::min(now, impact_.ms)) / float(duration);
            result.impactLeft = pulse_.impactLeft * gain * (1-t)*(1-t);
            result.impactRight = pulse_.impactRight * gain * (1-t)*(1-t);
            result.impactHz = pulse_.impactHz;
        }
        if (riding && std::isfinite(state.horizontalSpeedUu) && state.horizontalSpeedUu > 45) {
            const auto& travel = rail_[0];
            if (travel.instance && Fresh(now, travel.ms, 30000)) {
                const float speed = std::min(1.f, state.horizontalSpeedUu / 900.f);
                float load = .15f + .15f * speed;
                if (throttle_.Matches(now, travel.object)) load += .12f * std::abs(throttle_.value);
                constexpr float add[] = {0, .16f, .36f, .12f, .08f, .06f, .20f};
                for (size_t i = 1; i < rail_.size(); ++i)
                    if (rail_[i].object == travel.object && Fresh(now, rail_[i].ms, 5000)) load += add[i];
                result.rail = gain * std::min(load, 1.f);
            }
        }
        return result;
    }
};

} // namespace bsi_ds::scene
