// Opening and bounded reopening of /dev/ttyS2 (spec §5.2, core README "Reopen sequence"). Control
// thread only.
//
// Triggers: the heartbeat's reopen request after 3 failed writes (raised on the heartbeat thread,
// delivered through the control WakeFd), and a reader error or hang-up. Sequence:
//
//   stop the reader -> close -> PowerMachine::onPortClosed()          (tx gate off while closed)
//   open (O_NONBLOCK, termios TCSANOW, TCFLSH) -> FrameParser::reset() -> start the reader
//     -> PowerMachine::onPortOpened()
//
// The core README lists onPortClosed() after the reopen; here it runs before, so a reopen that
// fails leaves the link reported down. A reopen never ends the silence after a sleep answer (the
// core keeps its X3 flag across onPortOpened()).
//
// Bounded: each attempt is a non-blocking open, never a wait. A failed attempt is retried after
// 100, 200, 400, 800 ms and then every 1000 ms, from deadlines on the control loop, so a missing
// port never blocks the control thread or the heartbeat. Failures are logged on the first one and
// then at most once per 10 s. The daemon never aborts because the port is missing.
#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <string>

#include "Interfaces.h"

namespace fytmcud {

class PortDriver {
  public:
    virtual ~PortDriver() = default;
    virtual bool open(std::string* error) = 0;
    virtual void close() = 0;
    virtual void startReader(uint64_t generation) = 0;
    virtual void stopReader() = 0;  // returns once the reader thread has stopped
    virtual void resetParser() = 0;  // only while the reader is stopped
    // False when the driver cannot work at all (e.g. its reader stop fd could not be created): a
    // reader that cannot be stopped would make every reopen hang in join(). Daemon::start refuses
    // to run then.
    virtual bool ready() const { return true; }
};

class LinkManager {
  public:
    LinkManager(PortDriver& driver, fytmcu::Logger& logger, std::function<void()> onOpened,
                std::function<void()> onClosed);

    void openInitial(int64_t nowMs);
    void requestReopen(int64_t nowMs, const std::string& why);
    // A reader error for an older generation (a port already replaced) is ignored.
    void onReaderError(uint64_t generation, int err, int64_t nowMs);
    void poll(int64_t nowMs);
    std::optional<int64_t> nextDeadlineMs() const { return retryAt_; }

    bool up() const { return up_; }
    uint64_t generation() const { return generation_; }
    uint64_t reopens() const { return reopens_; }
    uint64_t openFailures() const { return openFailures_; }
    int64_t currentBackoffMs() const { return backoffMs_; }

  private:
    void attempt(int64_t nowMs);
    void takeDown();

    PortDriver& driver_;
    fytmcu::Logger& logger_;
    std::function<void()> onOpened_;
    std::function<void()> onClosed_;
    bool up_ = false;
    uint64_t generation_ = 0;
    std::optional<int64_t> retryAt_;
    int64_t backoffMs_ = 0;
    std::optional<int64_t> failLoggedAt_;
    uint64_t failuresSinceLog_ = 0;
    uint64_t reopens_ = 0;
    uint64_t openFailures_ = 0;
};

}  // namespace fytmcud
