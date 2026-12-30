#pragma once

#include "game/immersion.h"
#include "common/event_timeline.h"
#include "transport/dualsense_audio_haptics.h"

namespace bsi_ds {

// One batch policy for the game and control center. The caller retains the
// single-pulse events for FeedbackEngine and the pipeline owns the PCM batch.
class FeedbackPipeline {
public:
    uint32_t Prepare(std::vector<GameEvent>& events, const ModConfig& cfg,
                     immersion::Mode mode, uint64_t nowMs, float opening = 0,
                     float lowLeft = 0, float lowRight = 0, float rain = 0,
                     const GameStateSnapshot* captured = nullptr) {
        if (!cfg.enabled) mode = immersion::Mode::Silent;
        transition_ = mode != mode_;
        if (transition_) {
            duckUntilMs_ = 0;
            timeline_.Reset();
        }
        mode_ = mode;
        immersion::Filter(events, mode, cfg);
        if (captured && (mode == immersion::Mode::Gameplay || mode == immersion::Mode::Scripted)) {
            timeline_.Resolve(events,*captured,nowMs);
            immersion::Filter(events,mode,cfg);
        }
        audioEvents_ = events;
        NormalizeEventBatchForAudio(audioEvents_);
        const auto discarded = NormalizeEventBatch(events);
        for (const auto& e : audioEvents_) {
            if (e.type == GameEventType::VanillaRumbleAmbient ||
                (EventRank(e.type) >= 2 && HasDiscretePulse(e.type) && !IsNavigation(e.type))) {
                duckUntilMs_ = nowMs + 180;
                break;
            }
        }
        levels_ = immersion::Mix(cfg, mode, opening, lowLeft, lowRight, rain, nowMs < duckUntilMs_);
        return discarded;
    }

    bool Submit(DualSenseAudioHaptics& output, const GameStateSnapshot& state,
                const ModConfig& cfg, uint64_t nowMs, bool resetRoute = false) const {
        if (resetRoute) output.SilenceAll(false);
        else if (transition_) output.SilenceAll(true);
        if (!cfg.enabled || !cfg.enableHaptics || !output.IsActive()) return false;
        if (mode_ == immersion::Mode::Silent) return true; // retain ownership while paused
        // UI previews can arrive while the sandbox still has rail/charge
        // controls enabled. Those continuous sources belong to gameplay only.
        GameStateSnapshot inactive{};
        if (mode_ == immersion::Mode::Scripted) inactive.scene = state.scene;
        const auto& audioState = mode_ == immersion::Mode::Gameplay ? state : inactive;
        return output.SubmitEventsAndState(audioState, audioEvents_, cfg, nowMs,
                                           levels_.left, levels_.right, levels_.rain);
    }

    const std::vector<GameEvent>& AudioEvents() const { return audioEvents_; }
    uint32_t WaitMs(uint64_t now, uint64_t interaction) const {
        const auto due = timeline_.Deadline(interaction);
        if (!due) return 8;
        return due <= now ? 1u : uint32_t(std::min<uint64_t>(8,due-now));
    }
    const auto& WaveStats() const { return timeline_.Counts(); }
    const immersion::Levels& Levels() const { return levels_; }
    void Reset() {
        mode_ = immersion::Mode::Silent;
        transition_ = false;
        duckUntilMs_ = 0;
        audioEvents_.clear();
        timeline_.Reset();
        levels_ = {};
    }

private:
    EventTimeline timeline_;
    immersion::Mode mode_ = immersion::Mode::Silent;
    bool transition_ = false;
    uint64_t duckUntilMs_ = 0;
    std::vector<GameEvent> audioEvents_;
    immersion::Levels levels_{};
};

} // namespace bsi_ds
