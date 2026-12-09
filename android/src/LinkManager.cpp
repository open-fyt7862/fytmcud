#include "LinkManager.h"

#include <algorithm>
#include <cstring>
#include <utility>

#include "WrapperConfig.h"

namespace fytmcud {

using fytmcu::LogCode;

LinkManager::LinkManager(PortDriver& driver, fytmcu::Logger& logger, std::function<void()> onOpened,
                         std::function<void()> onClosed)
    : driver_(driver), logger_(logger), onOpened_(std::move(onOpened)), onClosed_(std::move(onClosed)) {}

void LinkManager::openInitial(int64_t nowMs) {
    if (up_ || retryAt_) return;
    backoffMs_ = 0;
    attempt(nowMs);
}

void LinkManager::attempt(int64_t nowMs) {
    std::string err;
    if (driver_.open(&err)) {
        ++generation_;
        driver_.resetParser();
        driver_.startReader(generation_);
        up_ = true;
        retryAt_.reset();
        backoffMs_ = 0;
        if (failuresSinceLog_ > 0 || failLoggedAt_)
            logger_.log(LogCode::REOPEN, std::string(kTtyPath) + " open after " +
                                             std::to_string(failuresSinceLog_) + " more failure(s)");
        failuresSinceLog_ = 0;
        failLoggedAt_.reset();
        if (onOpened_) onOpened_();
        return;
    }
    ++openFailures_;
    backoffMs_ = backoffMs_ == 0 ? kReopenFirstRetryMs : std::min(backoffMs_ * 2, kReopenMaxRetryMs);
    retryAt_ = nowMs + backoffMs_;
    if (!failLoggedAt_ || nowMs - *failLoggedAt_ >= kReopenFailLogIntervalMs) {
        logger_.log(LogCode::REOPEN, std::string(kTtyPath) + " open failed: " + err + "; retry in " +
                                         std::to_string(backoffMs_) + " ms");
        failLoggedAt_ = nowMs;
        failuresSinceLog_ = 0;
    } else {
        ++failuresSinceLog_;
    }
}

void LinkManager::takeDown() {
    if (!up_) return;
    driver_.stopReader();
    driver_.close();
    up_ = false;
    if (onClosed_) onClosed_();
}

void LinkManager::requestReopen(int64_t nowMs, const std::string& why) {
    if (!up_ && retryAt_) return;  // already down and retrying
    ++reopens_;
    logger_.log(LogCode::REOPEN, "reopen " + std::string(kTtyPath) + ": " + why);
    takeDown();
    backoffMs_ = 0;
    attempt(nowMs);
}

void LinkManager::onReaderError(uint64_t generation, int err, int64_t nowMs) {
    if (generation != generation_ || !up_) return;
    requestReopen(nowMs, std::string("reader: ") + (err ? std::strerror(err) : "hang-up"));
}

void LinkManager::poll(int64_t nowMs) {
    if (!up_ && retryAt_ && nowMs >= *retryAt_) {
        retryAt_.reset();
        attempt(nowMs);
    }
}

}  // namespace fytmcud
