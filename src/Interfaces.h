// Injected dependencies. The host tests provide fakes; the Android daemon will provide timerfd /
// clock_gettime, the serial port, libpower (ISystemSuspend) and the binder callback fan-out.
#pragma once

#include <cstdint>
#include <optional>
#include <string_view>

#include "Types.h"

namespace fytmcu {

class EncodedFrame;

class Clock {
  public:
    virtual ~Clock() = default;
    virtual int64_t boottimeMs() const = 0;   // CLOCK_BOOTTIME
    virtual int64_t monotonicMs() const = 0;  // CLOCK_MONOTONIC (stops in suspend)
    // Local wall time for the `0D` frame; nullopt while the system clock is not set.
    virtual std::optional<WallTime> wallTime() const = 0;
};

// The single writer path to /dev/ttyS2. Called from the heartbeat thread and the control thread;
// the implementation must serialise them with one mutex around write() (§7.2) and must not hold
// that mutex for anything else. It accepts only frames built by `Encoder`.
class FrameWriter {
  public:
    virtual ~FrameWriter() = default;
    virtual bool write(const EncodedFrame& frame) = 0;
};

// The ACC wake lock `fytmcud_acc` (§5.5). Control thread only. acquire() may fail while
// system_suspend is not up yet; PowerMachine retries every 100 ms and logs the first failure and
// then at most one line per 10 s. The future ISystemSuspend implementation must also re-acquire
// on its own if system_suspend dies while the lock is wanted (gate FM-WL1).
class WakeLock {
  public:
    virtual ~WakeLock() = default;
    virtual bool acquire() = 0;
    virtual void release() = 0;
};

class Platform {
  public:
    virtual ~Platform() = default;
    virtual void sync() = 0;                 // sync(2)
    virtual bool bootCompleted() const = 0;  // sys.boot_completed == 1
};

// Called from the heartbeat thread and the control thread: must be thread-safe and must not block
// on storage (the daemon's events.log ring buffers in memory and writes from its own thread).
class Logger {
  public:
    virtual ~Logger() = default;
    virtual void log(LogCode code, std::string_view text) = 0;
};

// Callback fan-out (IFytMcuCallback). Called on the control thread. Must not block: the binder layer queues oneway calls.
class StatusListener {
  public:
    virtual ~StatusListener() = default;
    virtual void onPowerStatus(const PowerStatus& status) = 0;
    virtual void onEvent(const McuEvent& event) = 0;
};

struct Settings;

// persist() is called on the control thread and MUST NOT block on storage: a slow fsync on /data
// would delay the sleep answers. Use LatestSettingsQueue (SettingsQueue.h), which only copies the
// value under a short mutex and lets an I/O thread do the write.
class SettingsSink {
  public:
    virtual ~SettingsSink() = default;
    virtual void persist(const Settings& settings) = 0;
};

}  // namespace fytmcu
