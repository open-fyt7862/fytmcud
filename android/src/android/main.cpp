// /vendor/bin/fytmcud: the native FYT 6315 MCU-link daemon (librehu-fyt-profile §7,
// init-selinux §3.3). Started by the board .rc `on init` right after `start vndservicemanager`.
//
// Order: wake lock -> /dev/ttyS2 -> heartbeat -> control/I-O threads (Daemon::start), then the
// binder service. Registration is retried every second on this thread if servicemanager refuses it;
// the heartbeat and the sleep answers never wait for it.
#include <android-base/logging.h>
#include <android/binder_ibinder_platform.h>
#include <android/binder_manager.h>
#include <android/binder_process.h>

#include <chrono>
#include <cstdlib>
#include <thread>
#include <unistd.h>

#include "AndroidAdapters.h"
#include "Daemon.h"
#include "FytMcuService.h"
#include "SerialPort.h"
#include "WrapperConfig.h"

using namespace fytmcud;

// Set by Android.bp per variant: 0 for `fytmcud` (fytmcud.rc, no bridge), 1 for `fytmcud_fmwl1`
// (fytmcud-fmwl1.rc, onrestart take + this release). Never defaulted here.
#ifndef FYTMCUD_RESTART_BRIDGE_RELEASE
#error "FYTMCUD_RESTART_BRIDGE_RELEASE must come from Android.bp (fytmcud or fytmcud_fmwl1)"
#endif
static constexpr bool kRestartBridgeReleaseEnabled = FYTMCUD_RESTART_BRIDGE_RELEASE != 0;

int main(int /*argc*/, char** argv) {
    android::base::InitLogging(argv, android::base::LogdLogger(android::base::MAIN));
    ABinderProcess_setThreadPoolMaxThreadCount(2);

    AndroidClock clock;
    LogcatLogger logger;
    AndroidProperties props;
    SystemSuspendBackend suspend;
    TimerFdTicker ticker;

    DaemonEnv env{
        clock,
        logger,
        props,
        suspend,
        ticker,
        [](std::function<void(uint64_t, const fytmcu::Bytes&)> onFrame, std::function<void(uint64_t, int)> onError)
            -> std::unique_ptr<Port> {
            return std::make_unique<PortAdapter>(
                std::make_unique<SerialPort>(kTtyPath, std::move(onFrame), std::move(onError)));
        },
        writeSysWakeUnlock,
        [] { ::sync(); },
        [] { std::abort(); },  // supervisor: init restarts us (restart_period 1, onrestart bridge)
        kTimingPath,
        kDataDir,
        kRestartBridgeReleaseEnabled,
        nullptr,
    };

    Daemon daemon(env);
    if (!daemon.start()) {
        LOG(FATAL) << "fytmcud: required eventfd/timerfd unavailable; aborting for init restart";
    }

    std::shared_ptr<FytMcuService> service = ndk::SharedRefBase::make<FytMcuService>(daemon.service(), daemon.clients());
    ndk::SpAIBinder binder = service->asBinder();
    AIBinder_setRequestingSid(binder.get(), true);  // CallerAuth needs the caller's SELinux context
    ABinderProcess_startThreadPool();

    for (int attempt = 1;; ++attempt) {
        binder_status_t st = AServiceManager_addService(binder.get(), kServiceInstance);
        if (st == STATUS_OK) {
            LOG(INFO) << "registered " << kServiceInstance;
            break;
        }
        if (attempt == 1 || attempt % 60 == 0)
            LOG(ERROR) << "addService(" << kServiceInstance << ") failed: " << st << "; retrying every 1 s";
        std::this_thread::sleep_for(std::chrono::seconds(1));
    }

    ABinderProcess_joinThreadPool();
    return 1;  // not reached; init restarts the service
}
