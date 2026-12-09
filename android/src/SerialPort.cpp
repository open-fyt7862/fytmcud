#include "SerialPort.h"

#include <cerrno>
#include <chrono>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <unistd.h>
#include <utility>

#include "Encoder.h"
#include "WrapperConfig.h"

namespace fytmcud {

using fytmcu::Bytes;

void makeMcuTermios(struct termios& t) {
    ::cfmakeraw(&t);
    t.c_cflag &= ~static_cast<tcflag_t>(CSIZE | PARENB | CSTOPB);
#ifdef CRTSCTS
    t.c_cflag &= ~static_cast<tcflag_t>(CRTSCTS);
#endif
    t.c_cflag |= static_cast<tcflag_t>(CS8 | CLOCAL | CREAD);
    t.c_iflag &= ~static_cast<tcflag_t>(IXON | IXOFF | IXANY | INPCK | ISTRIP);
    t.c_cc[VMIN] = 0;
    t.c_cc[VTIME] = 0;
    ::cfsetispeed(&t, B115200);
    ::cfsetospeed(&t, B115200);
}

bool isMcuTermios(const struct termios& t) {
    if (::cfgetispeed(&t) != B115200 || ::cfgetospeed(&t) != B115200) return false;
    if ((t.c_cflag & CSIZE) != CS8) return false;
    if (t.c_cflag & (PARENB | CSTOPB)) return false;
#ifdef CRTSCTS
    if (t.c_cflag & CRTSCTS) return false;
#endif
    if (!(t.c_cflag & CREAD) || !(t.c_cflag & CLOCAL)) return false;
    if (t.c_iflag & (IXON | IXOFF | ICRNL | INLCR | IGNCR | ISTRIP)) return false;
    if (t.c_oflag & OPOST) return false;
    if (t.c_lflag & (ICANON | ECHO | ISIG | IEXTEN)) return false;
    return t.c_cc[VMIN] == 0 && t.c_cc[VTIME] == 0;
}

SerialPort::SerialPort(std::string path, FrameFn onFrame, ErrorFn onError)
    : path_(std::move(path)), onFrame_(std::move(onFrame)), onError_(std::move(onError)) {}

SerialPort::~SerialPort() {
    stopReader();
    close();
}

bool SerialPort::open(std::string* error) {
    if (!stop_.valid()) {  // a reader without a stop fd could never be joined
        if (error) *error = "reader stop fd unavailable";
        return false;
    }
    if (fd_ >= 0) return true;
    int fd = ::open(path_.c_str(), O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) {
        if (error) *error = std::string("open: ") + std::strerror(errno);
        return false;
    }
    struct termios t {};
    if (::tcgetattr(fd, &t) != 0) {  // TCGETS
        if (error) *error = std::string("tcgetattr: ") + std::strerror(errno);
        ::close(fd);
        return false;
    }
    makeMcuTermios(t);
    if (::tcsetattr(fd, TCSANOW, &t) != 0) {  // TCSETS
        if (error) *error = std::string("tcsetattr: ") + std::strerror(errno);
        ::close(fd);
        return false;
    }
    ::tcflush(fd, TCIOFLUSH);  // TCFLSH: drop bytes from before the open
    std::lock_guard<std::mutex> lock(writeMu_);
    fd_ = fd;
    return true;
}

void SerialPort::close() {
    std::lock_guard<std::mutex> lock(writeMu_);
    if (fd_ >= 0) {
        ::close(fd_);
        fd_ = -1;
    }
}

bool SerialPort::writeAll(int fd, const uint8_t* data, size_t len) {
    using clock = std::chrono::steady_clock;
    const auto deadline = clock::now() + std::chrono::milliseconds(kSerialWriteBudgetMs);
    size_t off = 0;
    while (off < len) {
        ssize_t r = ::write(fd, data + off, len - off);
        if (r > 0) {
            off += static_cast<size_t>(r);
            continue;
        }
        if (r < 0 && errno == EINTR) continue;
        if (r < 0 && errno != EAGAIN && errno != EWOULDBLOCK) return false;
        const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - clock::now()).count();
        if (left <= 0) return false;
        struct pollfd p {};
        p.fd = fd;
        p.events = POLLOUT;
        if (::poll(&p, 1, static_cast<int>(left)) <= 0 && errno != EINTR) return false;
    }
    return true;
}

bool SerialPort::write(const fytmcu::EncodedFrame& frame) {
    const Bytes& wire = frame.wire();
    std::lock_guard<std::mutex> lock(writeMu_);
    if (fd_ < 0) return false;
    if (!writeAll(fd_, wire.data(), wire.size())) return false;
    bytesWritten_ += wire.size();
    return true;
}

void SerialPort::startReader(uint64_t generation) {
    stopReader();
    int fd;
    {
        std::lock_guard<std::mutex> lock(writeMu_);
        fd = fd_;
    }
    if (fd < 0 || !stop_.valid()) return;
    stop_.consume();
    reader_ = std::thread([this, fd, generation] { readerMain(fd, generation); });
}

void SerialPort::stopReader() {
    if (!reader_.joinable()) return;
    stop_.signal();
    reader_.join();
    stop_.consume();
}

void SerialPort::resetParser() {
    parser_.reset();
    std::lock_guard<std::mutex> lock(statsMu_);
    stats_ = parser_.stats();
}

fytmcu::ParserStats SerialPort::parserStats() const {
    std::lock_guard<std::mutex> lock(statsMu_);
    return stats_;
}

void SerialPort::readerMain(int fd, uint64_t generation) {
    uint8_t buf[1024];
    int zeroRun = 0;
    for (;;) {
        struct pollfd p[2] {};
        p[0].fd = fd;
        p[0].events = POLLIN;
        p[1].fd = stop_.pollFd();
        p[1].events = POLLIN;
        int r = ::poll(p, 2, -1);
        if (r < 0) {
            if (errno == EINTR) continue;
            onError_(generation, errno);
            return;
        }
        if (p[1].revents & POLLIN) return;  // stop request (reopen or shutdown)
        if (p[0].revents & (POLLERR | POLLNVAL)) {
            onError_(generation, EIO);
            return;
        }
        if (p[0].revents & (POLLIN | POLLHUP)) {
            ssize_t n = ::read(fd, buf, sizeof buf);
            if (n > 0) {
                zeroRun = 0;
                bytesRead_ += static_cast<uint64_t>(n);
                parser_.feed(buf, static_cast<size_t>(n), [&](const Bytes& data) { onFrame_(generation, data); });
                std::lock_guard<std::mutex> lock(statsMu_);
                stats_ = parser_.stats();
                continue;
            }
            if (n < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)) continue;
            if (n == 0 && !(p[0].revents & POLLHUP)) {
                // VMIN = VTIME = 0: n_tty returns 0 (not EAGAIN) when the data poll() saw is gone.
                // That is not a hang-up on a UART, so no reopen; back off briefly if it repeats so
                // a stuck POLLIN cannot spin this thread.
                ++zeroReads_;
                if (++zeroRun >= kZeroReadsBeforeBackoff) {
                    zeroRun = 0;
                    ::poll(nullptr, 0, 10);
                }
                continue;
            }
            onError_(generation, n < 0 ? errno : 0);  // 0 with POLLHUP = hang-up
            return;
        }
    }
}

}  // namespace fytmcud
