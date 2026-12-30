#pragma once

#include "game/encounters.h"
#include "game/event_capture.h"
#include "game/interaction_points.h"
#include "game/patterns.h"
#include "game/source_proof.h"
#include "game/ue3_reflect.h"

namespace bsi_ds::hooks {

// Game thread only. Component pointers are weak identities, never forwarded
// to the mixer. Revalidate template, class and flags on every refresh.
struct ParticleMetadata : proof::Live {
    static bool Name(int32_t index, char* text, size_t length) {
        return patterns::FNameText(index,text,length);
    }
};

template<class Metadata = ParticleMetadata>
class BasicWeatherSources {
    using Ptr = const void*;
    struct List { const void* const* data; int32_t count, capacity; };
    struct Emitter {
        const void* component = nullptr;
        const void* asset = nullptr;
        const void* cls = nullptr;
        float level = 0;
        Ptr member = nullptr;
        unsigned slot = 0;
    };
    // Both particle classes can be active at once. Switching them must not
    // restart an incomplete Owner walk every sample.
    struct OwnerCache { Ptr type = nullptr; typename Metadata::Scan scan; };
    std::array<OwnerCache,2> owners_{};
    std::array<Emitter, 6> emitters_{};
    struct NameMatch { int32_t index = 0; float level = 0; scene::Kind hit = scene::Kind::None; };
    struct Burst { Ptr component{}, asset{}, cls{}; scene::Kind hit{}; uint64_t at{}; };
    std::array<Burst,8> bursts_{};
    struct PoseCache { Ptr type{}; typename Metadata::Scan scan; StructLayout<Metadata> layout; };
    std::array<PoseCache,2> poses_{};
    unsigned burstCursor_ = 0;
    static bool Point(Ptr component, uint32_t offset, scene::Signal& s) {
        // UE row-vector affine transform. Reject an uninitialised transform,
        // a local Translation field, a corrupt matrix or a bogus origin.
        float m[16]{};
        if (!offset || !patterns::ReadFieldBytes(component,offset,m,sizeof(m))) return false;
        for (float v : m) if (!std::isfinite(v) || std::abs(v)>1000000.f) return false;
        if (m[3]!=0 || m[7]!=0 || m[11]!=0 || std::abs(m[15]-1.f)>.001f) return false;
        for (unsigned i : {0u,4u,8u}) {
            const float n = m[i]*m[i]+m[i+1]*m[i+1]+m[i+2]*m[i+2];
            if (n<.000001f || n>1000000.f) return false;
        }
        s.x=m[12]; s.y=m[13]; s.z=m[14];
        return s.x!=0 || s.y!=0 || s.z!=0;
    }
    std::array<NameMatch, 64> names_{};
    uint64_t next_ = 0;
    bool wet_ = false;

    unsigned actor_ = 0, cursor_ = 0;
    uint64_t rescan_ = 0;

    static bool Active(const void* component, const void*& asset) {
        patterns::FieldBlock<points::kParticleTemplate, points::kParticleFlags+4> data(component);
        uint32_t flags = 0;
        return data.Get<points::kParticleFlags>(flags) && (flags & 0x8c) == 0x80 &&
               data.Get<points::kParticleTemplate>(asset) && asset;
    }
public:
    void Remove(const void* component) {
        for (auto& b : bursts_) if (b.component==component) b={};
        for (auto& e : emitters_) if (e.component == component) {
            e = {};
            next_ = 0;
        }
    }
    void Activate(const void* component, Ptr member = nullptr, unsigned slot = 0, uint64_t at = 0) {
        if (!component) return;
        Remove(component);
        const void *asset = nullptr, *cls = nullptr;
        if (!Active(component, asset)) return;
        // Use the fingerprinted FName directly. Emitters can start before
        // the first pawn has established the general reflection cache.
        int32_t name = 0;
        if (!patterns::ReadField(asset, patterns::kUObjectNameIndexOffset, name) || name <= 0) return;
        auto& entry = names_[unsigned(name) % names_.size()];
        if (entry.index != name) {
            char text[96]{};
            if (!Metadata::Name(name, text, sizeof(text))) return;
            entry = {name, scene::AttachedRain(text), scene::ParticleKind(text)};
        }
        const float wet = entry.level;
        if ((!wet && entry.hit==scene::Kind::None) ||
            !patterns::ReadField(component,patterns::kUObjectClassOffset,cls) || !cls) return;
        if (!wet) {
            // A discovery pass sees already running components, never an onset.
            if (at && !member) bursts_[burstCursor_++ % bursts_.size()]={component,asset,cls,entry.hit,at};
            return;
        }
        Emitter* free = nullptr;
        for (auto& e : emitters_) {
            if (!e.component) { free = &e; break; }
            if (member && !e.member) free = &e;
        }
        if (!free) return;
        *free = {component, asset, cls, wet, member, slot};
        next_ = 0;
    }
    void Recheck() { rescan_ = next_ = 0; cursor_ = actor_ = 0; bursts_ = {}; }

    template<class Send>
    void FlushBursts(uint64_t now, reflect::LookupBudget& budget, Send send) {
        unsigned reads=0;
        for (auto& b : bursts_) {
            if (!b.component) continue;
            if (!scene::Fresh(now,b.at,55)) { b={}; continue; }
            if (reads>=3 || !budget.Available()) continue;
            ++reads;
            Ptr asset=nullptr, cls=nullptr, field=nullptr;
            if (!Active(b.component,asset) || asset!=b.asset ||
                !patterns::ReadField(b.component,patterns::kUObjectClassOffset,cls) || cls!=b.cls) {
                b={}; continue;
            }
            auto& cache=poses_[poses_[0].type && poses_[0].type!=cls ? 1 : 0];
            cache.type=cls;
            uint32_t matrix=0;
            if (!cache.scan.Advance(b.component,cls,now,budget,{
                {{"LocalToWorld"},"StructProperty",&matrix,nullptr,&field}}) ||
                !cache.layout.Resolve(field,"Matrix",false) || cache.layout.stride!=64) continue;
            scene::Signal s{b.hit};
            if (!Point(b.component,matrix,s)) continue;
            s.ms=b.at;
            s.origin=scene::Origin::Particle;
            send(s);
            b={};
        }
    }

    // Recover effects already active on the local pawn, controller or camera.
    // All three inherit Actor. Copy only one small array slice per sample,
    // never keeping an array pointer across views.
    void Discover(const void* pawn, const void* pc, uint32_t components, uint32_t camera,
                  uint64_t now, reflect::LookupBudget& budget) {
        if (!components || now < rescan_ || !budget.Available()) return;
        const void* owner = actor_ == 0 ? pawn : pc;
        if (actor_ == 2 && (!camera || !patterns::ReadField(pc, camera, owner))) owner = nullptr;
        List items{};
        const void* slice[4]{};
        if (owner && patterns::ReadField(owner, components, items) && items.data &&
            items.count > 0 && items.count <= items.capacity && items.capacity <= 4096 &&
            cursor_ < unsigned(items.count)) {
            const unsigned n = std::min(4u, unsigned(items.count) - cursor_);
            if (patterns::ReadFieldBytes(items.data, cursor_*sizeof(void*), slice, n*sizeof(void*))) {
                for (unsigned i = 0; i < n; ++i) {
                    if (!budget.Available()) return;
                    --budget.remaining;
                    ++cursor_;
                    if (slice[i] && (Metadata::Is(slice[i],"ParticleSystemComponent") ||
                                     Metadata::Is(slice[i],"XParticleSystemComponent")))
                        Activate(slice[i],owner,cursor_-1);
                }
                if (cursor_ < unsigned(items.count)) return;
            }
        }
        cursor_ = 0;
        if (++actor_ == 3) { actor_ = 0; rescan_ = now + 3000; }
    }

    scene::Signal Refresh(uint64_t now, Ptr pawn, Ptr pc, uint32_t components, uint32_t camera,
                          reflect::LookupBudget& budget, proof::Journal* journal) {
        if (now < next_) return {};
        next_ = now + 90;
        float strength = 0;
        Ptr lens = nullptr;
        if (camera) patterns::ReadField(pc,camera,lens);
        auto local = [&](Ptr p) { return p && (p == pc || p == pawn || p == lens); };
        int accepted = 0, foreign = 0, unknown = 0, invalid = 0;
        const char* who = "unknown";
        for (auto& e : emitters_) if (e.component) {
            const void *asset = nullptr, *cls = nullptr;
            if (!Active(e.component, asset) || asset != e.asset ||
                !patterns::ReadField(e.component, patterns::kUObjectClassOffset, cls) || cls != e.cls)
                { e = {}; ++invalid; continue; }
            Ptr owner = nullptr;
            uint32_t off = 0;
            auto& cache = owners_[owners_[0].type && owners_[0].type != cls ? 1 : 0];
            cache.type = cls;
            if (cache.scan.Advance(e.component,cls,now,budget,{{{"Owner"},"ObjectProperty",&off}}))
                patterns::ReadField(e.component,off,owner);
            if (owner && !local(owner)) { ++foreign; continue; }
            if (!owner && local(e.member) && components) {
                // Re-read the array and this slot. Neither old actor addresses
                // nor a previous component activation prove current attachment.
                List list{};
                Ptr current = nullptr;
                if (patterns::ReadField(e.member,components,list) && list.data && list.count > 0 &&
                    list.count <= list.capacity && list.capacity <= 4096 && e.slot < unsigned(list.count) &&
                    patterns::ReadField(list.data,e.slot*sizeof(Ptr),current) && current == e.component)
                    owner = e.member;
            }
            if (!owner) { ++unknown; continue; }
            if (e.level > strength) {
                strength = e.level;
                who = owner == pawn ? "pawn" : owner == pc ? "controller" : "camera";
            }
            ++accepted;
        }
        if (journal) journal->Note(now,proof::Topic::Rain,
            strength ? wet_ ? "active" : "start" : wet_ ? "stop" : "idle",who,
            strength ? "attached" : foreign ? "foreign" : unknown ? "owner" : invalid ? "stale" : "none",
            {accepted,foreign,unknown,invalid,int(std::round(strength*1000.f))});
        if (!wet_ && !strength) return {};
        wet_ = strength > 0;
        return {scene::Kind::Rain, 0, 0, 0, strength};
    }
};

using WeatherSources = BasicWeatherSources<>;

class PlayerSources {
    using Kind = scene::Kind;
    const void *pc_ = nullptr, *pawn_ = nullptr, *lastWave_ = nullptr;
    reflect::PropertyScan managerScan_, targetScan_;
    uint32_t wave_ = 0;
    bool resume_ = false;
    uint64_t nextPoll_ = 0;
    Kind waveKind_ = Kind::None;
    scene::CatchCycle catching_{};
    scene::KillClock kills_{};

    static Kind Identify(const void* wave) {
        char text[96]{};
        // Some XForceFeedbackWaveform subobjects carry a generic name.
        // Only accept a complete name on the object, archetype or owner.
        for (unsigned depth = 0; wave && depth < 3; ++depth) {
            if (reflect::ObjectName(wave, text, sizeof(text))) {
                auto k = scene::WaveKind(text);
                if (k != Kind::None) return k;
            }
            if (reflect::ArchetypeName(wave, text, sizeof(text))) {
                auto k = scene::WaveKind(text);
                if (k != Kind::None) return k;
            }
            const void* outer = nullptr;
            if (!patterns::ReadField(wave, patterns::kUObjectNameIndexOffset-sizeof(void*), outer) ||
                outer == wave) break;
            wave = outer;
        }
        return Kind::None;
    }
    bool Wave(const void* pc, uint64_t now, reflect::LookupBudget& budget, const void*& wave) {
        const void *manager = nullptr, *cls = nullptr;
        if (!manager_ || !patterns::ReadField(pc, manager_, manager) || !manager ||
            !patterns::ReadField(manager, patterns::kUObjectClassOffset, cls) || !cls) return false;
        if (!(managerScan_.Advance(manager, cls, now, budget,
              {{{"FFWaveform"}, "ObjectProperty", &wave_}}) & 1)) return false;
        return wave_ && patterns::ReadField(manager, wave_, wave);
    }
public:
    // Offsets resolved together with cinematic and vital fields on the same classes.
    uint32_t mode_ = 0, item_ = 0, manager_ = 0, kill_ = 0, camera_ = 0, components_ = 0;
    bool WaitingForCatch() const { return catching_.seenItem && !catching_.emitted; }
    void ClearEdges() {
        catching_ = {};
        kills_ = {};
        resume_ = true;
        nextPoll_ = 0;
    }

    template<class Sink>
    void Sample(const void* pc, const void* pawn, uint64_t now, bool playing,
                reflect::LookupBudget& budget, Sink send) {
        if (pc != pc_ || pawn != pawn_) {
            ClearEdges();
            pc_ = pc;
            pawn_ = pawn;
            lastWave_ = nullptr;
            waveKind_ = Kind::None;
        }
        uint8_t mode = 0;
        const void* item = nullptr;
        if (mode_ && item_ && patterns::ReadField(pc, mode_, mode) &&
            (!mode || patterns::ReadField(pc, item_, item))) {
            if (catching_.Observe(mode, item != nullptr)) send(scene::Signal{Kind::Catch});
        } else catching_ = {};
        if (!playing) kills_ = {};
        if (now < nextPoll_) return;
        nextPoll_ = now + 32;
        float time = 0;
        if (playing && kill_ && patterns::ReadField(pawn, kill_, time)) {
            if (kills_.Observe(time)) {
                scene::Signal signal{Kind::Kill};
                signal.origin = scene::Origin::Clock;
                send(signal);
            }
        } else kills_ = {};

        const void* wave = nullptr;
        if (!Wave(pc, now, budget, wave)) {
            resume_ = true;
            return;
        }
        // A controller manager can reference an effect destined for
        // a different player. Unknown ownership never authorises a named cue.
        if (wave) {
            const void *type=nullptr,*owner=nullptr;
            uint32_t off=0;
            if (!patterns::ReadField(wave,patterns::kUObjectClassOffset,type) || !type ||
                !targetScan_.Advance(wave,type,now,budget,{
                  {{"AffectedPlayerController"},"ObjectProperty",&off}}) ||
                !patterns::ReadField(wave,off,owner) || owner!=pc) {
                if (waveKind_==Kind::NativeLoop) send(scene::Signal{Kind::NativeLoop});
                waveKind_=Kind::None;
                lastWave_=nullptr;
                resume_=true;
                return;
            }
        }
        const bool changed = wave != lastWave_;
        const bool wasLoop = waveKind_ == Kind::NativeLoop;
        if (changed) {
            lastWave_ = wave;
            waveKind_ = Identify(wave);
        }
        const bool loop = waveKind_ == Kind::NativeLoop;
        if (loop || wasLoop) send(scene::Signal{Kind::NativeLoop, 0, 0, 0, loop ? 1.f : 0.f});
        if (changed && !loop && !resume_ && waveKind_ != Kind::None) {
            scene::Signal signal{waveKind_};
            signal.origin = scene::Origin::Wave;
            send(signal);
        }
        resume_ = false;
    }
};

} // namespace bsi_ds::hooks
