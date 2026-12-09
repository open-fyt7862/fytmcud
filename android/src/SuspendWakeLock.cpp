#include "SuspendWakeLock.h"

#include <cerrno>
#include <cstring>
#include <utility>

#include "WrapperConfig.h"

namespace fytmcud {

using fytmcu::LogCode;

RestartBridge::RestartBridge(std::function<int(const std::string&)> writeUnlock, fytmcu::Logger& logger,
                             bool releaseEnabled)
    : writeUnlock_(std::move(writeUnlock)), logger_(logger), enabled_(releaseEnabled) {}

void RestartBridge::onAccLockOwned() {
    if (done_) return;
    done_ = true;
    if (!enabled_) {
        logger_.log(LogCode::WAKELOCK, std::string(kRestartBridgeWakeLock) +
                                           " bridge not in this build (FM-WL1): restart gap uncovered, bench only");
        return;
    }
    const int err = writeUnlock_(kRestartBridgeWakeLock);
    if (err == 0) {
        released_ = true;
        logger_.log(LogCode::WAKELOCK, std::string(kRestartBridgeWakeLock) + " released after " + kAccWakeLock);
    } else if (err == EINVAL) {
        // No such lock: a cold start, not a restart.
        logger_.log(LogCode::WAKELOCK, std::string(kRestartBridgeWakeLock) + " not present (cold start)");
    } else {
        logger_.log(LogCode::WAKELOCK,
                    std::string(kRestartBridgeWakeLock) + " release failed: " + std::strerror(err));
    }
}

SuspendWakeLock::SuspendWakeLock(SuspendBackend& backend, std::string name, RestartBridge& bridge,
                                 fytmcu::Logger& logger, std::function<void()> wakeControl)
    : backend_(backend),
      name_(std::move(name)),
      bridge_(bridge),
      logger_(logger),
      wakeControl_(std::move(wakeControl)) {}

bool SuspendWakeLock::tryAcquire() {
    const uint64_t gen = ++gen_;
    std::shared_ptr<std::atomic<uint64_t>> dead = deadGen_;
    std::function<void()> wake = wakeControl_;
    handle_ = backend_.acquire(name_, [dead, gen, wake] {
        dead->store(gen, std::memory_order_release);
        if (wake) wake();
    });
    if (!handle_) return false;
    bridge_.onAccLockOwned();
    return true;
}

bool SuspendWakeLock::acquire() {
    wanted_ = true;
    if (handle_) return true;
    retryAt_.reset();
    return tryAcquire();
}

void SuspendWakeLock::release() {
    wanted_ = false;
    retryAt_.reset();
    if (handle_) {
        handle_->release();
        handle_.reset();
    }
}

void SuspendWakeLock::poll(int64_t nowMs) {
    const uint64_t dead = deadGen_->load(std::memory_order_acquire);
    if (handle_ && dead == gen_) {
        ++deaths_;
        handle_.reset();  // the service that granted it is gone; nothing to release
        logger_.log(LogCode::WAKELOCK, name_ + " lost: system_suspend died");
        if (wanted_) retryAt_ = nowMs;
    }
    if (wanted_ && !handle_ && retryAt_ && nowMs >= *retryAt_) {
        if (tryAcquire()) {
            retryAt_.reset();
            logger_.log(LogCode::WAKELOCK, name_ + " re-acquired after system_suspend death");
        } else {
            retryAt_ = nowMs + 100;
        }
    }
}

std::optional<int64_t> SuspendWakeLock::nextDeadlineMs() const { return retryAt_; }

}  // namespace fytmcud
