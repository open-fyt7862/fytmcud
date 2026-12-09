// fytmcud process wiring (spec §7.2; init-selinux §3.3 "Order inside the daemon").
//
// Daemon::start() runs on the main thread, in this order, and returns before any binder work:
//
//   1. load /vendor/etc/fytmcu/fyt-6315.json (unvalidated when a value is missing) and default
//      settings; log START, UNVALIDATED and the bench-only note
//   2. PowerMachine::start(): take `fytmcud_acc` (ISystemSuspend; retried every 100 ms if
//      system_suspend is not up yet)
//   3. open /dev/ttyS2 (bounded retries) and start the reader thread
//   4. start the heartbeat thread (its own CLOCK_BOOTTIME timer; first beat at once)
//   5. start the control, settings-I/O, property and data-ready threads
//
// The caller then registers the binder service (main.cpp). A slow servicemanager or
// system_suspend therefore never delays the heartbeat.
//
// Threads and what they may touch (core README "Threads" + this wrapper):
//   heartbeat   Heartbeat::start/onTimer, PowerMachine::txEnabled (atomic), FrameWriter, Logger
//   reader      FrameParser (SerialPort-owned); queues frames; reports errors through an atomic
//   control     PowerMachine, LinkManager, SuspendWakeLock, ClientRegistry fan-out, supervisor
//   settings    LatestSettingsQueue::run -> SettingsStore::save
//   property    AsyncPropertySetter::run (vendor.fytmcu.validated)
//   data-ready  waits for vendor.fytmcu.data_ready, loads settings.json, posts onDataReady
//   events      EventLog::run -> /data/vendor/fytmcu/events.log (2 x 64 KiB ring)
// Watchdogs: the control thread aborts if the heartbeat has not ticked for 3 s, and the heartbeat
// thread aborts if the control thread has not iterated for 5 s (both CLOCK_MONOTONIC).
//   binder pool ServiceCore (authorise, validate, hand to control)
#pragma once

#include <atomic>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "Adapters.h"
#include "CallerAuth.h"
#include "ClientRegistry.h"
#include "Config.h"
#include "ControlLoop.h"
#include "EventLog.h"
#include "Heartbeat.h"
#include "Interfaces.h"
#include "LinkManager.h"
#include "PowerMachine.h"
#include "ServiceCore.h"
#include "SettingsQueue.h"
#include "SuspendWakeLock.h"

namespace fytmcud {

// The MCU port as the daemon sees it (SerialPort on the device).
class Port : public fytmcu::FrameWriter, public PortDriver {};

class PortAdapter : public Port {
  public:
    template <typename P>
    explicit PortAdapter(std::unique_ptr<P> p) : writer_(p.get()), driver_(p.get()), owner_(std::move(p)) {}
    bool write(const fytmcu::EncodedFrame& f) override { return writer_->write(f); }
    bool open(std::string* e) override { return driver_->open(e); }
    void close() override { driver_->close(); }
    void startReader(uint64_t g) override { driver_->startReader(g); }
    void stopReader() override { driver_->stopReader(); }
    void resetParser() override { driver_->resetParser(); }

  private:
    fytmcu::FrameWriter* writer_;
    PortDriver* driver_;
    std::shared_ptr<void> owner_;
};

// The heartbeat thread's timer: a CLOCK_BOOTTIME timerfd armed with TFD_TIMER_ABSTIME on Android.
class HeartbeatTicker {
  public:
    virtual ~HeartbeatTicker() = default;
    // Blocks until CLOCK_BOOTTIME >= deadlineMs. false when stop() was called.
    virtual bool waitUntil(int64_t deadlineMs) = 0;
    virtual void stop() = 0;
    virtual bool valid() const { return true; }  // false: the timerfd or its stop fd is missing
};

struct DaemonEnv {
    const fytmcu::Clock& clock;
    fytmcu::Logger& logger;
    PropertyStore& props;
    SuspendBackend& suspend;
    HeartbeatTicker& ticker;
    // Builds the port; the callbacks run on the reader thread.
    std::function<std::unique_ptr<Port>(std::function<void(uint64_t, const fytmcu::Bytes&)> onFrame,
                                        std::function<void(uint64_t, int)> onError)>
        makePort;
    std::function<int(const std::string&)> writeWakeUnlock;  // RestartBridge
    std::function<void()> syncFn;                             // sync(2)
    std::function<void()> abortProcess;                       // std::abort on Android
    std::string timingPath;
    std::string dataDir;
    bool restartBridgeReleaseEnabled = false;
    // Test hook: records each startup step name in order.
    std::function<void(const std::string&)> trace;
};

class Daemon {
  public:
    explicit Daemon(DaemonEnv env);
    ~Daemon();
    Daemon(const Daemon&) = delete;
    Daemon& operator=(const Daemon&) = delete;

    // False (and no thread started) when a required wake-up fd is missing; main() then aborts.
    bool start();
    void stop();  // host tests; the device process never stops

    ServiceCore& service() { return *service_; }
    ClientRegistry& clients() { return clients_; }
    ControlLoop& loop() { return *loop_; }
    LinkManager& link() { return *link_; }
    SuspendWakeLock& wakeLock() { return *wakeLock_; }
    RestartBridge& bridge() { return *bridge_; }
    const fytmcu::TimingParse& timing() const { return timing_; }
    // Control-thread objects: read only after stop() or from a control task.
    fytmcu::PowerMachine& machine() { return *machine_; }
    fytmcu::Heartbeat& heartbeat() { return *heartbeat_; }
    fytmcu::LatestSettingsQueue& settingsQueue() { return queue_; }
    AsyncPropertySetter& propertySetter() { return propSetter_; }
    EventLog& eventLog() { return events_; }
    uint64_t droppedFrames() const { return droppedFrames_.load(); }

  private:
    void step(const std::string& name);

    DaemonEnv env_;
    EventLog events_;  // /data/vendor/fytmcu/events.log ring (enabled at data_ready)
    TeeLogger log_;    // env_.logger (logcat) + events_; every component logs through this
    fytmcu::TimingParse timing_;
    CallerAuth auth_;
    ClientRegistry clients_;
    WakeFdWaiter waiter_;
    PropertyPlatform platform_;
    AsyncPropertySetter propSetter_;
    ValidatedPublisher validated_;
    fytmcu::SettingsStore store_;
    fytmcu::LatestSettingsQueue queue_;

    std::unique_ptr<RestartBridge> bridge_;
    std::unique_ptr<SuspendWakeLock> wakeLock_;
    std::unique_ptr<Port> port_;
    std::unique_ptr<fytmcu::PowerMachine> machine_;
    std::unique_ptr<fytmcu::Heartbeat> heartbeat_;
    std::unique_ptr<LinkManager> link_;
    std::unique_ptr<ControlLoop> loop_;
    std::unique_ptr<ServiceCore> service_;
    std::unique_ptr<DataReadyWatcher> dataReady_;

    std::atomic<uint64_t> readerErrorGen_{0};
    std::atomic<int> readerErrno_{0};
    std::atomic<uint64_t> droppedFrames_{0};
    std::atomic<bool> stopping_{false};
    bool started_ = false;
    bool startedOk_ = false;
    std::vector<std::thread> threads_;
};

}  // namespace fytmcud
