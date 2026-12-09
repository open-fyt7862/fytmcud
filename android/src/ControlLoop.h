// The control thread (spec §7.2): state machine, OFF_DELAY / prepTimeoutMs / wake-lock timers,
// resume monitor, link (re)open, the heartbeat supervisor, and every task other threads hand over.
//
// Inputs arrive as tasks on one bounded queue (frames from the reader, validated binder calls,
// data-ready) or as atomics read each iteration (the heartbeat's reopen request). Every producer
// signals the Waiter (an eventfd on Android). The loop sleeps until the earliest deadline of the
// PowerMachine, the LinkManager and the wake lock, and at least once per second for the supervisor.
//
// Nothing here waits on a client, servicemanager or storage: binder callbacks are oneway, settings
// writes go to the I/O thread, property writes go to the property thread.
#pragma once

#include <atomic>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <optional>

#include "Heartbeat.h"
#include "Interfaces.h"
#include "LinkManager.h"
#include "PowerMachine.h"
#include "SuspendWakeLock.h"
#include "WakeFd.h"

namespace fytmcud {

class Waiter {
  public:
    virtual ~Waiter() = default;
    virtual void wait(int64_t timeoutMs) = 0;  // returns early when woken
    virtual void wake() = 0;                    // any thread, never blocks
};

class WakeFdWaiter : public Waiter {
  public:
    void wait(int64_t timeoutMs) override { fd_.wait(timeoutMs); }
    void wake() override { fd_.signal(); }
    bool valid() const { return fd_.valid(); }

  private:
    WakeFd fd_;
};

// The reverse of HeartbeatSupervisor: run by the heartbeat thread after every tick. The control
// thread drives every sleep answer (01 AA 5F/61/62, 60), so a wedged control thread must restart
// the daemon. The loop wakes at least once per second, so its iteration stamp (MONOTONIC, which
// stops in suspend) is never older than about 1 s while it is healthy. When the stamp is older than
// stallMs, the first check only wakes the control thread (a stamp can be stale because the loop
// is sleeping on a deadline); if it is still stale on the next tick, check() returns true once and
// the caller aborts, so init restarts fytmcud.
class ControlWatchdog {
  public:
    explicit ControlWatchdog(int64_t stallMs) : stallMs_(stallMs) {}
    bool check(int64_t nowMonoMs, int64_t lastIterationMonoMs, const std::function<void()>& wakeControl);
    bool warned() const { return warned_; }

  private:
    const int64_t stallMs_;
    bool warned_ = false;
    bool fired_ = false;
};

class ControlLoop {
  public:
    using Task = std::function<void()>;

    struct Deps {
        const fytmcu::Clock& clock;
        Waiter& waiter;
        fytmcu::PowerMachine& machine;
        LinkManager& link;
        fytmcu::Heartbeat& heartbeat;
        SuspendWakeLock& wakeLock;
        fytmcu::Logger& logger;
        std::function<void()> abortProcess;  // supervisor: std::abort() on Android
        std::function<void(int64_t nowMs)> beforeTimers;  // e.g. a reader error raised through an atomic
        std::function<void()> afterIteration;  // e.g. publish vendor.fytmcu.validated
    };

    ControlLoop(Deps deps, size_t queueLimit);

    // Any thread. false (and the task is dropped) when the queue is full or the loop stopped.
    bool post(Task task);
    void wake() { deps_.waiter.wake(); }
    void requestStop();

    // Heartbeat thread, right after Heartbeat::start(): from now on a stalled heartbeat aborts.
    void armSupervisor() { supervisorArmed_.store(true, std::memory_order_release); }

    // Control thread.
    void runOnce();
    void run();  // until requestStop()

    // Any thread: CLOCK_MONOTONIC stamp of the latest iteration start (0 before the first one).
    int64_t lastIterationMonoMs() const { return lastIterMono_.load(std::memory_order_acquire); }

    // Diagnostics.
    uint64_t droppedTasks() const { return dropped_.load(); }
    uint64_t iterations() const { return iterations_; }
    bool stopped() const { return stop_.load(); }
    int64_t lastSleepMs() const { return lastSleepMs_; }

  private:
    Deps deps_;
    const size_t limit_;
    std::mutex mu_;
    std::deque<Task> queue_;
    std::atomic<bool> stop_{false};
    std::atomic<bool> supervisorArmed_{false};
    std::atomic<uint64_t> dropped_{0};
    std::atomic<int64_t> lastIterMono_{0};
    uint64_t iterations_ = 0;
    int64_t lastSleepMs_ = 0;
};

}  // namespace fytmcud
