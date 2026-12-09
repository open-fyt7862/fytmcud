// A pollable wake-up file descriptor: eventfd(2) on Linux/Android, a self-pipe elsewhere (host tests
// on macOS). signal() is async-signal-safe and never blocks; consume() drains it.
//
// Used for: the control thread's wake (heartbeat reopen requests, reader frames, binder tasks) and
// the reader thread's stop request during a bounded port reopen.
#pragma once

#include <cstdint>

namespace fytmcud {

class WakeFd {
  public:
    WakeFd();
    ~WakeFd();
    WakeFd(const WakeFd&) = delete;
    WakeFd& operator=(const WakeFd&) = delete;

    bool valid() const { return readFd_ >= 0; }
    int pollFd() const { return readFd_; }  // POLLIN when signalled
    void signal();
    void consume();
    // Blocks for at most timeoutMs (< 0 = forever) until signalled; consumes. True if signalled.
    bool wait(int64_t timeoutMs);

  private:
    int readFd_ = -1;
    int writeFd_ = -1;  // == readFd_ for eventfd
};

}  // namespace fytmcud
