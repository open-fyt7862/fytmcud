#include "ServiceCore.h"

#include <chrono>
#include <condition_variable>
#include <mutex>
#include <string>
#include <utility>

#include "WrapperConfig.h"

namespace fytmcud {

using fytmcu::LogCode;
using fytmcu::PowerStatus;
using fytmcu::Result;

namespace {

struct Pending {
    enum State { QUEUED, RUNNING, DONE, CANCELLED };
    std::mutex mu;
    std::condition_variable cv;
    State state = QUEUED;
};

}  // namespace

ServiceCore::ServiceCore(const CallerAuth& auth, ControlLoop& loop, fytmcu::PowerMachine& machine,
                         ClientRegistry& clients, fytmcu::Logger& logger, int64_t timeoutMs)
    : auth_(auth), loop_(loop), machine_(machine), clients_(clients), logger_(logger), timeoutMs_(timeoutMs) {}

bool ServiceCore::authorise(const char* sid, Method m) {
    if (auth_.allowed(sid, m)) return true;
    denied_.fetch_add(1);
    std::optional<std::string> d = sidDomain(sid);
    logger_.log(LogCode::REFUSED, "EX_SECURITY " + std::string(methodName(m)) + " from " + (d ? *d : "<no sid>"));
    return false;
}

template <typename F>
bool ServiceCore::runOnControl(F&& fn) {
    auto p = std::make_shared<Pending>();
    // fn captures binder-thread locals by reference. That is safe: it either runs while this thread
    // still waits (RUNNING is always waited for) or never (CANCELLED).
    const bool posted = loop_.post([p, &fn] {
        {
            std::lock_guard<std::mutex> lock(p->mu);
            if (p->state != Pending::QUEUED) return;
            p->state = Pending::RUNNING;
        }
        fn();
        {
            std::lock_guard<std::mutex> lock(p->mu);
            p->state = Pending::DONE;
        }
        p->cv.notify_all();
    });
    if (!posted) {
        timedOut_.fetch_add(1);
        return false;
    }
    std::unique_lock<std::mutex> lock(p->mu);
    if (p->cv.wait_for(lock, std::chrono::milliseconds(timeoutMs_), [&] { return p->state == Pending::DONE; }))
        return true;
    if (p->state == Pending::QUEUED) {
        p->state = Pending::CANCELLED;
        timedOut_.fetch_add(1);
        return false;
    }
    p->cv.wait(lock, [&] { return p->state == Pending::DONE; });
    return true;
}

CallResult<PowerStatus> ServiceCore::getPowerStatus(const char* sid) {
    CallResult<PowerStatus> r;
    if (!authorise(sid, Method::GET_POWER_STATUS)) return {CallStatus::SECURITY, {}};
    PowerStatus s;
    if (!runOnControl([&] { s = machine_.getPowerStatus(); })) return {CallStatus::BUSY, {}};
    r.value = clients_.overlay(s);
    return r;
}

CallStatus ServiceCore::registerCallback(const char* sid, std::shared_ptr<ClientChannel> channel, uint64_t* clientId) {
    if (!authorise(sid, Method::REGISTER_CALLBACK)) return CallStatus::SECURITY;
    const CallbackAccess access = auth_.callbackAccess(sid);
    if (access == CallbackAccess::NONE || !channel) return CallStatus::SECURITY;
    const std::string domain = sidDomain(sid).value_or("");
    const size_t before = clients_.size();
    const uint64_t id = clients_.add(std::move(channel), domain, access == CallbackAccess::POWER_ONLY);
    if (id == 0) {
        logger_.log(LogCode::REFUSED, "registerCallback: client table full for " + domain);
        return CallStatus::BUSY;
    }
    const bool created = clients_.size() > before;
    // The new client gets the current status from the control thread; nothing waits for it. If the
    // control queue refuses the task the client would never get a first status, so a new entry is
    // removed again and the caller sees BUSY and can retry.
    ClientRegistry* clients = &clients_;
    fytmcu::PowerMachine* machine = &machine_;
    if (!loop_.post([clients, machine, id] { clients->sendCurrent(id, machine->getPowerStatus()); })) {
        logger_.log(LogCode::REFUSED, "registerCallback: initial status not queued (control queue full)");
        if (created) clients_.remove(id);
        return CallStatus::BUSY;
    }
    if (clientId) *clientId = id;
    return CallStatus::OK;
}

CallStatus ServiceCore::powerDownPrepared(const char* sid) {
    if (!authorise(sid, Method::POWER_DOWN_PREPARED)) return CallStatus::SECURITY;
    return runOnControl([&] { machine_.powerDownPrepared(); }) ? CallStatus::OK : CallStatus::BUSY;
}

CallStatus ServiceCore::setOffDelayMs(const char* sid, int32_t ms) {
    if (!authorise(sid, Method::SET_OFF_DELAY_MS)) return CallStatus::SECURITY;
    return runOnControl([&] { machine_.setOffDelayMs(ms); }) ? CallStatus::OK : CallStatus::BUSY;  // core clamps
}

CallStatus ServiceCore::setClockFormat24h(const char* sid, bool is24h) {
    if (!authorise(sid, Method::SET_CLOCK_FORMAT_24H)) return CallStatus::SECURITY;
    // NOT_LINKED is not an error here: the value is persisted and sent at the next link open.
    return runOnControl([&] { (void)machine_.setClockFormat24h(is24h); }) ? CallStatus::OK : CallStatus::BUSY;
}

CallStatus ServiceCore::setMasterMute(const char* sid, bool muted) {
    if (!authorise(sid, Method::SET_MASTER_MUTE)) return CallStatus::SECURITY;
    return runOnControl([&] { (void)machine_.setMasterMute(muted); }) ? CallStatus::OK : CallStatus::BUSY;
}

CallResult<int32_t> ServiceCore::reportAudioSource(const char* sid, int32_t source) {
    if (!authorise(sid, Method::REPORT_AUDIO_SOURCE)) return {CallStatus::SECURITY, 0};
    Result res = Result::NOT_LINKED;
    if (!runOnControl([&] { res = machine_.reportAudioSource(source); })) return {CallStatus::BUSY, 0};
    return {CallStatus::OK, static_cast<int32_t>(res)};
}

CallResult<int32_t> ServiceCore::sendCanBoxPayload(const char* sid, const fytmcu::Bytes& payload) {
    if (!authorise(sid, Method::SEND_CAN_BOX_PAYLOAD)) return {CallStatus::SECURITY, 0};
    if (payload.empty() || payload.size() > kMaxCanPayload) {
        logger_.log(LogCode::REFUSED, "sendCanBoxPayload: bad size " + std::to_string(payload.size()));
        return {CallStatus::OK, static_cast<int32_t>(Result::REFUSED)};
    }
    Result res = Result::REFUSED;
    if (!runOnControl([&] { res = machine_.sendCanBoxPayload(payload); })) return {CallStatus::BUSY, 0};
    return {CallStatus::OK, static_cast<int32_t>(res)};
}

}  // namespace fytmcud
