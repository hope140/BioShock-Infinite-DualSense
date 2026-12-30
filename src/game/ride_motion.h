#pragma once

#include "game/encounters.h"

namespace bsi_ds::scene {

// The pawn owns the rolling texture. Wwise can add specific loads, but
// cannot attach the player or synthesize travel while stationary.
class RailMotion {
    uint64_t stamp_ = 0;
    float speed_ = 0, x_ = 0, y_ = 0, offset_ = 0;
    float change_ = 0, turn_ = 0, slope_ = 0;
public:
    bool Update(const GameStateSnapshot& s, uint64_t now, float gain, SceneTexture& out) {
        const auto at = s.timestampMs;
        const float speed = s.RailSpeed();
        if (!Fresh(now,at,100) || speed <= 45 || at < stamp_) { *this = {}; return false; }
        const bool advance = stamp_ != at;
        const float input = std::isfinite(s.skylineInputY) ? std::clamp(s.skylineInputY,-1.f,1.f) : 0;
        const float offset = std::isfinite(s.skylineAccelDelta) ? std::clamp(s.skylineAccelDelta,-2000.f,2000.f) : 0;
        if (advance) {
            const bool first = !stamp_ || at-stamp_ > 100;
            const float dt = first ? .01f : float(at-stamp_)*.001f;
            const float accel = first ? 0 : std::clamp((speed-speed_)/(180.f+dt*1100.f),-1.f,1.f);
            const float drive = first ? 0 : std::min(1.f,std::abs(offset-offset_)/120.f);
            // Signed curvature from actual travel, not camera yaw. Reject
            // reversals and discontinuities: their own action has the impact.
            float turn = 0;
            const float vx = s.velocityX, vy = s.velocityY;
            const float norm = std::hypot(vx,vy);
            if (std::isfinite(norm) && norm > 90 && norm <= 3500) {
                const float x = vx/norm, y = vy/norm;
                if (!first && x*x_+y*y_ > .6f)
                    turn = std::clamp((x_*y-y_*x)/(dt*3.f+.025f),-1.f,1.f);
                x_ = x; y_ = y;
            } else x_ = y_ = 0;
            const float mix = first ? 1.f : dt/(dt+.055f);
            turn_ += (turn-turn_)*mix;
            change_ += (std::max(std::abs(accel),drive)-change_)*mix;
            speed_ += (speed-speed_)*mix;
            slope_ += (s.verticalSpeedUu/speed-slope_)*mix;
            offset_ = offset;
            stamp_ = at;
        }
        const float brake = std::max(0.f,-input);
        const float load = .06f + .08f*std::min(1.f,speed_/900.f) + .14f*change_ +
            .11f*brake + .04f*std::max(0.f,input) + .07f*std::abs(slope_) + .08f*std::abs(turn_);
        out.railMotion = gain*load;
        out.railSlope = gain*slope_;
        out.railTurn = gain*turn_;
        return advance;
    }
};

// Measured motion of the pawn's own Base. A support change never produces
// a click. Blend with (do not add to) a stronger matching machine bed.
class PlatformMotion {
    uint32_t serial_ = 0;
    uint64_t stamp_ = 0, began_ = 0;
    float speed_ = 0, vertical_ = 0, change_ = 0;
public:
    bool Update(const SupportObservation& s, uint64_t now, float gain, SceneTexture& out) {
        if (!s.serial || !Fresh(now,s.observed,155) || s.observed < stamp_ ||
            !std::isfinite(s.speed) || s.speed < 18 || s.speed > 2200 ||
            !std::isfinite(s.vertical) || std::abs(s.vertical)>s.speed+1 ||
            !std::isfinite(s.relative)) { *this = {}; return false; }
        const bool first = serial_ != s.serial || s.observed-stamp_ > 160;
        const bool advance = first || stamp_ != s.observed;
        if (advance) {
            if (first) { began_ = s.observed; change_ = 0; }
            else {
                const float delta = std::max(std::abs(s.speed-speed_),std::abs(s.vertical-vertical_));
                change_ = std::max(change_*.52f,std::clamp((delta-15.f)/180.f,0.f,1.f));
            }
            speed_ = s.speed;
            vertical_ = s.vertical;
            stamp_ = s.observed;
            serial_ = s.serial;
        }
        const float age = float(now-std::min(now,began_))*.001f;
        const float ramp = std::min(1.f,age*8.f);
        const float settle = std::clamp(1.12f-age*.21f,0.f,1.f);
        const float load = std::min(1.f,speed_/600.f);
        const float confidence = (s.displaced ? 1.f : .68f)*(s.relative > 650 ? .75f : 1.f);
        const float level = gain*confidence*ramp*((.15f+.11f*load)*settle+.22f*change_);
        if (level > out.machine) {
            out.machine = level;
            out.machineHz = 45.f+17.f*load-6.f*std::min(1.f,std::abs(vertical_)/speed_);
            out.machinePan = 0;
        }
        return advance;
    }
};
} // namespace bsi_ds::scene
