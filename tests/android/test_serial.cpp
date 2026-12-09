// SerialPort over a pseudo-terminal: ttyS2 termios, the single write path, the reader thread with a
// stop fd, hang-up reporting. Plus the wall-clock and timing-file adapters.
#include <atomic>
#include <cerrno>
#include <chrono>
#include <fcntl.h>
#include <mutex>
#include <poll.h>
#include <string>
#include <termios.h>
#include <thread>
#include <unistd.h>
#include <vector>

#if defined(__APPLE__)
#include <util.h>
#else
#include <pty.h>
#endif

#include "Adapters.h"
#include "Encoder.h"
#include "Fakes.h"
#include "SerialPort.h"
#include "TestMain.h"

namespace {

struct Pty {
    int master = -1;
    std::string slave;
    Pty() {
        int s = -1;
        char name[128] = {};
        if (::openpty(&master, &s, name, nullptr, nullptr) == 0) {
            slave = name;
            ::close(s);
        }
    }
    ~Pty() {
        if (master >= 0) ::close(master);
    }
    fytmcu::Bytes readFor(int ms) {
        fytmcu::Bytes out;
        auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
        while (std::chrono::steady_clock::now() < end) {
            struct pollfd p {};
            p.fd = master;
            p.events = POLLIN;
            if (::poll(&p, 1, 10) > 0) {
                uint8_t b[256];
                ssize_t n = ::read(master, b, sizeof b);
                if (n > 0) out.insert(out.end(), b, b + n);
            }
        }
        return out;
    }
};

}  // namespace

TEST(serial_termios_is_115200_8n1_raw) {
    struct termios t {};
    t.c_iflag = ICRNL | IXON;
    t.c_oflag = OPOST;
    t.c_lflag = ICANON | ECHO | ISIG;
    t.c_cflag = PARENB | CSTOPB | CS7;
    fytmcud::makeMcuTermios(t);
    CHECK(fytmcud::isMcuTermios(t));
    t.c_cflag |= PARENB;
    CHECK(!fytmcud::isMcuTermios(t));
}

TEST(serial_pty_open_write_read_and_hangup) {
    Pty pty;
    CHECK(!pty.slave.empty());
    if (pty.slave.empty()) return;
    std::mutex mu;
    std::vector<std::string> frames;
    std::atomic<int> errors{0};
    std::atomic<uint64_t> errGen{0};
    fytmcud::SerialPort port(
        pty.slave,
        [&](uint64_t, const fytmcu::Bytes& d) {
            std::lock_guard<std::mutex> l(mu);
            frames.push_back(fake::str(d));
        },
        [&](uint64_t g, int) {
            errGen = g;
            errors++;
        });
    CHECK(!port.write(fytmcu::Encoder::heartbeat()));  // closed: refused, no crash
    std::string err;
    CHECK(port.open(&err));

    // The termios the daemon applied is visible on the slave.
    int probe = ::open(pty.slave.c_str(), O_RDWR | O_NOCTTY | O_NONBLOCK);
    struct termios t {};
    CHECK(probe >= 0 && ::tcgetattr(probe, &t) == 0);
    CHECK(fytmcud::isMcuTermios(t));
    if (probe >= 0) ::close(probe);

    port.resetParser();
    port.startReader(7);
    CHECK(port.write(fytmcu::Encoder::heartbeat()));
    CHECK_EQ(fake::str(pty.readFor(100)), fake::str(fake::frame(fake::hex("01 AA 55"))));

    fytmcu::Bytes in = fake::frame(fake::hex("01 00 00 31"));
    fytmcu::Bytes noise = {0x00, 0x13};
    noise.insert(noise.end(), in.begin(), in.end());
    CHECK(::write(pty.master, noise.data(), noise.size()) == static_cast<ssize_t>(noise.size()));
    for (int i = 0; i < 500; ++i) {
        {
            std::lock_guard<std::mutex> l(mu);
            if (!frames.empty()) break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    {
        std::lock_guard<std::mutex> l(mu);
        CHECK_EQ(frames.size(), 1u);
        if (!frames.empty()) CHECK_EQ(frames[0], std::string("01 00 00 31"));
    }

    // Stop for a reopen returns promptly even with no data.
    auto t0 = std::chrono::steady_clock::now();
    port.stopReader();
    CHECK(std::chrono::steady_clock::now() - t0 < std::chrono::milliseconds(500));
    CHECK_EQ(errors.load(), 0);
    port.close();
    CHECK(!port.write(fytmcu::Encoder::heartbeat()));
}

TEST(adapters_shipped_timing_file_is_valid_and_unvalidated) {
    const char* path = std::getenv("FYTMCUD_ANDROID_DIR");
    std::string file = std::string(path ? path : "../../android") + "/etc/fyt-6315.json";
    fytmcu::TimingParse p = fytmcud::loadTimingFile(file);
    CHECK_EQ(p.error, std::string());
    CHECK(!p.config.validated(3000));  // every gate value is null: profile unvalidated
    CHECK(!p.config.prepBudgetMs && !p.config.heartbeatSilenceMs && !p.config.restartGapMs);
}

TEST(adapters_wall_time_is_absent_until_the_clock_is_set) {
    CHECK(!fytmcud::wallTimeFromEpoch(0).has_value());
    CHECK(!fytmcud::wallTimeFromEpoch(1546300800).has_value());  // 2019
    auto w = fytmcud::wallTimeFromEpoch(1796000000);              // late 2026
    CHECK(w.has_value());
    if (w) CHECK(w->year == 2026 || w->year == 2027);
}

TEST(adapters_validated_publisher_writes_on_change_only) {
    fake::Props props;
    fytmcud::AsyncPropertySetter setter(props);
    fytmcud::ValidatedPublisher pub(setter);
    std::thread th([&] { setter.run(); });
    pub.update(false);
    pub.update(false);
    pub.update(true);
    for (int i = 0; i < 500 && !(setter.idle() && props.get("vendor.fytmcu.validated", "") == "1"); ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    setter.stop();
    th.join();
    CHECK_EQ(props.get("vendor.fytmcu.validated", ""), std::string("1"));
    CHECK(props.sets().size() <= 2u);  // coalesced latest value; never a repeat of the same value
}

TEST(adapters_platform_reads_boot_completed) {
    fake::Props props;
    int syncs = 0;
    fytmcud::PropertyPlatform p(props, [&] { ++syncs; });
    CHECK(!p.bootCompleted());
    props.set("sys.boot_completed", "1");
    CHECK(p.bootCompleted());
    p.sync();
    CHECK_EQ(syncs, 1);
}

TEST(serial_hangup_is_reported_once_and_no_data_is_not_a_hangup) {
    Pty pty;
    CHECK(!pty.slave.empty());
    if (pty.slave.empty()) return;
    std::atomic<int> errors{0};
    std::atomic<uint64_t> errGen{0};
    fytmcud::SerialPort port(
        pty.slave, [](uint64_t, const fytmcu::Bytes&) {},
        [&](uint64_t g, int) {
            errGen = g;
            errors++;
        });
    std::string err;
    CHECK(port.ready());
    CHECK(port.open(&err));
    port.startReader(3);
    std::this_thread::sleep_for(std::chrono::milliseconds(100));  // idle line: no error, no reopen
    CHECK_EQ(errors.load(), 0);
    ::close(pty.master);  // the other end goes away: POLLHUP / EIO
    pty.master = -1;
    for (int i = 0; i < 1000 && errors.load() == 0; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    CHECK_EQ(errors.load(), 1);
    CHECK_EQ(errGen.load(), 3u);
    port.stopReader();  // the reader already exited; join returns
    port.close();
}
