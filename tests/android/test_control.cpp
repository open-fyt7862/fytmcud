// ControlLoop: task hand-over, eventfd-style reopen request, supervisor, deadlines, queue bound.
#include <memory>
#include <string>

#include "Rig.h"
#include "TestMain.h"

TEST(control_frames_are_handled_on_the_control_thread_in_order) {
    rig::Loop r;
    CHECK(r.loop.post([&] { r.pm.onFrame(fake::hex("01 00 00 01")); }));  // McuPower(on) -> 01 AA 60
    CHECK(r.waiter.wakes.load() >= 1);
    CHECK_EQ(r.port.countWritten("01 AA 60"), 0u);  // nothing until the loop runs
    r.loop.runOnce();
    CHECK_EQ(r.port.countWritten("01 AA 60"), 1u);
    CHECK_EQ(r.afterIterations, 1);
}

TEST(control_heartbeat_reopen_request_reopens_the_port) {
    rig::Loop r;
    r.port.writeOk = false;
    for (int i = 0; i < 3; ++i) {
        r.hb.onTimer(r.clock.boottimeMs(), r.clock.monotonicMs());
        r.clock.advance(1000);
    }
    CHECK(r.hb.reopenPending());
    CHECK(r.waiter.wakes.load() >= 1);  // the heartbeat only signalled
    r.port.clearCalls();
    r.port.writeOk = true;
    r.loop.runOnce();
    CHECK(!r.hb.reopenPending());
    std::vector<std::string> want = {"stopReader", "close", "open", "resetParser", "startReader"};
    CHECK(r.port.calls() == want);
    CHECK_EQ(r.link.reopens(), 1u);
    CHECK(r.pm.getPowerStatus().linkUp);
}

TEST(control_reopen_does_not_end_the_silence_after_a_sleep_answer) {
    rig::Loop r;
    r.pm.onFrame(fake::hex("01 00 00 32"));  // ACC off
    r.clock.advance(3001);
    r.pm.poll();  // OFF_DELAY over
    r.pm.onFrame(fake::hex("01 00 89 55"));  // step 3, boot completed -> 01 AA 62, txEnabled false
    CHECK(!r.pm.txEnabled());
    r.link.requestReopen(r.clock.boottimeMs(), "test");
    CHECK(r.link.up());
    CHECK(!r.pm.txEnabled());
}

TEST(control_supervisor_aborts_after_3s_without_heartbeat_tick) {
    rig::Loop r;
    r.loop.runOnce();
    CHECK_EQ(r.aborts, 0);  // not armed yet
    r.loop.armSupervisor();
    r.clock.advance(2900);
    r.hb.onTimer(r.clock.boottimeMs(), r.clock.monotonicMs());
    r.clock.advance(3000);
    r.loop.runOnce();
    CHECK_EQ(r.aborts, 0);  // exactly 3 s: not yet
    r.clock.advance(1);
    r.loop.runOnce();
    CHECK_EQ(r.aborts, 1);
    CHECK(r.loop.stopped());
}

TEST(control_suspend_does_not_look_like_a_stall) {
    rig::Loop r;
    r.loop.armSupervisor();
    r.hb.onTimer(r.clock.boottimeMs(), r.clock.monotonicMs());
    r.clock.boot += 600000;  // 10 min suspended: BOOTTIME jumps, MONOTONIC does not
    r.loop.runOnce();
    CHECK_EQ(r.aborts, 0);
}

TEST(control_sleeps_until_the_earliest_deadline_and_at_most_one_second) {
    rig::Loop r;
    r.loop.runOnce();
    CHECK(r.loop.lastSleepMs() <= 1000);
    r.pm.onFrame(fake::hex("01 00 00 31"));  // ACC on
    r.pm.onFrame(fake::hex("01 00 00 32"));  // ACC off: OFF_DELAY 3000 ms
    r.clock.advance(2950);
    r.loop.runOnce();
    CHECK(r.loop.lastSleepMs() <= 50);
}

TEST(control_queue_is_bounded) {
    rig::Loop r;
    for (size_t i = 0; i < fytmcud::kControlQueueLimit; ++i) CHECK(r.loop.post([] {}));
    CHECK(!r.loop.post([] {}));
    CHECK_EQ(r.loop.droppedTasks(), 1u);
    r.loop.runOnce();
    CHECK(r.loop.post([] {}));
}

TEST(control_wake_lock_death_is_handled_on_the_loop) {
    rig::Loop r;
    CHECK(r.wl.held());  // pm.start() took fytmcud_acc
    r.backend.killService();
    r.loop.runOnce();
    CHECK(r.wl.held());  // re-acquired within the same iteration (service back at once)
    CHECK_EQ(r.wl.serviceDeaths(), 1u);
}

TEST(control_watchdog_wakes_first_then_aborts_once) {
    fytmcud::ControlWatchdog w(5000);
    int wakes = 0;
    auto wake = [&] { ++wakes; };
    CHECK(!w.check(100000, 0, wake));  // control loop not started
    CHECK(!w.check(10000, 5000, wake));  // exactly 5 s: healthy
    CHECK_EQ(wakes, 0);
    CHECK(!w.check(10001, 5000, wake));  // stale: wake the control thread first
    CHECK_EQ(wakes, 1);
    CHECK(w.check(11001, 5000, wake));   // still stale on the next tick: abort
    CHECK(!w.check(12001, 5000, wake));  // only once
}

TEST(control_watchdog_recovers_when_the_loop_iterates_again) {
    fytmcud::ControlWatchdog w(5000);
    CHECK(!w.check(10001, 5000, nullptr));
    CHECK(w.warned());
    CHECK(!w.check(11001, 11000, nullptr));  // the wake made it iterate
    CHECK(!w.warned());
    CHECK(!w.check(17000, 11000, nullptr));
    CHECK(w.check(18000, 11000, nullptr));
}

TEST(control_loop_stamps_each_iteration_in_monotonic_time) {
    rig::Loop r;
    CHECK_EQ(r.loop.lastIterationMonoMs(), 0);
    r.loop.runOnce();
    CHECK_EQ(r.loop.lastIterationMonoMs(), r.clock.monotonicMs());
    r.clock.boot += 60000;  // suspend: MONOTONIC unchanged
    r.loop.runOnce();
    CHECK_EQ(r.loop.lastIterationMonoMs(), r.clock.monotonicMs());
}
