#pragma once

#include "common/game_state.h"
#include <array>

namespace bsi_ds {

// A waveform is evidence for replacing an anonymous motor level, never an
// additional pulse. Require a real action, not a trigger press or a name.
// Only single, short, symmetric first segments from the live capture qualify.
class WaveOwnership {
public:
    enum class Family { Unknown, Gun, Vigor, Damage };
    struct Counts { unsigned gun = 0, vigor = 0, damage = 0, withheld = 0; };
    static Family Identify(const WaveObservation& w) {
        if (w.sustained) return Family::Unknown;
        const int ms = w.length, a = w.amplitude, f = w.function;
        if (f == 1 && ((ms == 50 && a == 45) || (ms == 60 && a == 50))) return Family::Gun;
        if (f == 0 && ms == 100 && a == 67) return Family::Vigor;
        if (f == 1 && ms == 80 && a == 35) return Family::Vigor;
        if (f == 1 && ms == 150 && (a == 22 || a == 23 || (a >= 64 && a <= 66))) return Family::Damage;
        return Family::Unknown;
    }
private:
    std::array<uint64_t,4> actions_{};
    uint32_t owned_ = 0;
    uint64_t onset_ = 0, consumed_[4]{};
    Family family_ = Family::Unknown;
public:
    static uint64_t Independent(const WaveObservation& w, uint64_t motor, uint64_t foreground, uint64_t now) {
        if (!w.sustained || !w.serial || !w.onset || w.observed < w.onset || w.observed > now+1 ||
            now > w.observed+34 || motor < w.onset || motor > w.observed+34 ||
            (foreground && w.onset <= foreground+24)) return 0;
        return w.onset;
    }
    void Observe(const GameEvent& e) {
        if (e.inferred || !e.timestampMs) return;
        using enum GameEventType;
        const auto family = e.type == WeaponFired ? Family::Gun :
                            e.type == VigorCast ? Family::Vigor :
                            e.type == DamageTaken ? Family::Damage : Family::Unknown;
        if (family != Family::Unknown) actions_[unsigned(family)] = e.timestampMs;
    }
    bool Match(const WaveObservation& w, uint64_t now, Counts& counts) {
        const auto family = Identify(w);
        if (!w.serial || !w.onset || w.observed < w.onset || w.observed > now+1 ||
            now > w.observed+34 || family == Family::Unknown || now > w.onset+unsigned(w.length)) {
            owned_ = 0;
            return false;
        }
        if (owned_ == w.serial && family_ == family && w.onset == onset_) return true;
        owned_ = 0;
        const auto idx = unsigned(family);
        const auto at = actions_[idx];
        if (!at || at == consumed_[idx] || at+28 < w.onset || w.onset+20 < at) return false;
        consumed_[idx] = at;
        owned_ = w.serial;
        onset_ = w.onset;
        family_ = family;
        if (family == Family::Gun) ++counts.gun;
        else if (family == Family::Vigor) ++counts.vigor;
        else ++counts.damage;
        return true;
    }
};

} // namespace bsi_ds
