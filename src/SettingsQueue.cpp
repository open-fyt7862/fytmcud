#include "SettingsQueue.h"

namespace fytmcu {

void LatestSettingsQueue::persist(const Settings& s) {
    {
        std::lock_guard<std::mutex> lock(mu_);
        pending_ = s;
        ++generation_;
    }
    cv_.notify_one();
}

void LatestSettingsQueue::stop() {
    {
        std::lock_guard<std::mutex> lock(mu_);
        stop_ = true;
    }
    cv_.notify_one();
}

void LatestSettingsQueue::run(const WriteFn& write) {
    std::unique_lock<std::mutex> lock(mu_);
    while (true) {
        cv_.wait(lock, [&] { return stop_ || pending_.has_value(); });
        if (!pending_) return;  // stopped with nothing left

        Settings value = *pending_;
        pending_.reset();
        writing_ = true;
        lock.unlock();
        const bool ok = write(value);  // storage I/O outside the lock
        lock.lock();
        writing_ = false;
        if (ok) {
            ++writes_;
            continue;
        }
        ++failures_;
        if (!pending_) pending_ = value;  // retry unless something newer arrived
        if (stop_) {
            // One final attempt was made; do not spin on a broken disk at shutdown.
            pending_.reset();
            return;
        }
        // Wait out the retry interval, but wake early for a newer value or stop.
        const uint64_t seen = generation_;
        cv_.wait_for(lock, retry_, [&] { return stop_ || generation_ != seen; });
    }
}

uint64_t LatestSettingsQueue::writes() const {
    std::lock_guard<std::mutex> lock(mu_);
    return writes_;
}

uint64_t LatestSettingsQueue::failures() const {
    std::lock_guard<std::mutex> lock(mu_);
    return failures_;
}

bool LatestSettingsQueue::idle() const {
    std::lock_guard<std::mutex> lock(mu_);
    return !pending_ && !writing_;
}

}  // namespace fytmcu
