// ClientRegistry: power-only filtering, death, (binder, domain) keys, fixed access, the reserved
// reverse-HAL slots, the client cap and the `resumed` latch.
#include <memory>

#include "ClientRegistry.h"
#include "Fakes.h"
#include "TestMain.h"
#include "WrapperConfig.h"

using fytmcud::ClientRegistry;
using fytmcu::McuEvent;
using fytmcu::PowerStatus;

namespace {
const std::string kLh = "librehu_app";
const std::string kRv = "hal_reversecam_default";
}  // namespace

TEST(registry_power_only_clients_get_no_events) {
    ClientRegistry r(8);
    auto full = std::make_shared<fake::Channel>(1);
    auto power = std::make_shared<fake::Channel>(2);
    CHECK(r.add(full, kLh, false) != 0);
    CHECK(r.add(power, kRv, true) != 0);
    r.onPowerStatus(PowerStatus{});
    McuEvent ev;
    ev.type = fytmcu::McuEventType::RAW;
    ev.payload = {0x01, 0x02};
    r.onEvent(ev);
    CHECK_EQ(full->statusCount(), 1u);
    CHECK_EQ(full->eventCount(), 1u);
    CHECK_EQ(power->statusCount(), 1u);
    CHECK_EQ(power->eventCount(), 0u);
}

TEST(registry_dead_clients_are_dropped_and_removed_by_id) {
    ClientRegistry r(8);
    auto a = std::make_shared<fake::Channel>(1);
    auto b = std::make_shared<fake::Channel>(2);
    uint64_t ia = r.add(a, kLh, false);
    uint64_t ib = r.add(b, kLh, false);
    CHECK(ia != ib);
    a->alive = false;
    r.onPowerStatus(PowerStatus{});
    CHECK_EQ(r.size(), 1u);
    CHECK_EQ(r.dropped(), 1u);
    r.remove(ib);  // linkToDeath
    r.remove(ib);  // a second death cookie for the same id is harmless
    CHECK_EQ(r.size(), 0u);
}

TEST(registry_same_binder_same_domain_keeps_id_and_access) {
    ClientRegistry r(8);
    auto a = std::make_shared<fake::Channel>(1);
    uint64_t id = r.add(a, kLh, false);
    CHECK_EQ(r.add(std::make_shared<fake::Channel>(1), kLh, true), id);  // access request ignored
    CHECK_EQ(r.size(), 1u);
    r.onEvent(McuEvent{});
    CHECK_EQ(a->eventCount(), 1u);  // still full access
}

TEST(registry_other_domain_cannot_change_a_clients_access) {
    ClientRegistry r(8, fytmcud::kReverseCamReservedSlots, kRv);
    auto lhBinder = std::make_shared<fake::Channel>(1);
    uint64_t lhId = r.add(lhBinder, kLh, false);
    // The reverse HAL passes LibreHU's binder: a separate power-only entry, LibreHU's is untouched.
    uint64_t rvId = r.add(std::make_shared<fake::Channel>(1), kRv, true);
    CHECK(rvId != 0 && rvId != lhId);
    r.onEvent(McuEvent{});
    CHECK_EQ(lhBinder->eventCount(), 1u);
    // And a power-only binder of the reverse HAL passed by librehu_app gets its own entry; the
    // reverse HAL's entry stays power-only.
    auto rvBinder = std::make_shared<fake::Channel>(7);
    r.add(rvBinder, kRv, true);
    r.add(std::make_shared<fake::Channel>(7), kLh, false);
    McuEvent ev;
    r.onEvent(ev);
    CHECK_EQ(rvBinder->eventCount(), 0u);
    CHECK(r.add(std::make_shared<fake::Channel>(9), "", false) == 0);  // no domain: refused
    CHECK_EQ(r.add(nullptr, kLh, false), 0u);
}

TEST(registry_reserved_slots_keep_room_for_the_reverse_hal) {
    ClientRegistry r(fytmcud::kMaxClients, fytmcud::kReverseCamReservedSlots, kRv);
    const size_t others = fytmcud::kMaxClients - fytmcud::kReverseCamReservedSlots;
    for (size_t i = 0; i < others; ++i) CHECK(r.add(std::make_shared<fake::Channel>(int(100 + i)), kLh, false) != 0);
    CHECK_EQ(r.add(std::make_shared<fake::Channel>(200), kLh, false), 0u);  // only reserved slots left
    CHECK(r.add(std::make_shared<fake::Channel>(300), kRv, true) != 0);
    CHECK(r.add(std::make_shared<fake::Channel>(301), kRv, true) != 0);
    CHECK_EQ(r.add(std::make_shared<fake::Channel>(302), kRv, true), 0u);  // table full
    CHECK_EQ(r.size(), fytmcud::kMaxClients);
}

TEST(registry_reverse_hal_may_also_use_unreserved_slots) {
    ClientRegistry r(4, 1, kRv);
    for (int i = 0; i < 4; ++i) CHECK(r.add(std::make_shared<fake::Channel>(i), kRv, true) != 0);
    CHECK_EQ(r.add(std::make_shared<fake::Channel>(9), kLh, false), 0u);
}

TEST(registry_resumed_reaching_no_full_client_is_latched_for_the_next_one) {
    ClientRegistry r(8);
    auto power = std::make_shared<fake::Channel>(9);
    r.add(power, kRv, true);
    PowerStatus s;
    s.resumed = true;
    r.onPowerStatus(s);  // only a power-only client: LibreHU-service has not seen it
    CHECK(r.overlay(PowerStatus{}).resumed);

    auto lh = std::make_shared<fake::Channel>(1);
    uint64_t id = r.add(lh, kLh, false);
    r.sendCurrent(id, PowerStatus{});  // the core already cleared it; the latch re-supplies it
    CHECK_EQ(lh->statusCount(), 1u);
    CHECK(lh->statuses[0].resumed);
    CHECK(!r.overlay(PowerStatus{}).resumed);  // delivered once, then cleared
}

TEST(registry_resumed_delivered_to_full_client_is_not_latched) {
    ClientRegistry r(8);
    auto lh = std::make_shared<fake::Channel>(1);
    r.add(lh, kLh, false);
    PowerStatus s;
    s.resumed = true;
    r.onPowerStatus(s);
    CHECK(!r.overlay(PowerStatus{}).resumed);
}
