// Heartbeat scheduler (spec §5.2) and its supervisor.
//
// Thread ownership:
//   * onTimer() and start() run only on the heartbeat thread. In the daemon that thread blocks on
//     its own CLOCK_BOOTTIME timerfd and does nothing else: it reads the tx gate (atomic), writes
//     `01 AA 55` through the shared FrameWriter (one mutex around write()), and on repeated
//     failures only raises a reopen request. It never reopens the port itself.
//   * lastTickMonoMs() and takeReopenRequest() are safe from any thread (atomics); the control
//     thread uses them for the supervisor check and to perform the reopen.
//   * The plain counters (sent(), skippedGated(), ...) belong to the heartbeat thread; read them
//     there or after joining it.
#pragma once

#include <atomic>
#include <cstdint>
#include <functional>

#include "Interfaces.h"

namespace fytmcu {

constexpr int64_t kHeartbeatPeriodMs = 1000;
constexpr int kHeartbeatFailuresBeforeReopen = 3;
constexpr int64_t kHeartbeatStallAbortMs = 3000;

class Heartbeat {
  public:
    // txGate: must be a lock-free read, e.g. PowerMachine::txEnabled() (an atomic).
    // wakeControl: called on the heartbeat thread after a reopen request is raised; it must only
    //   signal the control thread (eventfd write) and return. The control thread then calls
    //   takeReopenRequest(), reopens the port, resets the FrameParser and calls
    //   PowerMachine::onPortClosed() / onPortOpened().
    Heartbeat(FrameWriter& writer, Logger& logger, std::function<bool()> txGate, std::function<void()> wakeControl);

    // Port open: the first beat is due at once.
    void start(int64_t bootMs, int64_t monoMs);
    // One timer expiry. bootMs (CLOCK_BOOTTIME) drives the schedule; monoMs (CLOCK_MONOTONIC, stops
    // in suspend) is the liveness stamp for the supervisor. Sends `01 AA 55` if due and gated on;
    // returns the next deadline (absolute boottime ms). Deadlines advance by exactly one period, so
    // a late wake does not accumulate drift; a wake more than one period late re-phases to now.
    int64_t onTimer(int64_t bootMs, int64_t monoMs);

    // Any thread.
    int64_t lastTickMonoMs() const { return lastTickMono_.load(std::memory_order_acquire); }
    bool reopenPending() const { return reopenRequested_.load(std::memory_order_acquire); }
    // Control thread: returns true once per raised request.
    bool takeReopenRequest() { return reopenRequested_.exchange(false, std::memory_order_acq_rel); }

    // Heartbeat thread (or after join).
    int64_t nextDeadlineMs() const { return next_; }
    int consecutiveFailures() const { return failures_; }
    uint64_t sent() const { return sent_; }
    uint64_t skippedGated() const { return gated_; }
    uint64_t reopenRequests() const { return reopenRequests_; }

  private:
    FrameWriter& writer_;
    Logger& logger_;
    std::function<bool()> txGate_;
    std::function<void()> wakeControl_;
    std::atomic<int64_t> lastTickMono_{0};
    std::atomic<bool> reopenRequested_{false};
    int64_t next_ = 0;
    int failures_ = 0;
    uint64_t sent_ = 0;
    uint64_t gated_ = 0;
    uint64_t reopenRequests_ = 0;
};

// Runs on the control thread. If the heartbeat thread has not ticked for 3 s of CLOCK_MONOTONIC
// time the daemon must abort so init restarts it (§5.2, §5.6). MONOTONIC stops while the SoC is
// suspended, so a resume never looks like a stall regardless of which thread runs first.
class HeartbeatSupervisor {
  public:
    static bool mustAbort(int64_t nowMonoMs, int64_t lastTickMonoMs) {
        return nowMonoMs - lastTickMonoMs > kHeartbeatStallAbortMs;
    }
};

}  // namespace fytmcu
