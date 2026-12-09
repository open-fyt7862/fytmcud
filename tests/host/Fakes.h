// Deterministic fakes for the injected fytmcud interfaces.
#pragma once

#include <cstdio>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

#include "Config.h"
#include "Encoder.h"
#include "Interfaces.h"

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

// Independent test oracle for the wire format (PROTOCOL.md §2). Production code has no public
// framing function; only Encoder builds outbound bytes. This one also frames lengths > 512 so the
// parser's oversize handling can be fed.
inline Bytes frame(const Bytes& data) {
    Bytes out{0x88, 0x55, static_cast<uint8_t>((data.size() >> 8) & 0xFF), static_cast<uint8_t>(data.size() & 0xFF)};
    out.insert(out.end(), data.begin(), data.end());
    uint8_t cs = 0;
    for (size_t i = 2; i < out.size(); ++i) cs ^= out[i];
    out.push_back(cs);
    return out;
}
inline Bytes frame(const std::string& data) { return frame(hex(data)); }

class Clock : public fytmcu::Clock {
  public:
    int64_t boot = 10000;
    int64_t mono = 10000;
    std::optional<fytmcu::WallTime> wall = fytmcu::WallTime{2026, 12, 9, 2, 11, 30};

    int64_t boottimeMs() const override { return boot; }
    int64_t monotonicMs() const override { return mono; }
    std::optional<fytmcu::WallTime> wallTime() const override { return wall; }

    void advance(int64_t ms) {
        boot += ms;
        mono += ms;
    }
    void suspendFor(int64_t ms) { boot += ms; }  // CLOCK_MONOTONIC stops in suspend
};

class Writer : public fytmcu::FrameWriter {
  public:
    struct Sent {
        int64_t atMs;
        fytmcu::TxId id;
        Bytes data;
        Bytes wire;
    };
    const Clock* clock = nullptr;
    bool fail = false;
    std::vector<Sent> sent;
    int attempts = 0;

    std::mutex mu;  // the real writer serialises the heartbeat and control threads too
    bool write(const fytmcu::EncodedFrame& f) override {
        std::lock_guard<std::mutex> lock(mu);
        ++attempts;
        if (fail) return false;
        sent.push_back({clock ? clock->boot : 0, f.id(), f.data(), f.wire()});
        return true;
    }
    std::vector<std::string> dataStrings() const {
        std::vector<std::string> v;
        for (const Sent& s : sent) v.push_back(str(s.data));
        return v;
    }
    size_t count(const std::string& data) const {
        size_t n = 0;
        for (const Sent& s : sent) n += str(s.data) == data;
        return n;
    }
    void clear() { sent.clear(); }
};

class WakeLock : public fytmcu::WakeLock {
  public:
    bool available = true;
    bool held = false;
    int acquires = 0;
    int attempts = 0;
    int releases = 0;
    bool acquire() override {
        ++attempts;
        if (!available) return false;
        ++acquires;
        held = true;
        return true;
    }
    void release() override {
        ++releases;
        held = false;
    }
};

class Platform : public fytmcu::Platform {
  public:
    bool booted = true;
    int syncs = 0;
    Clock* clock = nullptr;
    int64_t syncCostMs = 0;
    void sync() override {
        ++syncs;
        if (clock) clock->advance(syncCostMs);
    }
    bool bootCompleted() const override { return booted; }
};

class Logger : public fytmcu::Logger {
  public:
    std::mutex mu;
    std::vector<std::pair<fytmcu::LogCode, std::string>> lines;
    void log(fytmcu::LogCode c, std::string_view text) override {
        std::lock_guard<std::mutex> lock(mu);
        lines.emplace_back(c, std::string(text));
    }
    bool contains(fytmcu::LogCode c, const std::string& needle) const {
        for (auto& l : lines)
            if (l.first == c && l.second.find(needle) != std::string::npos) return true;
        return false;
    }
    size_t count(fytmcu::LogCode c) const {
        size_t n = 0;
        for (auto& l : lines) n += l.first == c;
        return n;
    }
};

class Listener : public fytmcu::StatusListener {
  public:
    std::vector<fytmcu::PowerStatus> statuses;
    std::vector<fytmcu::McuEvent> events;
    void onPowerStatus(const fytmcu::PowerStatus& s) override { statuses.push_back(s); }
    void onEvent(const fytmcu::McuEvent& e) override { events.push_back(e); }
};

class Sink : public fytmcu::SettingsSink {
  public:
    std::vector<fytmcu::Settings> saved;
    void persist(const fytmcu::Settings& s) override { saved.push_back(s); }
};

}  // namespace fake
