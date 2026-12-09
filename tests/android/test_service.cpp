// ServiceCore: authorisation, hand-over to the control thread, bounded wait with cancellation,
// CAN refusal (empty allowlist, gate CAN-1), callbacks.
#include <atomic>
#include <chrono>
#include <memory>
#include <thread>

#include "CanAllowlist.h"
#include "Rig.h"
#include "TestMain.h"

using fytmcud::CallStatus;

namespace {

const char* kLh = "u:r:librehu_app:s0:c512,c768";
const char* kRv = "u:r:hal_reversecam_default:s0";

// Runs the control loop on its own thread, like the daemon.
struct Pump {
    rig::Loop& r;
    std::atomic<bool> stop{false};
    std::thread t;
    explicit Pump(rig::Loop& rr) : r(rr), t([this] {
        while (!stop.load()) {
            r.loop.runOnce();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }) {}
    ~Pump() {
        stop = true;
        t.join();
    }
};

}  // namespace

TEST(service_commands_reach_the_core_through_the_control_thread) {
    rig::Loop r;
    {
        Pump p(r);
        CHECK(r.service.setMasterMute(kLh, true) == CallStatus::OK);
        auto src = r.service.reportAudioSource(kLh, fytmcu::source::RADIO);
        CHECK(src.status == CallStatus::OK);
        CHECK_EQ(src.value, 0);
        auto bad = r.service.reportAudioSource(kLh, 99);
        CHECK_EQ(bad.value, -1);  // REFUSED
        CHECK(r.service.setOffDelayMs(kLh, 50000) == CallStatus::OK);
        CHECK(r.service.setClockFormat24h(kLh, false) == CallStatus::OK);
        auto st = r.service.getPowerStatus(kRv);
        CHECK(st.status == CallStatus::OK);
        CHECK(st.value.linkUp);
        CHECK(!st.value.validated);  // no §5.4 value is measured
    }
    CHECK_EQ(r.port.countWritten("01 00 A1"), 1u);
    CHECK_EQ(r.port.countWritten("01 00 12"), 1u);
    CHECK_EQ(r.port.countWritten("01 34 01"), 1u);
    CHECK_EQ(r.pm.settings().offDelayMs, 10000);  // clamped by the core
}

TEST(service_unauthorised_calls_get_security_and_never_reach_the_core) {
    rig::Loop r;
    Pump p(r);
    CHECK(r.service.setMasterMute(kRv, true) == CallStatus::SECURITY);
    CHECK(r.service.powerDownPrepared("u:r:untrusted_app:s0:c1") == CallStatus::SECURITY);
    CHECK(r.service.getPowerStatus(nullptr).status == CallStatus::SECURITY);
    CHECK(r.service.getPowerStatus("u:r:shell:s0").status == CallStatus::SECURITY);  // user build
    CHECK(r.service.sendCanBoxPayload(kRv, {0x01}).status == CallStatus::SECURITY);
    CHECK_EQ(r.service.denied(), 5u);
    CHECK_EQ(r.port.countWritten("01 00 A1"), 0u);
    CHECK(r.log.contains("EX_SECURITY setMasterMute from hal_reversecam_default"));
}

TEST(service_can_payloads_are_all_refused_while_allowlist_is_empty) {
    static_assert(fytmcu::kCanAllowlist.size() == 0, "CAN-1 has not passed: the allowlist must stay empty");
    rig::Loop r;
    Pump p(r);
    for (int cmd = 0; cmd < 256; ++cmd) {
        for (size_t len : {size_t(1), size_t(8)}) {
            fytmcu::Bytes payload(len, 0x00);
            payload[0] = static_cast<uint8_t>(cmd);
            auto res = r.service.sendCanBoxPayload(kLh, payload);
            CHECK(res.status == CallStatus::OK);
            if (res.value != -1) CHECK_EQ(res.value, -1);
        }
    }
    CHECK_EQ(r.service.sendCanBoxPayload(kLh, {}).value, -1);
    CHECK_EQ(r.service.sendCanBoxPayload(kLh, fytmcu::Bytes(512, 0xE3)).value, -1);
    for (const std::string& f : r.port.written()) CHECK(f.rfind("E3", 0) != 0);
}

TEST(service_call_not_taken_in_time_is_cancelled_not_run_late) {
    rig::Loop r;  // no pump: the control thread is "stuck"
    CHECK(r.service.setMasterMute(kLh, true) == CallStatus::BUSY);
    CHECK_EQ(r.service.timedOut(), 1u);
    r.loop.runOnce();  // the control thread recovers
    CHECK_EQ(r.port.countWritten("01 00 A1"), 0u);
}

TEST(service_register_callback_power_only_and_initial_status) {
    rig::Loop r;
    auto rv = std::make_shared<fake::Channel>(1);
    auto lh = std::make_shared<fake::Channel>(2);
    uint64_t idRv = 0, idLh = 0;
    {
        Pump p(r);
        CHECK(r.service.registerCallback(kRv, rv, &idRv) == CallStatus::OK);
        CHECK(r.service.registerCallback(kLh, lh, &idLh) == CallStatus::OK);
        CHECK(r.service.registerCallback("u:r:shell:s0", std::make_shared<fake::Channel>(3), nullptr) ==
              CallStatus::SECURITY);
        // Wait for the initial status tasks.
        for (int i = 0; i < 200 && (rv->statusCount() == 0 || lh->statusCount() == 0); ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        CHECK(r.loop.post([&] { r.pm.onFrame(fake::hex("01 00 00 31")); }));  // ACC on
        for (int i = 0; i < 200 && lh->eventCount() == 0; ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    CHECK(idRv != 0 && idLh != 0 && idRv != idLh);
    CHECK(rv->statusCount() >= 1);
    CHECK(lh->statusCount() >= 1);
    CHECK(lh->eventCount() >= 1);
    CHECK_EQ(rv->eventCount(), 0u);  // power only
    CHECK(lh->statuses.back().acc == fytmcu::Acc::ON);
}

TEST(service_register_callback_is_undone_when_initial_status_cannot_be_queued) {
    rig::Loop r;  // no pump
    for (size_t i = 0; i < fytmcud::kControlQueueLimit; ++i) CHECK(r.loop.post([] {}));
    uint64_t id = 0;
    CHECK(r.service.registerCallback(kLh, std::make_shared<fake::Channel>(5), &id) == CallStatus::BUSY);
    CHECK_EQ(id, 0u);
    CHECK_EQ(r.clients.size(), 0u);
    CHECK(r.log.contains("initial status not queued"));
    r.loop.runOnce();
    CHECK(r.service.registerCallback(kLh, std::make_shared<fake::Channel>(5), &id) == CallStatus::OK);
    CHECK_EQ(r.clients.size(), 1u);
}

TEST(service_reverse_hal_registers_even_when_librehu_filled_its_share) {
    rig::Loop r;
    Pump p(r);
    const size_t share = fytmcud::kMaxClients - fytmcud::kReverseCamReservedSlots;
    for (size_t i = 0; i < share; ++i)
        CHECK(r.service.registerCallback(kLh, std::make_shared<fake::Channel>(int(10 + i)), nullptr) == CallStatus::OK);
    CHECK(r.service.registerCallback(kLh, std::make_shared<fake::Channel>(99), nullptr) == CallStatus::BUSY);
    CHECK(r.service.registerCallback(kRv, std::make_shared<fake::Channel>(98), nullptr) == CallStatus::OK);
}
