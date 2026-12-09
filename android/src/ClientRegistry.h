// IFytMcuCallback fan-out (spec §7.2, §7.3). Implements the core's StatusListener.
//
// Threads: add()/remove() run on binder threads (registerCallback, linkToDeath); the fan-out runs on
// the control thread. The client list is copied under a short mutex and the calls are made outside
// it. On Android each ClientChannel wraps a `oneway` binder call, so a slow or dead client never
// blocks the control thread; a channel that reports a dead object is dropped.
//
// Power-only clients (hal_reversecam_default) get onPowerStatus only, never onEvent.
//
// `resumed` (README decision 12): the core keeps `resumed` set until "a listener has received it",
// but the registry is always installed as the core's listener. So the registry latches a resumed
// status that reached no full client (LibreHU-service runs the §6.4 re-init on it; a power-only
// client does not count) and hands it to the next full client that registers, overlaying it on
// getPowerStatus meanwhile.
#pragma once

#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "Interfaces.h"
#include "Types.h"

namespace fytmcud {

class ClientChannel {
  public:
    virtual ~ClientChannel() = default;
    // Identity of the remote binder, for de-duplication of a client that registers twice.
    virtual const void* key() const = 0;
    // false = the client is dead (DEAD_OBJECT); it is then removed.
    virtual bool onPowerStatus(const fytmcu::PowerStatus& status) = 0;
    virtual bool onEvent(const fytmcu::McuEvent& event) = 0;
};

class ClientRegistry : public fytmcu::StatusListener {
  public:
    // `reservedSlots` of the `maxClients` entries can only be taken by `reservedDomain`.
    ClientRegistry(size_t maxClients, size_t reservedSlots = 0, std::string reservedDomain = {});

    // Binder thread. Entries are keyed by (binder, caller SELinux domain). Returns a client id > 0,
    // or 0 when the table (or the unreserved part of it) is full or the domain is empty. The same
    // binder from the same domain keeps its id and its access; access is never changed after
    // creation, so one caller cannot alter the delivery of another caller's binder.
    uint64_t add(std::shared_ptr<ClientChannel> channel, const std::string& domain, bool powerOnly);
    void remove(uint64_t id);

    // Control thread.
    void onPowerStatus(const fytmcu::PowerStatus& status) override;
    void onEvent(const fytmcu::McuEvent& event) override;
    // Initial status for a newly registered client.
    void sendCurrent(uint64_t id, fytmcu::PowerStatus status);
    // getPowerStatus: the core's status with a latched `resumed` overlaid.
    fytmcu::PowerStatus overlay(fytmcu::PowerStatus status) const;

    // Any thread.
    size_t size() const;
    uint64_t dropped() const;

  private:
    struct Entry {
        uint64_t id;
        std::shared_ptr<ClientChannel> channel;
        std::string domain;
        bool powerOnly;
    };
    std::vector<Entry> snapshot() const;
    void dropDead(const std::vector<uint64_t>& dead);

    const size_t max_;
    const size_t reserved_;
    const std::string reservedDomain_;
    mutable std::mutex mu_;
    std::vector<Entry> clients_;
    uint64_t nextId_ = 1;
    uint64_t dropped_ = 0;
    bool resumedLatch_ = false;  // control thread writes; overlay() reads under mu_
};

}  // namespace fytmcud
