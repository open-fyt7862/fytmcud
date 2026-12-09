#include "FytMcuService.h"

#include <android/binder_ibinder.h>
#include <android/binder_ibinder_platform.h>
#include <android/binder_status.h>

#include "Types.h"

namespace fytmcud {

namespace aidl_fytmcu = aidl::vendor::librehu::fytmcu;

// The frozen V1 AIDL and the core's Types.h must agree value for value.
static_assert(static_cast<int32_t>(aidl_fytmcu::Acc::UNKNOWN) == static_cast<int32_t>(fytmcu::Acc::UNKNOWN));
static_assert(static_cast<int32_t>(aidl_fytmcu::Acc::OFF) == static_cast<int32_t>(fytmcu::Acc::OFF));
static_assert(static_cast<int32_t>(aidl_fytmcu::Acc::ON) == static_cast<int32_t>(fytmcu::Acc::ON));
#define FYTMCUD_SAME_EVENT(name)                                                 \
    static_assert(static_cast<int32_t>(aidl_fytmcu::McuEventType::name) ==       \
                  static_cast<int32_t>(fytmcu::McuEventType::name))
FYTMCUD_SAME_EVENT(MCU_POWER);
FYTMCUD_SAME_EVENT(ACC);
FYTMCUD_SAME_EVENT(STANDBY);
FYTMCUD_SAME_EVENT(SLEEP_STEP);
FYTMCUD_SAME_EVENT(RESET_NOTICE);
FYTMCUD_SAME_EVENT(HEADLIGHT);
FYTMCUD_SAME_EVENT(HANDBRAKE);
FYTMCUD_SAME_EVENT(VERSION);
FYTMCUD_SAME_EVENT(VOLUME_KNOB);
FYTMCUD_SAME_EVENT(FYT_KEY);
FYTMCUD_SAME_EVENT(CAN);
FYTMCUD_SAME_EVENT(RAW);
#undef FYTMCUD_SAME_EVENT
static_assert(aidl_fytmcu::IFytMcu::OK == static_cast<int32_t>(fytmcu::Result::OK));
static_assert(aidl_fytmcu::IFytMcu::REFUSED == static_cast<int32_t>(fytmcu::Result::REFUSED));
static_assert(aidl_fytmcu::IFytMcu::NOT_LINKED == static_cast<int32_t>(fytmcu::Result::NOT_LINKED));

namespace {

aidl_fytmcu::PowerStatus toAidl(const fytmcu::PowerStatus& s) {
    aidl_fytmcu::PowerStatus o;
    o.acc = static_cast<aidl_fytmcu::Acc>(static_cast<int32_t>(s.acc));
    o.mcuOn = s.mcuOn;
    o.powered = s.powered;
    o.sleeping = s.sleeping;
    o.txEnabled = s.txEnabled;
    o.linkUp = s.linkUp;
    o.resumed = s.resumed;
    o.validated = s.validated;
    o.timeNs = s.timeNs;
    return o;
}

aidl_fytmcu::McuEvent toAidl(const fytmcu::McuEvent& e) {
    aidl_fytmcu::McuEvent o;
    o.type = static_cast<aidl_fytmcu::McuEventType>(static_cast<int32_t>(e.type));
    o.a = e.a;
    o.b = e.b;
    o.flag = e.flag;
    o.payload = e.payload;  // read-only diagnostics; clients cannot send frames back
    o.timeNs = e.timeNs;
    return o;
}

ndk::ScopedAStatus toStatus(CallStatus s) {
    switch (s) {
        case CallStatus::OK: return ndk::ScopedAStatus::ok();
        case CallStatus::SECURITY: return ndk::ScopedAStatus::fromExceptionCode(EX_SECURITY);
        case CallStatus::BUSY:
            return ndk::ScopedAStatus::fromExceptionCodeWithMessage(EX_ILLEGAL_STATE, "fytmcud control thread busy");
    }
    return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_STATE);
}

class BinderChannel : public ClientChannel {
  public:
    explicit BinderChannel(std::shared_ptr<aidl_fytmcu::IFytMcuCallback> cb) : cb_(std::move(cb)) {}
    const void* key() const override { return cb_->asBinder().get(); }
    bool onPowerStatus(const fytmcu::PowerStatus& s) override {
        return cb_->onPowerStatus(toAidl(s)).getStatus() != STATUS_DEAD_OBJECT;  // oneway
    }
    bool onEvent(const fytmcu::McuEvent& e) override {
        return cb_->onEvent(toAidl(e)).getStatus() != STATUS_DEAD_OBJECT;  // oneway
    }

  private:
    std::shared_ptr<aidl_fytmcu::IFytMcuCallback> cb_;
};

struct DeathCookie {
    ClientRegistry* clients;
    uint64_t id;
};

void onClientDied(void* cookie) {
    auto* c = static_cast<DeathCookie*>(cookie);
    c->clients->remove(c->id);
}

void onClientUnlinked(void* cookie) { delete static_cast<DeathCookie*>(cookie); }

}  // namespace

FytMcuService::FytMcuService(ServiceCore& core, ClientRegistry& clients)
    : core_(core), clients_(clients), death_(AIBinder_DeathRecipient_new(onClientDied)) {
    AIBinder_DeathRecipient_setOnUnlinked(death_.get(), onClientUnlinked);
}

ndk::ScopedAStatus FytMcuService::getPowerStatus(aidl_fytmcu::PowerStatus* out) {
    CallResult<fytmcu::PowerStatus> r = core_.getPowerStatus(AIBinder_getCallingSid());
    if (r.status == CallStatus::OK) *out = toAidl(r.value);
    return toStatus(r.status);
}

ndk::ScopedAStatus FytMcuService::registerCallback(const std::shared_ptr<aidl_fytmcu::IFytMcuCallback>& cb) {
    if (!cb) return ndk::ScopedAStatus::fromExceptionCode(EX_NULL_POINTER);
    uint64_t id = 0;
    CallStatus s = core_.registerCallback(AIBinder_getCallingSid(), std::make_shared<BinderChannel>(cb), &id);
    if (s != CallStatus::OK) return toStatus(s);
    auto* cookie = new DeathCookie{&clients_, id};
    if (AIBinder_linkToDeath(cb->asBinder().get(), death_.get(), cookie) != STATUS_OK) {
        // Already dead (or link failed): drop it now. onUnlinked is not called for a failed link.
        delete cookie;
        clients_.remove(id);
    }
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus FytMcuService::powerDownPrepared() {
    return toStatus(core_.powerDownPrepared(AIBinder_getCallingSid()));
}

ndk::ScopedAStatus FytMcuService::setOffDelayMs(int32_t ms) {
    return toStatus(core_.setOffDelayMs(AIBinder_getCallingSid(), ms));
}

ndk::ScopedAStatus FytMcuService::setClockFormat24h(bool is24h) {
    return toStatus(core_.setClockFormat24h(AIBinder_getCallingSid(), is24h));
}

ndk::ScopedAStatus FytMcuService::setMasterMute(bool muted) {
    return toStatus(core_.setMasterMute(AIBinder_getCallingSid(), muted));
}

ndk::ScopedAStatus FytMcuService::reportAudioSource(int32_t source, int32_t* out) {
    CallResult<int32_t> r = core_.reportAudioSource(AIBinder_getCallingSid(), source);
    if (r.status == CallStatus::OK) *out = r.value;
    return toStatus(r.status);
}

ndk::ScopedAStatus FytMcuService::sendCanBoxPayload(const std::vector<uint8_t>& payload, int32_t* out) {
    CallResult<int32_t> r = core_.sendCanBoxPayload(AIBinder_getCallingSid(), payload);
    if (r.status == CallStatus::OK) *out = r.value;
    return toStatus(r.status);
}

}  // namespace fytmcud
