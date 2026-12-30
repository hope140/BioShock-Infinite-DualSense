#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace bsi_ds::audio {

// Unit sine on wrapped oscillator phases [0,2*pi]. Fold to [-pi/2,pi/2]
// before evaluating. Do not use for arbitrary angles or for event voices.
inline float Carrier(float phase) {
    constexpr float pi = 3.141592653589793f;
    const float a = phase <= pi ? phase : phase-2.f*pi;
    const float x = a > pi*.5f ? pi-a : a < -pi*.5f ? -pi-a : a;
    const float z = x*x;
    return x*(1.f+z*(-1.f/6+z*(1.f/120+z*(-1.f/5040+z*(1.f/362880-z/39916800)))));
}

// One per grip. Integrate the sustained buses BEFORE attenuation, excluding
// discrete contacts and recoil. Feeding back the attenuated output would turn
// a steady ride into a series of artificial swells. 10 ms buckets are indexed
// by audio frames, independent of the worker tick or WASAPI buffer boundaries.
class Sustain {
    static constexpr unsigned kShort = 100, kLong = 1000;
    std::array<float,kLong> history_{};
    double shortSum_ = 0, longSum_ = 0;
    float energy_ = 0, gain_ = 1, slope_ = 0;
    unsigned cursor_ = 0, elapsed_ = 0, length_ = 480, loaded_ = 0;
    unsigned idle_ = kLong, lastSound_ = 0;

    void Complete() {
        const float power = energy_ / float(length_);
        energy_ = 0;
        elapsed_ = 0;
        shortSum_ += double(power) - history_[(cursor_ + kLong - kShort) % kLong];
        longSum_ += double(power) - history_[cursor_];
        history_[cursor_] = power;
        cursor_ = (cursor_+1) % kLong;
        // Bridge very short troughs but let genuine quiet restore sensitivity.
        if (power > 1e-10f) {
            lastSound_ = 0;
            loaded_ = std::min(1800u, loaded_+1);
        } else if (++lastSound_ > 8) loaded_ -= std::min(loaded_,12u);
        if (power > 0) idle_ = 0;
        else if (++idle_ >= kLong) {
            idle_ = kLong;
            shortSum_ = longSum_ = 0;
            gain_ = 1;
            slope_ = 0;
            return;
        }
        // Soft compression for stacked sources. Output remains monotone
        // above each knee at a fixed age. Only sustained tone fades.
        auto compression = [](double powerSum, unsigned count, float knee) {
            const float rms = std::sqrt(float(std::max(0.,powerSum)/count));
            return rms > knee ? .18f + .82f*knee/rms : 1.f;
        };
        const float cap = std::min(compression(shortSum_,kShort,.083f),
                                   compression(longSum_,kLong,.059f));
        const float x = std::clamp((float(loaded_)-175.f)/1225.f,0.f,1.f);
        const float tail = std::clamp((float(loaded_)-1400.f)/400.f,0.f,1.f);
        const float settle = (1.f - .925f*x*x*(3.f-2.f*x))*(1.f-tail);
        const float target = cap * settle;
        if (!target && gain_ < .00001f) gain_ = 0;
        // Update control coefficients at 100 Hz and interpolate every frame.
        slope_ = (target-gain_)*(target < gain_ ? .20f : .06f)/float(length_);
    }

public:
    void Configure(float rate) {
        const auto n = std::max(1u,unsigned(rate*.01f+.5f));
        if (n == length_) return;
        elapsed_ = 0;
        energy_ = slope_ = 0;
        length_ = n;
    }
    float Advance(float bed) {
        if (bed == 0 && idle_ == kLong && !elapsed_) return 1;
        energy_ += bed*bed;
        gain_ = std::clamp(gain_+slope_,0.f,1.f);
        if (++elapsed_ == length_) Complete();
        return gain_;
    }
    void Silence(size_t frames) {
        while (frames && (idle_ < kLong || elapsed_)) {
            const unsigned n = unsigned(std::min<size_t>(length_-elapsed_,frames));
            elapsed_ += n;
            frames -= n;
            gain_ = std::clamp(gain_+slope_*float(n),0.f,1.f);
            if (elapsed_ == length_) Complete();
        }
    }
};

// A change in a measured control temporarily restores detail on that source.
// Tiny controller jitter, repeated snapshots and the passage of time cannot
// retrigger it. All slew and release durations are in audio time.
class Detail {
    float anchor_ = 0, target_ = 0, amount_ = 0, onset_ = 0;
public:
    // A fresh voice already has its own attack. Don't inherit the previous
    // voice's long-term attenuation during that attack.
    void Begin() { onset_ = .35f; target_ = amount_ = 1.f; }
    void Observe(float value, float threshold, float depth) {
        if (!std::isfinite(value)) value = 0;
        const float change = std::abs(value-anchor_);
        if (change < threshold) return;
        anchor_ = value;
        if (value > 0) target_ = std::max(target_,depth*std::min(1.f,change/(3.f*threshold)));
    }
    float Next(float dt) {
        if (onset_>0) { onset_-=dt; return 1; }
        if (!target_ && !amount_) return 0;
        amount_ += (target_-amount_)*std::min(1.f,dt*140.f);
        target_ = std::max(0.f,target_-dt*1.8f);
        if (!target_ && amount_<.0001f) amount_ = 0;
        return amount_;
    }
};

} // namespace bsi_ds::audio
