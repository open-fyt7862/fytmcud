#include "CallerAuth.h"

#include <cstring>

#include "WrapperConfig.h"

namespace fytmcud {

std::string_view methodName(Method m) {
    switch (m) {
        case Method::GET_POWER_STATUS: return "getPowerStatus";
        case Method::REGISTER_CALLBACK: return "registerCallback";
        case Method::POWER_DOWN_PREPARED: return "powerDownPrepared";
        case Method::SET_OFF_DELAY_MS: return "setOffDelayMs";
        case Method::SET_CLOCK_FORMAT_24H: return "setClockFormat24h";
        case Method::SET_MASTER_MUTE: return "setMasterMute";
        case Method::REPORT_AUDIO_SOURCE: return "reportAudioSource";
        case Method::SEND_CAN_BOX_PAYLOAD: return "sendCanBoxPayload";
    }
    return "?";
}

namespace {

bool identChar(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
}

bool ident(std::string_view s) {
    if (s.empty()) return false;
    for (char c : s)
        if (!identChar(c)) return false;
    return true;
}

}  // namespace

std::optional<std::string> sidDomain(const char* sid) {
    if (sid == nullptr) return std::nullopt;
    const size_t len = ::strnlen(sid, 256);
    if (len == 0 || len >= 256) return std::nullopt;
    std::string_view s(sid, len);

    std::string_view parts[3];
    for (std::string_view& p : parts) {
        size_t colon = s.find(':');
        if (colon == std::string_view::npos) return std::nullopt;
        p = s.substr(0, colon);
        s.remove_prefix(colon + 1);
    }
    // s is now the MLS part: "s0" or "s0:c512,c768" (categories are not interpreted).
    if (s.size() < 2 || s.substr(0, 2) != "s0") return std::nullopt;
    if (s.size() > 2 && s[2] != ':' && s[2] != '-') return std::nullopt;
    for (char c : s)
        if (!(identChar(c) || c == ':' || c == ',' || c == '.' || c == '-')) return std::nullopt;
    if (!ident(parts[0]) || parts[1] != "r" || !ident(parts[2])) return std::nullopt;
    return std::string(parts[2]);
}

bool CallerAuth::allowed(const char* sid, Method m) const {
    std::optional<std::string> d = sidDomain(sid);
    if (!d) return false;
    if (*d == kDomainLibreHu) return true;
    if (*d == kDomainReverseCam) return m == Method::GET_POWER_STATUS || m == Method::REGISTER_CALLBACK;
    if (*d == kDomainShell) return debuggable_ && m == Method::GET_POWER_STATUS;
    return false;
}

CallbackAccess CallerAuth::callbackAccess(const char* sid) const {
    std::optional<std::string> d = sidDomain(sid);
    if (!d) return CallbackAccess::NONE;
    if (*d == kDomainLibreHu) return CallbackAccess::FULL;
    if (*d == kDomainReverseCam) return CallbackAccess::POWER_ONLY;
    return CallbackAccess::NONE;
}

}  // namespace fytmcud
