#pragma once

#include "game/encounters.h"
#include "game/event_capture.h"
#include "game/interaction_points.h"
#include "game/patterns.h"
#include "game/ue3_reflect.h"

namespace bsi_ds::hooks {

// Game thread only. Component pointers are weak identities, never forwarded
// to the mixer. Revalidate template, class and flags on every refresh.
class WeatherSources {
    struct Emitter {
        const void* component = nullptr;
        const void* asset = nullptr;
        const void* cls = nullptr;
        float level = 0;
    };
    std::array<Emitter, 6> emitters_{};
    struct NameMatch { int32_t index = 0; float level = 0; };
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
        for (auto& e : emitters_) if (e.component == component) {
            e = {};
            next_ = 0;
        }
    }
    void Activate(const void* component) {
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
            if (!patterns::FNameText(name, text, sizeof(text))) return;
            entry = {name, scene::PlayerRain(text)};
        }
        const float wet = entry.level;
        if (!wet || !patterns::ReadField(component, patterns::kUObjectClassOffset, cls) || !cls) return;
        for (auto& e : emitters_) if (!e.component) {
            e = {component, asset, cls, wet};
            next_ = 0;
            return;
        }
    }
    void Recheck() { rescan_ = next_ = 0; cursor_ = actor_ = 0; }

    // Recover effects already active on the local pawn, controller or camera.
    // All three inherit Actor. Copy only one small array slice per sample,
    // never keeping an array pointer across views.
    void Discover(const void* pawn, const void* pc, uint32_t components, uint32_t camera,
                  uint64_t now, reflect::LookupBudget& budget) {
        if (!components || now < rescan_ || !budget.Available()) return;
        const void* owner = actor_ == 0 ? pawn : pc;
        if (actor_ == 2 && (!camera || !patterns::ReadField(pc, camera, owner))) owner = nullptr;
        struct List { const void* const* data; int32_t count, capacity; } items{};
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
                    char name[80]{};
                    if (slice[i] && reflect::ClassNameOf(slice[i], name, sizeof(name)) &&
                        (std::string_view(name) == "ParticleSystemComponent" ||
                         std::string_view(name) == "XParticleSystemComponent")) Activate(slice[i]);
                }
                if (cursor_ < unsigned(items.count)) return;
            }
        }
        cursor_ = 0;
        if (++actor_ == 3) { actor_ = 0; rescan_ = now + 3000; }
    }

    scene::Signal Refresh(uint64_t now) {
        if (now < next_) return {};
        next_ = now + 90;
        float strength = 0;
        for (auto& e : emitters_) if (e.component) {
            const void *asset = nullptr, *cls = nullptr;
            if (!Active(e.component, asset) || asset != e.asset ||
                !patterns::ReadField(e.component, patterns::kUObjectClassOffset, cls) || cls != e.cls)
                e = {};
            else strength = std::max(strength, e.level);
        }
        if (!wet_ && !strength) return {};
        wet_ = strength > 0;
        return {scene::Kind::Rain, 0, 0, 0, strength};
    }
};

class PlayerSources {
    using Kind = scene::Kind;
    const void *pc_ = nullptr, *pawn_ = nullptr, *lastWave_ = nullptr;
    reflect::PropertyScan managerScan_;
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
    uint32_t mode_ = 0, item_ = 0, manager_ = 0, kill_ = 0, velocity_ = 0, camera_ = 0, components_ = 0;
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
