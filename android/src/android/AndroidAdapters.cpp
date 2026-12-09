#include "AndroidAdapters.h"

#include <aidl/android/system/suspend/ISystemSuspend.h>
#include <aidl/android/system/suspend/IWakeLock.h>
#include <aidl/android/system/suspend/WakeLockType.h>
#include <android-base/logging.h>
#include <android-base/properties.h>
#include <android/binder_manager.h>

#include <cerrno>
#include <chrono>
#include <ctime>
#include <fcntl.h>
#include <poll.h>
#include <sys/timerfd.h>
#include <unistd.h>

#include "WrapperConfig.h"

namespace fytmcud {

namespace suspend = aidl::android::system::suspend;
using fytmcu::LogCode;

namespace {

int64_t clockMs(clockid_t id) {
    struct timespec ts {};
    ::clock_gettime(id, &ts);
    return static_cast<int64_t>(ts.tv_sec) * 1000 + ts.tv_nsec / 1000000;
}

}  // namespace

int64_t AndroidClock::boottimeMs() const { return clockMs(CLOCK_BOOTTIME); }
int64_t AndroidClock::monotonicMs() const { return clockMs(CLOCK_MONOTONIC); }
std::optional<fytmcu::WallTime> AndroidClock::wallTime() const { return wallTimeFromEpoch(::time(nullptr)); }

void LogcatLogger::log(LogCode code, std::string_view text) {
    switch (code) {
        case LogCode::UNVALIDATED:
        case LogCode::REFUSED:
        case LogCode::WRITE_FAIL:
        case LogCode::LATE:
        case LogCode::FACTORY_RESET_IGNORED:
            LOG(WARNING) << fytmcu::logCodeName(code) << " " << text;
            break;
        default:
            LOG(INFO) << fytmcu::logCodeName(code) << " " << text;
            break;
    }
}

std::string AndroidProperties::get(const std::string& name, const std::string& fallback) const {
    return android::base::GetProperty(name, fallback);
}

bool AndroidProperties::set(const std::string& name, const std::string& value) {
    return android::base::SetProperty(name, value);
}

bool AndroidProperties::waitFor(const std::string& name, const std::string& value, int64_t timeoutMs) {
    return android::base::WaitForProperty(name, value, std::chrono::milliseconds(timeoutMs));
}

// ---- ISystemSuspend --------------------------------------------------------------------------

namespace {

struct DeathState {
    std::function<void()> onDeath;
};

void onSuspendDied(void* cookie) {
    auto* d = static_cast<DeathState*>(cookie);
    if (d->onDeath) d->onDeath();
}

void onSuspendUnlinked(void* cookie) { delete static_cast<DeathState*>(cookie); }

class SuspendLockHandle : public SuspendHandle {
  public:
    SuspendLockHandle(ndk::SpAIBinder service, std::shared_ptr<suspend::IWakeLock> lock,
                      ndk::ScopedAIBinder_DeathRecipient recipient, DeathState* cookie)
        : service_(std::move(service)), lock_(std::move(lock)), recipient_(std::move(recipient)), cookie_(cookie) {}
    ~SuspendLockHandle() override {
        if (cookie_) AIBinder_unlinkToDeath(service_.get(), recipient_.get(), cookie_);  // onUnlinked frees it
    }
    void release() override {
        if (lock_) lock_->release();
        lock_.reset();
    }

  private:
    ndk::SpAIBinder service_;
    std::shared_ptr<suspend::IWakeLock> lock_;
    ndk::ScopedAIBinder_DeathRecipient recipient_;
    DeathState* cookie_;
};

}  // namespace

std::unique_ptr<SuspendHandle> SystemSuspendBackend::acquire(const std::string& name,
                                                             std::function<void()> onServiceDeath) {
    ndk::SpAIBinder binder(AServiceManager_checkService(kSystemSuspendInstance));
    if (binder.get() == nullptr) return nullptr;
    std::shared_ptr<suspend::ISystemSuspend> service = suspend::ISystemSuspend::fromBinder(binder);
    if (!service) return nullptr;
    std::shared_ptr<suspend::IWakeLock> lock;
    if (!service->acquireWakeLock(suspend::WakeLockType::PARTIAL, name, &lock).isOk() || !lock) return nullptr;

    ndk::ScopedAIBinder_DeathRecipient recipient(AIBinder_DeathRecipient_new(onSuspendDied));
    AIBinder_DeathRecipient_setOnUnlinked(recipient.get(), onSuspendUnlinked);
    auto* cookie = new DeathState{std::move(onServiceDeath)};
    if (AIBinder_linkToDeath(binder.get(), recipient.get(), cookie) != STATUS_OK) {
        // system_suspend died between acquire and link: the lock it granted is gone with it.
        delete cookie;
        return nullptr;
    }
    return std::make_unique<SuspendLockHandle>(std::move(binder), std::move(lock), std::move(recipient), cookie);
}

// ---- heartbeat timer -------------------------------------------------------------------------

TimerFdTicker::TimerFdTicker() { tfd_ = ::timerfd_create(CLOCK_BOOTTIME, TFD_CLOEXEC); }

TimerFdTicker::~TimerFdTicker() {
    if (tfd_ >= 0) ::close(tfd_);
}

bool TimerFdTicker::waitUntil(int64_t deadlineMs) {
    if (tfd_ < 0) return false;
    if (deadlineMs < 1) deadlineMs = 1;  // it_value 0 would disarm the timer
    struct itimerspec spec {};
    spec.it_value.tv_sec = static_cast<time_t>(deadlineMs / 1000);
    spec.it_value.tv_nsec = static_cast<long>((deadlineMs % 1000) * 1000000);
    if (::timerfd_settime(tfd_, TFD_TIMER_ABSTIME, &spec, nullptr) != 0) return false;
    for (;;) {
        struct pollfd p[2] {};
        p[0].fd = tfd_;
        p[0].events = POLLIN;
        p[1].fd = stop_.pollFd();
        p[1].events = POLLIN;
        int r = ::poll(p, 2, -1);
        if (r < 0 && errno == EINTR) continue;
        if (r < 0) return false;
        if (p[1].revents & POLLIN) return false;
        if (p[0].revents & POLLIN) {
            uint64_t expirations;
            (void)::read(tfd_, &expirations, sizeof expirations);
            return true;
        }
    }
}

void TimerFdTicker::stop() { stop_.signal(); }

int writeSysWakeUnlock(const std::string& name) {
    int fd = ::open(kSysWakeUnlock, O_WRONLY | O_CLOEXEC);
    if (fd < 0) return errno;
    ssize_t r = ::write(fd, name.data(), name.size());
    int err = r == static_cast<ssize_t>(name.size()) ? 0 : (r < 0 ? errno : EIO);
    ::close(fd);
    return err;
}

}  // namespace fytmcud
