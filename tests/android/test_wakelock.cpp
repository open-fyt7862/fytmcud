// ISystemSuspend adapter (spec §5.5) and the restart bridge hook (§5.6, gate FM-WL1).
#include <cerrno>
#include <string>
#include <vector>

#include "Fakes.h"
#include "SuspendWakeLock.h"
#include "TestMain.h"
#include "WrapperConfig.h"

using fytmcud::RestartBridge;
using fytmcud::SuspendWakeLock;

namespace {

struct Rig {
    fake::Logger log;
    fake::SuspendBackend backend;
    std::vector<std::string> unlocks;
    int unlockErr = 0;
    bool releaseEnabled;
    RestartBridge bridge;
    int wakes = 0;
    SuspendWakeLock wl;
    explicit Rig(bool enabled = false)
        : releaseEnabled(enabled),
          bridge(
              [this](const std::string& n) {
                  unlocks.push_back(n);
                  return unlockErr;
              },
              log, enabled),
          wl(backend, fytmcud::kAccWakeLock, bridge, log, [this] { ++wakes; }) {}
};

}  // namespace

TEST(wakelock_acquire_uses_canonical_name_and_fails_softly_before_system_suspend) {
    Rig r;
    r.backend.available = false;
    CHECK(!r.wl.acquire());  // the core retries every 100 ms
    CHECK(r.wl.wanted());
    CHECK(!r.wl.held());
    CHECK(!r.bridge.done());  // the bridge waits until fytmcud_acc is really owned
    r.backend.available = true;
    CHECK(r.wl.acquire());
    CHECK_EQ(r.backend.lastName, std::string("fytmcud_acc"));
    CHECK(r.wl.held());
    CHECK(r.wl.acquire());  // idempotent
    CHECK_EQ(r.backend.acquires.load(), 1);
    r.wl.release();
    CHECK_EQ(r.backend.releases.load(), 1);
    CHECK(!r.wl.held());
}

TEST(wakelock_system_suspend_death_reacquires_on_its_own) {
    Rig r;
    CHECK(r.wl.acquire());
    r.backend.available = false;
    r.backend.killService();
    CHECK_EQ(r.wakes, 1);  // the control thread is woken
    r.wl.poll(1000);
    CHECK(!r.wl.held());
    CHECK_EQ(r.wl.serviceDeaths(), 1u);
    CHECK(r.wl.nextDeadlineMs().has_value());
    CHECK_EQ(*r.wl.nextDeadlineMs(), 1100);  // first retry failed at 1000
    r.wl.poll(1050);                          // before the deadline: no attempt
    const int attempts = r.backend.attempts.load();
    r.backend.available = true;
    r.wl.poll(1100);
    CHECK_EQ(r.backend.attempts.load(), attempts + 1);
    CHECK(r.wl.held());
    CHECK(!r.wl.nextDeadlineMs().has_value());
    CHECK(r.log.contains("re-acquired"));
}

TEST(wakelock_stale_death_of_an_old_handle_is_ignored) {
    Rig r;
    CHECK(r.wl.acquire());
    r.wl.release();
    CHECK(r.wl.acquire());     // second handle
    r.backend.killService(0);  // late notification for the first one
    r.wl.poll(0);
    CHECK(r.wl.held());
    CHECK_EQ(r.wl.serviceDeaths(), 0u);
}

TEST(wakelock_death_while_not_wanted_does_not_reacquire) {
    Rig r;
    CHECK(r.wl.acquire());
    r.wl.release();
    r.backend.killService();
    r.wl.poll(0);
    CHECK(!r.wl.held());
    CHECK(!r.wl.nextDeadlineMs().has_value());
}

TEST(bridge_release_disabled_until_fm_wl1) {
    Rig r(false);
    CHECK(r.wl.acquire());
    CHECK(r.bridge.done());
    CHECK(!r.bridge.released());
    CHECK(r.unlocks.empty());
    CHECK(r.log.contains("fytmcud_restart bridge not in this build"));
}

TEST(bridge_release_after_acc_lock_once_when_enabled) {
    Rig r(true);
    r.backend.available = false;
    CHECK(!r.wl.acquire());
    CHECK(r.unlocks.empty());  // never before fytmcud_acc is owned
    r.backend.available = true;
    CHECK(r.wl.acquire());
    CHECK_EQ(r.unlocks.size(), 1u);
    CHECK_EQ(r.unlocks[0], std::string("fytmcud_restart"));
    CHECK(r.bridge.released());
    r.wl.release();
    CHECK(r.wl.acquire());
    CHECK_EQ(r.unlocks.size(), 1u);  // once per process
}

TEST(bridge_cold_start_without_bridge_is_not_an_error) {
    Rig r(true);
    r.unlockErr = EINVAL;
    CHECK(r.wl.acquire());
    CHECK(!r.bridge.released());
    CHECK(r.log.contains("cold start"));
}
