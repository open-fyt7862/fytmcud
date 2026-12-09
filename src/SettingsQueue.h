// Non-blocking settings persistence (spec §7.4, review M4).
//
// persist() runs on the control thread and only stores the latest value under a short mutex.
// An I/O thread runs run(), which writes values with the injected writer (SettingsStore::save in
// the daemon). Values are coalesced: a burst of changes produces at most one write in flight plus
// one pending latest value. A failed write is retried after retryMs unless a newer value arrives
// first. stop() makes run() write any pending value once more and return.
#pragma once

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>

#include "Config.h"
#include "Interfaces.h"

namespace fytmcu {

class LatestSettingsQueue : public SettingsSink {
  public:
    using WriteFn = std::function<bool(const Settings&)>;

    explicit LatestSettingsQueue(std::chrono::milliseconds retry = std::chrono::milliseconds(1000))
        : retry_(retry) {}

    // Control thread. Never blocks on I/O.
    void persist(const Settings& s) override;

    // I/O thread. Returns after stop().
    void run(const WriteFn& write);
    void stop();

    // Any thread (diagnostics).
    uint64_t writes() const;
    uint64_t failures() const;
    bool idle() const;  // nothing pending and nothing being written

  private:
    std::chrono::milliseconds retry_;
    mutable std::mutex mu_;
    std::condition_variable cv_;
    std::optional<Settings> pending_;
    uint64_t generation_ = 0;  // bumped by every persist()
    bool writing_ = false;
    bool stop_ = false;
    uint64_t writes_ = 0;
    uint64_t failures_ = 0;
};

}  // namespace fytmcu
