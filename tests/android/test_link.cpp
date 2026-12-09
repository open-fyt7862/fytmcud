// LinkManager: bounded open/reopen of /dev/ttyS2.
#include <string>
#include <vector>

#include "Fakes.h"
#include "LinkManager.h"
#include "TestMain.h"

using fytmcud::LinkManager;

namespace {

struct Rig {
    fake::DriverOnly driver;
    fake::Logger log;
    std::vector<std::string> events;
    LinkManager link;
    Rig()
        : link(
              driver, log,
              [this] {
                  driver.calls.push_back("pm.onPortOpened");
              },
              [this] { driver.calls.push_back("pm.onPortClosed"); }) {}
};

}  // namespace

TEST(link_initial_open_starts_reader_after_parser_reset) {
    Rig r;
    r.link.openInitial(0);
    CHECK(r.link.up());
    CHECK_EQ(r.link.generation(), 1u);
    std::vector<std::string> want = {"open", "resetParser", "startReader", "pm.onPortOpened"};
    CHECK(r.driver.calls == want);
}

TEST(link_reopen_sequence_order) {
    Rig r;
    r.link.openInitial(0);
    r.driver.calls.clear();
    r.link.requestReopen(5000, "heartbeat");
    std::vector<std::string> want = {"stopReader", "close",       "pm.onPortClosed",
                                     "open",       "resetParser", "startReader", "pm.onPortOpened"};
    CHECK(r.driver.calls == want);
    CHECK_EQ(r.link.generation(), 2u);
    CHECK_EQ(r.link.reopens(), 1u);
}

TEST(link_failed_open_backs_off_and_is_bounded) {
    Rig r;
    r.driver.ok = false;
    r.link.openInitial(0);
    CHECK(!r.link.up());
    std::vector<int64_t> gaps;
    int64_t now = 0;
    for (int i = 0; i < 8; ++i) {
        CHECK(r.link.nextDeadlineMs().has_value());
        const int64_t next = *r.link.nextDeadlineMs();
        gaps.push_back(next - now);
        r.link.poll(next - 1);  // early: no attempt
        now = next;
        r.link.poll(now);
    }
    std::vector<int64_t> want = {100, 200, 400, 800, 1000, 1000, 1000, 1000};
    CHECK(gaps == want);
    CHECK_EQ(r.link.openFailures(), 9u);
    CHECK_EQ(r.log.count("open failed"), 1u);  // first failure, then at most one line per 10 s
    r.driver.ok = true;
    r.link.poll(*r.link.nextDeadlineMs());
    CHECK(r.link.up());
    CHECK(!r.link.nextDeadlineMs().has_value());
    CHECK(r.log.contains("open after"));
}

TEST(link_reopen_failure_reports_link_down_then_retries) {
    Rig r;
    r.link.openInitial(0);
    r.driver.ok = false;
    r.driver.calls.clear();
    r.link.requestReopen(100, "reader");
    CHECK(!r.link.up());
    CHECK_EQ(r.driver.calls[2], std::string("pm.onPortClosed"));
    CHECK_EQ(*r.link.nextDeadlineMs(), 200);
    r.link.requestReopen(150, "heartbeat again");  // already retrying: no extra attempt
    CHECK_EQ(r.link.reopens(), 1u);
}

TEST(link_stale_reader_error_is_ignored) {
    Rig r;
    r.link.openInitial(0);
    r.link.requestReopen(10, "x");
    CHECK_EQ(r.link.generation(), 2u);
    r.link.onReaderError(1, 5, 20);  // from the replaced port
    CHECK_EQ(r.link.reopens(), 1u);
    r.link.onReaderError(2, 5, 20);
    CHECK_EQ(r.link.reopens(), 2u);
}
