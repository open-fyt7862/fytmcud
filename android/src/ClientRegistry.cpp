#include "ClientRegistry.h"

#include <algorithm>

namespace fytmcud {

using fytmcu::McuEvent;
using fytmcu::PowerStatus;

ClientRegistry::ClientRegistry(size_t maxClients, size_t reservedSlots, std::string reservedDomain)
    : max_(maxClients), reserved_(std::min(reservedSlots, maxClients)), reservedDomain_(std::move(reservedDomain)) {}

uint64_t ClientRegistry::add(std::shared_ptr<ClientChannel> channel, const std::string& domain, bool powerOnly) {
    if (!channel || domain.empty()) return 0;
    std::lock_guard<std::mutex> lock(mu_);
    size_t others = 0;
    for (const Entry& e : clients_) {
        // Same binder from the same caller domain: the existing entry, unchanged. The access of an
        // entry is fixed when it is created; another domain can never up- or downgrade it.
        if (e.channel->key() == channel->key() && e.domain == domain) return e.id;
        if (e.domain != reservedDomain_) ++others;
    }
    if (clients_.size() >= max_) return 0;
    // The last `reserved_` slots are only for the reserved domain (the reverse HAL), so other
    // clients can never lock it out of its ACC status.
    if (domain != reservedDomain_ && others >= max_ - reserved_) return 0;
    const uint64_t id = nextId_++;
    clients_.push_back({id, std::move(channel), domain, powerOnly});
    return id;
}

void ClientRegistry::remove(uint64_t id) {
    std::lock_guard<std::mutex> lock(mu_);
    clients_.erase(std::remove_if(clients_.begin(), clients_.end(), [&](const Entry& e) { return e.id == id; }),
                   clients_.end());
}

std::vector<ClientRegistry::Entry> ClientRegistry::snapshot() const {
    std::lock_guard<std::mutex> lock(mu_);
    return clients_;
}

void ClientRegistry::dropDead(const std::vector<uint64_t>& dead) {
    if (dead.empty()) return;
    std::lock_guard<std::mutex> lock(mu_);
    for (uint64_t id : dead) {
        auto it = std::find_if(clients_.begin(), clients_.end(), [&](const Entry& e) { return e.id == id; });
        if (it != clients_.end()) {
            clients_.erase(it);
            ++dropped_;
        }
    }
}

void ClientRegistry::onPowerStatus(const PowerStatus& in) {
    PowerStatus s = overlay(in);
    std::vector<uint64_t> dead;
    bool delivered = false;
    for (const Entry& e : snapshot()) {
        if (e.channel->onPowerStatus(s)) {
            if (!e.powerOnly) delivered = true;  // `resumed` is for LibreHU-service (§6.4)
        } else {
            dead.push_back(e.id);
        }
    }
    dropDead(dead);
    std::lock_guard<std::mutex> lock(mu_);
    if (s.resumed) resumedLatch_ = !delivered;
}

void ClientRegistry::onEvent(const McuEvent& ev) {
    std::vector<uint64_t> dead;
    for (const Entry& e : snapshot()) {
        if (e.powerOnly) continue;
        if (!e.channel->onEvent(ev)) dead.push_back(e.id);
    }
    dropDead(dead);
}

void ClientRegistry::sendCurrent(uint64_t id, PowerStatus status) {
    PowerStatus s = overlay(status);
    std::shared_ptr<ClientChannel> ch;
    bool powerOnly = true;
    {
        std::lock_guard<std::mutex> lock(mu_);
        for (const Entry& e : clients_) {
            if (e.id == id) {
                ch = e.channel;
                powerOnly = e.powerOnly;
            }
        }
    }
    if (!ch) return;
    if (ch->onPowerStatus(s)) {
        if (s.resumed && !powerOnly) {
            std::lock_guard<std::mutex> lock(mu_);
            resumedLatch_ = false;
        }
    } else {
        dropDead({id});
    }
}

PowerStatus ClientRegistry::overlay(PowerStatus status) const {
    std::lock_guard<std::mutex> lock(mu_);
    if (resumedLatch_) status.resumed = true;
    return status;
}

size_t ClientRegistry::size() const {
    std::lock_guard<std::mutex> lock(mu_);
    return clients_.size();
}

uint64_t ClientRegistry::dropped() const {
    std::lock_guard<std::mutex> lock(mu_);
    return dropped_;
}

}  // namespace fytmcud
