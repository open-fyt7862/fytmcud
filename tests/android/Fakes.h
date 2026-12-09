// Fakes for the Android wrapper's injected adapters. Thread-safe where the daemon test runs real
// threads (clock, logger, port, suspend backend, properties, ticker).
#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdio>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

#include "ClientRegistry.h"
#include "ControlLoop.h"
#include "Daemon.h"
#include "Encoder.h"
#include "Interfaces.h"
#include "LinkManager.h"
#include "SuspendWakeLock.h"

namespace fake {

using fytmcu::Bytes;

inline Bytes hex(const std::string& s) {
    Bytes out;
    std::istringstream in(s);
    std::string tok;
    while (in >> tok) out.push_back(static_cast<uint8_t>(std::stoul(tok, nullptr, 16)));
    return out;
}

inline std::string str(const Bytes& b) {
    std::string s;
    char buf[4];
    for (size_t i = 0; i < b.size(); ++i) {
        std::snprintf(buf, sizeof buf, "%02X", b[i]);
        if (i) s += ' ';
        s += buf;
    }
    return s;
}

// Independent wire-format oracle (PROTOCOL.md §2).
inline Bytes frame(const Bytes& data) {
    Bytes out{0x88, 0x55, static_cast<uint8_t>((data.size() >> 8) & 0xFF), static_cast<uint8_t>(data.size() & 0xFF)};
    out.insert(out.end(), data.begin(), data.end());
    uint8_t cs = 0;
    for (size_t i = 2; i < out.size(); ++i) cs ^= out[i];
    out.push_back(cs);
    return out;
}

// Shared ordered trace of adapter calls.
class Trace {
  public:
    void add(const std::string& s) {
        std::lock_guard<std::mutex> l(mu_);
        v_.push_back(s);
    }
    std::vector<std::string> all() const {
        std::lock_guard<std::mutex> l(mu_);
        return v_;
    }
    int index(const std::string& s) const {
        std::lock_guard<std::mutex> l(mu_);
        for (size_t i = 0; i < v_.size(); ++i)
            if (v_[i] == s) return static_cast<int>(i);
        return -1;
    }
    void clear() {
        std::lock_guard<std::mutex> l(mu_);
        v_.clear();
    }

  private:
    mutable std::mutex mu_;
    std::vector<std::string> v_;
};

class Clock : public fytmcu::Clock {
  public:
    std::atomic<int64_t> boot{10000};
    std::atomic<int64_t> mono{10000};
    int64_t boottimeMs() const override { return boot.load(); }
    int64_t monotonicMs() const override { return mono.load(); }
    std::optional<fytmcu::WallTime> wallTime() const override { return fytmcu::WallTime{2026, 12, 9, 8, 7, 0}; }
    void advance(int64_t ms) {
        boot += ms;
        mono += ms;
    }
};

class Logger : public fytmcu::Logger {
  public:
    void log(fytmcu::LogCode code, std::string_view text) override {
        std::lock_guard<std::mutex> l(mu_);
        lines_.push_back(std::string(fytmcu::logCodeName(code)) + " " + std::string(text));
    }
    bool contains(const std::string& needle) const {
        std::lock_guard<std::mutex> l(mu_);
        for (const std::string& s : lines_)
            if (s.find(needle) != std::string::npos) return true;
        return false;
    }
    size_t count(const std::string& needle) const {
        std::lock_guard<std::mutex> l(mu_);
        size_t n = 0;
        for (const std::string& s : lines_)
            if (s.find(needle) != std::string::npos) ++n;
        return n;
    }

  private:
    mutable std::mutex mu_;
    std::vector<std::string> lines_;
};

// Port: records frames and the PortDriver call sequence; the test injects inbound frames.
class Port : public fytmcud::Port {
  public:
    explicit Port(Trace* trace = nullptr) : trace_(trace) {}
    std::function<void(uint64_t, const Bytes&)> onFrame;
    std::function<void(uint64_t, int)> onError;

    std::atomic<bool> openOk{true};
    std::atomic<bool> writeOk{true};

    bool write(const fytmcu::EncodedFrame& f) override {
        std::lock_guard<std::mutex> l(mu_);
        if (!isOpen_ || !writeOk.load()) return false;
        written_.push_back(f.data());
        return true;
    }
    bool open(std::string* err) override {
        rec("open");
        std::lock_guard<std::mutex> l(mu_);
        if (!openOk.load()) {
            if (err) *err = "open: No such file or directory";
            return false;
        }
        isOpen_ = true;
        return true;
    }
    void close() override {
        rec("close");
        std::lock_guard<std::mutex> l(mu_);
        isOpen_ = false;
    }
    void startReader(uint64_t g) override {
        rec("startReader");
        gen_ = g;
    }
    void stopReader() override { rec("stopReader"); }
    void resetParser() override { rec("resetParser"); }
    bool ready() const override { return readyOk.load(); }
    std::atomic<bool> readyOk{true};

    void inject(const std::string& data) {
        if (onFrame) onFrame(gen_.load(), hex(data));
    }
    void fail(int err) {
        if (onError) onError(gen_.load(), err);
    }
    std::vector<std::string> written() const {
        std::lock_guard<std::mutex> l(mu_);
        std::vector<std::string> out;
        for (const Bytes& b : written_) out.push_back(str(b));
        return out;
    }
    size_t countWritten(const std::string& data) const {
        size_t n = 0;
        for (const std::string& s : written())
            if (s == data) ++n;
        return n;
    }
    std::vector<std::string> calls() const {
        std::lock_guard<std::mutex> l(mu_);
        return calls_;
    }
    void clearCalls() {
        std::lock_guard<std::mutex> l(mu_);
        calls_.clear();
    }
    uint64_t generation() const { return gen_.load(); }

  private:
    void rec(const std::string& s) {
        {
            std::lock_guard<std::mutex> l(mu_);
            calls_.push_back(s);
        }
        if (trace_) trace_->add("port." + s);
    }
    Trace* trace_;
    mutable std::mutex mu_;
    bool isOpen_ = false;
    std::vector<Bytes> written_;
    std::vector<std::string> calls_;
    std::atomic<uint64_t> gen_{0};
};

class SuspendBackend : public fytmcud::SuspendBackend {
  public:
    explicit SuspendBackend(Trace* trace = nullptr) : trace_(trace) {}
    std::atomic<bool> available{true};
    std::atomic<int> acquires{0};
    std::atomic<int> releases{0};
    std::atomic<int> attempts{0};

    class Handle : public fytmcud::SuspendHandle {
      public:
        explicit Handle(SuspendBackend& b) : b_(b) {}
        void release() override { b_.releases++; }

      private:
        SuspendBackend& b_;
    };

    std::unique_ptr<fytmcud::SuspendHandle> acquire(const std::string& name, std::function<void()> onDeath) override {
        attempts++;
        if (trace_) trace_->add("suspend.acquire " + name);
        if (!available.load()) return nullptr;
        acquires++;
        std::lock_guard<std::mutex> l(mu_);
        deaths_.push_back(std::move(onDeath));
        lastName = name;
        return std::make_unique<Handle>(*this);
    }
    // Simulate system_suspend dying: notify the most recent handle's callback (or index i).
    void killService(size_t i = SIZE_MAX) {
        std::function<void()> f;
        {
            std::lock_guard<std::mutex> l(mu_);
            if (deaths_.empty()) return;
            f = deaths_[i == SIZE_MAX ? deaths_.size() - 1 : i];
        }
        f();
    }
    std::string lastName;

  private:
    Trace* trace_;
    std::mutex mu_;
    std::vector<std::function<void()>> deaths_;
};

class Props : public fytmcud::PropertyStore {
  public:
    std::string get(const std::string& n, const std::string& fb) const override {
        std::lock_guard<std::mutex> l(mu_);
        auto it = m_.find(n);
        return it == m_.end() ? fb : it->second;
    }
    bool set(const std::string& n, const std::string& v) override {
        {
            std::lock_guard<std::mutex> l(mu_);
            m_[n] = v;
            sets_.push_back(n + "=" + v);
        }
        cv_.notify_all();
        return true;
    }
    bool waitFor(const std::string& n, const std::string& v, int64_t timeoutMs) override {
        std::unique_lock<std::mutex> l(mu_);
        return cv_.wait_for(l, std::chrono::milliseconds(timeoutMs), [&] {
            auto it = m_.find(n);
            return it != m_.end() && it->second == v;
        });
    }
    std::vector<std::string> sets() const {
        std::lock_guard<std::mutex> l(mu_);
        return sets_;
    }

  private:
    mutable std::mutex mu_;
    std::condition_variable cv_;
    std::map<std::string, std::string> m_;
    std::vector<std::string> sets_;
};

// Heartbeat timer driven by the fake clock: waitUntil polls the clock every millisecond of real
// time, so the test advances the schedule by advancing the clock.
class Ticker : public fytmcud::HeartbeatTicker {
  public:
    explicit Ticker(const Clock& c) : clock_(c) {}
    bool waitUntil(int64_t deadline) override {
        std::unique_lock<std::mutex> l(mu_);
        while (!stop_) {
            if (clock_.boottimeMs() >= deadline) {
                ticks++;
                return true;
            }
            cv_.wait_for(l, std::chrono::milliseconds(1));
        }
        return false;
    }
    void stop() override {
        {
            std::lock_guard<std::mutex> l(mu_);
            stop_ = true;
        }
        cv_.notify_all();
    }
    bool valid() const override { return ok.load(); }
    std::atomic<bool> ok{true};
    std::atomic<int> ticks{0};

  private:
    const Clock& clock_;
    std::mutex mu_;
    std::condition_variable cv_;
    bool stop_ = false;
};

// Deterministic waiter for single-threaded ControlLoop tests: records the requested sleep.
class Waiter : public fytmcud::Waiter {
  public:
    void wait(int64_t ms) override { lastWait = ms; }
    void wake() override { wakes++; }
    int64_t lastWait = -1;
    std::atomic<int> wakes{0};
};

class Channel : public fytmcud::ClientChannel {
  public:
    explicit Channel(int k) : key_(k) {}
    const void* key() const override { return reinterpret_cast<const void*>(static_cast<intptr_t>(key_)); }
    bool onPowerStatus(const fytmcu::PowerStatus& s) override {
        std::lock_guard<std::mutex> l(mu_);
        statuses.push_back(s);
        return alive;
    }
    bool onEvent(const fytmcu::McuEvent& e) override {
        std::lock_guard<std::mutex> l(mu_);
        events.push_back(e);
        return alive;
    }
    size_t statusCount() {
        std::lock_guard<std::mutex> l(mu_);
        return statuses.size();
    }
    size_t eventCount() {
        std::lock_guard<std::mutex> l(mu_);
        return events.size();
    }
    bool alive = true;
    std::vector<fytmcu::PowerStatus> statuses;
    std::vector<fytmcu::McuEvent> events;

  private:
    int key_;
    std::mutex mu_;
};

class Platform : public fytmcu::Platform {
  public:
    void sync() override { syncs++; }
    bool bootCompleted() const override { return boot; }
    int syncs = 0;
    bool boot = true;
};

class DriverOnly : public fytmcud::PortDriver {
  public:
    bool ok = true;
    std::vector<std::string> calls;
    bool open(std::string* e) override {
        calls.push_back("open");
        if (!ok && e) *e = "ENOENT";
        return ok;
    }
    void close() override { calls.push_back("close"); }
    void startReader(uint64_t) override { calls.push_back("startReader"); }
    void stopReader() override { calls.push_back("stopReader"); }
    void resetParser() override { calls.push_back("resetParser"); }
};

}  // namespace fake
