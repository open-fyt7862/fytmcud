// /dev/ttyS2: 115200 8N1 raw (spec §3, §7.2). The only writer path to the MCU and the reader thread.
//
// * FrameWriter: heartbeat and control threads both call write(); one mutex serialises write() and
//   nothing else is done under it. Only Encoder-built frames reach the port (no raw path).
// * Reader thread: poll() on the port and a stop WakeFd, read(), FrameParser::feed, and hand each
//   frame to `onFrame` (which must only queue it to the control thread). On a read error, POLLERR /
//   POLLNVAL, or read() == 0 together with POLLHUP, it reports `onError` once and exits; the control
//   thread then performs the bounded reopen. read() == 0 without POLLHUP is normal for a raw tty
//   with VMIN = VTIME = 0 and is ignored (with a 10 ms back-off after 8 in a row).
// * ioctls: only TCGETS (tcgetattr), TCSETS (tcsetattr TCSANOW) and TCFLSH (tcflush) are used, the
//   exact set the fytmcu_device policy allows (0x5401 0x5402 0x540b). No TCSETSW/TCSETSF, no
//   TIOCEXCL, no modem-control ioctls.
//
// Portable POSIX code; the host tests drive it over a pseudo-terminal.
#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <termios.h>
#include <thread>

#include "Fyt6315Protocol.h"
#include "Interfaces.h"
#include "LinkManager.h"
#include "WakeFd.h"

namespace fytmcud {

// 115200 8N1, raw, no flow control, VMIN = VTIME = 0 (the reader polls).
void makeMcuTermios(struct termios& t);
bool isMcuTermios(const struct termios& t);

class SerialPort : public fytmcu::FrameWriter, public PortDriver {
  public:
    using FrameFn = std::function<void(uint64_t generation, const fytmcu::Bytes& data)>;
    using ErrorFn = std::function<void(uint64_t generation, int err)>;

    SerialPort(std::string path, FrameFn onFrame, ErrorFn onError);
    ~SerialPort() override;

    // FrameWriter (heartbeat + control threads).
    bool write(const fytmcu::EncodedFrame& frame) override;

    // PortDriver (control thread).
    bool open(std::string* error) override;
    void close() override;
    void startReader(uint64_t generation) override;
    void stopReader() override;
    void resetParser() override;
    bool ready() const override { return stop_.valid(); }

    // Diagnostics (any thread).
    uint64_t bytesWritten() const { return bytesWritten_.load(); }
    uint64_t bytesRead() const { return bytesRead_.load(); }
    uint64_t zeroReads() const { return zeroReads_.load(); }  // read() == 0 without POLLHUP
    fytmcu::ParserStats parserStats() const;

  private:
    void readerMain(int fd, uint64_t generation);
    bool writeAll(int fd, const uint8_t* data, size_t len);

    const std::string path_;
    FrameFn onFrame_;
    ErrorFn onError_;

    std::mutex writeMu_;  // the one write() mutex of §7.2
    int fd_ = -1;         // guarded by writeMu_ for writers; changed only by the control thread

    WakeFd stop_;
    std::thread reader_;
    fytmcu::FrameParser parser_;  // reader-owned; reset only while the reader is stopped
    mutable std::mutex statsMu_;
    fytmcu::ParserStats stats_;

    std::atomic<uint64_t> bytesWritten_{0};
    std::atomic<uint64_t> bytesRead_{0};
    std::atomic<uint64_t> zeroReads_{0};
    static constexpr int kZeroReadsBeforeBackoff = 8;
};

}  // namespace fytmcud
