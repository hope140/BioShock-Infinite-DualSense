#include "transport/controller_io.h"
#include "common/feedback_clock.h"

#include <windows.h>
#include <algorithm>
#include <chrono>
#include <utility>

namespace bsi_ds {
namespace {

void MergePersistent(ControllerOutputFrame& dest, const ControllerOutputFrame& src) {
    if (src.hasLeftTrigger) {
        dest.hasLeftTrigger = true;
        dest.leftTrigger = src.leftTrigger;
    }
    if (src.hasRightTrigger) {
        dest.hasRightTrigger = true;
        dest.rightTrigger = src.rightTrigger;
    }
    if (src.hasLightbar) {
        dest.hasLightbar = true;
        dest.lightbar = src.lightbar;
    }
    if (src.hasPlayerLed) {
        dest.hasPlayerLed = true;
        dest.playerLedMode = src.playerLedMode;
    }
}

bool SameRoute(const BackendCapabilities& a, const BackendCapabilities& b) {
    return a.controllerConnected == b.controllerConnected && a.compatibleDevice == b.compatibleDevice &&
           a.backendName == b.backendName && a.connection == b.connection && a.dsxIndex == b.dsxIndex &&
           a.dsxMac == b.dsxMac && SameInputDevice(a.binding,b.binding);
}

} // namespace

ControllerIo::ControllerIo(const ModConfig& cfg, TargetObserver observer, std::unique_ptr<TransportManager> manager)
    : cfg_(cfg), observer_(std::move(observer)),
      manager_(manager ? std::move(manager) : std::make_unique<TransportManager>(cfg)) {
    status_.caps.binding.ambiguous = true; // Wait for the first completed route selection.
    thread_ = std::thread(&ControllerIo::Run, this);
}

ControllerIo::~ControllerIo() { Shutdown(); }

IoStatus ControllerIo::Snapshot() const {
    std::lock_guard lock(mutex_);
    return status_;
}

void ControllerIo::AdvanceLocked() {
    ++status_.epoch;
    controlUntil_ = 0;
    status_.confirmed = false;
    status_.applied = {};
    status_.lastPulseMs = 0;
    hasPending_ = false;
    pending_ = {};
}

void ControllerIo::ClearLatencyLocked() {
    queueLatency_.Clear();
    writeLatency_.Clear();
    eventLatency_.Clear();
    status_.queueToAck = {};
    status_.backendWrite = {};
    status_.eventToAck = {};
}

void ControllerIo::UpdateConfig(const ModConfig& cfg) {
    std::lock_guard lock(mutex_);
    if (cfg == cfg_ || stopping_) return;
    const bool reroute = cfg.transportMode != cfg_.transportMode ||
                         cfg.directHidFallback != cfg_.directHidFallback ||
                         cfg.dsxControllerIndex != cfg_.dsxControllerIndex ||
                         cfg.dsxUdpPortOverride != cfg_.dsxUdpPortOverride ||
                         cfg.preferredDevice != cfg_.preferredDevice;
    if (reroute || cfg.enabled != cfg_.enabled || cfg.nativeSlotIsDualSense != cfg_.nativeSlotIsDualSense) {
        RequestResetLocked();
        if (reroute) {
            ++status_.route;
            ClearLatencyLocked();
            status_.caps = {};
            status_.caps.binding.ambiguous = true;
        }
    }
    cfg_ = cfg;
    reconfigure_ = true;
    wake_.notify_one();
}

uint64_t ControllerIo::RequestResetLocked() {
    AdvanceLocked();
    wake_.notify_one();
    return ++resetRequested_;
}

bool ControllerIo::Reset(bool wait) {
    std::unique_lock lock(mutex_);
    if (stopping_) return false;
    const auto request = RequestResetLocked();
    if (!wait) return true;
    return resetDone_.wait_for(lock, std::chrono::milliseconds(700),
                                [&] { return resetCompleted_ >= request || stopping_; }) &&
           resetCompleted_ >= request && resetOk_;
}

void ControllerIo::RenewControl(uint64_t epoch, uint64_t now) {
    std::lock_guard lock(mutex_);
    if (!stopping_ && status_.Connected() && status_.epoch == epoch) {
        if (controlUntil_ && now > controlUntil_) RequestResetLocked();
        else controlUntil_ = now + 150;
    }
}

bool ControllerIo::Submit(const ControllerOutputFrame& frame, uint64_t epoch) {
    std::lock_guard lock(mutex_);
    if (stopping_ || epoch != status_.epoch) return false;
    if (frame.resetToUserProfile) {
        if (resetRequested_ == resetCompleted_ && (needsReset_ || status_.confirmed || hasPending_ || writing_))
            RequestResetLocked();
        return true;
    }
    if (!cfg_.enabled || !status_.Connected()) return false;
    if (!frame.hasLeftTrigger && !frame.hasRightTrigger && !frame.hasLightbar && !frame.hasPlayerLed &&
        !frame.stopHaptics && !frame.hasHapticPulse && !(frame.hasAudioRouting && frame.audioRoutingGain > 0))
        return false;
    const uint64_t now = bsi_ds::FeedbackNowMs();
    if (!hasPending_) {
        // Coalescing preserves the first accepted enqueue time for this batch.
        pendingSince_ = now;
        enqueuedAt_ = std::chrono::steady_clock::now();
    }
    MergePersistent(pending_, frame);
    // Stop, pulse and DSX audio routing are mutually exclusive in the wire protocol.
    if (frame.stopHaptics || frame.hasHapticPulse || frame.hasAudioRouting) {
        if (!frame.hasHapticPulse || !pending_.hasHapticPulse ||
            frame.haptic.priority >= pending_.haptic.priority ||
            now - pulseSince_ >= static_cast<uint64_t>(std::max(1, pending_.haptic.durationMs))) {
            pending_.stopHaptics = frame.stopHaptics;
            pending_.hasHapticPulse = frame.hasHapticPulse;
            pending_.haptic = frame.haptic;
            pending_.hapticEventMs = frame.hasHapticPulse ? frame.hapticEventMs : 0;
            pending_.hasAudioRouting = frame.hasAudioRouting;
            pending_.audioRoutingGain = frame.audioRoutingGain;
            pending_.audioRoutingBand = frame.audioRoutingBand;
            pulseSince_ = now;
        }
    }
    hasPending_ = true;
    wake_.notify_one();
    return true;
}

void ControllerIo::Shutdown(bool reset) {
    {
        std::lock_guard lock(mutex_);
        if (stopping_) return;
        stopping_ = true;
        detach_ = !reset;
        wake_.notify_one();
        resetDone_.notify_all();
    }
    if (thread_.joinable()) thread_.join();
}

void ControllerIo::PublishLocked(bool sync, uint64_t now) {
    const auto& caps = manager_->Capabilities();
    const bool different = !SameRoute(caps, status_.caps);
    if (different) ++status_.route;
    if (different || (sync && !awaitingSync_)) {
        AdvanceLocked();
        ClearLatencyLocked();
    }
    awaitingSync_ = sync;
    status_.caps = caps;
    status_.heartbeatMs = now;
}

void ControllerIo::Run() {
    ModConfig active;
    {
        std::lock_guard lock(mutex_);
        active = cfg_;
    }
    uint64_t retryAfter = 0;
    bool retryUsed = false;
    for (;;) {
        std::unique_lock lock(mutex_);
        if (stopping_) break;
        if (controlUntil_ && FeedbackNowMs() > controlUntil_) RequestResetLocked();
        const bool changed = std::exchange(reconfigure_, false);
        if (changed) active = cfg_;
        const auto reset = resetRequested_;
        const bool resetDue = reset != resetCompleted_;
        lock.unlock();

        // All potentially blocking calls, including watchdog maintenance, run unlocked.
        if (observer_) observer_(active.enableWatchdog, manager_->CurrentResetTarget());
        bool resetOk = true;
        if (resetDue) {
            const auto target = manager_->CurrentResetTarget();
            resetOk = manager_->ResetController();
            if (!resetOk && target.backend != ResetBackend::None &&
                target == manager_->CurrentResetTarget()) {
                std::this_thread::sleep_for(std::chrono::milliseconds(25));
                resetOk = manager_->ResetController(); // probe the same identity again
            }
            retryAfter = resetOk || retryUsed ? 0 : bsi_ds::FeedbackNowMs() + 1000;
            if (resetOk) retryUsed = false;
        }
        if (changed) manager_->UpdateConfig(active);
        if (resetDue || changed) {
            if (observer_) observer_(active.enableWatchdog, manager_->CurrentResetTarget());
            lock.lock();
            resetCompleted_ = reset;
            resetOk_ = resetOk;
            if (!resetOk) ++status_.failedWrites;
            needsReset_ = manager_->CurrentResetTarget().backend != ResetBackend::None;
            resetDone_.notify_all();
            lock.unlock();
        }
        const bool sync = active.enabled && manager_->PollConnection(bsi_ds::FeedbackNowMs());
        lock.lock();
        if (stopping_ || reconfigure_ || resetRequested_ != reset) continue;
        PublishLocked(sync, bsi_ds::FeedbackNowMs());
        needsReset_ = manager_->CurrentResetTarget().backend != ResetBackend::None;
        if (retryAfter && !hasPending_ && needsReset_ && bsi_ds::FeedbackNowMs() >= retryAfter) {
            retryAfter = 0;
            retryUsed = true;
            RequestResetLocked();
            continue;
        }
        if (!hasPending_) {
            // Submit/reset/config changes signal wake_ immediately. Disconnected
            // devices do not need a 125 Hz motor-expiration timer.
            wake_.wait_for(lock, std::chrono::milliseconds(status_.Connected() ? 8 : 80), [&] {
                return stopping_ || reconfigure_ || resetRequested_ != resetCompleted_ || hasPending_;
            });
            continue;
        }
        // Watchdog bookkeeping may take time. Check for a reset, a route change
        // and stale deltas again after the observer returns, before draining work.
        if (observer_) {
            lock.unlock();
            observer_(active.enableWatchdog, manager_->SelectedTarget());
            lock.lock();
            if (stopping_ || reconfigure_ || resetRequested_ != reset || !hasPending_) {
                lock.unlock();
                observer_(active.enableWatchdog, manager_->CurrentResetTarget());
                continue;
            }
        }
        const auto now = bsi_ds::FeedbackNowMs();
        if (controlUntil_ && now > controlUntil_) {
            RequestResetLocked();
            continue;
        }
        if (!active.enabled || !status_.Connected() || now - pendingSince_ > 250) {
            if (pending_.hasHapticPulse) ++status_.expiredPulses;
            AdvanceLocked(); // request a fresh complete state instead of replaying stale commands
            continue;
        }
        ControllerOutputFrame outgoing = pending_;
        pending_ = {};
        hasPending_ = false;
        if (outgoing.hasHapticPulse &&
            ((outgoing.hapticEventMs && now > outgoing.hapticEventMs && now - outgoing.hapticEventMs > 100) ||
             now - pulseSince_ >= static_cast<uint64_t>(std::clamp(outgoing.haptic.durationMs, 20, 100)))) {
            outgoing.hasHapticPulse = false;
            outgoing.hapticEventMs = 0;
            ++status_.expiredPulses;
            if (!outgoing.hasLeftTrigger && !outgoing.hasRightTrigger &&
                !outgoing.hasLightbar && !outgoing.hasPlayerLed) continue;
        }
        const auto epoch = status_.epoch;
        // Submit can begin a new batch while this write is in flight.
        const auto queuedAt = enqueuedAt_;
        const auto pulseQueuedMs = pulseSince_;
        writing_ = true;
        retryAfter = 0;
        retryUsed = false;
        lock.unlock();
        const auto writeAt = std::chrono::steady_clock::now();
        const bool ok = manager_->SendFrame(outgoing, now);
        const auto completedAt = std::chrono::steady_clock::now();
        const auto completedMs = bsi_ds::FeedbackNowMs();
        if (observer_) observer_(active.enableWatchdog, manager_->CurrentResetTarget());
        lock.lock();
        writing_ = false;
        needsReset_ = manager_->CurrentResetTarget().backend != ResetBackend::None;
        if (status_.epoch != epoch || stopping_) continue;
        PublishLocked(false, bsi_ds::FeedbackNowMs());
        if (!ok) {
            ++status_.failedWrites;
            if (status_.epoch == epoch) AdvanceLocked();
            continue;
        }
        if (status_.epoch != epoch) continue;
        status_.confirmed = true;
        const auto elapsedUs = [completedAt](auto start) {
            return static_cast<uint64_t>(
                std::chrono::duration_cast<std::chrono::microseconds>(completedAt - start).count());
        };
        status_.queueToAck = queueLatency_.Add(elapsedUs(queuedAt));
        status_.backendWrite = writeLatency_.Add(elapsedUs(writeAt));
        MergePersistent(status_.applied, outgoing);
        if (outgoing.hasHapticPulse && !outgoing.stopHaptics) {
            status_.lastPulseMs = status_.heartbeatMs;
            status_.applied.hasHapticPulse = true;
            status_.applied.haptic = outgoing.haptic;
            // Source events use the shared monotonic clock. Never subtract a raw
            // timestamp from this coarser clock, or count a replaced/stale pulse.
            const uint64_t source = outgoing.hapticEventMs;
            status_.applied.hapticEventMs = source;
            if (source && source <= pulseQueuedMs && pulseQueuedMs <= completedMs &&
                completedMs - source <= UINT32_MAX / 1000u) {
                status_.eventToAck = eventLatency_.Add((completedMs - source) * 1000);
            }
        }
    }
    if (detach_) manager_->DetachWithoutReset();
    else manager_->Shutdown();
    if (observer_) observer_(active.enableWatchdog, manager_->CurrentResetTarget());
}

} // namespace bsi_ds
