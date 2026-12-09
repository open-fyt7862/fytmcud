// FM-H5: CallerAuth, every method against each SID of spec §3.
#include <vector>

#include "CallerAuth.h"
#include "TestMain.h"

using fytmcud::CallbackAccess;
using fytmcud::CallerAuth;
using fytmcud::Method;

namespace {

const std::vector<Method> kAll = {Method::GET_POWER_STATUS,     Method::REGISTER_CALLBACK, Method::POWER_DOWN_PREPARED,
                                  Method::SET_OFF_DELAY_MS,     Method::SET_CLOCK_FORMAT_24H, Method::SET_MASTER_MUTE,
                                  Method::REPORT_AUDIO_SOURCE, Method::SEND_CAN_BOX_PAYLOAD};

const char* kLibreHu = "u:r:librehu_app:s0:c512,c768";
const char* kReverse = "u:r:hal_reversecam_default:s0";
const char* kShell = "u:r:shell:s0";

}  // namespace

TEST(auth_librehu_app_may_call_every_method) {
    for (bool dbg : {false, true}) {
        CallerAuth a(dbg);
        for (Method m : kAll) CHECK(a.allowed(kLibreHu, m));
        CHECK(a.callbackAccess(kLibreHu) == CallbackAccess::FULL);
        CHECK(a.allowed("u:r:librehu_app:s0", Method::SEND_CAN_BOX_PAYLOAD));
    }
}

TEST(auth_reverse_hal_gets_power_status_and_power_only_callbacks) {
    for (bool dbg : {false, true}) {
        CallerAuth a(dbg);
        for (Method m : kAll) {
            const bool expect = m == Method::GET_POWER_STATUS || m == Method::REGISTER_CALLBACK;
            CHECK_EQ(a.allowed(kReverse, m), expect);
        }
        CHECK(a.callbackAccess(kReverse) == CallbackAccess::POWER_ONLY);
    }
}

TEST(auth_shell_only_get_power_status_and_only_on_debuggable_builds) {
    CallerAuth user(false), userdebug(true);
    for (Method m : kAll) {
        CHECK(!user.allowed(kShell, m));
        CHECK_EQ(userdebug.allowed(kShell, m), m == Method::GET_POWER_STATUS);
    }
    CHECK(userdebug.callbackAccess(kShell) == CallbackAccess::NONE);
}

TEST(auth_every_other_or_malformed_context_is_denied) {
    const char* denied[] = {
        nullptr,
        "",
        "u:r:untrusted_app:s0:c1,c256",
        "u:r:system_server:s0",
        "u:r:platform_app:s0:c512,c768",
        "u:r:hal_reversecam:s0",           // the attribute name is not a domain
        "u:r:librehu_app_debug:s0",         // prefix match must not pass
        "u:r:xlibrehu_app:s0",
        "u:object_r:librehu_app:s0",        // a file label, role object_r
        "u:r:librehu_app",                  // no level
        "u:r:librehu_app:s1",               // wrong sensitivity
        "u:r:librehu_app:s0x",
        "u:r::s0",
        "u:r:librehu app:s0",
        "u:r:librehu_app:s0;rm",
        "librehu_app",
    };
    for (bool dbg : {false, true}) {
        CallerAuth a(dbg);
        for (const char* sid : denied) {
            for (Method m : kAll) CHECK(!a.allowed(sid, m));
            CHECK(a.callbackAccess(sid) == CallbackAccess::NONE);
        }
    }
}

TEST(auth_sid_domain_parsing) {
    CHECK(fytmcud::sidDomain("u:r:librehu_app:s0:c512,c768").value_or("") == "librehu_app");
    CHECK(fytmcud::sidDomain("u:r:shell:s0").value_or("") == "shell");
    CHECK(!fytmcud::sidDomain("u:r:shell").has_value());
    std::string longSid = "u:r:" + std::string(300, 'a') + ":s0";
    CHECK(!fytmcud::sidDomain(longSid.c_str()).has_value());
}

TEST(auth_method_names_match_aidl) {
    CHECK(fytmcud::methodName(Method::GET_POWER_STATUS) == "getPowerStatus");
    CHECK(fytmcud::methodName(Method::REGISTER_CALLBACK) == "registerCallback");
    CHECK(fytmcud::methodName(Method::POWER_DOWN_PREPARED) == "powerDownPrepared");
    CHECK(fytmcud::methodName(Method::SET_OFF_DELAY_MS) == "setOffDelayMs");
    CHECK(fytmcud::methodName(Method::SET_CLOCK_FORMAT_24H) == "setClockFormat24h");
    CHECK(fytmcud::methodName(Method::SET_MASTER_MUTE) == "setMasterMute");
    CHECK(fytmcud::methodName(Method::REPORT_AUDIO_SOURCE) == "reportAudioSource");
    CHECK(fytmcud::methodName(Method::SEND_CAN_BOX_PAYLOAD) == "sendCanBoxPayload");
}
