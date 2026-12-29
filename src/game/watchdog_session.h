#pragma once

#include "watchdog/session.h"
#include <string>

namespace bsi_ds {

class WatchdogSession {
public:
    WatchdogSession() = default;
    ~WatchdogSession();
    WatchdogSession(const WatchdogSession&) = delete;
    WatchdogSession& operator=(const WatchdogSession&) = delete;

    bool Start(HMODULE module, HANDLE host = GetCurrentProcess());
    void Publish(const ResetTarget& target) {
        if (state_) state_->Publish(target);
    }
    HANDLE Child() const { return child_; }

private:
    HANDLE child_ = nullptr;
    WatchdogState* state_ = nullptr;
};

} // namespace bsi_ds
