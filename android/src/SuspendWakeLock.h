// The ACC wake lock `fytmcud_acc` over ISystemSuspend (spec §5.5) and the restart bridge hook (§5.6).
//
// SuspendWakeLock implements the core's fytmcu::WakeLock. The control thread is the only caller of
// acquire()/release()/poll(). The backend must never block waiting for system_suspend: on Android it
// uses AServiceManager_checkService (not waitForService), so at `on init`, before system_suspend
// runs, acquire() simply fails and the core retries every 100 ms without touching the heartbeat.
//
// If system_suspend dies while the lock is held, every lock it granted is gone. The backend reports
// the death (any thread); the wrapper wakes the control thread, which re-acquires on its own every
// 100 ms until it succeeds (the README requirement "re-acquire on its own", gate FM-WL1). The core
// keeps believing the lock is held, which is the state it wants.
//
// RestartBridge: after a crash, init's `onrestart write /sys/power/wake_lock fytmcud_restart`
// (fytmcud-fmwl1.rc only) holds the SoC awake across the restart gap. The restarted daemon releases that bridge
// only after it owns `fytmcud_acc` again. The release needs a `sysfs_wake_lock` write, which policy
// grants only in the FM-WL1 variant (FYTMCUD_RESTART_BRIDGE_RELEASE=1). The default variant takes
// no bridge (fytmcud.rc has no onrestart line) and releases none, so nothing can leak.
#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>

#include "Interfaces.h"

namespace fytmcud {

class SuspendHandle {
  public:
    virtual ~SuspendHandle() = default;
    virtual void release() = 0;
};

class SuspendBackend {
  public:
    virtual ~SuspendBackend() = default;
    // Non-blocking. nullptr when system_suspend is not reachable right now. onServiceDeath may be
    // called later from any thread if system_suspend dies while the returned handle exists.
    virtual std::unique_ptr<SuspendHandle> acquire(const std::string& name, std::function<void()> onServiceDeath) = 0;
};

class RestartBridge {
  public:
    // writeUnlock(name) writes `name` to /sys/power/wake_unlock and returns 0 or an errno.
    RestartBridge(std::function<int(const std::string&)> writeUnlock, fytmcu::Logger& logger, bool releaseEnabled);

    // Control thread, after every successful acquire of fytmcud_acc. Acts once per process.
    void onAccLockOwned();

    bool done() const { return done_; }
    bool released() const { return released_; }

  private:
    std::function<int(const std::string&)> writeUnlock_;
    fytmcu::Logger& logger_;
    bool enabled_;
    bool done_ = false;
    bool released_ = false;
};

class SuspendWakeLock : public fytmcu::WakeLock {
  public:
    // wakeControl: signals the control thread (eventfd); called on the backend's death thread.
    SuspendWakeLock(SuspendBackend& backend, std::string name, RestartBridge& bridge, fytmcu::Logger& logger,
                    std::function<void()> wakeControl);

    bool acquire() override;
    void release() override;

    // Control thread, every loop iteration: handles a reported system_suspend death.
    void poll(int64_t nowMs);
    std::optional<int64_t> nextDeadlineMs() const;

    bool held() const { return handle_ != nullptr; }
    bool wanted() const { return wanted_; }
    uint64_t serviceDeaths() const { return deaths_; }

  private:
    bool tryAcquire();

    SuspendBackend& backend_;
    std::string name_;
    RestartBridge& bridge_;
    fytmcu::Logger& logger_;
    std::function<void()> wakeControl_;
    // Generation of the handle whose service died (0 = none). Shared with the death callbacks so a
    // late notification for an old handle never marks the current one lost.
    std::shared_ptr<std::atomic<uint64_t>> deadGen_ = std::make_shared<std::atomic<uint64_t>>(0);
    uint64_t gen_ = 0;
    std::unique_ptr<SuspendHandle> handle_;
    bool wanted_ = false;
    std::optional<int64_t> retryAt_;
    uint64_t deaths_ = 0;
};

}  // namespace fytmcud
