#pragma once

#include "common/event_queue.h"
#include "common/wave_ownership.h"

namespace bsi_ds {

// Single consumer. Direct events have zero lookahead. Only ambiguous sources
// wait for a more specific observation. A stop always passes immediately.
class EventTimeline {
    using E = GameEventType;
    struct Held {
        GameEvent event{};
        uint64_t due = 0;
    };
    Held motor_, damage_, detach_, shieldCast_, landing_, swing_, chargeEnd_;
    uint64_t lastCast_ = 0;
    uint32_t castHand_ = 0;
    uint32_t executed_ = 0;
    uint64_t lastForeground_ = 0, lastDamage_ = 0, lastDetach_ = 0, lastRelease_ = 0;
    uint32_t releaseHand_ = 0;
    uint64_t emittedDetach_ = 0;
    uint32_t world_ = 0, player_ = 0, input_ = 0;
    WaveOwnership waves_;
    WaveOwnership::Counts counts_{};
    bool replacing_ = false;

    static bool Near(uint64_t a, uint64_t b, uint64_t window) {
        return a && b && (a >= b ? a-b : b-a) <= window;
    }
    static void Hold(Held& slot, const GameEvent& event, uint64_t now, unsigned delay) {
        if (!slot.due) slot.due = std::min(event.timestampMs ? event.timestampMs : now, now) + delay;
        slot.event = event;
    }

public:
    uint64_t Deadline(uint64_t other=0) const {
        for (auto* held : {&motor_,&damage_,&detach_,&shieldCast_,&landing_,&swing_,&chargeEnd_})
            if (held->due && (!other || held->due<other)) other=held->due;
        return other;
    }
    const auto& Counts() const { return counts_; }
    void Reset() { const auto c = counts_; *this = {}; counts_ = c; }

    void Resolve(std::vector<GameEvent>& events, const GameStateSnapshot& state, uint64_t now) {
        if (world_ != state.worldEpoch || player_ != state.playerGeneration || input_ != state.inputEpoch) {
            Reset();
            input_ = state.inputEpoch;
            world_ = state.worldEpoch;
            player_ = state.playerGeneration;
        }
        std::erase_if(events,[&](const GameEvent& e) { return !LiveEvent(e,state,now); });
        if (events.size() > 1) {
            std::sort(events.begin(),events.end(),[](const auto& a, const auto& b) {
                if (a.timestampMs != b.timestampMs) return a.timestampMs < b.timestampMs;
                if (a.capturedUs != b.capturedUs) return a.capturedUs < b.capturedUs;
                return a.sequence < b.sequence;
            });
        }
        // Record direct evidence first. This also handles reversed submission
        // order inside one batch. Independent shots and direct damage survive.
        for (const auto& e : events) {
            if (e.inferred) continue;
            waves_.Observe(e);
            const auto at = e.timestampMs ? e.timestampMs : now;
            if (e.type == E::MeleeExecution) executed_ = e.action;
            if (e.type == E::DamageTaken) lastDamage_ = at;
            if (e.type == E::SkylineAttach) lastDetach_ = 0;
            if (e.type == E::SkylineDetach) lastDetach_ = at;
            if (e.type == E::VigorCast || e.type == E::VigorShieldRelease) {
                lastCast_ = at;
                castHand_ = e.vigorGeneration;
            }
            if (e.type == E::VigorShieldRelease) {
                lastRelease_ = at;
                releaseHand_ = e.vigorGeneration;
            }
            if (HasDiscretePulse(e.type) && EventRank(e.type) >= 2 &&
                e.type != E::Interaction && !IsNavigation(e.type)) lastForeground_ = at;
        }
        std::erase_if(events,[&](const GameEvent& e) {
            if (e.type == E::SkylineAttach) {
                emittedDetach_ = 0;
                detach_ = {};
            }
            if (e.type == E::SkylineDetach && !e.inferred) {
                if (Near(e.timestampMs,emittedDetach_,150)) return true;
                emittedDetach_ = e.timestampMs;
            }
            if (e.type == E::AmbientStop) { motor_ = {}; return false; }
            if (e.type == E::VanillaRumbleAmbient) Hold(motor_,e,now,8);
            else if (e.type == E::GroundLanding && (e.inferred || state.isFalling))
                Hold(landing_,e,now,24);
            else if (e.action && MeleeRank(e.type) && e.type != E::MeleeExecution) {
                if (e.action == executed_) return true;
                if (swing_.due && swing_.event.action != e.action) return false;
                if (!swing_.due || MeleeRank(e.type) > MeleeRank(swing_.event.type))
                    Hold(swing_,e,now,8);
            }
            else if (e.type == E::DamageTaken && e.inferred) Hold(damage_,e,now,16);
            else if (e.type == E::SkylineDetach && e.inferred) Hold(detach_,e,now,16);
            else if (e.type == E::VigorChargeEnd) Hold(chargeEnd_,e,now,16);
            else if (e.type == E::VigorCast && e.vigor == VigorCategory::ReturnToSender)
                Hold(shieldCast_,e,now,12);
            else return false;
            return true;
        });
        auto flush = [&](Held& h, uint64_t direct, unsigned window) {
            if (!h.due) return;
            if (!LiveEvent(h.event,state,now) || Near(h.event.timestampMs,direct,window)) h = {};
            else if (now >= h.due) {
                events.push_back(h.event);
                h = {};
            }
        };
        if (swing_.due && swing_.event.action == executed_) swing_ = {};
        flush(swing_,0,0);
        if (landing_.due && (state.onSkyline || !state.playerAlive)) landing_ = {};
        if (landing_.due && !state.isFalling && state.timestampMs >= landing_.event.timestampMs &&
            state.timestampMs <= landing_.event.timestampMs+32) {
            // Include the final descent interval if contact preceded the view.
            auto& e = landing_.event;
            e.param2 = std::max(e.param2,-state.verticalSpeedUu);
            e.param1 = std::clamp((e.param2-280.f)/1100.f,.18f,1.f);
            if (state.groundSurface != SurfaceMaterial::Default) e.surface = state.groundSurface;
            landing_.due = now;
        }
        flush(landing_,0,0);
        const bool matched = waves_.Match(state.wave,now,counts_);
        if (matched && motor_.due && motor_.event.timestampMs+24 >= state.wave.onset &&
            motor_.event.timestampMs <= state.wave.onset+unsigned(state.wave.length)) {
            motor_ = {};
            ++counts_.withheld;
        }
        // A delayed observation can own a level that was already rendered.
        // Release just that bus. A stop never swallows a new dedicated pulse.
        if (matched && !replacing_ && lastForeground_ < now &&
            std::none_of(events.begin(),events.end(),[](const auto& e){return e.type == E::AmbientStop;}))
            events.push_back({E::AmbientStop,now});
        replacing_ = matched;
        if (motor_.due)
            motor_.event.separateMotorMs = WaveOwnership::Independent(state.wave,
                motor_.event.timestampMs,lastForeground_,now);
        flush(motor_,lastForeground_,24);
        flush(damage_,lastDamage_,100);
        const auto beforeDetach = events.size();
        flush(detach_,lastDetach_,150);
        if (events.size() != beforeDetach) emittedDetach_ = events.back().timestampMs;
        flush(shieldCast_,releaseHand_ == shieldCast_.event.vigorGeneration ? lastRelease_ : 0,80);
        flush(chargeEnd_,castHand_ == chargeEnd_.event.vigorGeneration ? lastCast_ : 0,60);
    }
};

} // namespace bsi_ds
