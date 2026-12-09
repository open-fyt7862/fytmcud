# fytmcud

Native daemon that owns the MCU serial link on FYT 6315 (UIS7862) Android head units: heartbeat, ignition and
sleep handshake, keys, and an allowlist of outbound commands. LibreHU-service and the other vendor services talk to
it over the `vendor.librehu.fytmcu` AIDL interface instead of opening the MCU port themselves.

Part of [open-fyt7862](https://github.com/open-fyt7862); developed in
[UIS7862_Headunit_Project](https://github.com/open-fyt7862/UIS7862_Headunit_Project), which holds the specs referred
to below as "spec" (`kernel-5.15/specs/`). Community project, not affiliated with FYT. Apache-2.0 (see `LICENSE`).

**Provenance:** the MCU frame values were learned by analysing the stock firmware and are described here as
protocol facts. This repository contains no FYT code, decompiler output or FYT binaries.

| Folder | Content |
|---|---|
| `src/` | Portable C++17 core (this page) |
| `android/` | Android vendor wrapper: AIDL service, serial port, wake lock, event log ([`android/README.md`](android/README.md)) |
| `tests/host/` | Core host tests (ASan/UBSan/TSan) |
| `tests/android/` | Wrapper host tests and the static validator. The validator's three spec cross-checks need the parent project's specs: set `FYTMCUD_SPECS_DIR`, or use this repo as the parent's `external/fytmcud` submodule; otherwise they are skipped |

## Supported targets

One `main` branch serves every target. `src/` is the same everywhere; each Android generation gets its own wrapper
directory, chosen by that tree's build. The kernel only has to provide the MCU serial port.

| Target | Android | Kernel | Wrapper | Status |
|---|---|---|---|---|
| FYT 6315, LineageOS 22.2 and later | 15+ | Unisoc 5.15 | `android/` (stable AIDL, `android.system.suspend`) | Host-tested; not built in AOSP or run on a unit yet |
| FYT 6315, LineageOS 17.1 | 10 | FYT stock 4.14.133 | `android10/` (planned) | Not started: Android 10 has neither stable AIDL nor the suspend AIDL |
| Host (Linux, macOS) | — | — | none (core only) | 83 core tests and 70 wrapper tests pass |

A target is removed from this table when it is no longer built; its wrapper is deleted with it.

## Portable core

Host-testable C++17 core of the native FYT 6315 MCU-link daemon specified in
[`librehu-fyt-profile.md`](https://github.com/open-fyt7862/UIS7862_Headunit_Project/blob/main/kernel-5.15/specs/librehu-fyt-profile.md) (rev. 2). Nothing here talks to
Android, binder, SELinux or a real serial port yet. All time, I/O, wake-lock and `sync()` access is injected, so
the rules below run under deterministic host tests in
[`tests/host/`](tests/host/).

**Status:** code-derived and host-tested only. Every frame comes from analysis of the stock firmware and is not yet confirmed by serial captures, and the
profile stays unusable on a build without `com.syu.ms` until G-MCU-1…3 pass (spec §1 rule 4).

## What is implemented

| File | Spec | Content |
|---|---|---|
| `src/Types.h` | §7.3 | `Acc`, `McuEventType`, `McuEvent`, `PowerStatus`, `Result`, with the frozen AIDL values; `SOURCE_*` of §6.2; log codes |
| `src/Interfaces.h` | §5, §7.2 | `Clock`, `FrameWriter`, `WakeLock`, `Platform` (`sync`, `sys.boot_completed`), `Logger`, `StatusListener`, `SettingsSink` |
| `src/Fyt6315Protocol.{h,cpp}` | §4.1, §4.3 | Streaming parser: resync on `88 55`, 16-bit length, `n ≤ 512`, XOR checksum, bounded buffer, counters. Behaves like `mcu-protocol/tools/fytmcu.py`. Typed decoder for the §4.3 table; `0D …` is ignored; everything else becomes `RAW`. No public framing function |
| `src/Encoder.{h,cpp}` | §4.2 | The complete outbound allowlist. Wire framing is private to `Encoder.cpp`; `EncodedFrame` can only be built by `Encoder`, and `FrameWriter` only takes `EncodedFrame`, so there is no raw-send path. `isAllowedOutboundData()` re-checks every frame against the exact §4.2 shapes. `time()` refuses days that do not exist |
| `src/CanAllowlist.h` | §4.2, gate CAN-1 | **Empty.** Every `sendCanBoxPayload` is refused until the table is generated from `CAN-XP-TOYOTA.md` and LH-H5 passes |
| `src/Heartbeat.{h,cpp}` | §5.2 | `01 AA 55` every 1000 ms of `CLOCK_BOOTTIME` on a fixed grid (no drift; re-phases after a long gap), gated by the atomic `txEnabled`, retry on the next tick. After 3 consecutive failures it only raises an atomic reopen request and wakes the control thread, which reopens. Liveness is stamped in `CLOCK_MONOTONIC`, so `HeartbeatSupervisor` (abort after 3 s without a tick) never fires because of a suspend |
| `src/PowerMachine.{h,cpp}` | §5.1, §5.3, §5.5, §7.3 | State machine `LINK_CLOSED → AWAKE → OFF_DELAY → UNPOWERED → SLEEP_HANDSHAKE → SLEEPING`, the `01 AA 60/5F/61/62` answers, `sync()`, the stock `X3` silence rule, ACC wake lock (100 ms retry), `prepTimeoutMs`, resume detection (`BOOTTIME − MONOTONIC` jump > 1 s), `LATE` check against `prepBudgetMs × 0.7`, minute-change `0D` frames, and the typed `IFytMcu` commands |
| `src/Config.{h,cpp}` | §5.4, §7.4 | Strict flat-JSON parser (≤ 4 KiB, ints/bools/null only); timing-file parse and validation (`validated` = every gate value present, `restartGapMs + 1000 < heartbeatSilenceMs / 2`, prep time left after `offDelayMs`); settings parse with clamping; crash-safe `SettingsStore` (stale tmp removed, tmp created `O_EXCL\|O_NOFOLLOW`, `fsync`, `rename`, directory `fsync` checked; load refuses symlinks; errors carry the failing step's `errno`; corrupt → defaults) |
| `src/SettingsQueue.{h,cpp}` | §7.4 | `LatestSettingsQueue`: the non-blocking `SettingsSink`. `persist()` copies the latest value under a short mutex; an I/O thread writes it (coalesced, failed writes retried, pending value flushed on stop) |

Not implemented on purpose: the AIDL and binder service, `CallerAuth` (SID policy, FM-H5), `WakeLock` over
`ISystemSuspend`, the serial port, `main.cpp`, `.rc`, VINTF, sepolicy, the events ring log, and the E7 volume
report (disabled by the spec).

## Threads

| Thread | May call | Shared state |
|---|---|---|
| heartbeat | `Heartbeat::start/onTimer`, `PowerMachine::txEnabled()`, `FrameWriter::write`, `Logger::log` | reads the atomic tx gate; writes the atomic liveness stamp and reopen flag |
| control | every other `PowerMachine` method, `Heartbeat::takeReopenRequest/lastTickMonoMs`, `HeartbeatSupervisor`, `WakeLock`, `Platform`, `StatusListener`, `SettingsSink::persist` | stores the tx gate at every change of link state or the X3 flag |
| reader | `FrameParser::feed`, then queues frames to the control thread | parser state is reader-only; the control thread resets it only while the reader is stopped for a reopen |
| settings I/O | `LatestSettingsQueue::run` → `SettingsStore::save` | the queue's mutex |

`FrameWriter` serialises heartbeat and control writes with one mutex. `Logger` and `persist()` must not block on
storage. Reopen sequence on the control thread: `takeReopenRequest()`, stop the reader, reopen `/dev/ttyS2`,
`FrameParser::reset()`, `onPortClosed()`, `onPortOpened()`. A reopen never ends the silence after a sleep answer.
At `vendor.fytmcu.data_ready` the control thread calls `onDataReady(store.load().settings, queue)`: a value a
client set before `/data` was ready wins and is persisted; otherwise the file is adopted.

## Timing file schema

Proposed for `/vendor/etc/fytmcu/fyt-6315.json`. Every key is required, `null` means "not measured", and unknown
keys make the whole file invalid (the daemon then runs unvalidated):

```json
{"version": 1, "prepBudgetMs": null, "cutAfterAccOffMs": null, "readyDeadlineMs": null,
 "heartbeatSilenceMs": null, "restartGapMs": null}
```

`/data/vendor/fytmcu/settings.json` is `{"offDelayMs": 3000, "clock24h": true}`.

## Decisions taken where the spec leaves room (review these)

1. **ACC UNKNOWN → ON in `AWAKE` sends no `01 AA 60`.** This follows the §5.1 table. Stock also sends `60` on
   the startup ACC broadcast (PROTOCOL.md §5 step 4), so G-MCU-1 may show that we should too.
2. **ACC on during `OFF_DELAY` sends no `01 AA 60`**, per the §5.1 row "nothing was switched off". The §4.2 row
   ("after ACC on that follows … ACC off") can be read either way.
3. The step-1 repeat counter is reset only by `01 00 88` (stock). After a wake, a new step-1 sequence is answered
   at once if the counter is already at 5 or more.
4. `SleepStep(3)` with boot completed stops all sending in any state, including ACC on (mirrors stock).
5. Commands while not linked or while silent after sleep return `NOT_LINKED` and send nothing.
   `setClockFormat24h` is still persisted and goes out at the next link open.
6. `01 00 1B` (source none) is not encodable until G-MCU-1 shows that stock sends it at power-down.
7. `FYT_KEY` carries `a` = frame-prefix group (`key_group::*`) and `b` = raw code. Keycode mapping stays in
   LibreHU-service. These group constants are a proposal and are not part of the frozen AIDL yet.
8. Received `01 00 21 40` (stock factory reset) is logged as `FACTORY_RESET_IGNORED` and forwarded as `RAW`.
9. A sleep handshake while not powered down (ACC on, or ACC UNKNOWN after a `fytmcud` restart) is answered as on
   stock but keeps the wake lock; it logs an `UNVALIDATED … (G-MCU-2)` line. Whether the MCU re-announces ACC
   decides the real fix.
10. Frame lengths are prefix-matched, as on stock (`01 00 00 31 FF` is ACC on). Exact-length
    checks wait for G-MCU-1 captures.
11. `setOffDelayMs` during a running `OFF_DELAY` applies to the next ACC off.
12. `PowerStatus.resumed` stays set until a listener has received it.
13. Wake-lock acquire failures are logged on the first failure and then at most every 10 s; the success line
    gives the failure count.

Items 1-4, 9 and 10 and every §5.4 timing value are **unvalidated**: host tests named `unvalidated_*` pin the
current behaviour so a change is deliberate, and `validated` stays false until G-MCU-1…3 and FM-S1 supply values.

## Mapping to the future Android files (spec §8)

| Future file | Built from | Owner / note |
|---|---|---|
| `aidl/vendor/librehu/fytmcu/*.aidl` (frozen V1) | `Types.h` mirrors its enums and parcelables | spec §7.3; a freeze needs API review |
| `Android.bp` (`cc_library_static fytmcud_core`, `cc_binary fytmcud`, `cc_test_host`) | the six `src/*.cpp` files | builds the same sources; host tests become `cc_test_host` |
| `FytMcuService.{h,cpp}` (`BnFytMcu`) | thin adapter over `PowerMachine`'s command methods; queues calls to the control thread | binder layer |
| `CallerAuth.{h,cpp}` | — | **policy-owned** (SIDs `librehu_app`, `hal_reversecam_default`, `shell` from §3); not written here |
| `WakeLock` (libpower `ISystemSuspend`) | implements `fytmcu::WakeLock` | FM-WL1 decides the restart bridge |
| `SerialPort` (`/dev/ttyS2`, 115200 8N1 raw, one write mutex) | implements `FrameWriter`; the reader thread feeds `FrameParser` | §7.2 |
| `main.cpp` | threads: heartbeat (`timerfd` `CLOCK_BOOTTIME` → `Heartbeat::onTimer(boot, mono)`), reader, control (`PowerMachine::poll` at `nextDeadlineMs()`, eventfd for reopen requests, supervisor check on `CLOCK_MONOTONIC`), settings I/O (`LatestSettingsQueue::run`), binder pool | §7.2 |
| `EventLog` (2 × 64 KiB ring, `/data/vendor/fytmcu/events.log`) | implements `Logger` | §7.4 |
| `fytmcud.rc`, `vendor.librehu.fytmcu.xml`, `sepolicy/{vendor,system_ext/public}` | — | **policy-owned** (init-selinux.md, android-vendor.md); not written here |

## Tests

```bash
tests/host/run_tests.sh          # clang++/g++ with ASan+UBSan, no CMake needed
SANITIZE=thread tests/host/run_tests.sh   # TSan; the thread_* tests matter here
cmake -S tests/host -B /tmp/fytmcud-cmake && cmake --build /tmp/fytmcud-cmake \
  && ctest --test-dir /tmp/fytmcud-cmake --output-on-failure
```

CMake uses `-DFYTMCUD_SANITIZE=address|thread|none` and the same warning set (`FYTMCUD_WARNINGS`) for the core and
the tests.

Still to do: FM-H3 replay of real G-MCU-1/2 captures (none exist yet; the tests use synthetic sequences), FM-H4 on
the real daemon threads with timerfd (the host `thread_*` tests cover the core's sharing rules only), FM-H5
(`CallerAuth`), and LH-H5 (CAN table).
