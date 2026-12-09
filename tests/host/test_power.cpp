// FM-H3 (synthetic sequences until G-MCU-1/2 captures exist): ready frame, ACC off/on, the
// three-step sleep handshake, wake lock, resume, unknown frames, refused commands.
#include "Fakes.h"
#include "Fyt6315Protocol.h"
#include "Heartbeat.h"
#include "PowerMachine.h"
#include "TestMain.h"

using namespace fytmcu;
using fake::hex;

namespace {

TimingConfig measuredTiming() {
    TimingConfig t;
    t.prepBudgetMs = 4000;
    t.cutAfterAccOffMs = 12000;
    t.readyDeadlineMs = 5000;
    t.heartbeatSilenceMs = 10000;
    t.restartGapMs = 2000;
    return t;
}

struct Rig {
    fake::Clock clock;
    fake::Writer writer;
    fake::WakeLock wake;
    fake::Platform platform;
    fake::Logger logger;
    fake::Listener listener;
    fake::Sink sink;
    std::unique_ptr<PowerMachine> pm;

    explicit Rig(TimingConfig t = TimingConfig{}, Settings s = Settings{}, bool withListener = true,
                 bool dataReady = true) {
        writer.clock = &clock;
        platform.clock = &clock;
        PowerMachine::Deps d{clock, writer, wake, platform, logger, withListener ? &listener : nullptr,
                             dataReady ? &sink : nullptr};
        pm = std::make_unique<PowerMachine>(d, t, s);
    }
    void open() {
        pm->start();
        pm->onPortOpened();
    }
    void rx(const std::string& data) { pm->onFrame(hex(data)); }
    void advance(int64_t ms) {
        // Step in 10 ms increments so timers fire close to their deadlines.
        for (int64_t done = 0; done < ms; done += 10) {
            clock.advance(std::min<int64_t>(10, ms - done));
            pm->poll();
        }
    }
    std::vector<std::string> sent() const { return writer.dataStrings(); }
};

}  // namespace

TEST(start_takes_wake_lock_before_port_and_reports_unvalidated) {
    Rig r;
    r.pm->start();
    CHECK(r.wake.held);
    CHECK(r.pm->wakeLockHeld());
    CHECK(r.pm->state() == PowerState::LINK_CLOSED);
    CHECK(r.writer.sent.empty());
    CHECK_EQ(r.logger.count(LogCode::UNVALIDATED), 1u);
    PowerStatus s = r.pm->getPowerStatus();
    CHECK(s.acc == Acc::UNKNOWN && s.powered && !s.linkUp && !s.txEnabled && !s.validated);
    CHECK(!r.pm->txEnabled());
}

TEST(measured_timing_reports_validated) {
    Rig r(measuredTiming());
    r.open();
    CHECK_EQ(r.logger.count(LogCode::UNVALIDATED), 0u);
    CHECK(r.pm->getPowerStatus().validated);
}

TEST(port_open_enables_tx_and_sends_time_and_clock_format) {
    Rig r;
    r.open();
    CHECK(r.pm->txEnabled());
    CHECK(r.pm->state() == PowerState::AWAKE);
    CHECK((r.sent() == std::vector<std::string>{"0D 1A 0C 09 02 0B 1E", "01 34 00"}));
    // Same minute: no new time frame. Minute change: one.
    r.advance(20000);
    CHECK_EQ(r.writer.sent.size(), 2u);
    r.clock.wall = WallTime{2026, 12, 9, 2, 12, 0};
    r.pm->poll();
    CHECK_EQ(r.writer.count("0D 1A 0C 09 02 0C 00"), 1u);
}

TEST(no_time_frame_while_clock_unset) {
    Rig r;
    r.clock.wall.reset();
    r.open();
    CHECK((r.sent() == std::vector<std::string>{"01 34 00"}));
}

TEST(mcu_on_answered_with_ready_without_any_client) {
    Rig r(TimingConfig{}, Settings{}, /*withListener=*/false);
    r.open();
    r.writer.clear();
    r.rx("01 00 00 01");
    CHECK((r.sent() == std::vector<std::string>{"01 AA 60"}));
    CHECK(r.pm->getPowerStatus().mcuOn);
    r.rx("01 00 00 00");
    CHECK(!r.pm->getPowerStatus().mcuOn);
    CHECK_EQ(r.writer.sent.size(), 1u);
}

TEST(acc_unknown_to_on_needs_no_ready_and_keeps_lock) {
    Rig r;
    r.open();
    r.writer.clear();
    r.rx("01 00 00 31");
    CHECK(r.writer.sent.empty());
    CHECK(r.pm->getPowerStatus().acc == Acc::ON);
    CHECK(r.wake.held);
}

TEST(acc_off_delay_then_power_down_released_by_prepared) {
    Rig r;
    r.open();
    r.rx("01 00 00 31");
    size_t statuses = r.listener.statuses.size();
    r.rx("01 00 00 32");
    // acc=false reported at once, still powered.
    CHECK(r.listener.statuses.size() == statuses + 1);
    CHECK(r.listener.statuses.back().acc == Acc::OFF && r.listener.statuses.back().powered);
    CHECK(r.pm->state() == PowerState::OFF_DELAY);
    CHECK(r.wake.held);  // held through OFF_DELAY
    r.advance(2990);
    CHECK(r.pm->state() == PowerState::OFF_DELAY);
    r.advance(10);
    CHECK(r.pm->state() == PowerState::UNPOWERED);
    CHECK(!r.listener.statuses.back().powered);
    CHECK(r.wake.held);  // waiting for powerDownPrepared
    r.advance(1000);
    r.pm->powerDownPrepared();
    CHECK(!r.wake.held);
    CHECK_EQ(r.wake.releases, 1);
    // A second prepared is ignored.
    r.pm->powerDownPrepared();
    CHECK_EQ(r.wake.releases, 1);
}

TEST(prep_timeout_releases_lock_when_no_client_answers) {
    Rig r(TimingConfig{}, Settings{}, false);
    r.open();
    r.rx("01 00 00 31");
    r.rx("01 00 00 32");
    r.advance(3000);
    CHECK(r.pm->state() == PowerState::UNPOWERED);
    r.advance(4990);
    CHECK(r.wake.held);
    r.advance(10);  // prepTimeoutMs = 5000 while unmeasured
    CHECK(!r.wake.held);
}

TEST(prep_timeout_follows_cut_after_acc_off) {
    TimingConfig t = measuredTiming();
    t.cutAfterAccOffMs = 8000;  // 8000 - 3000 - 2000 = 3000 ms
    Rig r(t);
    r.open();
    r.rx("01 00 00 32");
    r.advance(3000);
    r.advance(2990);
    CHECK(r.wake.held);
    r.advance(10);
    CHECK(!r.wake.held);
}

TEST(acc_on_during_off_delay_cancels_without_ready) {
    Rig r;
    r.open();
    r.rx("01 00 00 31");
    r.rx("01 00 00 32");
    r.advance(1500);
    r.writer.clear();
    r.rx("01 00 00 31");
    CHECK(r.pm->state() == PowerState::AWAKE);
    CHECK(r.writer.sent.empty());
    r.advance(5000);
    CHECK(r.pm->state() == PowerState::AWAKE);
    CHECK(r.pm->getPowerStatus().powered);
    CHECK_EQ(r.wake.releases, 0);
}

TEST(acc_on_after_power_down_sends_ready_and_retakes_lock) {
    Rig r;
    r.open();
    r.rx("01 00 00 32");
    r.advance(3000);
    r.pm->powerDownPrepared();
    CHECK(!r.wake.held);
    r.writer.clear();
    r.rx("01 00 00 31");
    CHECK((r.sent() == std::vector<std::string>{"01 AA 60"}));
    CHECK(r.wake.held);
    CHECK(r.pm->state() == PowerState::AWAKE);
    PowerStatus s = r.listener.statuses.back();
    CHECK(s.acc == Acc::ON && s.powered && !s.sleeping);
}

TEST(acc_on_during_prep_wait_keeps_lock_and_cancels_timeout) {
    Rig r;
    r.open();
    r.rx("01 00 00 32");
    r.advance(3000);
    CHECK(r.pm->waitingForPrep());
    r.rx("01 00 00 31");
    CHECK(!r.pm->waitingForPrep());
    r.advance(10000);
    CHECK(r.wake.held);
    CHECK_EQ(r.wake.releases, 0);
}

TEST(three_step_sleep_handshake_matches_stock) {
    Rig r;
    r.open();
    r.rx("01 00 00 31");
    r.rx("01 00 00 32");
    r.advance(3000);
    r.pm->powerDownPrepared();
    r.writer.clear();

    // Step 1: repeats 1-4 unanswered, 5th and later answered with 5F.
    for (int i = 1; i <= 4; ++i) r.rx("01 00 89 53");
    CHECK(r.writer.sent.empty());
    CHECK(r.pm->getPowerStatus().sleeping);
    CHECK(r.pm->state() == PowerState::SLEEP_HANDSHAKE);
    r.rx("01 00 89 53");
    r.rx("01 00 89 53");
    CHECK((r.sent() == std::vector<std::string>{"01 AA 5F", "01 AA 5F"}));

    r.rx("01 00 89 54");
    CHECK_EQ(r.writer.count("01 AA 61"), 1u);

    const int syncs = r.platform.syncs;
    r.rx("01 00 89 55");
    CHECK_EQ(r.writer.count("01 AA 62"), 1u);
    CHECK_EQ(r.platform.syncs, syncs + 1);
    CHECK(!r.pm->txEnabled());
    CHECK(r.pm->state() == PowerState::SLEEPING);
    CHECK(!r.listener.statuses.back().txEnabled);

    // Order on the wire is exactly the stock reply sequence.
    CHECK((r.sent() == std::vector<std::string>{"01 AA 5F", "01 AA 5F", "01 AA 61", "01 AA 62"}));
}

TEST(silence_after_sleep_stops_heartbeat_until_mcu_speaks) {
    Rig r;
    r.open();
    Heartbeat hb(r.writer, r.logger, [&] { return r.pm->txEnabled(); }, [] {});
    hb.start(r.clock.boot, r.clock.mono);
    int64_t d = hb.onTimer(r.clock.boot, r.clock.mono);
    r.rx("01 00 89 55");  // boot completed: answer, then silence
    r.writer.clear();
    r.pm->setMasterMute(true);
    for (int i = 0; i < 5; ++i) {
        r.clock.advance(1000);
        d = hb.onTimer(d, r.clock.mono);
    }
    r.clock.wall = WallTime{2026, 12, 9, 3, 0, 0};
    r.pm->poll();  // minute changed, but no time frame while silent
    CHECK(r.writer.sent.empty());
    CHECK_EQ(hb.skippedGated(), 5u);

    // Any received frame re-enables sending (stock X3), even an unknown one.
    r.rx("75 04");
    CHECK(r.pm->txEnabled());
    r.clock.advance(1000);
    hb.onTimer(d + 5000, r.clock.mono);
    CHECK(r.writer.count("01 AA 55") == 1u);
    CHECK(r.writer.count("0D 1A 0C 09 03 00 00") == 1u);
}

TEST(sleep_step_3_before_boot_completed_is_not_answered) {
    Rig r;
    r.platform.booted = false;
    r.open();
    r.writer.clear();
    r.rx("01 00 89 55");
    CHECK(r.writer.sent.empty());
    CHECK(r.pm->txEnabled());
    CHECK_EQ(r.platform.syncs, 0);
}

TEST(mcu_off_88_resets_step1_counter) {
    Rig r;
    r.open();
    r.writer.clear();
    for (int i = 0; i < 3; ++i) r.rx("01 00 89 53");
    r.rx("01 00 88");
    CHECK_EQ(r.pm->sleepStep1Repeats(), 0);
    for (int i = 0; i < 4; ++i) r.rx("01 00 89 53");
    CHECK(r.writer.sent.empty());
    r.rx("01 00 89 53");
    CHECK_EQ(r.writer.count("01 AA 5F"), 1u);
}

TEST(wake_from_sleeping_by_acc_on) {
    Rig r;
    r.open();
    r.rx("01 00 00 32");
    r.advance(3000);
    r.pm->powerDownPrepared();
    for (int i = 0; i < 5; ++i) r.rx("01 00 89 53");
    r.rx("01 00 89 54");
    r.rx("01 00 89 55");
    CHECK(r.pm->state() == PowerState::SLEEPING);
    r.writer.clear();
    r.clock.suspendFor(60000);
    r.pm->poll();
    // Resume alone sends nothing but reports `resumed` once.
    CHECK(r.writer.sent.empty());
    CHECK(r.listener.statuses.back().resumed);
    CHECK(!r.pm->getPowerStatus().resumed);
    CHECK_EQ(r.logger.count(LogCode::RESUMED), 1u);

    r.rx("01 00 00 31");  // MCU speaks first: tx back on, then ACC on drives the ready frame
    CHECK((r.sent() == std::vector<std::string>{"01 AA 60"}));
    CHECK(r.wake.held);
    PowerStatus s = r.pm->getPowerStatus();
    CHECK(s.powered && !s.sleeping && s.txEnabled && s.acc == Acc::ON);
    CHECK(r.pm->state() == PowerState::AWAKE);
}

TEST(late_sleep_work_is_logged) {
    Rig r(measuredTiming());  // prepBudgetMs 4000 -> LATE above 2800 ms
    r.open();
    r.platform.syncCostMs = 3000;
    r.rx("01 00 89 55");
    CHECK_EQ(r.logger.count(LogCode::LATE), 1u);
    CHECK_EQ(r.pm->counters().lateSleepWork, 1u);
    Rig ok(measuredTiming());
    ok.open();
    ok.platform.syncCostMs = 100;
    ok.rx("01 00 89 55");
    CHECK_EQ(ok.logger.count(LogCode::LATE), 0u);
}

TEST(reset_notice_syncs_and_sends_no_echo) {
    Rig r;
    r.open();
    r.writer.clear();
    r.rx("06 20 05");
    CHECK_EQ(r.platform.syncs, 1);
    CHECK(r.writer.sent.empty());  // the stock double echo is a §7 frame
    CHECK(r.listener.events.back().type == McuEventType::RESET_NOTICE);
}

TEST(unknown_and_factory_reset_frames_are_forwarded_read_only) {
    Rig r;
    r.open();
    r.writer.clear();
    const PowerStatus before = r.pm->getPowerStatus();
    r.rx("01 00 21 40");
    r.rx("EA F0 13");
    r.rx("01 00 00 10");  // standby: logged, no action
    r.rx("01 00 00 13");  // headlight: no power action
    CHECK(r.writer.sent.empty());
    CHECK_EQ(r.logger.count(LogCode::FACTORY_RESET_IGNORED), 1u);
    CHECK_EQ(r.pm->counters().rawEvents, 2u);
    CHECK(r.listener.events.size() == 4u);
    CHECK(r.listener.events[0].type == McuEventType::RAW);
    const PowerStatus after = r.pm->getPowerStatus();
    CHECK(after.powered == before.powered && after.acc == before.acc && r.pm->state() == PowerState::AWAKE);
}

TEST(clock_frame_from_mcu_is_ignored_and_not_forwarded) {
    Rig r;
    r.open();
    r.rx("0D 1A 0C 09 02 0B 00");
    CHECK(r.listener.events.empty());
}

TEST(wake_lock_retried_every_100ms_until_system_suspend_is_up) {
    Rig r;
    r.wake.available = false;
    r.pm->start();
    CHECK(!r.pm->wakeLockHeld());
    r.pm->onPortOpened();  // heartbeat does not wait for the lock
    CHECK(r.pm->txEnabled());
    CHECK_EQ(*r.pm->nextDeadlineMs(), r.clock.boot + 100);
    r.clock.advance(50);
    r.pm->poll();
    CHECK_EQ(r.wake.attempts, 1);
    r.clock.advance(50);
    r.pm->poll();
    CHECK_EQ(r.wake.attempts, 2);
    r.wake.available = true;
    r.clock.advance(100);
    r.pm->poll();
    CHECK(r.pm->wakeLockHeld());
    CHECK_EQ(r.wake.attempts, 3);
}

TEST(commands_before_link_and_refusals) {
    Rig r;
    r.pm->start();
    CHECK(r.pm->setMasterMute(true) == Result::NOT_LINKED);
    CHECK(r.pm->reportAudioSource(source::RADIO) == Result::NOT_LINKED);
    CHECK(r.pm->reportAudioSource(9) == Result::REFUSED);
    CHECK(r.pm->sendCanBoxPayload(hex("20 01")) == Result::REFUSED);
    CHECK(r.writer.sent.empty());

    r.pm->onPortOpened();
    r.writer.clear();
    CHECK(r.pm->setMasterMute(true) == Result::OK);
    CHECK(r.pm->setMasterMute(false) == Result::OK);
    CHECK(r.pm->reportAudioSource(source::RADIO) == Result::OK);
    CHECK(r.pm->reportAudioSource(source::ANDROID) == Result::OK);
    CHECK(r.pm->reportAudioSource(-1) == Result::REFUSED);
    CHECK(r.pm->sendCanBoxPayload(hex("20 01")) == Result::REFUSED);
    CHECK(r.pm->sendCanBoxPayload({}) == Result::REFUSED);
    CHECK((r.sent() == std::vector<std::string>{"01 00 A1", "01 00 A0", "01 00 12", "01 00 29"}));
    CHECK_EQ(r.pm->counters().refused, 5u);
    CHECK_EQ(r.logger.count(LogCode::REFUSED), 5u);
}

TEST(settings_clamped_and_persisted) {
    Rig r;
    r.open();
    r.pm->setOffDelayMs(-5);
    CHECK_EQ(r.pm->settings().offDelayMs, 0);
    r.pm->setOffDelayMs(99999);
    CHECK_EQ(r.pm->settings().offDelayMs, 10000);
    r.writer.clear();
    CHECK(r.pm->setClockFormat24h(false) == Result::OK);
    CHECK((r.sent() == std::vector<std::string>{"01 34 01"}));
    CHECK_EQ(r.sink.saved.size(), 3u);
    CHECK(!r.sink.saved.back().clock24h && r.sink.saved.back().offDelayMs == 10000);
}

TEST(zero_off_delay_powers_down_immediately) {
    Settings s;
    s.offDelayMs = 0;
    Rig r(TimingConfig{}, s);
    r.open();
    r.rx("01 00 00 32");
    CHECK(r.pm->state() == PowerState::UNPOWERED);
}

TEST(write_failures_on_control_path_are_counted) {
    Rig r;
    r.open();
    r.writer.fail = true;
    r.rx("01 00 00 01");
    CHECK_EQ(r.pm->counters().writeFailures, 1u);
    CHECK_EQ(r.logger.count(LogCode::WRITE_FAIL), 1u);
    CHECK(r.pm->setMasterMute(true) == Result::NOT_LINKED);
}

TEST(full_stream_through_parser_drives_machine) {
    // Bytes as they would come off /dev/ttyS2: split, with noise, a corrupt frame in between.
    Rig r;
    r.open();
    r.writer.clear();
    FrameParser p;
    Bytes stream;
    auto add = [&](const std::string& d) {
        Bytes w = fake::frame(d);
        stream.insert(stream.end(), w.begin(), w.end());
    };
    stream.push_back(0x00);
    add("01 00 00 01");
    add("01 00 00 31");
    Bytes bad = fake::frame("01 00 00 32");
    bad.back() ^= 0xFF;  // corrupt ACC off must be ignored
    stream.insert(stream.end(), bad.begin(), bad.end());
    add("E0 4A 59");
    for (size_t i = 0; i < stream.size(); i += 3)
        p.feed(stream.data() + i, std::min<size_t>(3, stream.size() - i), [&](const Bytes& d) { r.pm->onFrame(d); });
    CHECK((r.sent() == std::vector<std::string>{"01 AA 60"}));
    CHECK(r.pm->getPowerStatus().acc == Acc::ON);
    CHECK(r.pm->state() == PowerState::AWAKE);
    CHECK_EQ(p.stats().badChecksum, 1u);
    CHECK(r.listener.events.back().type == McuEventType::VERSION);
}

// ---- review fixes: ordering, races, suspend ---------------------------------------------------

namespace {
void toSleeping(Rig& r) {
    r.rx("01 00 00 32");
    r.advance(3000);
    r.pm->powerDownPrepared();
    for (int i = 0; i < 5; ++i) r.rx("01 00 89 53");
    r.rx("01 00 89 54");
    r.rx("01 00 89 55");
}
}  // namespace

// Review M1.
TEST(port_reopen_while_sleeping_keeps_silence) {
    Rig r;
    r.open();
    toSleeping(r);
    CHECK(r.pm->state() == PowerState::SLEEPING);
    r.writer.clear();
    r.pm->onPortClosed();
    r.pm->onPortOpened();
    CHECK(!r.pm->txEnabled());
    CHECK(r.writer.sent.empty());  // no time, no clock format
    CHECK(!r.pm->getPowerStatus().txEnabled && r.pm->getPowerStatus().linkUp);
    CHECK(r.pm->state() == PowerState::SLEEPING);
    // The MCU speaks: sending resumes and the clock format skipped at reopen goes out.
    r.rx("75 04");
    CHECK(r.pm->txEnabled());
    CHECK_EQ(r.writer.count("01 34 00"), 1u);
}

TEST(heartbeat_reopen_request_is_performed_by_control_thread) {
    Rig r;
    r.open();
    int wakes = 0;
    Heartbeat hb(r.writer, r.logger, [&] { return r.pm->txEnabled(); }, [&] { ++wakes; });
    hb.start(r.clock.boot, r.clock.mono);
    r.writer.fail = true;
    int64_t d = hb.onTimer(r.clock.boot, r.clock.mono);
    for (int i = 0; i < 2; ++i) {
        r.clock.advance(1000);
        d = hb.onTimer(d, r.clock.mono);
    }
    CHECK_EQ(wakes, 1);
    // The heartbeat did not touch the link.
    CHECK(r.pm->getPowerStatus().linkUp);
    // Control thread: reopen (port fd + parser reset are the daemon's), then tell the machine.
    r.writer.fail = false;
    r.writer.clear();
    CHECK(hb.takeReopenRequest());
    r.pm->onPortClosed();
    CHECK(!r.pm->txEnabled());
    r.pm->onPortOpened();
    CHECK(r.pm->txEnabled());
    CHECK((r.sent() == std::vector<std::string>{"0D 1A 0C 09 02 0B 1E", "01 34 00"}));
}

// Review M2.
TEST(resume_not_lost_when_acc_on_arrives_before_poll_from_sleeping) {
    Rig r;
    r.open();
    toSleeping(r);
    const size_t before = r.listener.statuses.size();
    r.clock.suspendFor(60000);
    r.rx("01 00 00 31");  // no poll() in between
    CHECK_EQ(r.logger.count(LogCode::RESUMED), 1u);
    bool sawResumed = false;
    for (size_t i = before; i < r.listener.statuses.size(); ++i) sawResumed |= r.listener.statuses[i].resumed;
    CHECK(sawResumed);
    // Resumed is reported before the ACC-on status.
    CHECK(r.listener.statuses.back().acc == Acc::ON && !r.listener.statuses.back().resumed);
    CHECK(r.pm->state() == PowerState::AWAKE);
}

TEST(resume_not_lost_when_acc_on_arrives_before_poll_from_unpowered) {
    Rig r;
    r.open();
    r.rx("01 00 00 32");
    r.advance(3000);
    r.pm->powerDownPrepared();
    CHECK(r.pm->state() == PowerState::UNPOWERED);
    r.clock.suspendFor(5000);
    r.rx("01 00 00 31");
    CHECK_EQ(r.logger.count(LogCode::RESUMED), 1u);
    CHECK(r.wake.held);
}

TEST(resumed_stays_pending_until_a_listener_sees_it) {
    Rig r(TimingConfig{}, Settings{}, /*withListener=*/false);
    r.open();
    toSleeping(r);
    r.clock.suspendFor(60000);
    r.pm->poll();
    CHECK(r.pm->getPowerStatus().resumed);  // not consumed by a publish nobody received
    CHECK(r.pm->getPowerStatus().resumed);  // reading does not consume it either
}

TEST(tx_gate_tracks_link_and_x3_on_every_change) {
    Rig r;
    r.pm->start();
    CHECK(!r.pm->txEnabled());
    r.pm->onPortOpened();
    CHECK(r.pm->txEnabled());
    r.rx("01 00 89 55");
    CHECK(!r.pm->txEnabled());
    r.rx("01 00 00 10");
    CHECK(r.pm->txEnabled());
    r.pm->onPortClosed();
    CHECK(!r.pm->txEnabled());
    r.pm->onPortOpened();
    CHECK(r.pm->txEnabled());
}

// Review L2.
TEST(wake_lock_failure_logged_first_then_every_10s) {
    Rig r;
    r.wake.available = false;
    r.pm->start();
    auto failLines = [&] {
        size_t n = 0;
        for (auto& l : r.logger.lines) n += l.first == LogCode::WAKELOCK && l.second.find("acquire fytmcud_acc failed") == 0;
        return n;
    };
    CHECK_EQ(failLines(), 1u);
    r.advance(9900);  // ~99 retries, no new line
    CHECK(r.wake.attempts > 90);
    CHECK_EQ(failLines(), 1u);
    r.advance(200);
    CHECK_EQ(failLines(), 2u);
    r.wake.available = true;
    r.advance(100);
    CHECK(r.pm->wakeLockHeld());
    CHECK(r.logger.contains(LogCode::WAKELOCK, "acquired fytmcud_acc after"));
    // A later failure starts a fresh first-failure line.
    r.pm->onPortOpened();
    r.rx("01 00 00 32");
    r.advance(3000);
    r.pm->powerDownPrepared();
    r.wake.available = false;
    r.rx("01 00 00 31");
    CHECK_EQ(failLines(), 3u);
}

// Review M5.
TEST(data_ready_adopts_loaded_settings_and_sends_changed_clock_format) {
    Rig r(TimingConfig{}, Settings{}, true, /*dataReady=*/false);
    r.open();
    r.writer.clear();
    fake::Sink later;
    r.pm->onDataReady(Settings{6000, false}, later);
    CHECK(r.pm->settings() == (Settings{6000, false}));
    CHECK((r.sent() == std::vector<std::string>{"01 34 01"}));
    CHECK(later.saved.empty());  // adopting the file does not rewrite it
    // Later setters persist through the new sink.
    r.pm->setOffDelayMs(1000);
    CHECK_EQ(later.saved.size(), 1u);
    // A second data-ready is ignored.
    r.pm->onDataReady(Settings{9000, true}, later);
    CHECK_EQ(r.pm->settings().offDelayMs, 1000);
}

TEST(data_ready_keeps_values_set_before_data_and_persists_them) {
    Rig r(TimingConfig{}, Settings{}, true, /*dataReady=*/false);
    r.open();
    r.pm->setOffDelayMs(500);
    CHECK(r.sink.saved.empty());  // nothing to persist to yet
    fake::Sink later;
    r.writer.clear();
    r.pm->onDataReady(Settings{7000, false}, later);
    CHECK(r.pm->settings() == (Settings{500, true}));
    CHECK_EQ(later.saved.size(), 1u);
    CHECK(later.saved.back() == (Settings{500, true}));
    CHECK(r.writer.sent.empty());
}

TEST(data_ready_while_silent_defers_clock_format_until_mcu_speaks) {
    Rig r(TimingConfig{}, Settings{}, true, /*dataReady=*/false);
    r.open();
    r.rx("01 00 89 55");
    r.writer.clear();
    fake::Sink later;
    r.pm->onDataReady(Settings{3000, false}, later);
    CHECK(r.writer.sent.empty());
    r.rx("75 04");
    CHECK_EQ(r.writer.count("01 34 01"), 1u);
}

TEST(off_delay_change_during_off_delay_applies_to_next_acc_off) {
    Rig r;
    r.open();
    r.rx("01 00 00 32");
    r.advance(1000);
    r.pm->setOffDelayMs(10000);
    r.advance(2000);
    CHECK(r.pm->state() == PowerState::UNPOWERED);  // the running delay kept its 3000 ms
    r.rx("01 00 00 31");
    r.rx("01 00 00 32");
    r.advance(9990);
    CHECK(r.pm->state() == PowerState::OFF_DELAY);
    r.advance(10);
    CHECK(r.pm->state() == PowerState::UNPOWERED);
}

// ---- behaviour blocked on G-MCU captures: pinned as UNVALIDATED, not changed -----------------

TEST(unvalidated_handshake_with_acc_unknown_after_restart_keeps_lock_and_logs) {
    Rig r;
    r.open();  // ACC UNKNOWN, like a fytmcud restart while ACC is off
    for (int i = 0; i < 5; ++i) r.rx("01 00 89 53");
    r.rx("01 00 89 54");
    r.rx("01 00 89 55");
    CHECK_EQ(r.writer.count("01 AA 5F"), 1u);
    CHECK_EQ(r.writer.count("01 AA 61"), 1u);
    CHECK_EQ(r.writer.count("01 AA 62"), 1u);
    CHECK(r.pm->state() == PowerState::AWAKE);
    CHECK(r.wake.held);
    CHECK(r.logger.contains(LogCode::UNVALIDATED, "with acc UNKNOWN"));
    CHECK_EQ(r.logger.count(LogCode::UNVALIDATED), 4u);  // timing line + step 1 once + steps 2, 3
}

TEST(unvalidated_step3_with_acc_on_silences_like_stock_and_logs) {
    Rig r;
    r.open();
    r.rx("01 00 00 31");
    r.rx("01 00 89 55");
    PowerStatus s = r.pm->getPowerStatus();
    CHECK(!s.txEnabled && s.powered && s.acc == Acc::ON);
    CHECK(r.logger.contains(LogCode::UNVALIDATED, "with acc ON"));
}

TEST(unvalidated_no_ready_frame_for_acc_unknown_to_on_or_during_off_delay) {
    Rig r;
    r.open();
    r.writer.clear();
    r.rx("01 00 00 31");
    r.rx("01 00 00 32");
    r.advance(1000);
    r.rx("01 00 00 31");
    CHECK_EQ(r.writer.count("01 AA 60"), 0u);
    CHECK(!r.pm->validated());
}
