// Property, config-file, data-ready and wall-clock adapters (spec §1 rule 4, §5.4, §7.4;
// init-selinux §3.2, §4.3).
//
//   vendor.fytmcu.validated   set by fyt_mcu: "0" while any §5.4 value is missing (always, until
//                             G-MCU-2/3 and FM-S1), "1" only when TimingConfig::validated(). Written
//                             from the property thread, never from the control thread.
//   vendor.fytmcu.data_ready  set by fytmcud.rc at post-fs-data. A watcher thread waits for it,
//                             loads settings.json there (storage I/O off the control thread) and
//                             hands the result to PowerMachine::onDataReady() on the control thread.
//                             Defaults apply until then; nothing blocks on it.
//   sys.boot_completed        read (non-blocking) for the `01 AA 62` rule. Type boot_status_prop,
//                             gate SE-FM1.
//   ro.debuggable             read once at start; widens CallerAuth for `shell` on userdebug/eng.
//
// No property is a decision input for clients (reverse-service K6); `validated` is diagnostics.
#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <ctime>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <string>

#include "Config.h"
#include "Interfaces.h"
#include "SettingsQueue.h"
#include "Types.h"

namespace fytmcud {

class ControlLoop;

class PropertyStore {
  public:
    virtual ~PropertyStore() = default;
    virtual std::string get(const std::string& name, const std::string& fallback) const = 0;
    virtual bool set(const std::string& name, const std::string& value) = 0;
    // Blocks the calling thread for at most timeoutMs until `name` == `value`.
    virtual bool waitFor(const std::string& name, const std::string& value, int64_t timeoutMs) = 0;
};

// fytmcu::Platform: sync(2) and sys.boot_completed.
class PropertyPlatform : public fytmcu::Platform {
  public:
    PropertyPlatform(const PropertyStore& props, std::function<void()> syncFn)
        : props_(props), sync_(std::move(syncFn)) {}
    void sync() override {
        if (sync_) sync_();
    }
    bool bootCompleted() const override;

  private:
    const PropertyStore& props_;
    std::function<void()> sync_;
};

// Latest-value property writer on its own thread, so a slow property service at early boot never
// delays the control thread. set() only records the value.
// A failed write is logged (WRITE_FAIL) and retried after retryMs unless a newer value for the same
// property was set meanwhile.
class AsyncPropertySetter {
  public:
    explicit AsyncPropertySetter(PropertyStore& props, fytmcu::Logger* logger = nullptr, int64_t retryMs = 1000)
        : props_(props), logger_(logger), retryMs_(retryMs) {}
    void set(const std::string& name, const std::string& value);  // any thread, non-blocking
    void run();                                                    // property thread, until stop()
    void stop();
    bool idle() const;
    uint64_t writes() const;
    uint64_t failures() const;

  private:
    PropertyStore& props_;
    fytmcu::Logger* logger_;
    const int64_t retryMs_;
    mutable std::mutex mu_;
    std::condition_variable cv_;
    std::map<std::string, std::string> pending_;
    bool writing_ = false;
    bool stop_ = false;
    uint64_t writes_ = 0;
    uint64_t failures_ = 0;
};

// Publishes vendor.fytmcu.validated on the first call and on every change. Control thread.
class ValidatedPublisher {
  public:
    explicit ValidatedPublisher(AsyncPropertySetter& setter) : setter_(setter) {}
    void update(bool validated);

  private:
    AsyncPropertySetter& setter_;
    std::optional<bool> last_;
};

// Waits for vendor.fytmcu.data_ready=1 on its own thread, then loads settings and posts
// PowerMachine::onDataReady(settings, queue) to the control thread.
class DataReadyWatcher {
  public:
    using Post = std::function<bool(std::function<void()>)>;
    using OnReady = std::function<void(const fytmcu::Settings&)>;  // runs on the control thread

    DataReadyWatcher(PropertyStore& props, const fytmcu::SettingsStore& store, fytmcu::Logger& logger, Post post,
                     OnReady onReady);
    // One bounded wait. Returns true once the data-ready task has been posted (then call no more).
    bool runOnce(int64_t timeoutMs);
    void run(const std::atomic<bool>& stop);  // loops runOnce(1000) until done or stop

    bool fired() const { return fired_; }

  private:
    PropertyStore& props_;
    const fytmcu::SettingsStore& store_;
    fytmcu::Logger& logger_;
    Post post_;
    OnReady onReady_;
    bool fired_ = false;
};

// /vendor/etc/fytmcu/fyt-6315.json. A missing, oversized or invalid file yields all-unmeasured
// timing (the daemon then runs unvalidated) and an error text.
fytmcu::TimingParse loadTimingFile(const std::string& path);

// Local wall time for the `0D` frame. nullopt when the system clock is evidently not set: before
// 2024 (Android starts from 1970 or the build date) or outside the encoder's 2000-2099 range.
std::optional<fytmcu::WallTime> wallTimeFromEpoch(std::time_t t);

}  // namespace fytmcud
