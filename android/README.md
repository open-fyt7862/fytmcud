# fytmcud: Android/vendor wrapper

Binder, threads, serial port, wake lock, properties, event log and policy around the portable core in
[`../src/`](../src/) (spec [`librehu-fyt-profile.md`](https://github.com/open-fyt7862/UIS7862_Headunit_Project/blob/main/kernel-5.15/specs/librehu-fyt-profile.md) §2-§7,
integration [`init-selinux.md`](https://github.com/open-fyt7862/UIS7862_Headunit_Project/blob/main/kernel-5.15/specs/init-selinux.md) §3.3, §4, §5). The core is not modified;
[`../Android.bp`](../Android.bp) declares it as `fytmcud_core`.

**Status:** host-tested only; never built in an Android tree or run on the unit. **Bench only**: every frame is
code-derived (G-MCU-1), every §5.4 timing value is `null` (G-MCU-2/3, FM-S1), so `vendor.fytmcu.validated=0`;
the default module has no restart bridge at all (no `onrestart` take, no release, no policy, FM-WL1); the CAN
allowlist is empty (CAN-1), so every `sendCanBoxPayload` returns `REFUSED`. The daemon logs all of this at start.

## Files

| Path | Content |
|---|---|
| `aidl/vendor/librehu/fytmcu/*.aidl` | Stable AIDL V1 of §7.3, `@VintfStability`. No raw-frame method; the only `byte[]` input is the CAN payload |
| `aidl_api/vendor.librehu.fytmcu/{1,current}/` | Frozen V1 snapshot and `.hash` (AOSP freeze rule, recomputed by the validator) |
| `src/WrapperConfig.h` | Canonical names, paths, limits, gate switches |
| `src/CallerAuth.*` | SID allowlist (FM-H5): `librehu_app` all methods; `hal_reversecam_default` `getPowerStatus` + power-only callbacks; `shell` `getPowerStatus` on `ro.debuggable=1` only; anything else or a malformed context → `EX_SECURITY` |
| `src/ServiceCore.*` | Binder-free method logic: authorise, validate, hand to the control thread, wait ≤ 1 s; a call the control thread has not started by then is cancelled (never runs late). A registration whose first status cannot be queued is undone and answered BUSY |
| `src/ClientRegistry.*` | `IFytMcuCallback` fan-out, ≤ 8 entries keyed by (binder, caller domain); access is fixed at creation, so one domain cannot up- or downgrade another's binder; 2 slots reserved for `hal_reversecam_default`; dead clients dropped; latches a `resumed` status that reached no full client |
| `src/ControlLoop.*` | Control thread: bounded task queue (1024), eventfd wake, heartbeat reopen request, link/wake-lock/machine deadlines, 3 s heartbeat supervisor; MONOTONIC iteration stamp. `ControlWatchdog` (run by the heartbeat thread): stamp > 5 s old → wake the loop; still stale on the next tick → abort for an init restart |
| `src/LinkManager.*` | Bounded `/dev/ttyS2` (re)open: stop reader → close → `onPortClosed` → open → `FrameParser::reset` → reader → `onPortOpened`; retries 100/200/400/800/1000 ms…, rate-limited logs |
| `src/SerialPort.*` | 115200 8N1 raw termios; only `tcgetattr`/`tcsetattr(TCSANOW)`/`tcflush` (= TCGETS/TCSETS/TCFLSH); one write mutex, 50 ms write budget; reader with a stop fd (refuses to open without one). Reopen only on a read error, `POLLERR`/`POLLNVAL`, or `read()==0` with `POLLHUP`; `read()==0` alone (normal for VMIN=VTIME=0) is ignored with a 10 ms back-off after 8 in a row |
| `src/SuspendWakeLock.*` | `fytmcud_acc` over a non-blocking ISystemSuspend backend; re-acquires on its own after a system_suspend death; `RestartBridge` releases `fytmcud_restart` once after `fytmcud_acc` is owned (disabled until FM-WL1) |
| `src/EventLog.*` | §7.4 `events.log`: lines stamped with `CLOCK_BOOTTIME`, queued in memory (≤ 64 KiB, oldest dropped and counted) and written by an I/O thread after `data_ready`; ring of `events.log` + `events.log.1`, each ≤ 64 KiB; `O_APPEND\|O_NOFOLLOW`, 0640. `TeeLogger` also sends every line to logcat |
| `src/Adapters.*` | `sys.boot_completed` platform; async `vendor.fytmcu.validated` writer (failures logged as `WRITE_FAIL`, retried after 1 s unless a newer value arrived); `vendor.fytmcu.data_ready` watcher (loads settings off the control thread); timing-file loader; wall clock (absent before 2024) |
| `src/Daemon.*` | Refuses to start (no thread started; `main` aborts) if the control eventfd, the reader stop fd or the heartbeat timerfd is missing. Then: config → `fytmcud_acc` → port → heartbeat thread → control/settings/property/data-ready/event-log threads; binder last |
| `src/android/` | Android only: `BnFytMcu` (`FytMcuService`, `static_assert`s AIDL == core values), libpower/liblog (main buffer)/property/timerfd (`CLOCK_BOOTTIME`, not `_ALARM`) adapters, `main.cpp` (`AIBinder_setRequestingSid`, `addService` retried every 1 s) |
| `fytmcud.rc` | Default variant: `service vendor.fytmcud`, `class early_hal`, `user system`, `group system wakelock`, `restart_period 1`, not critical, **no** `onrestart`/`capabilities`; `post-fs-data`: `mkdir` then `setprop vendor.fytmcu.data_ready 1` |
| `fytmcud-fmwl1.rc` | FM-WL1 variant: identical plus `capabilities BLOCK_SUSPEND` and `onrestart write /sys/power/wake_lock fytmcud_restart` |
| `vendor.librehu.fytmcu.xml` | Device manifest fragment, AIDL V1 `IFytMcu/default` |
| `etc/fyt-6315.json` | Timing file, all values `null` |
| `sepolicy/system_ext/public/` | `hal_attribute(fytmcu)`, `hal_fytmcu_service` |
| `sepolicy/system_ext/private/` | `userdebug_or_eng(hal_client_domain(shell, hal_fytmcu))` for the debug `getPowerStatus` |
| `sepolicy/vendor/` | `fyt_mcu`, `fyt_mcu_exec`, `fytmcu_device`, `vendor_fytmcu_data_file`, `vendor_fytmcu_prop`, contexts, ioctl allowlist `{ 0x5401 0x5402 0x540b }`, callbacks to `{ hal_fytmcu_client -shell }`, the §4.5 neverallows (data-file rule amended, below) |
| `sepolicy/fm-wl1/` | Bridge take (`vendor_init`: `sysfs_wake_lock` write + `block_suspend`) and release (`fyt_mcu`: same); only with `fytmcud_fmwl1` |
| `Android.bp`, `../Android.bp` | `vendor.librehu.fytmcu` (frozen V1, NDK + Java), `fytmcud_android_portable` and `fytmcud_core` (`vendor_available` + `host_supported`), `fytmcu-fyt-6315.json` (`vendor`), and the daemon in two variants over `fytmcud_daemon_defaults`: `fytmcud` (`fytmcud.rc`, release flag 0) and `fytmcud_fmwl1` (`stem: "fytmcud"`, `fytmcud-fmwl1.rc`, release flag 1, `overrides: ["fytmcud"]`, so an image never holds both); both files carry the `Android-Apache-2.0` package licence |

## Tests

```bash
tests/android/run_tests.sh                  # C++ (ASan+UBSan) + static validator
SANITIZE=thread tests/android/run_tests.sh  # TSan
```

Results on 2026-12-09 (macOS, Apple clang): 70 C++ tests / 3237 checks pass under ASan+UBSan and under TSan
(3 runs, `halt_on_error=1`, no reports); static validator 41 checks pass; the core suite (`tests/host`)
still passes 83/83. The C++ tests use fake clock, port, ISystemSuspend, properties and ticker, a real
pseudo-terminal for `SerialPort` (including hang-up), and real files for `events.log`. The validator checks the
AIDL surface against the spec and `Types.h`, source == `aidl_api/1` == `current`, the `.hash`, rc options and
ordering, the bounded-wait rule, VINTF, policy names/contexts/xperms/neverallows and their init/vendor_init
exceptions, the shell rule, the FM-WL1 split (default rc has no bridge; gated rc = default + exactly the two bridge lines;
variants pair rc and release flag, share one stem and are mutually exclusive via `overrides`; the release switch
is set only on the two binaries), gate switches, both `Android.bp` files (sources, licence,
partition flags, same sources as CMake), and that no wrapper source builds wire bytes or names a forbidden
method.

`src/android/*` is not compiled on the host (needs NDK/AOSP headers). There is no `cc_test_host`: the test
sources live in `tests/host/`, outside these module directories.

## Integration items (not in this directory; not done here)

1. **Spec:** `init-selinux.md` §4.5 must change `neverallow { domain -fyt_mcu } vendor_fytmcu_data_file:file …`
   to `{ domain -fyt_mcu -init -vendor_init }`: AOSP `init.te`/`vendor_init.te` grant create/write/unlink on every
   non-core `file_type`, so the spec form does not compile. The validator accepts either spec form until then.
2. **Board `.rc`:** `start vendor.fytmcud` right after `start vndservicemanager` `on init`.
3. **Device policy and manifests:** `sepolicy/vendor` → `BOARD_VENDOR_SEPOLICY_DIRS`; `sepolicy/system_ext/public`
   → `SYSTEM_EXT_PUBLIC_SEPOLICY_DIRS`; `sepolicy/system_ext/private` → `SYSTEM_EXT_PRIVATE_SEPOLICY_DIRS` (new
   relative to spec §8); `vendor.librehu.fytmcu` `optional="true"` in the device framework compatibility matrix;
   `fytmcud` in `PRODUCT_PACKAGES`; ueventd `/dev/ttyS2 0660 system system`.
4. **Client policy:** `hal_client_domain(librehu_app, hal_fytmcu)` belongs to `android/librehu/` system_ext
   private; `hal_client_domain(hal_reversecam_default, hal_fytmcu)` to the reverse HAL.
5. **FM-WL1 enable (all together, product side):** `fytmcud_fmwl1` instead of `fytmcud` in `PRODUCT_PACKAGES`
   (this brings the take, the release and `BLOCK_SUSPEND`), `sepolicy/fm-wl1/` in `BOARD_VENDOR_SEPOLICY_DIRS`,
   `CONFIG_PM_WAKELOCKS=y`. Soong cannot tie the policy directory to the module, so the product makefile must
   select both or neither. The default `fytmcud` has no `onrestart` write, so it causes no denial (AN-2) and
   cannot leak a bridge; its restart gap is uncovered (bench only).

## Open points to verify on the Android tree

- First `m fytmcud`: the hand-written `aidl_api` dump and `.hash`; `vendor_available` + `host_supported` on both
  static libraries; `android.system.suspend-V1-ndk` version; the `Android-Apache-2.0` licence module.
- `binder_call(hal_fytmcu_server, { hal_fytmcu_client -shell })` into `librehu_app` against the Treble neverallows.
- SE-FM1 (`sys.boot_completed` is `boot_status_prop`); `restart_period 1` accepted by the pinned init (older
  inits required ≥ 5 s); `vendor_configs_file` read; no AVC denials from the `on init` start.
- Not implemented: FM-H3 capture replay, FM-S1/FM-S2 (device gates).
- Spec-level (§5.5/§5.6): after a crash with the MCU asleep, `acc=UNKNOWN` holds `fytmcud_acc` until the MCU
  speaks; a timeout for `UNKNOWN` needs a spec decision, so the wrapper does not add one.

## Decisions to review

- `onPortClosed()` runs before the reopen attempt (the core README lists it after), so a failed reopen
  reports `linkUp=false`.
- Binder calls answer `EX_ILLEGAL_STATE` when the control thread does not take them within 1 s;
  `setClockFormat24h`/`setMasterMute` are `void` in V1, so `NOT_LINKED` from the core is not reported.
- A `resumed` status that only a power-only client saw is re-delivered to the next LibreHU-service registration.
- The same binder registered by two domains gets two entries, each with its own domain's access.
- `events.log` is not fsynced per line; the core's `sync()` at the step-3 answer flushes it. Lines logged before
  `data_ready` wait in memory (≤ 64 KiB).
- Control-thread watchdog threshold 5 s (the loop wakes at least once per second).
