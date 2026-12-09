// NDK binder service `vendor.librehu.fytmcu.IFytMcu/default` (spec §7.3). Android only.
//
// A thin adapter: takes the calling SID (the binder is registered with AIBinder_setRequestingSid),
// converts parcelables to the core's types and back, and delegates to ServiceCore, which authorises,
// validates and hands each call to the control thread. Callbacks are linked to death and dropped
// when the client dies; there is no unregister call.
#pragma once

#include <aidl/vendor/librehu/fytmcu/BnFytMcu.h>
#include <android/binder_auto_utils.h>

#include "ClientRegistry.h"
#include "ServiceCore.h"

namespace fytmcud {

class FytMcuService : public aidl::vendor::librehu::fytmcu::BnFytMcu {
  public:
    FytMcuService(ServiceCore& core, ClientRegistry& clients);

    ndk::ScopedAStatus getPowerStatus(aidl::vendor::librehu::fytmcu::PowerStatus* out) override;
    ndk::ScopedAStatus registerCallback(
        const std::shared_ptr<aidl::vendor::librehu::fytmcu::IFytMcuCallback>& cb) override;
    ndk::ScopedAStatus powerDownPrepared() override;
    ndk::ScopedAStatus setOffDelayMs(int32_t ms) override;
    ndk::ScopedAStatus setClockFormat24h(bool is24h) override;
    ndk::ScopedAStatus setMasterMute(bool muted) override;
    ndk::ScopedAStatus reportAudioSource(int32_t source, int32_t* out) override;
    ndk::ScopedAStatus sendCanBoxPayload(const std::vector<uint8_t>& payload, int32_t* out) override;

  private:
    ServiceCore& core_;
    ClientRegistry& clients_;
    ndk::ScopedAIBinder_DeathRecipient death_;
};

}  // namespace fytmcud
