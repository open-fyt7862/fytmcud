#include "ControlLoop.h"

#include <algorithm>
#include <utility>

#include "WrapperConfig.h"

namespace fytmcud {

using fytmcu::LogCode;

ControlLoop::ControlLoop(Deps deps, size_t queueLimit) : deps_(std::move(deps)), limit_(queueLimit) {}

bool ControlLoop::post(Task task) {
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (stop_.load() || queue_.size() >= limit_) {
            dropped_.fetch_add(1);
            return false;
        }
        queue_.push_back(std::move(task));
    }
    deps_.waiter.wake();
    return true;
}

void ControlLoop::requestStop() {
    stop_.store(true);
    deps_.waiter.wake();
}

bool ControlWatchdog::check(int64_t nowMonoMs, int64_t lastIterationMonoMs, const std::function<void()>& wakeControl) {
    if (lastIterationMonoMs == 0) return false;  // control thread not started yet
    if (nowMonoMs - lastIterationMonoMs <= stallMs_) {
        warned_ = false;
        return false;
    }
    if (!warned_) {
        warned_ = true;
        if (wakeControl) wakeControl();
        return false;
    }
    if (fired_) return false;
    fired_ = true;
    return true;
}

void ControlLoop::runOnce() {
    lastIterMono_.store(deps_.clock.monotonicMs(), std::memory_order_release);
    ++iterations_;
    std::deque<Task> tasks;
    {
        std::lock_guard<std::mutex> lock(mu_);
        tasks.swap(queue_);
    }
    for (Task& t : tasks) t();

    const int64_t now = deps_.clock.boottimeMs();
    if (deps_.beforeTimers) deps_.beforeTimers(now);
    if (deps_.heartbeat.takeReopenRequest()) deps_.link.requestReopen(now, "heartbeat: 3 consecutive write failures");
    deps_.link.poll(now);
    deps_.wakeLock.poll(now);
    deps_.machine.poll();

    if (supervisorArmed_.load(std::memory_order_acquire) &&
        fytmcu::HeartbeatSupervisor::mustAbort(deps_.clock.monotonicMs(), deps_.heartbeat.lastTickMonoMs())) {
        deps_.logger.log(LogCode::WRITE_FAIL, "heartbeat thread stalled > 3 s: abort for init restart");
        if (deps_.abortProcess) deps_.abortProcess();
        stop_.store(true);
        return;
    }
    if (deps_.afterIteration) deps_.afterIteration();

    int64_t next = now + kControlMaxSleepMs;
    for (const std::optional<int64_t>& d :
         {deps_.machine.nextDeadlineMs(), deps_.link.nextDeadlineMs(), deps_.wakeLock.nextDeadlineMs()})
        if (d) next = std::min(next, *d);
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (!queue_.empty()) next = now;  // a task arrived while we were busy
    }
    lastSleepMs_ = std::max<int64_t>(0, next - deps_.clock.boottimeMs());
    if (!stop_.load()) deps_.waiter.wait(lastSleepMs_);
}

void ControlLoop::run() {
    while (!stop_.load()) runOnce();
}

}  // namespace fytmcud
