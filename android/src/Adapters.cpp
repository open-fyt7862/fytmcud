#include "Adapters.h"

#include <cerrno>
#include <chrono>
#include <cstring>
#include <thread>
#include <fcntl.h>
#include <unistd.h>
#include <utility>

#include "WrapperConfig.h"

namespace fytmcud {

using fytmcu::LogCode;

bool PropertyPlatform::bootCompleted() const { return props_.get(kPropBootCompleted, "0") == "1"; }

// ---- AsyncPropertySetter -----------------------------------------------------------------------

void AsyncPropertySetter::set(const std::string& name, const std::string& value) {
    {
        std::lock_guard<std::mutex> lock(mu_);
        pending_[name] = value;
    }
    cv_.notify_all();
}

void AsyncPropertySetter::run() {
    std::unique_lock<std::mutex> lock(mu_);
    for (;;) {
        cv_.wait(lock, [&] { return stop_ || !pending_.empty(); });
        if (pending_.empty() && stop_) return;
        std::map<std::string, std::string> batch;
        batch.swap(pending_);
        writing_ = true;
        lock.unlock();
        uint64_t ok = 0;
        std::map<std::string, std::string> failed;
        for (const auto& kv : batch) {
            if (props_.set(kv.first, kv.second))
                ++ok;
            else
                failed.insert(kv);
        }
        if (!failed.empty() && logger_)
            logger_->log(fytmcu::LogCode::WRITE_FAIL, "setprop " + failed.begin()->first + " failed; retry in " +
                                                          std::to_string(retryMs_) + " ms");
        lock.lock();
        writing_ = false;
        writes_ += ok;
        failures_ += failed.size();
        // Retry a failed value unless a newer one arrived meanwhile (latest value wins).
        for (auto& kv : failed) pending_.insert(std::move(kv));
        cv_.notify_all();
        if (stop_) {
            if (failed.empty() && pending_.empty()) return;
            if (!failed.empty()) return;  // no retry loop during shutdown
            continue;
        }
        if (!failed.empty()) cv_.wait_for(lock, std::chrono::milliseconds(retryMs_), [&] { return stop_; });
    }
}

void AsyncPropertySetter::stop() {
    {
        std::lock_guard<std::mutex> lock(mu_);
        stop_ = true;
    }
    cv_.notify_all();
}

bool AsyncPropertySetter::idle() const {
    std::lock_guard<std::mutex> lock(mu_);
    return pending_.empty() && !writing_;
}

uint64_t AsyncPropertySetter::writes() const {
    std::lock_guard<std::mutex> lock(mu_);
    return writes_;
}

uint64_t AsyncPropertySetter::failures() const {
    std::lock_guard<std::mutex> lock(mu_);
    return failures_;
}

void ValidatedPublisher::update(bool validated) {
    if (last_ && *last_ == validated) return;
    last_ = validated;
    setter_.set(kPropValidated, validated ? "1" : "0");
}

// ---- DataReadyWatcher --------------------------------------------------------------------------

DataReadyWatcher::DataReadyWatcher(PropertyStore& props, const fytmcu::SettingsStore& store, fytmcu::Logger& logger,
                                   Post post, OnReady onReady)
    : props_(props), store_(store), logger_(logger), post_(std::move(post)), onReady_(std::move(onReady)) {}

bool DataReadyWatcher::runOnce(int64_t timeoutMs) {
    if (fired_) return true;
    if (props_.get(kPropDataReady, "0") != "1" && !props_.waitFor(kPropDataReady, "1", timeoutMs)) return false;
    fytmcu::SettingsParse loaded = store_.load();  // storage I/O on this thread, not the control thread
    if (!loaded.error.empty())
        logger_.log(LogCode::SETTINGS, "settings.json: " + loaded.error + "; using defaults");
    fytmcu::Settings s = loaded.settings;
    OnReady onReady = onReady_;
    // Retry the post until the control queue accepts it: dropping data-ready would leave settings
    // unpersisted for the whole boot.
    int tries = 0;
    while (!post_([onReady, s] { onReady(s); })) {
        if (++tries >= 500) {  // 5 s: the control loop has stopped or is wedged (the supervisor handles that)
            logger_.log(LogCode::SETTINGS, "data ready: control queue refused the task; settings stay in memory");
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    fired_ = true;
    return true;
}

void DataReadyWatcher::run(const std::atomic<bool>& stop) {
    while (!stop.load() && !runOnce(1000)) {
    }
}

// ---- files and clocks --------------------------------------------------------------------------

fytmcu::TimingParse loadTimingFile(const std::string& path) {
    fytmcu::TimingParse bad;
    int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        bad.error = path + ": " + std::strerror(errno);
        return bad;
    }
    std::string text;
    char buf[1024];
    for (;;) {
        ssize_t r = ::read(fd, buf, sizeof buf);
        if (r < 0 && errno == EINTR) continue;
        if (r < 0) {
            bad.error = path + ": read: " + std::strerror(errno);
            ::close(fd);
            return bad;
        }
        if (r == 0) break;
        text.append(buf, static_cast<size_t>(r));
        if (text.size() > fytmcu::kMaxConfigBytes) {
            ::close(fd);
            bad.error = path + ": larger than 4 KiB";
            return bad;
        }
    }
    ::close(fd);
    fytmcu::TimingParse parsed = fytmcu::parseTimingConfig(text);
    if (!parsed.error.empty()) parsed.error = path + ": " + parsed.error;
    return parsed;
}

std::optional<fytmcu::WallTime> wallTimeFromEpoch(std::time_t t) {
    struct tm tm {};
    if (::localtime_r(&t, &tm) == nullptr) return std::nullopt;
    const int year = tm.tm_year + 1900;
    if (year < 2024 || year > 2099) return std::nullopt;
    fytmcu::WallTime w;
    w.year = year;
    w.month = tm.tm_mon + 1;
    w.day = tm.tm_mday;
    w.hour = tm.tm_hour;
    w.minute = tm.tm_min;
    w.second = tm.tm_sec > 59 ? 59 : tm.tm_sec;  // leap second
    return w;
}

}  // namespace fytmcud
