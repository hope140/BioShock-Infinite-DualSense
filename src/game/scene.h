#pragma once

#include "game/immersion.h"
#include "game/encounters.h"
#include "game/ride_motion.h"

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
    std::array<Signal, 1024> values{};
    std::array<uint16_t, 2048> index{};
    uint32_t serial = 0;
    size_t count = 0, valueCount = 0;
    unsigned missedValues = 0, missedEvents = 0, missedStops = 0;
    bool overflow = false;
    void Push(Signal s) {
        if (s.kind == Kind::None) return;
        if (!s.sequence) s.sequence = ++serial;
        if (Continuous(s)) {
            const unsigned hash = (s.object * 2654435761u) ^ (unsigned(s.kind)*2246822519u);
            for (unsigned i = 0; i < 8; ++i) {
                auto& n = index[((hash >> 21) + i) % index.size()];
                if (!n && valueCount < values.size()) n = static_cast<uint16_t>(++valueCount);
                if (!n) break;
                auto& old = values[n-1];
                if (old.kind == Kind::None || (old.kind == s.kind && old.object == s.object && old.world == s.world)) {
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
        serial = 0;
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
    static constexpr size_t page = 128;
    std::array<std::atomic<bool>,1024/page> dirty_{};
public:
    bool Offer(Signal s) {
        const uint32_t hash = (s.object*2654435761u) ^ (unsigned(s.kind)*2246822519u);
        const uint32_t key = hash | 2u;
        for (unsigned i=0; i<12; ++i) {
            const size_t slot = ((hash >> 22)+i)%cells_.size();
            auto& cell = cells_[slot];
            auto tag = cell.tag.load(std::memory_order_relaxed);
            if (tag && tag != key) continue;
            if (!cell.tag.compare_exchange_strong(tag,1,std::memory_order_acquire)) continue;
            if (tag && (cell.value.object != s.object || cell.value.kind != s.kind || cell.value.world != s.world)) {
                cell.tag.store(tag,std::memory_order_release);
                // The consumer may have skipped this cell while we held it.
                dirty_[slot/page].store(true,std::memory_order_release);
                continue;
            }
            if (!tag || s.ms > cell.value.ms ||
                (s.ms == cell.value.ms && s.sequence-cell.value.sequence < 0x80000000u))
                cell.value = s;
            cell.tag.store(key,std::memory_order_release);
            dirty_[slot/page].store(true,std::memory_order_release);
            return true;
        }
        return false;
    }
    void Drain(Batch& out) {
        for (size_t i=0;i<dirty_.size();++i) {
            if (!dirty_[i].load(std::memory_order_relaxed) ||
                !dirty_[i].exchange(false,std::memory_order_acquire)) continue;
            for (size_t j=i*page;j<(i+1)*page;++j) {
                auto& cell = cells_[j];
                auto tag = cell.tag.load(std::memory_order_relaxed);
                if (tag < 2 || !cell.tag.compare_exchange_strong(tag,1,std::memory_order_acquire)) continue;
                const auto value = cell.value;
                cell.tag.store(0,std::memory_order_release);
                out.Push(value);
            }
        }
    }
};

class Mailbox {
    LatestSamples samples_;
    Inbox<256> events_;
    std::atomic<uint32_t> serial_{0};
    std::atomic<unsigned> values_{0}, actions_{0}, stops_{0};
public:
    uint32_t Issue() {
        uint32_t n = serial_.fetch_add(1,std::memory_order_relaxed)+1;
        if (!n) n = serial_.fetch_add(1,std::memory_order_relaxed)+1;
        return n;
    }
    void Push(Signal s) {
        if (!s.sequence) s.sequence = Issue();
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
    uint32_t sequence = 0;
    bool Newer(const Signal& s) const {
        return ms > s.ms || (ms == s.ms && int32_t(sequence-s.sequence)>0);
    }
    void Store(const Signal& s, float v) {
        if (!Newer(s)) *this = {s.ms,s.object,v,s.sequence};
    }
    bool Matches(uint64_t now, uint32_t source) const {
        return Fresh(now, ms, 1500) && object == source;
    }
};

// A delayed writer can publish an old packet in a later drain. Keep the
// retirement fence for the entire admission window, even after erasing the
// old location. On collisions, conservatively reject earlier packets.
class Retirements {
    struct Fence {
        uint64_t ms = 0;
        uint32_t seq = 0;
        bool After(const Signal& s) const {
            return ms > s.ms || (ms && ms == s.ms && int32_t(seq-s.sequence) > 0);
        }
        void Set(const Signal& s) { if (!After(s)) *this = {s.ms,s.sequence}; }
    };
    struct Table {
        struct Entry { Fence fence; uint32_t id = 0; };
        struct Bucket { Entry entries[4]{}; Fence displaced; };
        std::array<Bucket,256> buckets{};
        static unsigned Slot(uint32_t id) { return (id * 2654435761u) >> 24; }
        void Set(uint32_t id, const Signal& s) {
            auto& bucket = buckets[Slot(id)];
            auto* oldest = &bucket.entries[0];
            for (auto& entry : bucket.entries) {
                if (entry.fence.ms && entry.id == id) { entry.fence.Set(s); return; }
                if (entry.fence.ms < oldest->fence.ms) oldest = &entry;
            }
            if (oldest->fence.After(s)) { bucket.displaced.Set(s); return; }
            if (oldest->fence.ms >= bucket.displaced.ms) bucket.displaced = oldest->fence;
            *oldest = {{s.ms,s.sequence},id};
        }
        bool After(uint32_t id, const Signal& s) const {
            const auto& bucket = buckets[Slot(id)];
            for (const auto& entry : bucket.entries)
                if (entry.fence.ms && entry.id == id) return entry.fence.After(s);
            return bucket.displaced.After(s);
        }
    };
    Table objects_{}, instances_{};
    std::array<Signal,32> specific_{};
    unsigned cursor_ = 0;
    Fence all_, displaced_;
public:
    void Remember(const Signal& s) {
        if (s.kind == Kind::StopObject) {
            if (s.object == globalObject) all_.Set(s);
            else objects_.Set(s.object,s);
        } else if (s.kind == Kind::StopInstance) {
            if (s.instance) instances_.Set(s.instance,s);
        } else {
            auto& slot = specific_[cursor_++ % specific_.size()];
            if (slot.ms) displaced_.Set(slot);
            slot = s;
        }
    }
    bool Retired(const Signal& s) const {
        if (s.kind == Kind::Rain || s.kind == Kind::NativeLoop ||
            (s.kind >= Kind::Catch && !s.instance && !s.stop)) return false;
        if (all_.After(s) || objects_.After(s.object,s) ||
            (s.instance && instances_.After(s.instance,s))) return true;
        if (!s.instance || !cursor_) return false;
        if (displaced_.After(s)) return true;
        for (const auto& f : specific_)
            if (f.kind == s.kind && f.source == s.source && Older(s,f) &&
                (f.object == globalObject || s.object == f.object) &&
                (!f.instance || f.instance == s.instance)) return true;
        return false;
    }
};

struct WorldStats {
    unsigned nativeSegments = 0;
    unsigned particle = 0, localBlast = 0, mergedBlast = 0, rain = 0, weather = 0;
    unsigned preReset = 0, late = 0, earlyExpired = 0, earlyCancelled = 0;
    unsigned physical = 0, cruise = 0, railStarts = 0, railRemote = 0, auxiliary = 0, platform = 0;
    unsigned spatial = 0, fallback = 0, acquired = 0, obscured = 0, outside = 0;
    unsigned evictions = 0, missing = 0, unpaired = 0, expired = 0, retired = 0;
    unsigned otherWorld = 0, cuts = 0, lostStops = 0, resets = 0, located = 0;
};

class Tracker {
    struct Location {
        uint32_t object = 0;
        uint64_t positionMs = 0, occlusionMs = 0;
        uint32_t positionSeq = 0, occlusionSeq = 0;
        float x = 0, y = 0, z = 0, blocked = 0;
        void Retire(const Signal& s) {
            auto older = [&](uint64_t ms, uint32_t seq) {
                return ms < s.ms || (ms == s.ms && int32_t(s.sequence-seq) >= 0);
            };
            if (older(positionMs,positionSeq)) positionMs = 0;
            if (older(occlusionMs,occlusionSeq)) occlusionMs = 0;
            if (!positionMs && !occlusionMs) *this = {};
        }
    };
    struct Playing {
        uint32_t object = 0, instance = 0;
        uint64_t ms = 0;
        uint32_t sequence = 0;
        uint64_t paused = 0;
        bool Newer(const Signal& s) const {
            return ms > s.ms || (ms == s.ms && int32_t(sequence-s.sequence)>0);
        }
        uint64_t Start() const { return ms+paused; }
    };
    std::array<Location, 1024> locations_{};
    WorldStats stats_{};
    Retirements retired_;
    uint32_t world_ = 0;
    uint64_t since_ = 0;
    static_assert(std::size(loops) == unsigned(Kind::Electric) - unsigned(Kind::Traverse) + 1);
    std::array<Playing, std::size(loops)> rail_{};
    struct Wind {
        Control intensity, volume, side, front, blocking;
        uint64_t last = 0;
        uint32_t object = 0;
    };
    std::array<Wind,8> winds_{};
    Wind& WindFor(uint32_t object, uint64_t ms) {
        auto* slot = &winds_.front();
        for (auto& w : winds_) {
            if (w.last && w.object == object) { slot = &w; break; }
            if (w.last < slot->last) slot = &w;
        }
        if (slot->object != object) *slot = {};
        slot->last = std::max(ms,slot->last);
        slot->object = object;
        return *slot;
    }
    Control throttle_;
    RailMotion motion_;
    PlatformMotion platform_;
    bool RailLocal(uint32_t obj, const View& camera, float reach) {
        if (!camera.valid || obj == globalObject) return false;
        const auto& p = Slot(obj);
        return p.object == obj && Fresh(lastMs_,p.positionMs,150) &&
               Distance2(camera,{p.x,p.y,p.z}) < reach*reach;
    }
    bool CoLocated(uint32_t anchor, uint32_t other, const View& camera) {
        if (!RailLocal(anchor,camera,220) || !RailLocal(other,camera,220)) return false;
        const auto& a = Slot(anchor);
        const auto& b = Slot(other);
        return Distance2({a.x,a.y,a.z},{b.x,b.y,b.z}) <= 64.f*64.f;
    }
    bool Remote(uint32_t obj, const View& camera) {
        if (!camera.valid) return false;
        const auto& p = Slot(obj);
        return p.object == obj && Fresh(lastMs_,p.positionMs,250) &&
               Distance2(camera,{p.x,p.y,p.z}) > 850.f*850.f;
    }
    uint64_t pausedAt_ = 0, lastPauseSample_ = 0;
    Playing impact_{};
    uint64_t latestSegment_ = 0, gustAt_ = 0, glassAt_ = 0;
    uint8_t gust_ = 0;
    float glassSide_ = 0;
    uint64_t hurtAt_ = 0, blastAt_ = 0, volumeAt_ = 0, volumeStart_ = 0;
    float hurtSide_ = 0, blastSide_ = 0;
    bool nativeBlast_ = false;
    // One local explosion produces one leading edge. Do not suppress
    // independent opposite-side world effects or successive real injuries.
    bool DuplicateBlast(uint64_t at, float side) {
        if (hurtAt_ && std::abs(side-hurtSide_)<1.15f &&
            (at>hurtAt_ ? at-hurtAt_ : hurtAt_-at)<=95) {
            ++stats_.mergedBlast;
            return true;
        }
        return false;
    }
    void LocalBlasts(std::vector<GameEvent>& events,const GameStateSnapshot& state,uint64_t now,float gain) {
        for (auto& e:events) {
            if (e.type!=GameEventType::DamageTaken || e.inferred || e.damageKind!=DamageKind::Explosion ||
                !e.timestampMs || !LiveEvent(e,state,now)) continue;
            hurtAt_=e.timestampMs;
            hurtSide_=std::isfinite(e.dirX) ? std::clamp(e.dirX,-1.f,1.f) : 0;
            ++stats_.localBlast;
            const bool delayed = Fresh(hurtAt_,blastAt_,95) && std::abs(blastSide_-hurtSide_)<1.15f;
            if (delayed) {
                if (nativeBlast_) encounters_.RetireExplosion(hurtAt_);
                else if (pulse_.impactHz==42.f) impact_={};
                ++stats_.mergedBlast;
            }
            // The spatial cue may already have reached a previous buffer.
            e.param3=delayed ? 0.f : std::clamp(gain,0.f,1.f);
        }
    }
    Encounters encounters_;
    SceneTexture pulse_{};
    bool active_ = false;
    bool riding_ = false, paused_ = false;
    // A load can precede both the pawn attachment and the cruise event.
    std::array<Signal,std::size(loops)+1> pendingRail_{};
    uint64_t lastMs_ = 0;
    View lastView_{};

    static float Distance2(const View& a, const View& b) {
        const float x = a.x - b.x, y = a.y - b.y, z = a.z - b.z;
        return x*x + y*y + z*z;
    }
    Location& Slot(uint32_t object, bool write = false) {
        // Eight candidates with an odd step. Reads never evict.
        const auto hash = object*2654435761u;
        const auto start = hash >> 22;
        const auto step = (hash & 1023u) | 1u;
        auto* oldest = &locations_[start];
        for (unsigned i=0; i<8; ++i) {
            auto& slot = locations_[(start+i*step) & 1023u];
            if (slot.object == object && (slot.positionMs || slot.occlusionMs)) return slot;
            if (std::max(slot.positionMs,slot.occlusionMs) <
                std::max(oldest->positionMs,oldest->occlusionMs)) oldest = &slot;
        }
        if (write && (oldest->positionMs || oldest->occlusionMs)) {
            ++stats_.evictions;
            // Pay for checking the eight active sources only on a collision.
            if (encounters_.Running(oldest->object)) {
                Location* alternate = nullptr;
                for (unsigned i=0; i<8; ++i) {
                    auto& slot = locations_[(start+i*step) & 1023u];
                    if (!encounters_.Running(slot.object) && (!alternate ||
                        std::max(slot.positionMs,slot.occlusionMs) <
                        std::max(alternate->positionMs,alternate->occlusionMs))) alternate = &slot;
                }
                if (alternate) return *alternate;
            }
        }
        return *oldest;
    }

    void Impact(const Signal& s, const View& camera) {
        const bool particle = s.origin==Origin::Particle;
        Location point{};
        if (particle) {
            point.positionMs=s.ms;
            point.x=s.x; point.y=s.y; point.z=s.z;
        }
        const auto& src = particle ? point : Slot(s.object);
        if (!camera.valid || (!particle && (!s.instance || s.object == globalObject || src.object!=s.object)) ||
            !Fresh(lastMs_, src.positionMs, 250)) { ++stats_.missing; return; }
        ++stats_.located;
        if (!particle && impact_.object == s.object && impact_.instance == s.instance &&
            Fresh(s.ms, impact_.ms, 175)) return;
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
        if (blast && (DuplicateBlast(s.ms,pan) ||
            (Fresh(s.ms,blastAt_,90) && std::abs(pan-blastSide_)<.4f))) return;
        if (s.kind==Kind::Glass && Fresh(s.ms,glassAt_,65) && std::abs(pan-glassSide_)<.45f) return;
        if (s.kind==Kind::Water && pulse_.impactHz==93.f && Fresh(s.ms,impact_.ms,65)) return;
        // Only the strongest recent contact is retained. No backlog of late hits.
        if (Fresh(s.ms, impact_.ms, 45) && amp <= std::max(pulse_.impactLeft, pulse_.impactRight)) return;
        if (blast) { blastAt_=s.ms; blastSide_=pan; nativeBlast_=false; }
        if (s.kind==Kind::Glass) { glassAt_=s.ms; glassSide_=pan; }
        if (particle) ++stats_.particle;
        impact_ = {particle ? globalObject : s.object, s.instance, s.ms, s.sequence};
        pulse_.impactLeft = amp * (1 - .8f * std::max(0.f, pan));
        pulse_.impactRight = amp * (1 + .8f * std::min(0.f, pan));
        pulse_.impactHz = blast ? 42.f : s.kind == Kind::Glass ? 205.f : s.kind == Kind::Water ? 93.f : 148.f;
    }

    float SceneGain(const Signal& s, const View& camera, bool* located = nullptr, float* pan = nullptr) {
        if (s.kind >= Kind::Catch || s.kind == Kind::Rain || s.kind == Kind::NativeLoop) return 1;
        const auto& src = Slot(s.object);
        // Scripted 2D sound often has no emitter. Do not invent a direction.
        const bool match = src.object == s.object;
        const float obscured = match && Fresh(lastMs_, src.occlusionMs, 250) ? src.blocked : 0;
        if (!camera.valid || !match || !Fresh(lastMs_, src.positionMs, 250))
            return located && *located ? 0.f : .55f * (1.f-obscured);
        if (located) *located = true;
        const float distance = std::sqrt(Distance2(camera, {src.x,src.y,src.z}));
        if (pan && std::isfinite(distance) && distance > 0) {
            const float yaw = float(camera.yaw & 65535)*(6.28318530718f/65536.f);
            // A nearby platform under both feet remains nearly centred.
            const float side = (src.y-camera.y)*std::cos(yaw)-(src.x-camera.x)*std::sin(yaw);
            *pan = std::clamp(side/std::max(350.f,distance),-1.f,1.f);
        }
        const bool distant = s.kind == Kind::Collapse || s.kind == Kind::Explosion || s.kind == Kind::Lightning ||
            s.kind == Kind::Bridge || (s.kind >= Kind::Depart && s.kind <= Kind::BridgeSeat) ||
            s.kind == Kind::Launch;
        const float reach = distant ? 4500.f : 2000.f;
        return std::max(0.f, 1.f-distance/reach) * (1.f-obscured);
    }

    void Accept(const Signal& s, const View& camera, bool riding) {
        if (IsStop(s)) {
            const auto cruise = pendingRail_[1];
            for (auto& p : pendingRail_) {
                if (!p.ms || Older(s,p)) continue;
                if (s.kind == Kind::StopInstance ?
                    (s.instance == p.instance || (s.instance == cruise.instance && p.object == cruise.object)) :
                    ((s.object == globalObject || s.object == p.object) &&
                    (s.kind == Kind::StopObject || (s.kind == p.kind && (!s.instance || s.instance == p.instance)) ||
                     (s.kind == Kind::Traverse && (!s.instance || s.instance == cruise.instance))))) p = {};
            }
        }
        if ((s.kind >= Kind::Rain && s.kind <= Kind::Deck) || s.kind > Kind::Blast) {
            auto cue = s;
            float gain = 0;
            if (cue.origin==Origin::Particle) {
                if (!camera.valid || s.kind!=Kind::Collapse) return;
                const float dx=s.x-camera.x, dy=s.y-camera.y;
                const float dist=std::sqrt(Distance2(camera,{s.x,s.y,s.z}));
                if (!std::isfinite(dist) || dist>=2100.f) return;
                const float yaw=float(camera.yaw & 65535)*(6.28318530718f/65536.f);
                cue.y=(dy*std::cos(yaw)-dx*std::sin(yaw))/std::max(240.f,dist);
                cue.located=true;
                gain=.55f*(1.f-dist/2100.f);
                ++stats_.particle;
            } else gain = SceneGain(s,camera,&cue.located,&cue.y);
            if (!s.stop && s.kind==Kind::Shatter && gain>0) {
                if (Fresh(s.ms,glassAt_,65) && (!cue.located || std::abs(cue.y-glassSide_)<.45f)) return;
                glassAt_=s.ms; glassSide_=cue.y;
            }
            if (!s.stop && s.kind==Kind::Explosion && gain>0) {
                if (DuplicateBlast(s.ms,cue.y) || (Fresh(s.ms,blastAt_,90) &&
                    std::abs(cue.y-blastSide_)<.4f)) return;
                blastAt_=s.ms; blastSide_=cue.y; nativeBlast_=true;
            }
            if (!s.stop && s.kind==Kind::Rain && s.x>0) ++stats_.rain;
            if (!s.stop && s.instance && s.kind < Kind::Catch) {
                if (cue.located) ++stats_.spatial; else ++stats_.fallback;
                if (!gain) ++stats_.outside;
                const auto& p = Slot(s.object);
                if (p.object == s.object && Fresh(lastMs_,p.occlusionMs,250) && p.blocked>0)
                    ++stats_.obscured;
            }
            encounters_.Accept(cue,gain);
            return;
        }
        if (s.kind == Kind::StopObject || s.kind == Kind::StopInstance) {
            encounters_.Accept(s);
            const bool all = s.kind == Kind::StopObject && s.object == globalObject;
            auto stops = [&](const Playing& p) {
                return s.kind == Kind::StopInstance ? p.instance == s.instance : all || p.object == s.object;
            };
            if (rail_[0].instance && stops(rail_[0]) && !rail_[0].Newer(s)) {
                rail_ = {};
                throttle_ = {};
            } else for (auto& l : rail_) if (stops(l) && !l.Newer(s)) l = {};
            if (stops(impact_) && !impact_.Newer(s)) impact_ = {};
            if (s.kind == Kind::StopObject) {
                if (all) { for (auto& loc : locations_) loc.Retire(s); }
                else if (auto& loc = Slot(s.object); loc.object == s.object) loc.Retire(s);
                for (auto& w : winds_) if (all || w.object == s.object) {
                    for (auto* c : {&w.intensity,&w.volume,&w.side,&w.front,&w.blocking})
                        if (!c->Newer(s)) *c = {};
                    if (!w.intensity.ms && !w.volume.ms && !w.side.ms && !w.front.ms && !w.blocking.ms) w = {};
                }
                if ((all || throttle_.object == s.object) && !throttle_.Newer(s)) throttle_ = {};
            }
            return;
        }
        if (s.kind >= Kind::Traverse && s.kind <= Kind::Electric) {
            if (!riding && !s.stop) return;
            auto& loop = rail_[unsigned(s.kind) - unsigned(Kind::Traverse)];
            if (loop.Newer(s)) return;
            if (!s.stop) {
                if (!s.instance || s.object == globalObject) return;
                if (Remote(s.object,camera)) { ++stats_.railRemote; return; }
                if (s.kind == Kind::Traverse && loop.instance && loop.object != s.object &&
                    Fresh(s.ms,loop.Start(),30000) && !Remote(loop.object,camera) &&
                    !RailLocal(s.object,camera,220)) { ++stats_.railRemote; return; }
                if (s.kind == Kind::Traverse && (loop.instance != s.instance || loop.object != s.object)) {
                    // Keep early matching loads only on the first cruise.
                    for (size_t i=1; i<rail_.size(); ++i)
                        if (loop.instance || rail_[i].object != s.object || !Fresh(s.ms,rail_[i].ms,80))
                            rail_[i] = {};
                    if (loop.instance || throttle_.object != s.object || !Fresh(s.ms,throttle_.ms,80))
                        throttle_ = {};
                } else if (s.kind != Kind::Traverse && rail_[0].instance && s.object != rail_[0].object) {
                    // Split emitters require spatial AND temporal evidence.
                    // Never associate another rider just by the sound ID.
                    const auto& anchor = rail_[0];
                    if (!Fresh(s.ms,anchor.Start(),80) || !CoLocated(anchor.object,s.object,camera)) {
                        ++stats_.railRemote;
                        return;
                    }
                    ++stats_.auxiliary;
                }
                if (loop.instance != s.instance || loop.object != s.object)
                    loop = {s.object, s.instance, s.ms, s.sequence};
            }
            else if (s.ms >= loop.ms && (loop.object == s.object || s.object == globalObject) &&
                     (!s.instance || loop.instance == s.instance)) {
                if (s.kind == Kind::Traverse) { rail_ = {}; throttle_ = {}; }
                else loop = {};
            }
            return;
        }
        if (s.kind >= Kind::Water) {
            if (!s.stop) Impact(s, camera);
            else if (!impact_.Newer(s) && (!s.instance || impact_.instance == s.instance) &&
                     (s.object == impact_.object || s.object == globalObject)) impact_ = {};
            return;
        }
        if (!std::isfinite(s.x) || !std::isfinite(s.y) || !std::isfinite(s.z)) return;
        const auto unit = std::clamp(s.x, 0.f, 1.f);
        const auto axis = std::clamp(s.x, -1.f, 1.f);
        switch (s.kind) {
            case Kind::WindIntensity: WindFor(s.object,s.ms).intensity.Store(s,unit); break;
            case Kind::WindVolume: WindFor(s.object,s.ms).volume.Store(s,unit); break;
            case Kind::WindSide: WindFor(s.object,s.ms).side.Store(s,axis); break;
            case Kind::WindFront: WindFor(s.object,s.ms).front.Store(s,axis); break;
            case Kind::WindBlock: WindFor(s.object,s.ms).blocking.Store(s,unit); break;
            case Kind::Throttle:
                if (riding && (!rail_[0].instance || rail_[0].object == s.object)) throttle_.Store(s,axis);
                break;
            case Kind::Position: case Kind::Obstruction: {
                if (s.object == globalObject) break;
                auto& src = Slot(s.object,true);
                if (src.object != s.object) src = {s.object};
                if (s.kind == Kind::Position) {
                    if (s.ms < src.positionMs || (s.ms == src.positionMs &&
                        int32_t(s.sequence-src.positionSeq)<0)) break;
                    src.positionSeq = s.sequence;
                    // Wwise (Y,Z,X) -> UE (X,Y,Z), checked against camera samples.
                    src.x = s.z; src.y = s.x; src.z = s.y; src.positionMs = s.ms;
                } else {
                    if (s.ms < src.occlusionMs || (s.ms == src.occlusionMs &&
                        int32_t(s.sequence-src.occlusionSeq)<0)) break;
                    src.occlusionSeq = s.sequence;
                    src.occlusionMs = s.ms;
                    src.blocked = std::clamp(std::max(s.x, s.y), 0.f, 1.f);
                }
                break;
            }
            default: break;
        }
    }

    void LostStops(uint64_t now) {
        ++stats_.lostStops;
        encounters_.StopLoops();
        rail_ = {};
        pendingRail_ = {};
        throttle_ = {};
        winds_ = {};
        impact_ = {};
        locations_ = {};
        since_ = now;
    }
    // A dense mailbox usually covers a short range of tickets. Scatter to
    // ticket order in linear time only if that order also respects capture
    // time. A stalled producer, duplicate ticket or large gap falls back
    // to the canonical time/sequence comparison before any signal is used.
    static void Order(const Signal** list, size_t count) {
        if (count >= 48) {
            const auto first = (*std::min_element(list,list+count,[](auto a,auto b) {
                return int32_t(a->sequence-b->sequence)<0;
            }))->sequence;
            std::array<const Signal*,2048> bySequence;
            const size_t limit = std::min(count*2,bySequence.size());
            std::fill_n(bySequence.begin(),limit,nullptr);
            size_t n=0, end=0;
            for (;n<count;++n) {
                const size_t at = list[n]->sequence-first;
                if (at>=limit || bySequence[at]) break;
                bySequence[at]=list[n];
                end=std::max(end,at+1);
            }
            if (n==count) {
                size_t j=0;
                bool monotone=true;
                for (size_t i=0;i<end;++i) if (auto* item=bySequence[i]) {
                    if (j && item->ms<list[j-1]->ms) monotone=false;
                    list[j++]=item;
                }
                if (monotone) return;
            }
        }
        std::sort(list,list+count,[](auto a,auto b){ return Older(*a,*b); });
    }
public:
    unsigned Evictions() const { return stats_.evictions; }
    const auto& Results() const { return encounters_.Results(); }
    const WorldStats& Stats() const { return stats_; }
    void Reset() {
        auto stats = stats_;
        ++stats.resets;
        const auto totals = encounters_.Results();
        *this = {};
        stats_ = stats;
        encounters_.RestoreResults(totals);
    }
    Signal StructureCue() const { return encounters_.StructureCue(lastMs_); }
    SceneTexture Update(const Batch& batch, const View& camera, const GameStateSnapshot& state,
                        immersion::Mode mode, uint64_t now, float gain, bool discontinuity = false,
                        std::vector<GameEvent>* actions = nullptr) {
        const bool playing = mode == immersion::Mode::Gameplay;
        const bool frozenPause = !state.timestampMs && state.worldEpoch && paused_;
        const bool pause = (mode == immersion::Mode::Menu || mode == immersion::Mode::Silent) &&
                           state.paused && (state.playerAlive || frozenPause) && !state.inLoading;
        if (discontinuity || state.inLoading || (!pause && (!state.playerAlive || state.paused)) ||
            (!playing && !pause && mode != immersion::Mode::Scripted) || !std::isfinite(gain) || gain <= 0) {
            if (active_) Reset();
            return {};
        }
        const bool newWorld = world_ && state.worldEpoch && world_ != state.worldEpoch;
        const bool cut = camera.valid && lastView_.valid && Distance2(camera,lastView_) > 2500.f*2500.f;
        const bool gap = lastMs_ && (now < lastMs_ || (!paused_ && !Fresh(now,lastMs_,250)));
        if (newWorld || gap || cut) {
            Reset();
            if (cut) ++stats_.cuts;
            if (!newWorld) since_ = state.timestampMs && Fresh(now,state.timestampMs,180) ?
                                     state.timestampMs : now;
        }
        world_ = state.worldEpoch;
        active_ = true;
        lastMs_ = now;
        if (camera.valid) lastView_ = camera;
        if (pause) {
            if (!paused_) {
                encounters_.SilenceTransient();
                impact_ = {};
                pendingRail_ = {};
                winds_ = {};
                pausedAt_ = now;
            }
            motion_ = {};
            platform_ = {};
            paused_ = true;
            lastPauseSample_ = now;
            for (size_t i=0; i<batch.count; ++i) {
                const auto& s = batch.items[i];
                if (IsStop(s) && (!s.world || s.world == state.worldEpoch)) {
                    retired_.Remember(s);
                    Accept(s,camera,false);
                }
            }
            if (batch.missedStops) LostStops(now);
            return {};
        }
        if (paused_ && pausedAt_ && now >= pausedAt_) {
            const auto dt = now-pausedAt_;
            encounters_.Resume(dt);
            for (auto& p : rail_) if (p.ms) p.paused += dt;
            throttle_ = {};
            const auto resumeAt = Fresh(now,state.timestampMs,180) ? state.timestampMs : lastPauseSample_;
            since_ = std::max(since_,std::max(lastPauseSample_,resumeAt));
        }
        paused_ = false;
        if (actions && playing) LocalBlasts(*actions,state,now,gain);
        const bool riding = playing && state.onSkyline;
        if (!riding) { rail_ = {}; throttle_ = {}; motion_ = {}; }
        if (!playing || riding || state.isFalling) platform_ = {};
        for (auto& early : pendingRail_) if (early.ms) {
            // A longer lead is safe only with a measured local emitter.
            const unsigned lead = RailLocal(early.object,camera,220) ? 160 : 80;
            if (!playing || !Fresh(now,early.ms,lead)) {
                ++stats_.unpaired;
                if (playing) ++stats_.earlyExpired; else ++stats_.earlyCancelled;
                early={};
            }
            else if (riding) { Accept(early,camera,true); early = {}; }
        }
        auto apply = [&](const Signal& s) {
            if ((s.world && s.world != state.worldEpoch) || (cut && !s.world)) {
                ++stats_.otherWorld;
                return;
            }
            if (s.kind == Kind::Traverse && !IsStop(s)) ++stats_.railStarts;
            if (IsStop(s)) {
                retired_.Remember(s);
            } else {
                if (s.ms < since_ || !Fresh(now,s.ms,120)) {
                    ++stats_.expired;
                    if (s.ms<since_) ++stats_.preReset; else ++stats_.late;
                    return;
                }
                if (retired_.Retired(s)) { ++stats_.retired; return; }
                if (playing && !riding && !riding_ && s.kind >= Kind::Throttle && s.kind <= Kind::Electric &&
                    state.timestampMs && (s.ms >= state.timestampMs || RailLocal(s.object,camera,220)) &&
                    Fresh(now,s.ms,80) && !Remote(s.object,camera)) {
                    auto& early = pendingRail_[unsigned(s.kind)-unsigned(Kind::Throttle)];
                    if (!early.ms || (!Older(s,early) && (!RailLocal(early.object,camera,220) ||
                        RailLocal(s.object,camera,220)))) early = s;
                }
            }
            Accept(s,camera,riding);
        };
        if (!batch.count) {
            for (size_t i=0;i<batch.valueCount;++i) apply(batch.values[i]);
        } else {
            // Restore order across both lanes around retirement and ID reuse.
            std::array<const Signal*,1280> order;
            size_t n = 0;
            for (size_t i=0;i<batch.count;++i) order[n++] = &batch.items[i];
            for (size_t i=0;i<batch.valueCount;++i) order[n++] = &batch.values[i];
            Order(order.data(),n);
            for (size_t i=0;i<n;++i) apply(*order[i]);
        }
        if (rail_[0].instance && Remote(rail_[0].object,camera)) {
            // A late far position must not turn into an unlocated local
            // cruise when the location expires.
            ++stats_.railRemote;
            rail_ = {};
            throttle_ = {};
        }
        riding_ = riding;
        if (batch.missedStops || (batch.overflow && batch.count == batch.items.size())) {
            LostStops(now);
        }
        gain = std::min(1.f, gain);
        SceneTexture result{};
        encounters_.Mix(result, now, gain, [&](Signal& loop, float& pan) {
            const bool known = loop.located;
            const auto level = SceneGain(loop,camera,&loop.located,&pan);
            if (!known && loop.located) ++stats_.acquired;
            return level;
        });
        if (!result.ownsRumble && Fresh(now,state.nativeSampleAt,38) && state.nativeSegmentMs>=8 &&
            state.nativeSegmentMs<=10000) {
            // The game still supplies the actual motor levels and stops.
            // Segment length affects colour only, never amplitude or onset.
            const float crisp=std::clamp((150.f-state.nativeSegmentMs)/120.f,-.35f,1.f);
            result.nativePitch=22.f*gain*crisp;
            if (latestSegment_!=state.nativeSampleAt) {
                ++stats_.nativeSegments;
                latestSegment_=state.nativeSampleAt;
            }
        }
        bool pairedWind=false;
        for (const auto& w : winds_) {
            const auto obj = w.object;
            if (!w.intensity.Matches(now,obj) || !w.volume.Matches(now,obj)) continue;
            pairedWind=true;
            const float block = w.blocking.Matches(now,obj) ? w.blocking.value : 0;
            const float side = w.side.Matches(now,obj) ? w.side.value : 0;
            const float front = w.front.Matches(now,obj) ? std::abs(w.front.value) : 0;
            const float wind = gain * std::sqrt(w.intensity.value * w.volume.value) * (1-block) * (.85f+.15f*front);
            if (wind <= std::max(result.windLeft,result.windRight)) continue;
            result.windLeft = wind * (1 - .8f * std::max(0.f, side));
            result.windRight = wind * (1 + .8f * std::min(0.f, side));
        }
        const auto& v=state.weather;
        if (!pairedWind && playing && camera.valid && Fresh(now,v.observed,155) &&
            std::isfinite(v.intensity) && v.intensity>0 && std::isfinite(v.x) && std::isfinite(v.y) &&
            v.x*v.x+v.y*v.y<=1.05f) {
            if (!volumeStart_ || !Fresh(now,volumeAt_,180)) {
                volumeStart_=now;
                gust_=v.gust;
                gustAt_=0;
            }
            if (v.observed!=volumeAt_) {
                ++stats_.weather;
                if (v.gust!=gust_) { gustAt_=now; gust_=v.gust; }
            }
            volumeAt_=v.observed;
            const float yaw=float(camera.yaw&65535)*(6.28318530718f/65536.f);
            const float side=std::clamp(v.y*std::cos(yaw)-v.x*std::sin(yaw),-1.f,1.f);
            const float age=float(now-volumeStart_)*.001f;
            // No known physical unit for this field. Bound the fallback,
            // honour even a lone occlusion control and let steady wind settle.
            float shelter=0;
            for (const auto& w:winds_)
                if (w.blocking.Matches(now,w.object)) shelter=std::max(shelter,w.blocking.value);
            const float gust=Fresh(now,gustAt_,450) ? .52f*(1-float(now-gustAt_)/450.f) : 0;
            const float strength=gain*.48f*(v.intensity/(1.f+v.intensity))*(1-shelter)*
                std::min(1.f,age*6.f)*std::clamp(1.15f-age*.21f+gust,.20f,1.f);
            result.windLeft=strength*(1-.76f*std::max(0.f,side));
            result.windRight=strength*(1+.76f*std::min(0.f,side));
        } else volumeAt_=volumeStart_=0;
        const uint64_t duration = pulse_.impactHz == 42.f ? 175 : 75;
        if (Fresh(now, impact_.ms, duration)) {
            const float t = float(now - std::min(now, impact_.ms)) / float(duration);
            result.impactLeft = pulse_.impactLeft * gain * (1-t)*(1-t);
            result.impactRight = pulse_.impactRight * gain * (1-t)*(1-t);
            result.impactHz = pulse_.impactHz;
        }
        if (playing && !riding && !state.isFalling && platform_.Update(state.support,now,gain,result))
            ++stats_.platform;
        const float travelSpeed = state.RailSpeed();
        const bool movingSample = riding && motion_.Update(state,now,gain,result);
        if (movingSample) ++stats_.physical;
        if (riding && travelSpeed > 45) {
            const auto& travel = rail_[0];
            if (travel.instance && Fresh(now, travel.Start(), 30000) && !Remote(travel.object,camera)) {
                if (movingSample) ++stats_.cruise;
                const float speed = std::min(1.f,travelSpeed/900.f);
                float load = .15f + .15f * speed;
                if (throttle_.Matches(now, travel.object)) load += .12f * std::abs(throttle_.value);
                constexpr float add[] = {0, .16f, .36f, .12f, .08f, .06f, .20f};
                for (size_t i = 1; i < rail_.size(); ++i) {
                    const auto& part = rail_[i];
                    if (!part.instance || !Fresh(now,part.Start(),5000)) continue;
                    if (part.object != travel.object && !CoLocated(travel.object,part.object,camera)) continue;
                    load += add[i];
                    if (i == 6) result.railElectric = gain;
                }
                result.rail = gain * std::min(load, 1.f);
            }
        }
        return result;
    }
};

} // namespace bsi_ds::scene
