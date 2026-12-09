// IFytMcu method logic without binder types (spec §7.2, §7.3). The NDK BnFytMcu in
// android/FytMcuService.cpp converts parcelables, takes the calling SID and maps CallStatus to a
// binder status; everything else lives here so the host tests can drive it.
//
// Every call runs on a binder thread: it is authorised by SID (CallerAuth), validated, and then
// handed to the control thread, which owns the PowerMachine. The binder thread waits at most
// kBinderCallTimeoutMs for the result. A call that the control thread has not started by then is
// cancelled (it never runs late) and returns BUSY; one it has started is waited for.
//
// There is no method that takes a frame, a command byte or an MCU payload. The only byte input is
// the CAN-box payload, which the core checks against CanAllowlist.h (empty, gate CAN-1: every call
// returns REFUSED).
#pragma once

#include <atomic>
#include <cstdint>
#include <memory>

#include "CallerAuth.h"
#include "ClientRegistry.h"
#include "ControlLoop.h"
#include "PowerMachine.h"
#include "Types.h"

namespace fytmcud {

enum class CallStatus {
    OK,
    SECURITY,  // EX_SECURITY
    BUSY,      // control thread did not take the call in time, or the table/queue is full
};

template <typename T>
struct CallResult {
    CallStatus status = CallStatus::OK;
    T value{};
};

class ServiceCore {
  public:
    ServiceCore(const CallerAuth& auth, ControlLoop& loop, fytmcu::PowerMachine& machine, ClientRegistry& clients,
                fytmcu::Logger& logger, int64_t timeoutMs);

    CallResult<fytmcu::PowerStatus> getPowerStatus(const char* sid);
    // On OK, *clientId is the registry id; the binder layer links the client's death to remove(id).
    CallStatus registerCallback(const char* sid, std::shared_ptr<ClientChannel> channel, uint64_t* clientId);
    CallStatus powerDownPrepared(const char* sid);
    CallStatus setOffDelayMs(const char* sid, int32_t ms);
    CallStatus setClockFormat24h(const char* sid, bool is24h);
    CallStatus setMasterMute(const char* sid, bool muted);
    CallResult<int32_t> reportAudioSource(const char* sid, int32_t source);
    CallResult<int32_t> sendCanBoxPayload(const char* sid, const fytmcu::Bytes& payload);

    uint64_t denied() const { return denied_.load(); }
    uint64_t timedOut() const { return timedOut_.load(); }

  private:
    bool authorise(const char* sid, Method m);
    template <typename F>
    bool runOnControl(F&& fn);

    const CallerAuth& auth_;
    ControlLoop& loop_;
    fytmcu::PowerMachine& machine_;
    ClientRegistry& clients_;
    fytmcu::Logger& logger_;
    const int64_t timeoutMs_;
    std::atomic<uint64_t> denied_{0};
    std::atomic<uint64_t> timedOut_{0};
};

}  // namespace fytmcud
