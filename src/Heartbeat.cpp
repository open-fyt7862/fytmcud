#include "Heartbeat.h"

#include <string>
#include <utility>

#include "Encoder.h"

namespace fytmcu {

Heartbeat::Heartbeat(FrameWriter& writer, Logger& logger, std::function<bool()> txGate,
                     std::function<void()> wakeControl)
    : writer_(writer), logger_(logger), txGate_(std::move(txGate)), wakeControl_(std::move(wakeControl)) {}

void Heartbeat::start(int64_t bootMs, int64_t monoMs) {
    next_ = bootMs;
    failures_ = 0;
    lastTickMono_.store(monoMs, std::memory_order_release);
}

int64_t Heartbeat::onTimer(int64_t bootMs, int64_t monoMs) {
    lastTickMono_.store(monoMs, std::memory_order_release);
    if (bootMs < next_) return next_;  // early or spurious wake

    if (txGate_()) {
        if (writer_.write(Encoder::heartbeat())) {
            ++sent_;
            failures_ = 0;
        } else {
            ++failures_;
            logger_.log(LogCode::WRITE_FAIL, "heartbeat write failed (" + std::to_string(failures_) + ")");
            if (failures_ >= kHeartbeatFailuresBeforeReopen) {
                failures_ = 0;
                ++reopenRequests_;
                // Raise once; a request still pending is not raised again.
                if (!reopenRequested_.exchange(true, std::memory_order_acq_rel)) {
                    logger_.log(LogCode::REOPEN, "heartbeat requests port reopen");
                    wakeControl_();
                }
            }
        }
    } else {
        ++gated_;
    }

    next_ += kHeartbeatPeriodMs;
    if (next_ <= bootMs) next_ = bootMs + kHeartbeatPeriodMs;
    return next_;
}

}  // namespace fytmcu
