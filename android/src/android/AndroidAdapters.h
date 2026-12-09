// Android implementations of the wrapper's injected interfaces. Android only.
#pragma once

#include <memory>
#include <string>

#include "Adapters.h"
#include "Daemon.h"
#include "Interfaces.h"
#include "SuspendWakeLock.h"
#include "WakeFd.h"

namespace fytmcud {

// CLOCK_BOOTTIME / CLOCK_MONOTONIC and local wall time.
class AndroidClock : public fytmcu::Clock {
  public:
    int64_t boottimeMs() const override;
    int64_t monotonicMs() const override;
    std::optional<fytmcu::WallTime> wallTime() const override;
};

// logd through libbase. liblog does not block on a full buffer. The events.log ring of §7.4 is
// not part of this wrapper yet (see README).
class LogcatLogger : public fytmcu::Logger {
  public:
    void log(fytmcu::LogCode code, std::string_view text) override;
};

class AndroidProperties : public PropertyStore {
  public:
    std::string get(const std::string& name, const std::string& fallback) const override;
    bool set(const std::string& name, const std::string& value) override;
    bool waitFor(const std::string& name, const std::string& value, int64_t timeoutMs) override;
};

// ISystemSuspend (android.system.suspend) through AServiceManager_checkService: never waits for
// the service, so a call before system_suspend runs just fails and is retried by the core.
class SystemSuspendBackend : public SuspendBackend {
  public:
    std::unique_ptr<SuspendHandle> acquire(const std::string& name, std::function<void()> onServiceDeath) override;
};

// The heartbeat thread's CLOCK_BOOTTIME timerfd (absolute deadlines). CLOCK_BOOTTIME, not
// CLOCK_BOOTTIME_ALARM: the heartbeat must never wake a suspended SoC.
class TimerFdTicker : public HeartbeatTicker {
  public:
    TimerFdTicker();
    ~TimerFdTicker() override;
    bool waitUntil(int64_t deadlineMs) override;
    void stop() override;
    bool valid() const override { return tfd_ >= 0 && stop_.valid(); }

  private:
    int tfd_ = -1;
    WakeFd stop_;
};

// Writes `name` to /sys/power/wake_unlock. 0 or errno.
int writeSysWakeUnlock(const std::string& name);

}  // namespace fytmcud
