#include "EventLog.h"

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

#include "WrapperConfig.h"

namespace fytmcud {

EventLog::EventLog(const fytmcu::Clock& clock, size_t fileBytes, size_t pendingBytes)
    : clock_(clock), fileBytes_(fileBytes), pendingMax_(pendingBytes) {}

EventLog::~EventLog() {
    if (fd_ >= 0) ::close(fd_);
}

void EventLog::log(fytmcu::LogCode code, std::string_view text) {
    char stamp[32];
    std::snprintf(stamp, sizeof stamp, "%lld ", static_cast<long long>(clock_.boottimeMs()));
    std::string line = stamp;
    line += fytmcu::logCodeName(code);
    line += ' ';
    for (char c : text) {
        if (line.size() >= kEventLogMaxLine) break;
        line += (c == '\n' || c == '\r') ? ' ' : c;
    }
    line += '\n';
    {
        std::lock_guard<std::mutex> lock(mu_);
        pending_.push_back(std::move(line));
        pendingBytes_ += pending_.back().size();
        while (pendingBytes_ > pendingMax_ && pending_.size() > 1) {
            pendingBytes_ -= pending_.front().size();
            pending_.pop_front();
            ++dropped_;
        }
    }
    cv_.notify_one();
}

void EventLog::enable(const std::string& dir) {
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (!dir_.empty()) return;
        dir_ = dir;
    }
    cv_.notify_one();
}

bool EventLog::appendIo(const std::string& dir, const std::string& chunk, std::string* err) {
    const std::string path = dir + "/" + kEventLogName;
    if (fd_ >= 0 && fileSize_ > 0 && fileSize_ + chunk.size() > fileBytes_) {
        ::close(fd_);
        fd_ = -1;
        if (::rename(path.c_str(), (path + ".1").c_str()) != 0 && errno != ENOENT) {
            *err = std::string("rename: ") + std::strerror(errno);
            return false;
        }
        ++rotations_;
    }
    if (fd_ < 0) {
        fd_ = ::open(path.c_str(), O_WRONLY | O_CREAT | O_APPEND | O_NOFOLLOW | O_CLOEXEC, 0640);
        if (fd_ < 0) {
            *err = std::string("open: ") + std::strerror(errno);
            return false;
        }
        struct stat st {};
        fileSize_ = ::fstat(fd_, &st) == 0 ? static_cast<size_t>(st.st_size) : 0;
        if (fileSize_ > 0 && fileSize_ + chunk.size() > fileBytes_) return appendIo(dir, chunk, err);
    }
    size_t off = 0;
    while (off < chunk.size()) {
        ssize_t r = ::write(fd_, chunk.data() + off, chunk.size() - off);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) {
            *err = std::string("write: ") + std::strerror(errno);
            ::close(fd_);
            fd_ = -1;
            return false;
        }
        off += static_cast<size_t>(r);
    }
    fileSize_ += chunk.size();
    return true;
}

void EventLog::run() {
    std::unique_lock<std::mutex> lock(mu_);
    for (;;) {
        cv_.wait(lock, [&] { return stop_ || (!dir_.empty() && !pending_.empty()); });
        if (dir_.empty() || pending_.empty()) {
            if (stop_) return;
            continue;
        }
        std::deque<std::string> batch;
        batch.swap(pending_);
        pendingBytes_ = 0;
        const uint64_t lost = dropped_ - droppedReported_;
        droppedReported_ = dropped_;
        const std::string dir = dir_;
        writing_ = true;
        lock.unlock();

        if (lost > 0) {
            char note[96];
            std::snprintf(note, sizeof note, "%lld LOG %llu line(s) dropped\n",
                          static_cast<long long>(clock_.boottimeMs()), static_cast<unsigned long long>(lost));
            batch.push_front(note);
        }
        // Chunks never larger than one ring half, so rotation keeps each file <= fileBytes_.
        std::vector<std::string> chunks(1);
        for (std::string& l : batch) {
            if (!chunks.back().empty() && chunks.back().size() + l.size() > fileBytes_) chunks.emplace_back();
            chunks.back() += l;
        }
        uint64_t failed = 0;
        for (const std::string& c : chunks) {
            std::string err;
            if (!appendIo(dir, c, &err)) ++failed;  // the chunk is lost; the next one retries the open
        }

        lock.lock();
        writing_ = false;
        writeFailures_ += failed;
        cv_.notify_all();
        if (stop_ && pending_.empty()) return;
    }
}

void EventLog::stop() {
    {
        std::lock_guard<std::mutex> lock(mu_);
        stop_ = true;
    }
    cv_.notify_all();
}

uint64_t EventLog::droppedLines() const {
    std::lock_guard<std::mutex> lock(mu_);
    return dropped_;
}

uint64_t EventLog::writeFailures() const {
    std::lock_guard<std::mutex> lock(mu_);
    return writeFailures_;
}

uint64_t EventLog::rotations() const { return rotations_.load(); }

bool EventLog::idle() const {
    std::lock_guard<std::mutex> lock(mu_);
    return !writing_ && (pending_.empty() || dir_.empty());
}

}  // namespace fytmcud
