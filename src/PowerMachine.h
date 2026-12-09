// Power / sleep state machine and the typed command surface of IFytMcu (spec §5.1, §5.3, §5.5,
// §7.3). Runs on the control thread. Everything that must answer the MCU (01 AA 60/5F/61/62) is
// decided here and never waits on a client.
//
// Timers are deadline based: the control thread calls poll() at nextDeadlineMs() (or earlier) and
// after every input. All time comes from the injected Clock.
//
// Thread ownership: every method except txEnabled() belongs to the control thread (spec §7.2).
// The reader thread hands frames to the control thread through a queue; binder calls are validated
// on the binder pool and then queued to the control thread too. txEnabled() is the only
// cross-thread read: it loads an atomic that the control thread stores at every change of linkUp
// or the X3 flag, so the heartbeat thread never touches the machine's plain fields.
//
// Behaviour still blocked on captures and therefore UNVALIDATED (README "Decisions"): no `01 AA 60`
// for ACC UNKNOWN->ON or ACC on during OFF_DELAY, the step-1 repeat counter rule, silence after
// step 3 while ACC is on, a handshake while ACC is UNKNOWN, prefix-matched frame lengths, and all
// §5.4 timing values (`validated` stays false until they are measured).
#pragma once

#include <atomic>
#include <cstdint>
#include <optional>
#include <string>

#include "Config.h"
#include "Encoder.h"
#include "Interfaces.h"
#include "Types.h"

namespace fytmcu {

enum class PowerState { LINK_CLOSED, AWAKE, OFF_DELAY, UNPOWERED, SLEEP_HANDSHAKE, SLEEPING };

std::string_view powerStateName(PowerState s);

constexpr int kSleepStep1RepeatsBeforeAck = 5;  // stock answers the 5th and later repeats
constexpr int64_t kWakeLockRetryMs = 100;
constexpr int64_t kWakeLockFailLogIntervalMs = 10000;
constexpr int64_t kResumeJumpMs = 1000;

struct PowerCounters {
    uint64_t framesIn = 0;
    uint64_t rawEvents = 0;
    uint64_t refused = 0;
    uint64_t writeFailures = 0;
    uint64_t txWhileDisabled = 0;  // sends dropped because txEnabled was false
    uint64_t lateSleepWork = 0;
};

class PowerMachine {
  public:
    struct Deps {
        const Clock& clock;
        FrameWriter& writer;
        WakeLock& wakeLock;
        Platform& platform;
        Logger& logger;
        StatusListener* listener = nullptr;      // may be null (no client registered)
        // Non-null when /data is already usable; otherwise null until onDataReady().
        SettingsSink* settingsSink = nullptr;
    };

    PowerMachine(Deps deps, TimingConfig timing, Settings settings);

    // Process start (§5.1 row 1): takes the ACC wake lock before the port is opened.
    void start();

    // Link.
    void onPortOpened();
    void onPortClosed();
    void onFrame(const Bytes& data);  // one parsed frame from the reader thread

    // `vendor.fytmcu.data_ready`: /data/vendor/fytmcu is readable. `loaded` is what
    // SettingsStore::load() returned (defaults on error). If a setter ran before this call the
    // in-memory value is kept and persisted; otherwise `loaded` is adopted, and a changed clock
    // format is sent at once (or when the link next allows). Later calls are ignored.
    void onDataReady(const Settings& loaded, SettingsSink& sink);

    // Timers: OFF_DELAY, prepTimeoutMs, wake-lock retry, minute change, resume monitor.
    void poll();
    std::optional<int64_t> nextDeadlineMs() const;

    // IFytMcu (validated and authorised by the binder layer before reaching here).
    PowerStatus getPowerStatus() const;
    void powerDownPrepared();
    void setOffDelayMs(int32_t ms);
    Result setClockFormat24h(bool is24h);
    Result setMasterMute(bool muted);
    Result reportAudioSource(int32_t source);
    Result sendCanBoxPayload(const Bytes& payload);

    // Heartbeat gate, safe from any thread: link up and the X3 flag set.
    bool txEnabled() const { return txGate_.load(std::memory_order_acquire); }

    // Diagnostics.
    PowerState state() const { return state_; }
    bool wakeLockHeld() const { return wakeHeld_; }
    bool waitingForPrep() const { return prepDeadline_.has_value(); }
    int sleepStep1Repeats() const { return step1Repeats_; }
    const PowerCounters& counters() const { return counters_; }
    const Settings& settings() const { return settings_; }
    bool validated() const { return timing_.validated(settings_.offDelayMs); }

  private:
    int64_t now() const { return deps_.clock.boottimeMs(); }
    void publish();
    void setState(PowerState s);
    bool send(const EncodedFrame& f);
    void sendTime();
    void wantWakeLock(bool want);
    void tryAcquireWakeLock();
    void releaseAfterPrep(const char* why);

    void onAcc(bool on);
    void onSleepStep(int step);
    void enterUnpowered();
    void checkResume();
    void updateGate();
    void persistSettings();

    Deps deps_;
    TimingConfig timing_;
    Settings settings_;
    SettingsSink* sink_ = nullptr;
    bool changedBeforeDataReady_ = false;

    PowerState state_ = PowerState::LINK_CLOSED;
    Acc acc_ = Acc::UNKNOWN;
    bool mcuOn_ = false;
    bool powered_ = true;
    bool sleeping_ = false;
    bool x3Enabled_ = true;  // stock p0.b.X3: starts true, cleared by the step-3 answer
    std::atomic<bool> txGate_{false};
    bool clockFormatOwed_ = false;
    bool linkUp_ = false;
    bool resumedPending_ = false;  // reported once in the next PowerStatus
    bool started_ = false;

    bool wakeWanted_ = false;
    bool wakeHeld_ = false;
    uint64_t wakeFailures_ = 0;
    std::optional<int64_t> wakeFailLoggedAt_;
    std::optional<int64_t> wakeRetryAt_;

    std::optional<int64_t> offDelayDeadline_;
    std::optional<int64_t> prepDeadline_;

    int step1Repeats_ = 0;

    std::optional<int64_t> resumeBaseline_;  // boottime - monotonic at entry to UNPOWERED

    bool timeSentSinceOpen_ = false;
    WallTime lastTime_{};

    PowerCounters counters_;
};

}  // namespace fytmcu
