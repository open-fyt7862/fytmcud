// FM-H4 (deterministic part): heartbeat period, drift, gating, write failures, the reopen request
// hand-off, and the suspend-safe supervisor.
#include "Fakes.h"
#include "Heartbeat.h"
#include "TestMain.h"

using namespace fytmcu;

namespace {
struct Rig {
    fake::Writer writer;
    fake::Logger logger;
    bool gate = true;
    int wakes = 0;  // control-thread wake-ups (eventfd writes in the daemon)
    Heartbeat hb{writer, logger, [this] { return gate; }, [this] { ++wakes; }};
    // Same clock for both when nothing suspends.
    int64_t tick(int64_t t) { return hb.onTimer(t, t); }
};
}  // namespace

TEST(heartbeat_first_beat_at_once_then_every_1000ms) {
    Rig r;
    r.hb.start(5000, 5000);
    std::vector<int64_t> sentAt;
    int64_t deadline = r.tick(5000);
    sentAt.push_back(5000);
    for (int i = 0; i < 10; ++i) {
        size_t before = r.writer.sent.size();
        deadline = r.tick(deadline);
        if (r.writer.sent.size() > before) sentAt.push_back(deadline - kHeartbeatPeriodMs);
    }
    CHECK_EQ(r.writer.sent.size(), 11u);
    for (size_t i = 0; i < sentAt.size(); ++i) CHECK_EQ(sentAt[i], 5000 + static_cast<int64_t>(i) * 1000);
    for (auto& s : r.writer.sent) CHECK(s.id == TxId::HEARTBEAT && fake::str(s.data) == "01 AA 55");
}

TEST(heartbeat_late_wakes_do_not_drift) {
    Rig r;
    r.hb.start(0, 0);
    CHECK_EQ(r.tick(0), 1000);
    CHECK_EQ(r.tick(1080), 2000);  // 80 ms late: next stays on the 1000 ms grid
    CHECK_EQ(r.tick(2050), 3000);
    CHECK_EQ(r.tick(2500), 3000);  // early wake: nothing sent
    CHECK_EQ(r.writer.sent.size(), 3u);
    // More than one period late (e.g. the SoC was suspended): re-phase instead of bursting.
    CHECK_EQ(r.tick(9400), 10400);
    CHECK_EQ(r.writer.sent.size(), 4u);
}

TEST(heartbeat_gated_while_tx_disabled_but_keeps_ticking) {
    Rig r;
    r.hb.start(0, 0);
    int64_t d = r.tick(0);
    r.gate = false;
    for (int i = 0; i < 5; ++i) d = r.tick(d);
    CHECK_EQ(r.writer.sent.size(), 1u);
    CHECK_EQ(r.hb.skippedGated(), 5u);
    CHECK_EQ(r.hb.lastTickMonoMs(), 5000);  // liveness advances while gated
    r.gate = true;  // MCU spoke: heartbeat resumes on the next tick
    d = r.tick(d);
    CHECK_EQ(r.writer.sent.size(), 2u);
}

TEST(heartbeat_failures_raise_reopen_request_but_never_reopen_itself) {
    Rig r;
    r.hb.start(0, 0);
    r.writer.fail = true;
    int64_t d = r.tick(0);
    CHECK_EQ(r.hb.consecutiveFailures(), 1);
    d = r.tick(d);
    CHECK(!r.hb.reopenPending());
    CHECK_EQ(r.wakes, 0);
    d = r.tick(d);
    // Third failure: the request is raised and the control thread woken; nothing else happens.
    CHECK(r.hb.reopenPending());
    CHECK_EQ(r.wakes, 1);
    CHECK_EQ(r.hb.consecutiveFailures(), 0);
    CHECK_EQ(r.logger.count(LogCode::WRITE_FAIL), 3u);
    CHECK_EQ(r.logger.count(LogCode::REOPEN), 1u);

    // Still failing before the control thread acted: the pending request is not raised twice.
    for (int i = 0; i < 3; ++i) d = r.tick(d);
    CHECK_EQ(r.wakes, 1);
    CHECK_EQ(r.hb.reopenRequests(), 2u);

    // Control thread takes it exactly once.
    CHECK(r.hb.takeReopenRequest());
    CHECK(!r.hb.takeReopenRequest());
    CHECK(!r.hb.reopenPending());

    // A success in between resets the count; the next request needs three new failures.
    r.writer.fail = false;
    d = r.tick(d);
    CHECK_EQ(r.hb.consecutiveFailures(), 0);
    r.writer.fail = true;
    d = r.tick(d);
    d = r.tick(d);
    CHECK(!r.hb.reopenPending());
    d = r.tick(d);
    CHECK(r.hb.reopenPending());
    CHECK_EQ(r.wakes, 2);
    // Failed beats are retried on the next tick, not immediately: one attempt per tick.
    CHECK_EQ(r.writer.attempts, 10);
}

TEST(supervisor_aborts_after_3s_of_monotonic_time_without_tick) {
    CHECK(!HeartbeatSupervisor::mustAbort(13000, 10000));
    CHECK(HeartbeatSupervisor::mustAbort(13001, 10000));
    Rig r;
    r.hb.start(0, 0);
    r.tick(0);
    CHECK(!HeartbeatSupervisor::mustAbort(2999, r.hb.lastTickMonoMs()));
    CHECK(HeartbeatSupervisor::mustAbort(3500, r.hb.lastTickMonoMs()));
}

// Review H1: after a 60 s suspend the control thread may check before the heartbeat thread has
// read its timerfd. BOOTTIME jumped 60 s, MONOTONIC did not, so no abort.
TEST(supervisor_does_not_abort_after_suspend_whichever_thread_runs_first) {
    fake::Clock clock;
    Rig r;
    r.hb.start(clock.boot, clock.mono);
    int64_t d = r.hb.onTimer(clock.boot, clock.mono);
    clock.advance(800);
    clock.suspendFor(60000);
    clock.advance(10);
    // Control thread first.
    CHECK(!HeartbeatSupervisor::mustAbort(clock.mono, r.hb.lastTickMonoMs()));
    // Then the heartbeat thread wakes, far past its boottime deadline: one beat, re-phased.
    const size_t before = r.writer.sent.size();
    d = r.hb.onTimer(clock.boot, clock.mono);
    CHECK_EQ(r.writer.sent.size(), before + 1);
    CHECK_EQ(d, clock.boot + kHeartbeatPeriodMs);
    CHECK(!HeartbeatSupervisor::mustAbort(clock.mono, r.hb.lastTickMonoMs()));
    // A real stall (awake time passes, no tick) is still caught.
    clock.advance(3001);
    CHECK(HeartbeatSupervisor::mustAbort(clock.mono, r.hb.lastTickMonoMs()));
}
