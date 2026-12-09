// Daemon lifecycle with fake adapters and real threads: startup order, heartbeat, frames, data
// ready, validated property, reader-error reopen, clean stop.
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <memory>
#include <string>
#include <thread>
#include <unistd.h>

#include "Daemon.h"
#include "Fakes.h"
#include "TestMain.h"
#include "WrapperConfig.h"

namespace {

std::string tempDir() {
    std::string tmpl = std::string(std::getenv("TMPDIR") ? std::getenv("TMPDIR") : "/tmp") + "/fytmcud-android-XXXXXX";
    char* d = ::mkdtemp(&tmpl[0]);
    return d ? std::string(d) : std::string();
}

template <typename F>
bool eventually(F f, int ms = 2000) {
    for (int i = 0; i < ms; ++i) {
        if (f()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return f();
}

struct World {
    fake::Trace trace;
    fake::Clock clock;
    fake::Logger log;
    fake::Props props;
    fake::SuspendBackend suspend{&trace};
    fake::Ticker ticker{clock};
    fake::Port* port = nullptr;
    std::atomic<int> aborts{0};
    std::string dir = tempDir();
    std::string timing;

    fytmcud::DaemonEnv env() {
        timing = dir + "/fyt-6315.json";
        std::ofstream(timing) << "{\"version\": 1, \"prepBudgetMs\": null, \"cutAfterAccOffMs\": null, "
                                 "\"readyDeadlineMs\": null, \"heartbeatSilenceMs\": null, \"restartGapMs\": null}";
        return fytmcud::DaemonEnv{
            clock,
            log,
            props,
            suspend,
            ticker,
            [this](std::function<void(uint64_t, const fytmcu::Bytes&)> onFrame,
                   std::function<void(uint64_t, int)> onError) -> std::unique_ptr<fytmcud::Port> {
                auto p = std::make_unique<fake::Port>(&trace);
                p->onFrame = std::move(onFrame);
                p->onError = std::move(onError);
                port = p.get();
                return p;
            },
            [](const std::string&) { return 0; },
            [] {},
            [this] { ++aborts; },
            timing,
            dir,
            false,
            [this](const std::string& s) { trace.add("step." + s); },
        };
    }
};

}  // namespace

TEST(daemon_startup_order_wakelock_port_heartbeat_then_binder) {
    World w;
    fytmcud::Daemon d(w.env());
    d.start();
    const fake::Trace& t = w.trace;
    CHECK(t.index("step.config") < t.index("step.wakelock"));
    CHECK(t.index("suspend.acquire fytmcud_acc") > t.index("step.wakelock"));
    CHECK(t.index("suspend.acquire fytmcud_acc") < t.index("port.open"));  // §5.5: lock before port
    CHECK(t.index("port.open") < t.index("step.heartbeat"));
    CHECK(t.index("step.heartbeat") < t.index("step.control"));
    CHECK(t.index("step.control") < t.index("step.ready-for-binder"));
    CHECK(eventually([&] { return w.port->countWritten("01 AA 55") >= 1; }));  // first beat at once
    CHECK(w.log.contains("bench only"));
    CHECK(w.log.contains("CAN allowlist 0 rules"));
    CHECK(w.log.contains("UNVALIDATED"));
    d.stop();
}

TEST(daemon_heartbeat_keeps_period_while_the_control_thread_is_blocked) {
    World w;
    fytmcud::Daemon d(w.env());
    d.start();
    CHECK(eventually([&] { return w.port->countWritten("01 AA 55") >= 1; }));
    std::atomic<bool> release{false};
    CHECK(d.loop().post([&] {
        while (!release.load()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }));
    for (int i = 0; i < 3; ++i) {
        const size_t before = w.port->countWritten("01 AA 55");
        w.clock.advance(1000);
        CHECK(eventually([&] { return w.port->countWritten("01 AA 55") == before + 1; }));
    }
    release = true;
    d.stop();
    CHECK_EQ(w.aborts.load(), 0);
}

TEST(daemon_frames_flow_to_the_core_and_answers_go_out) {
    World w;
    fytmcud::Daemon d(w.env());
    d.start();
    w.port->inject("01 00 00 01");  // McuPower(on)
    CHECK(eventually([&] { return w.port->countWritten("01 AA 60") == 1; }));
    d.stop();
}

TEST(daemon_validated_property_is_published_as_zero) {
    World w;
    fytmcud::Daemon d(w.env());
    d.start();
    CHECK(eventually([&] { return w.props.get(fytmcud::kPropValidated, "") == "0"; }));
    d.stop();
    for (const std::string& s : w.props.sets()) CHECK(s.rfind("vendor.fytmcu.", 0) == 0);
}

TEST(daemon_data_ready_loads_and_persists_settings) {
    World w;
    {
        std::ofstream(w.dir + "/settings.json") << "{\"offDelayMs\": 4500, \"clock24h\": false}";
    }
    fytmcud::Daemon d(w.env());
    d.start();
    CHECK(eventually([&] { return w.port->countWritten("01 34 00") >= 1; }));  // default 24 h at link open
    w.props.set(fytmcud::kPropDataReady, "1");
    CHECK(eventually([&] { return w.port->countWritten("01 34 01") >= 1; }));  // adopted 12 h from the file
    CHECK(eventually([&] { return w.log.contains("offDelayMs=4500"); }));
    d.stop();
}

TEST(daemon_reader_error_reopens_the_port) {
    World w;
    fytmcud::Daemon d(w.env());
    d.start();
    CHECK(eventually([&] { return w.port->generation() == 1; }));
    w.port->fail(5);
    CHECK(eventually([&] { return w.port->generation() == 2; }));
    CHECK(w.log.contains("reopen /dev/ttyS2: reader"));
    d.stop();
}

TEST(daemon_supervisor_aborts_when_heartbeat_thread_stalls) {
    World w;
    fytmcud::Daemon d(w.env());
    d.start();
    CHECK(eventually([&] { return w.port->countWritten("01 AA 55") >= 1; }));
    // Only MONOTONIC moves: the BOOTTIME timer never fires, i.e. the heartbeat thread is stuck.
    w.clock.mono += 3500;
    d.loop().wake();
    CHECK(eventually([&] { return w.aborts == 1; }));
    d.stop();
}

TEST(daemon_missing_timing_file_runs_unvalidated) {
    World w;
    fytmcud::DaemonEnv env = w.env();
    env.timingPath = w.dir + "/missing.json";
    fytmcud::Daemon d(env);
    CHECK(!d.timing().error.empty());
    CHECK(!d.timing().config.validated(3000));
    d.start();
    CHECK(eventually([&] { return w.log.contains("timing file:"); }));
    d.stop();
}

TEST(daemon_refuses_to_start_without_its_wakeup_fds) {
    for (int which = 0; which < 2; ++which) {
        World w;
        fytmcud::Daemon d(w.env());
        if (which == 0) w.ticker.ok = false;
        if (which == 1) w.port->readyOk = false;
        CHECK(!d.start());
        CHECK(w.trace.index("step.wakelock") < 0);  // nothing past the fd check ran
        CHECK(w.port->calls().empty());
        CHECK(w.log.contains("startup refused"));
        CHECK(!d.start());  // stays refused
        d.stop();           // no thread to join; returns at once
    }
}

TEST(daemon_heartbeat_aborts_when_the_control_thread_stalls) {
    World w;
    fytmcud::Daemon d(w.env());
    CHECK(d.start());
    CHECK(eventually([&] { return d.loop().lastIterationMonoMs() != 0; }));
    std::atomic<bool> release{false};
    CHECK(d.loop().post([&] {
        while (!release.load()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }));
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    w.clock.advance(5100);  // tick: stale -> wake only
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    CHECK_EQ(w.aborts.load(), 0);
    w.clock.advance(1000);  // next tick: still stale -> abort
    CHECK(eventually([&] { return w.aborts.load() == 1; }));
    CHECK(w.log.contains("control thread stalled"));
    release = true;
    d.stop();
}

TEST(daemon_healthy_control_thread_is_not_mistaken_for_a_stall) {
    World w;
    fytmcud::Daemon d(w.env());
    CHECK(d.start());
    CHECK(eventually([&] { return d.loop().lastIterationMonoMs() != 0; }));
    // Fake time runs far ahead of the loop's real-time wait, so its stamp goes stale (> 5 s) while it
    // is healthy. Steps of 2.9 s stay under the 3 s heartbeat supervisor whichever thread wakes first.
    for (int i = 0; i < 4; ++i) {
        w.clock.advance(2900);
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    CHECK_EQ(w.aborts.load(), 0);
    d.stop();
}

TEST(daemon_events_log_is_written_after_data_ready) {
    World w;
    fytmcud::Daemon d(w.env());
    CHECK(d.start());
    w.port->inject("01 00 00 01");
    CHECK(eventually([&] { return w.port->countWritten("01 AA 60") == 1; }));
    std::ifstream before(w.dir + "/events.log");
    CHECK(!before.good());  // nothing on /data before data_ready
    w.props.set(fytmcud::kPropDataReady, "1");
    std::string text;
    CHECK(eventually([&] {
        std::ifstream f(w.dir + "/events.log");
        text.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
        return text.find("LINK_OPEN") != std::string::npos && text.find("data ready") != std::string::npos;
    }));
    CHECK(text.find("START fytmcud core start") != std::string::npos);  // early lines were kept
    d.stop();
}
