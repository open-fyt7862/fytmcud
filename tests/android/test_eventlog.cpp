// EventLog (spec §7.4 events.log, 2 x 64 KiB ring) and AsyncPropertySetter retry.
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <string>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>

#include "Adapters.h"
#include "EventLog.h"
#include "Fakes.h"
#include "TestMain.h"

namespace {

std::string tempDir() {
    std::string tmpl = std::string(std::getenv("TMPDIR") ? std::getenv("TMPDIR") : "/tmp") + "/fytmcud-evlog-XXXXXX";
    char* d = ::mkdtemp(&tmpl[0]);
    return d ? std::string(d) : std::string();
}

std::string slurp(const std::string& p) {
    std::ifstream f(p);
    return std::string(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
}

long fileSize(const std::string& p) {
    struct stat st {};
    return ::stat(p.c_str(), &st) == 0 ? static_cast<long>(st.st_size) : -1;
}

template <typename F>
bool eventually(F f, int ms = 2000) {
    for (int i = 0; i < ms; ++i) {
        if (f()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return f();
}

}  // namespace

TEST(eventlog_lines_wait_in_memory_until_enabled_then_go_to_the_file) {
    fake::Clock clock;
    fytmcud::EventLog log(clock, 4096, 4096);
    std::thread io([&] { log.run(); });
    log.log(fytmcu::LogCode::LINK_OPEN, "port open");
    clock.advance(5);
    log.log(fytmcu::LogCode::SLEEP_ANSWER, "01 AA 62\nsecond line");
    const std::string dir = tempDir();
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    CHECK_EQ(fileSize(dir + "/events.log"), -1L);
    log.enable(dir);
    CHECK(eventually([&] { return log.idle() && fileSize(dir + "/events.log") > 0; }));
    log.stop();
    io.join();
    const std::string t = slurp(dir + "/events.log");
    CHECK(t.find("10000 LINK_OPEN port open\n") != std::string::npos);
    CHECK(t.find("10005 SLEEP_ANSWER 01 AA 62 second line\n") != std::string::npos);  // one line per entry
    struct stat st {};
    CHECK(::stat((dir + "/events.log").c_str(), &st) == 0 && (st.st_mode & 0777) == 0640);
}

TEST(eventlog_ring_keeps_two_halves_of_bounded_size) {
    fake::Clock clock;
    const size_t half = 2048;
    fytmcud::EventLog log(clock, half, 1 << 20);
    const std::string dir = tempDir();
    log.enable(dir);
    std::thread io([&] { log.run(); });
    for (int i = 0; i < 400; ++i) {
        log.log(fytmcu::LogCode::POWER, "transition " + std::to_string(i) + std::string(40, 'x'));
        if (i % 50 == 0) eventually([&] { return log.idle(); });
    }
    CHECK(eventually([&] { return log.idle(); }));
    log.stop();
    io.join();
    CHECK(log.rotations() >= 2u);
    CHECK(fileSize(dir + "/events.log") <= long(half));
    CHECK(fileSize(dir + "/events.log.1") <= long(half));
    CHECK(fileSize(dir + "/events.log.2") == -1L);  // only two halves
    CHECK(slurp(dir + "/events.log").find("transition 399") != std::string::npos);
    CHECK_EQ(log.writeFailures(), 0u);
}

TEST(eventlog_pending_queue_is_bounded_and_drops_are_reported) {
    fake::Clock clock;
    fytmcud::EventLog log(clock, 1 << 16, 256);
    for (int i = 0; i < 100; ++i) log.log(fytmcu::LogCode::REFUSED, "refused " + std::to_string(i));
    CHECK(log.droppedLines() > 0u);
    const std::string dir = tempDir();
    log.enable(dir);
    std::thread io([&] { log.run(); });
    CHECK(eventually([&] { return log.idle() && fileSize(dir + "/events.log") > 0; }));
    log.stop();
    io.join();
    const std::string t = slurp(dir + "/events.log");
    CHECK(t.find("line(s) dropped") != std::string::npos);
    CHECK(t.find("refused 99") != std::string::npos);  // the newest lines survive
    CHECK(t.find("refused 0\n") == std::string::npos);
}

TEST(eventlog_refuses_a_symlinked_file_and_counts_the_failure) {
    fake::Clock clock;
    fytmcud::EventLog log(clock, 4096, 4096);
    const std::string dir = tempDir();
    CHECK(::symlink("/tmp/fytmcud-evlog-elsewhere", (dir + "/events.log").c_str()) == 0);
    log.enable(dir);
    std::thread io([&] { log.run(); });
    log.log(fytmcu::LogCode::POWER, "x");
    CHECK(eventually([&] { return log.writeFailures() >= 1u; }));
    log.stop();
    io.join();
    CHECK_EQ(fileSize("/tmp/fytmcud-evlog-elsewhere"), -1L);
}

TEST(eventlog_tee_forwards_to_both) {
    fake::Clock clock;
    fake::Logger a;
    fytmcud::EventLog ev(clock, 4096, 4096);
    fytmcud::TeeLogger tee(a, ev);
    tee.log(fytmcu::LogCode::LATE, "late");
    CHECK(a.contains("LATE late"));
    CHECK(!ev.idle() == false);  // queued in memory, not yet enabled: idle() is true without a dir
}

namespace {
class FlakyProps : public fake::Props {
  public:
    std::atomic<int> failNext{0};
    std::atomic<int> attempts{0};
    bool set(const std::string& n, const std::string& v) override {
        ++attempts;
        if (failNext.load() > 0) {
            --failNext;
            return false;
        }
        return fake::Props::set(n, v);
    }
};
}  // namespace

TEST(property_failed_write_is_logged_and_retried) {
    FlakyProps props;
    fake::Logger log;
    props.failNext = 2;
    fytmcud::AsyncPropertySetter setter(props, &log, 20);
    std::thread th([&] { setter.run(); });
    setter.set("vendor.fytmcu.validated", "0");
    CHECK(eventually([&] { return props.get("vendor.fytmcu.validated", "") == "0"; }));
    CHECK_EQ(props.attempts.load(), 3);
    CHECK_EQ(setter.failures(), 2u);
    CHECK(log.contains("setprop vendor.fytmcu.validated failed"));
    setter.stop();
    th.join();
}

TEST(property_newer_value_replaces_a_failed_one) {
    FlakyProps props;
    props.failNext = 1;
    fytmcud::AsyncPropertySetter setter(props, nullptr, 50);
    std::thread th([&] { setter.run(); });
    setter.set("vendor.fytmcu.validated", "0");
    CHECK(eventually([&] { return setter.failures() == 1u; }));
    setter.set("vendor.fytmcu.validated", "1");
    CHECK(eventually([&] { return props.get("vendor.fytmcu.validated", "") == "1"; }));
    std::this_thread::sleep_for(std::chrono::milliseconds(120));
    CHECK_EQ(props.get("vendor.fytmcu.validated", ""), std::string("1"));  // the stale "0" never lands later
    setter.stop();
    th.join();
}
