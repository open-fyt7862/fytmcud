// Caller authorisation by SELinux context (librehu-fyt-profile §3, init-selinux §3.3; host test FM-H5).
//
// The binder service enables AIBinder_setRequestingSid(true) and passes AIBinder_getCallingSid() here.
// The decision depends only on the SELinux domain of the caller:
//
//   librehu_app             every method; callbacks get power status and events
//   hal_reversecam_default  getPowerStatus, registerCallback (power status only)
//   shell                   getPowerStatus, only on a debuggable build (userdebug/eng)
//   anything else, a missing or malformed context  EX_SECURITY
//
// The allowlist is compiled in; there is no property or file that widens it.
#pragma once

#include <optional>
#include <string>
#include <string_view>

namespace fytmcud {

enum class Method {
    GET_POWER_STATUS,
    REGISTER_CALLBACK,
    POWER_DOWN_PREPARED,
    SET_OFF_DELAY_MS,
    SET_CLOCK_FORMAT_24H,
    SET_MASTER_MUTE,
    REPORT_AUDIO_SOURCE,
    SEND_CAN_BOX_PAYLOAD,
};

std::string_view methodName(Method m);

enum class CallbackAccess { NONE, POWER_ONLY, FULL };

// Domain of "user:role:type:level[:categories]". Requires role `r` and a level starting with `s0`;
// nullopt for anything else (null, empty, missing fields, bad characters).
std::optional<std::string> sidDomain(const char* sid);

class CallerAuth {
  public:
    explicit CallerAuth(bool debuggableBuild) : debuggable_(debuggableBuild) {}

    bool allowed(const char* sid, Method m) const;
    // Only meaningful when allowed(sid, REGISTER_CALLBACK).
    CallbackAccess callbackAccess(const char* sid) const;

    bool debuggable() const { return debuggable_; }

  private:
    bool debuggable_;
};

}  // namespace fytmcud
