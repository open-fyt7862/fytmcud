#include "WakeFd.h"

#include <cerrno>
#include <climits>
#include <fcntl.h>
#include <poll.h>
#include <unistd.h>

#if defined(__linux__)
#include <sys/eventfd.h>
#endif

namespace fytmcud {

WakeFd::WakeFd() {
#if defined(__linux__)
    readFd_ = writeFd_ = ::eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
#else
    int fds[2];
    if (::pipe(fds) == 0) {
        for (int fd : fds) {
            ::fcntl(fd, F_SETFL, ::fcntl(fd, F_GETFL) | O_NONBLOCK);
            ::fcntl(fd, F_SETFD, FD_CLOEXEC);
        }
        readFd_ = fds[0];
        writeFd_ = fds[1];
    }
#endif
}

WakeFd::~WakeFd() {
    if (readFd_ >= 0) ::close(readFd_);
    if (writeFd_ >= 0 && writeFd_ != readFd_) ::close(writeFd_);
}

void WakeFd::signal() {
    if (writeFd_ < 0) return;
#if defined(__linux__)
    uint64_t one = 1;
    ssize_t r;
    do {
        r = ::write(writeFd_, &one, sizeof one);
    } while (r < 0 && errno == EINTR);
#else
    char c = 1;
    ssize_t r;
    do {
        r = ::write(writeFd_, &c, 1);
    } while (r < 0 && errno == EINTR);  // EAGAIN: the pipe is already full, i.e. already signalled
#endif
    (void)r;
}

void WakeFd::consume() {
    if (readFd_ < 0) return;
    uint8_t buf[64];
    for (;;) {
        ssize_t r = ::read(readFd_, buf, sizeof buf);
        if (r > 0) {
#if defined(__linux__)
            return;  // one read resets an eventfd counter
#else
            continue;
#endif
        }
        if (r < 0 && errno == EINTR) continue;
        return;
    }
}

bool WakeFd::wait(int64_t timeoutMs) {
    if (readFd_ < 0) {
        // Never spin: an invalid fd still waits out the timeout (Daemon::start refuses to run with
        // an invalid WakeFd; this is only the belt to that brace).
        ::poll(nullptr, 0, timeoutMs < 0 ? 1000 : static_cast<int>(timeoutMs > INT_MAX ? INT_MAX : timeoutMs));
        return false;
    }
    struct pollfd p {};
    p.fd = readFd_;
    p.events = POLLIN;
    int t = timeoutMs < 0 ? -1 : (timeoutMs > INT_MAX ? INT_MAX : static_cast<int>(timeoutMs));
    int r;
    do {
        r = ::poll(&p, 1, t);
    } while (r < 0 && errno == EINTR);
    if (r > 0 && (p.revents & POLLIN)) {
        consume();
        return true;
    }
    return false;
}

}  // namespace fytmcud
