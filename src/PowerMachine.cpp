#include "PowerMachine.h"

#include <algorithm>
#include <string>

#include "Fyt6315Protocol.h"

namespace fytmcu {

std::string_view logCodeName(LogCode c) {
    switch (c) {
        case LogCode::START: return "START";
        case LogCode::UNVALIDATED: return "UNVALIDATED";
        case LogCode::LINK_OPEN: return "LINK_OPEN";
        case LogCode::LINK_CLOSE: return "LINK_CLOSE";
        case LogCode::POWER: return "POWER";
        case LogCode::SLEEP_STEP: return "SLEEP_STEP";
        case LogCode::SLEEP_ANSWER: return "SLEEP_ANSWER";
        case LogCode::RESET_NOTICE: return "RESET_NOTICE";
        case LogCode::FACTORY_RESET_IGNORED: return "FACTORY_RESET_IGNORED";
        case LogCode::REFUSED: return "REFUSED";
        case LogCode::WRITE_FAIL: return "WRITE_FAIL";
        case LogCode::REOPEN: return "REOPEN";
        case LogCode::LATE: return "LATE";
        case LogCode::WAKELOCK: return "WAKELOCK";
        case LogCode::RESUMED: return "RESUMED";
        case LogCode::SETTINGS: return "SETTINGS";
    }
    return "?";
}

std::string_view powerStateName(PowerState s) {
    switch (s) {
        case PowerState::LINK_CLOSED: return "LINK_CLOSED";
        case PowerState::AWAKE: return "AWAKE";
        case PowerState::OFF_DELAY: return "OFF_DELAY";
        case PowerState::UNPOWERED: return "UNPOWERED";
        case PowerState::SLEEP_HANDSHAKE: return "SLEEP_HANDSHAKE";
        case PowerState::SLEEPING: return "SLEEPING";
    }
    return "?";
}

namespace {
bool sameMinute(const WallTime& a, const WallTime& b) {
    return a.year == b.year && a.month == b.month && a.day == b.day && a.hour == b.hour && a.minute == b.minute;
}
}  // namespace

PowerMachine::PowerMachine(Deps deps, TimingConfig timing, Settings settings)
    : deps_(deps), timing_(timing), settings_(settings), sink_(deps.settingsSink) {
    settings_.offDelayMs = clampOffDelayMs(settings_.offDelayMs);
}

void PowerMachine::updateGate() { txGate_.store(linkUp_ && x3Enabled_, std::memory_order_release); }

void PowerMachine::start() {
    if (started_) return;
    started_ = true;
    deps_.logger.log(LogCode::START, "fytmcud core start");
    std::vector<std::string> problems = timing_.problems(settings_.offDelayMs);
    if (!problems.empty()) {
        std::string text = "UNVALIDATED:";
        for (const std::string& p : problems) text += " [" + p + "]";
        deps_.logger.log(LogCode::UNVALIDATED, text);
    }
    acc_ = Acc::UNKNOWN;
    powered_ = true;
    wantWakeLock(true);  // before the port is opened (§5.5)
}

// ---- helpers ---------------------------------------------------------------------------------

void PowerMachine::publish() {
    if (!deps_.listener) return;  // keep `resumed` pending until a listener has seen it
    deps_.listener->onPowerStatus(getPowerStatus());
    resumedPending_ = false;
}

void PowerMachine::setState(PowerState s) {
    if (s == state_) return;
    deps_.logger.log(LogCode::POWER,
                     std::string(powerStateName(state_)) + " -> " + std::string(powerStateName(s)));
    state_ = s;
}

bool PowerMachine::send(const EncodedFrame& f) {
    if (!linkUp_ || !x3Enabled_) {
        ++counters_.txWhileDisabled;
        return false;
    }
    if (!deps_.writer.write(f)) {
        ++counters_.writeFailures;
        deps_.logger.log(LogCode::WRITE_FAIL, "control write failed");
        return false;
    }
    return true;
}

void PowerMachine::sendTime() {
    std::optional<WallTime> wt = deps_.clock.wallTime();
    if (!wt) return;
    if (timeSentSinceOpen_ && sameMinute(*wt, lastTime_)) return;
    std::optional<EncodedFrame> f = Encoder::time(*wt);
    if (!f) return;  // clock outside 2000..2099 or invalid: send nothing
    if (send(*f)) {
        timeSentSinceOpen_ = true;
        lastTime_ = *wt;
    }
}

void PowerMachine::wantWakeLock(bool want) {
    wakeWanted_ = want;
    if (want) {
        if (!wakeHeld_) tryAcquireWakeLock();
        return;
    }
    wakeRetryAt_.reset();
    if (wakeHeld_) {
        deps_.wakeLock.release();
        wakeHeld_ = false;
        deps_.logger.log(LogCode::WAKELOCK, "released fytmcud_acc");
    }
}

void PowerMachine::tryAcquireWakeLock() {
    const int64_t t = now();
    if (deps_.wakeLock.acquire()) {
        wakeHeld_ = true;
        wakeRetryAt_.reset();
        if (wakeFailures_ > 0) {
            deps_.logger.log(LogCode::WAKELOCK,
                             "acquired fytmcud_acc after " + std::to_string(wakeFailures_) + " failed attempts");
        } else {
            deps_.logger.log(LogCode::WAKELOCK, "acquired fytmcud_acc");
        }
        wakeFailures_ = 0;
        wakeFailLoggedAt_.reset();
        return;
    }
    ++wakeFailures_;
    wakeRetryAt_ = t + kWakeLockRetryMs;
    // First failure is logged at once, then at most one line per 10 s while it keeps failing.
    if (!wakeFailLoggedAt_ || t - *wakeFailLoggedAt_ >= kWakeLockFailLogIntervalMs) {
        deps_.logger.log(LogCode::WAKELOCK, "acquire fytmcud_acc failed (" + std::to_string(wakeFailures_) +
                                                " attempts); retrying every 100 ms");
        wakeFailLoggedAt_ = t;
    }
}

void PowerMachine::releaseAfterPrep(const char* why) {
    prepDeadline_.reset();
    deps_.logger.log(LogCode::POWER, std::string("power-down prep done: ") + why);
    wantWakeLock(false);
}

// ---- link ------------------------------------------------------------------------------------

void PowerMachine::onPortOpened() {
    // Opening (or reopening) the port does not touch the X3 flag: after a sleep answer the link
    // stays silent until the MCU speaks, even across a heartbeat-requested reopen (stock rule).
    linkUp_ = true;
    updateGate();
    timeSentSinceOpen_ = false;
    if (state_ == PowerState::LINK_CLOSED) setState(PowerState::AWAKE);
    deps_.logger.log(LogCode::LINK_OPEN, x3Enabled_ ? "port open" : "port open, silent after sleep");
    if (x3Enabled_) {
        clockFormatOwed_ = false;
        sendTime();
        send(Encoder::clockFormat(settings_.clock24h));
    } else {
        clockFormatOwed_ = true;  // goes out when the MCU speaks
    }
    publish();
}

void PowerMachine::onPortClosed() {
    linkUp_ = false;
    updateGate();
    deps_.logger.log(LogCode::LINK_CLOSE, "port closed");
    publish();
}

void PowerMachine::onFrame(const Bytes& data) {
    ++counters_.framesIn;
    // Detect a suspend before anything in this frame (e.g. ACC on) can end the resume monitor.
    checkResume();
    bool statusDirty = false;
    if (!x3Enabled_) {  // stock X3: every received frame re-enables sending
        x3Enabled_ = true;
        updateGate();
        statusDirty = true;
        if (linkUp_ && clockFormatOwed_) {
            clockFormatOwed_ = false;
            send(Encoder::clockFormat(settings_.clock24h));
        }
    }

    if (isFactoryResetRequest(data))
        deps_.logger.log(LogCode::FACTORY_RESET_IGNORED, "01 00 21 40 received; no action");
    if (isMcuOffCounterReset(data)) step1Repeats_ = 0;

    std::optional<McuEvent> ev = decodeEvent(data, now() * 1000000);
    if (ev) {
        switch (ev->type) {
            case McuEventType::MCU_POWER:
                mcuOn_ = ev->flag;
                if (ev->flag) send(Encoder::ready());
                statusDirty = true;
                break;
            case McuEventType::ACC:
                if (statusDirty) publish();
                statusDirty = false;
                onAcc(ev->flag);
                break;
            case McuEventType::STANDBY:
                deps_.logger.log(LogCode::POWER, ev->flag ? "MCU standby on" : "MCU standby off");
                break;
            case McuEventType::SLEEP_STEP:
                if (statusDirty) publish();
                statusDirty = false;
                onSleepStep(ev->a);
                break;
            case McuEventType::RESET_NOTICE:
                deps_.platform.sync();
                deps_.logger.log(LogCode::RESET_NOTICE, "06 20 " + std::to_string(ev->a));
                break;
            case McuEventType::RAW:
                ++counters_.rawEvents;
                break;
            default:
                break;
        }
        if (statusDirty) publish();
        if (deps_.listener) deps_.listener->onEvent(*ev);
    } else if (statusDirty) {
        publish();
    }
    poll();
}

// ---- power -----------------------------------------------------------------------------------

void PowerMachine::onAcc(bool on) {
    if (on) {
        acc_ = Acc::ON;
        switch (state_) {
            case PowerState::OFF_DELAY:
                offDelayDeadline_.reset();  // nothing was switched off
                setState(PowerState::AWAKE);
                break;
            case PowerState::UNPOWERED:
            case PowerState::SLEEP_HANDSHAKE:
            case PowerState::SLEEPING:
                checkResume();  // never drop a pending resume when ACC wins the race
                send(Encoder::ready());
                prepDeadline_.reset();
                wantWakeLock(true);
                powered_ = true;
                sleeping_ = false;
                resumeBaseline_.reset();
                setState(PowerState::AWAKE);
                break;
            case PowerState::AWAKE:
            case PowerState::LINK_CLOSED:
                break;
        }
        publish();
        return;
    }

    acc_ = Acc::OFF;
    publish();  // at once, before the delay
    if (state_ == PowerState::AWAKE) {
        offDelayDeadline_ = now() + settings_.offDelayMs;
        setState(PowerState::OFF_DELAY);
    }
}

void PowerMachine::enterUnpowered() {
    powered_ = false;
    setState(PowerState::UNPOWERED);
    resumeBaseline_ = deps_.clock.boottimeMs() - deps_.clock.monotonicMs();
    prepDeadline_ = now() + timing_.prepTimeoutMs(settings_.offDelayMs);
    publish();
}

void PowerMachine::onSleepStep(int step) {
    deps_.logger.log(LogCode::SLEEP_STEP, "step " + std::to_string(step));
    // UNVALIDATED (G-MCU-2/3): a handshake while not powered down (ACC on, or ACC UNKNOWN after a
    // fytmcud restart) is answered exactly like stock, but the wake lock stays held because nothing
    // reported ACC off. Logged so captures can decide; no new behaviour is guessed.
    const bool poweredDownPath = state_ == PowerState::UNPOWERED || state_ == PowerState::SLEEP_HANDSHAKE ||
                                 state_ == PowerState::SLEEPING;
    if (!poweredDownPath && (step != 1 || step1Repeats_ == 0)) {
        const char* acc = acc_ == Acc::ON ? "ON" : acc_ == Acc::OFF ? "OFF" : "UNKNOWN";
        deps_.logger.log(LogCode::UNVALIDATED, "sleep step " + std::to_string(step) + " in state " +
                                                   std::string(powerStateName(state_)) + " with acc " + acc +
                                                   " (G-MCU-2)");
    }
    if (!sleeping_) {
        sleeping_ = true;
        publish();
    }
    if (state_ == PowerState::UNPOWERED) setState(PowerState::SLEEP_HANDSHAKE);

    switch (step) {
        case 1:
            ++step1Repeats_;
            if (step1Repeats_ >= kSleepStep1RepeatsBeforeAck) {
                if (send(*Encoder::sleepAck(1))) deps_.logger.log(LogCode::SLEEP_ANSWER, "01 AA 5F");
            }
            break;
        case 2:
            if (send(*Encoder::sleepAck(2))) deps_.logger.log(LogCode::SLEEP_ANSWER, "01 AA 61");
            break;
        case 3: {
            if (!deps_.platform.bootCompleted()) {
                deps_.logger.log(LogCode::SLEEP_ANSWER, "step 3 before boot completed: no answer");
                break;
            }
            const int64_t t0 = now();
            if (send(*Encoder::sleepAck(3))) deps_.logger.log(LogCode::SLEEP_ANSWER, "01 AA 62");
            deps_.platform.sync();
            x3Enabled_ = false;  // heartbeat and all sends stop until the MCU speaks
            updateGate();
            if (state_ == PowerState::SLEEP_HANDSHAKE) setState(PowerState::SLEEPING);
            const int64_t spent = now() - t0;
            if (timing_.prepBudgetMs && spent * 10 > static_cast<int64_t>(*timing_.prepBudgetMs) * 7) {
                ++counters_.lateSleepWork;
                deps_.logger.log(LogCode::LATE, "sleep work took " + std::to_string(spent) + " ms");
            }
            publish();
            break;
        }
        default:
            break;
    }
}

void PowerMachine::poll() {
    const int64_t t = now();

    if (wakeWanted_ && !wakeHeld_ && wakeRetryAt_ && t >= *wakeRetryAt_) tryAcquireWakeLock();

    if (offDelayDeadline_ && t >= *offDelayDeadline_) {
        offDelayDeadline_.reset();
        if (acc_ != Acc::ON && state_ == PowerState::OFF_DELAY) enterUnpowered();
    }

    if (prepDeadline_ && t >= *prepDeadline_) releaseAfterPrep("prepTimeoutMs");

    checkResume();

    if (linkUp_ && x3Enabled_) sendTime();
}

void PowerMachine::checkResume() {
    if (!resumeBaseline_) return;
    const int64_t offset = deps_.clock.boottimeMs() - deps_.clock.monotonicMs();
    if (offset - *resumeBaseline_ > kResumeJumpMs) {
        resumeBaseline_ = offset;
        resumedPending_ = true;
        deps_.logger.log(LogCode::RESUMED, "suspend detected");
        publish();
    }
}

std::optional<int64_t> PowerMachine::nextDeadlineMs() const {
    std::optional<int64_t> best;
    auto consider = [&](const std::optional<int64_t>& d) {
        if (d && (!best || *d < *best)) best = d;
    };
    consider(wakeRetryAt_);
    consider(offDelayDeadline_);
    consider(prepDeadline_);
    if (linkUp_ || resumeBaseline_) consider(now() + 1000);  // minute change, resume monitor
    return best;
}

// ---- IFytMcu ---------------------------------------------------------------------------------

PowerStatus PowerMachine::getPowerStatus() const {
    PowerStatus s;
    s.acc = acc_;
    s.mcuOn = mcuOn_;
    s.powered = powered_;
    s.sleeping = sleeping_;
    s.txEnabled = linkUp_ && x3Enabled_;
    s.linkUp = linkUp_;
    s.resumed = resumedPending_;
    s.validated = validated();
    s.timeNs = now() * 1000000;
    return s;
}

void PowerMachine::powerDownPrepared() {
    if (!prepDeadline_) {
        deps_.logger.log(LogCode::POWER, "powerDownPrepared ignored: not waiting");
        return;
    }
    releaseAfterPrep("powerDownPrepared");
}

void PowerMachine::persistSettings() {
    if (sink_) {
        sink_->persist(settings_);
    } else {
        changedBeforeDataReady_ = true;  // written by onDataReady()
    }
}

void PowerMachine::onDataReady(const Settings& loaded, SettingsSink& sink) {
    if (sink_) {
        deps_.logger.log(LogCode::SETTINGS, "onDataReady ignored: already ready");
        return;
    }
    sink_ = &sink;
    if (changedBeforeDataReady_) {
        // A client set something before /data was mounted: that newer value wins over the file.
        changedBeforeDataReady_ = false;
        deps_.logger.log(LogCode::SETTINGS, "data ready: keeping settings changed before data was ready");
        sink_->persist(settings_);
        return;
    }
    Settings adopted = loaded;
    adopted.offDelayMs = clampOffDelayMs(adopted.offDelayMs);
    const bool formatChanged = adopted.clock24h != settings_.clock24h;
    const bool delayChanged = adopted.offDelayMs != settings_.offDelayMs;
    settings_ = adopted;
    deps_.logger.log(LogCode::SETTINGS, "data ready: offDelayMs=" + std::to_string(settings_.offDelayMs) +
                                            " clock24h=" + (settings_.clock24h ? "1" : "0"));
    if (formatChanged && linkUp_ && x3Enabled_) send(Encoder::clockFormat(settings_.clock24h));
    if (formatChanged && !(linkUp_ && x3Enabled_)) clockFormatOwed_ = true;
    if (delayChanged) publish();  // `validated` depends on offDelayMs
}

void PowerMachine::setOffDelayMs(int32_t ms) {
    // Applies to the next ACC off; a running OFF_DELAY keeps the deadline it started with.
    settings_.offDelayMs = clampOffDelayMs(ms);
    deps_.logger.log(LogCode::SETTINGS, "offDelayMs=" + std::to_string(settings_.offDelayMs));
    persistSettings();
    publish();  // `validated` depends on offDelayMs
}

Result PowerMachine::setClockFormat24h(bool is24h) {
    settings_.clock24h = is24h;
    persistSettings();
    if (!txEnabled()) clockFormatOwed_ = true;
    if (!txEnabled()) return Result::NOT_LINKED;  // stored; sent at the next link open
    return send(Encoder::clockFormat(is24h)) ? Result::OK : Result::NOT_LINKED;
}

Result PowerMachine::setMasterMute(bool muted) {
    if (!txEnabled()) return Result::NOT_LINKED;
    return send(Encoder::masterMute(muted)) ? Result::OK : Result::NOT_LINKED;
}

Result PowerMachine::reportAudioSource(int32_t src) {
    std::optional<EncodedFrame> f = Encoder::audioSource(src);
    if (!f) {
        ++counters_.refused;
        deps_.logger.log(LogCode::REFUSED, "reportAudioSource(" + std::to_string(src) + ")");
        return Result::REFUSED;
    }
    if (!txEnabled()) return Result::NOT_LINKED;
    return send(*f) ? Result::OK : Result::NOT_LINKED;
}

Result PowerMachine::sendCanBoxPayload(const Bytes& payload) {
    std::optional<EncodedFrame> f = Encoder::canBox(payload);
    if (!f) {
        ++counters_.refused;
        deps_.logger.log(LogCode::REFUSED, "sendCanBoxPayload(" + std::to_string(payload.size()) + " bytes)");
        return Result::REFUSED;
    }
    if (!txEnabled()) return Result::NOT_LINKED;
    return send(*f) ? Result::OK : Result::NOT_LINKED;
}

}  // namespace fytmcu
