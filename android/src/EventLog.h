// /data/vendor/fytmcu/events.log (spec §7.4): a ring of 2 x 64 KiB with CLOCK_BOOTTIME stamps.
//
// log() is called from the heartbeat, control, reader and binder threads. It formats one line,
// appends it to a bounded in-memory queue (oldest lines dropped and counted when full) and returns;
// it never touches storage. An I/O thread (run()) appends queued lines to `events.log` once
// enable(dir) has been called (at vendor.fytmcu.data_ready). When the file would grow past 64 KiB,
// it is renamed to `events.log.1` (replacing the older half) and a new `events.log` is started, so
// at most 2 x 64 KiB are kept. The file is opened O_APPEND | O_NOFOLLOW | O_CLOEXEC, mode 0640.
// No fsync per line: the core's sync() at the step-3 sleep answer flushes it (§5.1).
//
// TeeLogger forwards every line to a second Logger (logcat on Android) as well.
#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>

#include "Interfaces.h"

namespace fytmcud {

class EventLog : public fytmcu::Logger {
  public:
    EventLog(const fytmcu::Clock& clock, size_t fileBytes, size_t pendingBytes);
    ~EventLog() override;

    void log(fytmcu::LogCode code, std::string_view text) override;  // any thread, non-blocking

    void enable(const std::string& dir);  // any thread; writing starts on the I/O thread
    void run();                            // I/O thread, until stop()
    void stop();                           // flushes what is queued, then run() returns

    // Diagnostics (any thread).
    uint64_t droppedLines() const;
    uint64_t writeFailures() const;
    uint64_t rotations() const;
    bool idle() const;

  private:
    bool appendIo(const std::string& dir, const std::string& lines, std::string* err);

    const fytmcu::Clock& clock_;
    const size_t fileBytes_;
    const size_t pendingMax_;
    mutable std::mutex mu_;
    std::condition_variable cv_;
    std::deque<std::string> pending_;
    size_t pendingBytes_ = 0;
    std::string dir_;
    bool writing_ = false;
    bool stop_ = false;
    uint64_t dropped_ = 0;
    uint64_t droppedReported_ = 0;
    uint64_t writeFailures_ = 0;
    std::atomic<uint64_t> rotations_{0};  // written by the I/O thread outside mu_
    int fd_ = -1;  // I/O thread only
    size_t fileSize_ = 0;
};

class TeeLogger : public fytmcu::Logger {
  public:
    TeeLogger(fytmcu::Logger& a, fytmcu::Logger& b) : a_(a), b_(b) {}
    void log(fytmcu::LogCode code, std::string_view text) override {
        a_.log(code, text);
        b_.log(code, text);
    }

  private:
    fytmcu::Logger& a_;
    fytmcu::Logger& b_;
};

}  // namespace fytmcud
