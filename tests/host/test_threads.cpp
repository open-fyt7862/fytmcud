// Threaded tests (FM-H4 threaded half, settings I/O queue). Meant to run under TSan:
//   SANITIZE=thread tests/host/run_tests.sh thread_
#include <stdlib.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <thread>

#include "Fakes.h"
#include "Heartbeat.h"
#include "PowerMachine.h"
#include "SettingsQueue.h"
#include "TestMain.h"

using namespace fytmcu;
using fake::hex;

namespace {

void waitUntil(const std::function<bool()>& cond) {
    for (int i = 0; i < 5000 && !cond(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
}

}  // namespace

// The heartbeat thread reads only the atomic gate and the shared writer while the control thread
// drives the machine (port open/close, sleep silence, X3 re-enable, supervisor reads). TSan must
// report nothing; every beat is a well-formed `01 AA 55`.
TEST(thread_heartbeat_and_control_share_only_atomics_and_the_writer) {
    fake::Clock clock;  // control thread only
    fake::Writer writer;  // no clock pointer: written from both threads
    fake::WakeLock wake;
    fake::Platform platform;
    fake::Logger logger;
    fake::Listener listener;
    PowerMachine pm({clock, writer, wake, platform, logger, &listener, nullptr}, TimingConfig{}, Settings{});
    pm.start();
    pm.onPortOpened();

    std::atomic<bool> reopenWake{false};
    Heartbeat hb(writer, logger, [&] { return pm.txEnabled(); }, [&] { reopenWake = true; });
    std::atomic<bool> stop{false};
    std::thread beat([&] {
        int64_t t = 0;
        hb.start(t, t);
        int64_t d = hb.onTimer(t, t);
        while (!stop.load()) {
            t = d;
            d = hb.onTimer(t, t);
            std::this_thread::sleep_for(std::chrono::microseconds(50));
        }
    });

    for (int i = 0; i < 300; ++i) {
        clock.advance(10);
        pm.onFrame(hex("01 00 00 31"));
        pm.onFrame(hex("01 00 89 55"));  // silence
        pm.onFrame(hex("75 04"));        // X3 re-enable
        if (i % 7 == 0) {
            pm.onPortClosed();
            pm.onPortOpened();
        }
        (void)HeartbeatSupervisor::mustAbort(hb.lastTickMonoMs(), hb.lastTickMonoMs());
        (void)hb.takeReopenRequest();
        pm.poll();
    }
    stop = true;
    beat.join();

    CHECK(hb.sent() > 0);
    for (auto& s : writer.sent) {
        if (s.id == TxId::HEARTBEAT) CHECK(fake::str(s.wire) == "88 55 00 03 01 AA 55 FD");
    }
    CHECK(!reopenWake.load());
}

// FM-H4: the heartbeat keeps going while the control thread is stuck (e.g. blocked in a callback).
TEST(thread_heartbeat_runs_while_control_thread_is_blocked) {
    fake::Clock clock;
    fake::Writer writer;
    fake::WakeLock wake;
    fake::Platform platform;
    fake::Logger logger;
    PowerMachine pm({clock, writer, wake, platform, logger, nullptr, nullptr}, TimingConfig{}, Settings{});
    pm.start();
    pm.onPortOpened();

    std::mutex mu;
    std::condition_variable cv;
    bool release = false;
    std::thread control([&] {
        std::unique_lock<std::mutex> lock(mu);
        cv.wait(lock, [&] { return release; });  // stuck until the heartbeat is done
    });

    Heartbeat hb(writer, logger, [&] { return pm.txEnabled(); }, [] {});
    std::thread beat([&] {
        hb.start(0, 0);
        int64_t d = hb.onTimer(0, 0);
        for (int i = 0; i < 200; ++i) d = hb.onTimer(d, d);
    });
    beat.join();
    CHECK_EQ(hb.sent(), 201u);
    {
        std::lock_guard<std::mutex> lock(mu);
        release = true;
    }
    cv.notify_one();
    control.join();
}

// Review M4: persist() returns while the I/O thread is blocked inside a write.
TEST(thread_settings_queue_persist_never_waits_for_storage) {
    LatestSettingsQueue q(std::chrono::milliseconds(5));
    std::mutex gateMu;
    std::condition_variable gateCv;
    bool open = false;
    std::atomic<int> entered{0};
    std::mutex seenMu;
    std::vector<Settings> written;
    std::thread io([&] {
        q.run([&](const Settings& s) {
            ++entered;
            std::unique_lock<std::mutex> lock(gateMu);
            gateCv.wait(lock, [&] { return open; });
            std::lock_guard<std::mutex> l2(seenMu);
            written.push_back(s);
            return true;
        });
    });

    q.persist(Settings{1, true});
    waitUntil([&] { return entered.load() == 1; });
    CHECK_EQ(entered.load(), 1);
    // The writer is blocked; these must all return at once and coalesce.
    for (int i = 2; i <= 1000; ++i) q.persist(Settings{i, (i % 2) == 0});
    CHECK(!q.idle());
    {
        std::lock_guard<std::mutex> lock(gateMu);
        open = true;
    }
    gateCv.notify_all();
    waitUntil([&] { return q.idle(); });
    q.stop();
    io.join();

    std::lock_guard<std::mutex> l(seenMu);
    CHECK_EQ(written.size(), 2u);  // the in-flight value, then only the latest
    if (written.size() == 2) {
        CHECK(written[0] == (Settings{1, true}));
        CHECK(written[1] == (Settings{1000, true}));
    }
}

TEST(thread_settings_queue_retries_failed_write_and_newer_value_wins) {
    LatestSettingsQueue q(std::chrono::milliseconds(5));
    std::atomic<int> calls{0};
    std::mutex mu;
    Settings last{};
    std::thread io([&] {
        q.run([&](const Settings& s) {
            const int n = ++calls;
            if (n <= 2) return false;  // disk error twice
            std::lock_guard<std::mutex> lock(mu);
            last = s;
            return true;
        });
    });
    q.persist(Settings{1234, false});
    waitUntil([&] { return q.writes() == 1; });
    CHECK_EQ(q.failures(), 2u);
    {
        std::lock_guard<std::mutex> lock(mu);
        CHECK(last == (Settings{1234, false}));
    }
    q.stop();
    io.join();
}

TEST(thread_settings_queue_stop_flushes_pending_value) {
    LatestSettingsQueue q;
    std::mutex mu;
    std::vector<Settings> written;
    q.persist(Settings{42, false});
    q.stop();  // stop before the I/O thread even started
    std::thread io([&] {
        q.run([&](const Settings& s) {
            std::lock_guard<std::mutex> lock(mu);
            written.push_back(s);
            return true;
        });
    });
    io.join();
    CHECK_EQ(written.size(), 1u);
    if (!written.empty()) CHECK(written[0] == (Settings{42, false}));
}

TEST(thread_machine_to_queue_to_store_end_to_end) {
    char tmpl[] = "/tmp/fytmcud-q-XXXXXX";
    char* dir = mkdtemp(tmpl);
    CHECK(dir != nullptr);
    if (!dir) return;
    SettingsStore store(dir);
    LatestSettingsQueue q(std::chrono::milliseconds(5));
    std::thread io([&] { q.run([&](const Settings& s) { return store.save(s, nullptr); }); });

    fake::Clock clock;
    fake::Writer writer;
    fake::WakeLock wake;
    fake::Platform platform;
    fake::Logger logger;
    PowerMachine pm({clock, writer, wake, platform, logger, nullptr, nullptr}, TimingConfig{}, Settings{});
    pm.start();
    pm.setOffDelayMs(4321);  // before data is ready
    pm.onDataReady(store.load().settings, q);
    pm.setClockFormat24h(false);
    waitUntil([&] { return q.idle(); });
    q.stop();
    io.join();
    CHECK(store.load().settings == (Settings{4321, false}));
    ::unlink(store.path().c_str());
    ::rmdir(dir);
}
