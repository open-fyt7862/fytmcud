// Canonical names, paths and switches of the Android wrapper around the fytmcud core.
//
// Every name here is the canonical one of kernel-5.15/specs/init-selinux.md §3.3 / §4 and
// librehu-fyt-profile.md §3, §5.5, §5.6, §7. The static validator
// (tests/android/check_android_wrapper.py) cross-checks them against the .rc,
// sepolicy, VINTF and AIDL files, so a rename in one place fails the host tests.
#pragma once

#include <cstdint>

namespace fytmcud {

// Binder / VINTF.
inline constexpr const char* kServiceInstance = "vendor.librehu.fytmcu.IFytMcu/default";
inline constexpr const char* kSystemSuspendInstance = "android.system.suspend.ISystemSuspend/default";

// Files.
inline constexpr const char* kTtyPath = "/dev/ttyS2";
inline constexpr const char* kTimingPath = "/vendor/etc/fytmcu/fyt-6315.json";
inline constexpr const char* kDataDir = "/data/vendor/fytmcu";
inline constexpr const char* kSysWakeUnlock = "/sys/power/wake_unlock";

// Properties.
inline constexpr const char* kPropValidated = "vendor.fytmcu.validated";
inline constexpr const char* kPropDataReady = "vendor.fytmcu.data_ready";
inline constexpr const char* kPropBootCompleted = "sys.boot_completed";  // gate SE-FM1: boot_status_prop
inline constexpr const char* kPropDebuggable = "ro.debuggable";

// Wake locks (§5.5, §5.6).
inline constexpr const char* kAccWakeLock = "fytmcud_acc";
inline constexpr const char* kRestartBridgeWakeLock = "fytmcud_restart";

// Caller SELinux domains (§3).
inline constexpr const char* kDomainLibreHu = "librehu_app";
inline constexpr const char* kDomainReverseCam = "hal_reversecam_default";
inline constexpr const char* kDomainShell = "shell";

// Limits.
inline constexpr int64_t kBinderCallTimeoutMs = 1000;  // binder thread waits this long for the control thread
inline constexpr size_t kControlQueueLimit = 1024;     // tasks (frames + commands) queued to the control thread
inline constexpr size_t kMaxClients = 8;               // registered IFytMcuCallback binders
inline constexpr size_t kReverseCamReservedSlots = 2;  // of kMaxClients, only for hal_reversecam_default
inline constexpr int64_t kControlStallAbortMs = 5000;  // heartbeat thread: control thread silent this long (MONOTONIC)
inline constexpr int64_t kPropertyRetryMs = 1000;      // failed vendor.fytmcu.* write retried after this

// /data/vendor/fytmcu/events.log (spec §7.4): ring of 2 x 64 KiB (events.log + events.log.1).
inline constexpr const char* kEventLogName = "events.log";
inline constexpr size_t kEventLogFileBytes = 64 * 1024;
inline constexpr size_t kEventLogPendingBytes = 64 * 1024;  // in memory before data_ready or while I/O lags
inline constexpr size_t kEventLogMaxLine = 480;
inline constexpr size_t kMaxCanPayload = 511;          // E3 + payload must fit n <= 512
inline constexpr int64_t kReopenFirstRetryMs = 100;    // port reopen backoff: 0, 100, 200, 400, 800, 1000, 1000 ...
inline constexpr int64_t kReopenMaxRetryMs = 1000;
inline constexpr int64_t kReopenFailLogIntervalMs = 10000;
inline constexpr int64_t kControlMaxSleepMs = 1000;    // control thread wakes at least once per second (supervisor)
inline constexpr int64_t kSerialWriteBudgetMs = 50;    // longest a write() may wait for POLLOUT

// Gate FM-WL1 (§5.6): the restart bridge (take in the .rc, release by the daemon) exists only in
// the `fytmcud_fmwl1` variant (fytmcud-fmwl1.rc, -DFYTMCUD_RESTART_BRIDGE_RELEASE=1, sepolicy/fm-wl1/).
// The switch is read only by src/android/main.cpp, so no shared translation unit depends on it.

// G-MCU-1…3 (librehu-fyt-profile §1 rule 4): nothing here is car-ready. The daemon logs this at start.
inline constexpr bool kBenchOnly = true;

}  // namespace fytmcud
