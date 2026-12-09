#include "Daemon.h"

#include <utility>

#include "CanAllowlist.h"
#include "WrapperConfig.h"

namespace fytmcud {

using fytmcu::LogCode;

Daemon::Daemon(DaemonEnv env)
    : env_(std::move(env)),
      events_(env_.clock, kEventLogFileBytes, kEventLogPendingBytes),
      log_(env_.logger, events_),
      timing_(loadTimingFile(env_.timingPath)),
      auth_(env_.props.get(kPropDebuggable, "0") == "1"),
      clients_(kMaxClients, kReverseCamReservedSlots, kDomainReverseCam),
      platform_(env_.props, env_.syncFn),
      propSetter_(env_.props, &log_, kPropertyRetryMs),
      validated_(propSetter_),
      store_(env_.dataDir) {
    bridge_ = std::make_unique<RestartBridge>(env_.writeWakeUnlock, log_, env_.restartBridgeReleaseEnabled);
    wakeLock_ = std::make_unique<SuspendWakeLock>(env_.suspend, kAccWakeLock, *bridge_, log_,
                                                  [this] { waiter_.wake(); });
    port_ = env_.makePort(
        [this](uint64_t, const fytmcu::Bytes& data) {
            if (!loop_->post([this, data] { machine_->onFrame(data); })) droppedFrames_.fetch_add(1);
        },
        [this](uint64_t gen, int err) {
            // Through atomics, not the queue: a full queue must not lose the only error report.
            readerErrno_.store(err);
            readerErrorGen_.store(gen);
            waiter_.wake();
        });
    machine_ = std::make_unique<fytmcu::PowerMachine>(
        fytmcu::PowerMachine::Deps{env_.clock, *port_, *wakeLock_, platform_, log_, &clients_, nullptr},
        timing_.config, fytmcu::Settings{});
    heartbeat_ = std::make_unique<fytmcu::Heartbeat>(
        *port_, log_, [this] { return machine_->txEnabled(); }, [this] { waiter_.wake(); });
    link_ = std::make_unique<LinkManager>(
        *port_, log_, [this] { machine_->onPortOpened(); }, [this] { machine_->onPortClosed(); });
    loop_ = std::make_unique<ControlLoop>(
        ControlLoop::Deps{env_.clock,
                          waiter_,
                          *machine_,
                          *link_,
                          *heartbeat_,
                          *wakeLock_,
                          log_,
                          env_.abortProcess,
                          [this](int64_t now) {
                              const uint64_t gen = readerErrorGen_.exchange(0);
                              if (gen) link_->onReaderError(gen, readerErrno_.load(), now);
                          },
                          [this] { validated_.update(machine_->validated()); }},
        kControlQueueLimit);
    service_ = std::make_unique<ServiceCore>(auth_, *loop_, *machine_, clients_, log_, kBinderCallTimeoutMs);
    dataReady_ = std::make_unique<DataReadyWatcher>(
        env_.props, store_, log_, [this](std::function<void()> t) { return loop_->post(std::move(t)); },
        [this](const fytmcu::Settings& s) {
            events_.enable(env_.dataDir);  // /data/vendor/fytmcu exists from here on
            machine_->onDataReady(s, queue_);
        });
}

Daemon::~Daemon() { stop(); }

void Daemon::step(const std::string& name) {
    if (env_.trace) env_.trace(name);
}

bool Daemon::start() {
    if (started_) return startedOk_;
    started_ = true;

    // 0. Every wake-up fd must exist: an invalid control eventfd would make the control loop spin,
    //    a reader without a stop fd could never be joined on a reopen, and a missing timerfd would
    //    stop the heartbeat. Refuse to run; main() aborts and init restarts the service.
    step("fds");
    std::string bad;
    if (!waiter_.valid()) bad += " control-eventfd";
    if (!port_->ready()) bad += " reader-stop-fd";
    if (!env_.ticker.valid()) bad += " heartbeat-timerfd";
    if (!bad.empty()) {
        log_.log(LogCode::WRITE_FAIL, "startup refused, unavailable:" + bad);
        return false;
    }
    startedOk_ = true;

    // 1. configuration
    step("config");
    if (!timing_.error.empty()) log_.log(LogCode::UNVALIDATED, "timing file: " + timing_.error);
    if (kBenchOnly)
        log_.log(LogCode::UNVALIDATED,
                        "bench only: frames code-derived (G-MCU-1), timing unmeasured (G-MCU-2/3, FM-S1), "
                        "restart bridge " +
                            std::string(env_.restartBridgeReleaseEnabled ? "FM-WL1 variant (take + release)" : "absent (FM-WL1 not built)") +
                            ", CAN allowlist " + std::to_string(fytmcu::kCanAllowlist.size()) + " rules (CAN-1)");

    // 2. ACC wake lock before the port (§5.5). Control-thread objects are used here before the
    //    control thread exists; std::thread creation below orders these writes before its reads.
    step("wakelock");
    machine_->start();

    // 3. port
    step("port");
    link_->openInitial(env_.clock.boottimeMs());

    // 4. heartbeat
    step("heartbeat");
    threads_.emplace_back([this] {
        heartbeat_->start(env_.clock.boottimeMs(), env_.clock.monotonicMs());
        loop_->armSupervisor();
        int64_t next = heartbeat_->nextDeadlineMs();
        ControlWatchdog watchdog(kControlStallAbortMs);
        while (!stopping_.load() && env_.ticker.waitUntil(next)) {
            next = heartbeat_->onTimer(env_.clock.boottimeMs(), env_.clock.monotonicMs());
            if (watchdog.check(env_.clock.monotonicMs(), loop_->lastIterationMonoMs(), [this] { waiter_.wake(); })) {
                log_.log(LogCode::WRITE_FAIL, "control thread stalled > 5 s: abort for init restart");
                if (env_.abortProcess) env_.abortProcess();
            }
        }
    });

    // 5. control, settings I/O, property, data-ready
    step("control");
    threads_.emplace_back([this] { loop_->run(); });
    threads_.emplace_back([this] {
        queue_.run([this](const fytmcu::Settings& s) {
            std::string err;
            if (store_.save(s, &err)) return true;
            log_.log(LogCode::SETTINGS, "settings save failed: " + err);
            return false;
        });
    });
    threads_.emplace_back([this] { propSetter_.run(); });
    threads_.emplace_back([this] { dataReady_->run(stopping_); });
    threads_.emplace_back([this] { events_.run(); });
    step("ready-for-binder");
    return true;
}

void Daemon::stop() {
    if (!started_ || stopping_.exchange(true)) return;
    env_.ticker.stop();
    loop_->requestStop();
    queue_.stop();
    propSetter_.stop();
    events_.stop();
    for (std::thread& t : threads_)
        if (t.joinable()) t.join();
    threads_.clear();
    port_->stopReader();
    port_->close();
}

}  // namespace fytmcud
