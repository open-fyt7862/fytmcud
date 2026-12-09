#include "Config.h"

#include <fcntl.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <limits>

namespace fytmcu {

// ---- flat JSON -------------------------------------------------------------------------------

namespace {

class Cursor {
  public:
    explicit Cursor(std::string_view s) : s_(s) {}
    bool atEnd() const { return i_ >= s_.size(); }
    char peek() const { return atEnd() ? '\0' : s_[i_]; }
    void next() { ++i_; }
    size_t pos() const { return i_; }
    void skipWs() {
        while (!atEnd() && (s_[i_] == ' ' || s_[i_] == '\t' || s_[i_] == '\n' || s_[i_] == '\r')) ++i_;
    }
    bool literal(std::string_view word) {
        if (s_.substr(i_, word.size()) != word) return false;
        i_ += word.size();
        return true;
    }

  private:
    std::string_view s_;
    size_t i_ = 0;
};

bool fail(std::string* error, const std::string& what, size_t pos) {
    if (error) *error = what + " at byte " + std::to_string(pos);
    return false;
}

bool parseKey(Cursor& c, std::string* key, std::string* error) {
    if (c.peek() != '"') return fail(error, "expected key", c.pos());
    c.next();
    key->clear();
    while (true) {
        if (c.atEnd()) return fail(error, "unterminated key", c.pos());
        char ch = c.peek();
        if (ch == '"') break;
        bool ok = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '_';
        if (!ok) return fail(error, "unsupported character in key", c.pos());
        key->push_back(ch);
        if (key->size() > 64) return fail(error, "key too long", c.pos());
        c.next();
    }
    c.next();
    if (key->empty()) return fail(error, "empty key", c.pos());
    return true;
}

bool parseValue(Cursor& c, JsonValue* v, std::string* error) {
    if (c.literal("null")) {
        v->kind = JsonValue::Kind::NUL;
        return true;
    }
    if (c.literal("true")) {
        v->kind = JsonValue::Kind::BOOL;
        v->b = true;
        return true;
    }
    if (c.literal("false")) {
        v->kind = JsonValue::Kind::BOOL;
        v->b = false;
        return true;
    }
    bool neg = false;
    if (c.peek() == '-') {
        neg = true;
        c.next();
    }
    if (c.peek() < '0' || c.peek() > '9') return fail(error, "unsupported value", c.pos());
    if (c.peek() == '0') {
        c.next();
        if (c.peek() >= '0' && c.peek() <= '9') return fail(error, "leading zero", c.pos());
        v->kind = JsonValue::Kind::INT;
        v->i = 0;
    } else {
        int64_t acc = 0;
        int digits = 0;
        while (c.peek() >= '0' && c.peek() <= '9') {
            if (++digits > 10) return fail(error, "integer too long", c.pos());
            acc = acc * 10 + (c.peek() - '0');
            c.next();
        }
        v->kind = JsonValue::Kind::INT;
        v->i = neg ? -acc : acc;
    }
    if (c.peek() == '.' || c.peek() == 'e' || c.peek() == 'E') return fail(error, "non-integer number", c.pos());
    if (v->i < std::numeric_limits<int32_t>::min() || v->i > std::numeric_limits<int32_t>::max())
        return fail(error, "integer out of int32 range", c.pos());
    return true;
}

}  // namespace

std::optional<FlatJson> parseFlatJson(std::string_view text, std::string* error) {
    if (text.size() > kMaxConfigBytes) {
        fail(error, "file larger than 4096 bytes", 0);
        return std::nullopt;
    }
    Cursor c(text);
    FlatJson out;
    c.skipWs();
    if (c.peek() != '{') {
        fail(error, "expected '{'", c.pos());
        return std::nullopt;
    }
    c.next();
    c.skipWs();
    if (c.peek() == '}') {
        c.next();
    } else {
        while (true) {
            c.skipWs();
            std::string key;
            if (!parseKey(c, &key, error)) return std::nullopt;
            c.skipWs();
            if (c.peek() != ':') {
                fail(error, "expected ':'", c.pos());
                return std::nullopt;
            }
            c.next();
            c.skipWs();
            JsonValue v;
            if (!parseValue(c, &v, error)) return std::nullopt;
            if (!out.values.emplace(key, v).second) {
                fail(error, "duplicate key " + key, c.pos());
                return std::nullopt;
            }
            c.skipWs();
            if (c.peek() == ',') {
                c.next();
                continue;
            }
            if (c.peek() == '}') {
                c.next();
                break;
            }
            fail(error, "expected ',' or '}'", c.pos());
            return std::nullopt;
        }
    }
    c.skipWs();
    if (!c.atEnd()) {
        fail(error, "trailing bytes", c.pos());
        return std::nullopt;
    }
    return out;
}

// ---- timing ----------------------------------------------------------------------------------

int32_t TimingConfig::prepTimeoutMs(int32_t offDelayMs) const {
    if (!cutAfterAccOffMs) return kMaxPrepTimeoutMs;
    int64_t v = static_cast<int64_t>(*cutAfterAccOffMs) - offDelayMs - 2000;
    return static_cast<int32_t>(std::clamp<int64_t>(v, 0, kMaxPrepTimeoutMs));
}

std::vector<std::string> TimingConfig::problems(int32_t offDelayMs) const {
    std::vector<std::string> p;
    auto need = [&](const std::optional<int32_t>& v, const char* name) {
        if (!v) p.push_back(std::string(name) + " not measured");
    };
    need(prepBudgetMs, "prepBudgetMs (G-MCU-2)");
    need(cutAfterAccOffMs, "cutAfterAccOffMs (G-MCU-2)");
    need(readyDeadlineMs, "readyDeadlineMs (G-MCU-2)");
    need(heartbeatSilenceMs, "heartbeatSilenceMs (G-MCU-3)");
    need(restartGapMs, "restartGapMs (FM-S1)");
    if (cutAfterAccOffMs && static_cast<int64_t>(*cutAfterAccOffMs) - offDelayMs - 2000 <= 0)
        p.push_back("cutAfterAccOffMs - offDelayMs - 2000 leaves no time for powerDownPrepared");
    if (restartGapMs && heartbeatSilenceMs &&
        !(static_cast<int64_t>(*restartGapMs) + 1000 < static_cast<int64_t>(*heartbeatSilenceMs) / 2))
        p.push_back("restartGapMs + 1000 >= heartbeatSilenceMs / 2 (bench-only)");
    return p;
}

TimingParse parseTimingConfig(std::string_view text) {
    TimingParse r;
    std::string err;
    std::optional<FlatJson> j = parseFlatJson(text, &err);
    if (!j) {
        r.error = err;
        return r;
    }
    struct Field {
        const char* key;
        std::optional<int32_t> TimingConfig::*member;
    };
    static const Field kFields[] = {
        {"prepBudgetMs", &TimingConfig::prepBudgetMs},
        {"cutAfterAccOffMs", &TimingConfig::cutAfterAccOffMs},
        {"readyDeadlineMs", &TimingConfig::readyDeadlineMs},
        {"heartbeatSilenceMs", &TimingConfig::heartbeatSilenceMs},
        {"restartGapMs", &TimingConfig::restartGapMs},
    };
    TimingConfig cfg;
    size_t seen = 0;
    auto ver = j->values.find("version");
    if (ver == j->values.end() || ver->second.kind != JsonValue::Kind::INT || ver->second.i != 1) {
        r.error = "version must be 1";
        return r;
    }
    ++seen;
    for (const Field& f : kFields) {
        auto it = j->values.find(f.key);
        if (it == j->values.end()) {
            r.error = std::string("missing key ") + f.key;
            return r;
        }
        ++seen;
        const JsonValue& v = it->second;
        if (v.kind == JsonValue::Kind::NUL) continue;
        if (v.kind != JsonValue::Kind::INT || v.i < 1 || v.i > kMaxTimingValueMs) {
            r.error = std::string(f.key) + " must be null or an integer 1..600000";
            return r;
        }
        cfg.*(f.member) = static_cast<int32_t>(v.i);
    }
    if (seen != j->values.size()) {
        r.error = "unknown key";
        return r;
    }
    r.config = cfg;
    return r;
}

// ---- settings --------------------------------------------------------------------------------

int32_t clampOffDelayMs(int64_t ms) { return static_cast<int32_t>(std::clamp<int64_t>(ms, 0, kMaxOffDelayMs)); }

SettingsParse parseSettings(std::string_view text) {
    SettingsParse r;
    std::string err;
    std::optional<FlatJson> j = parseFlatJson(text, &err);
    if (!j) {
        r.error = err;
        return r;
    }
    auto off = j->values.find("offDelayMs");
    auto fmt = j->values.find("clock24h");
    if (j->values.size() != 2 || off == j->values.end() || fmt == j->values.end()) {
        r.error = "expected exactly offDelayMs and clock24h";
        return r;
    }
    if (off->second.kind != JsonValue::Kind::INT || fmt->second.kind != JsonValue::Kind::BOOL) {
        r.error = "wrong value types";
        return r;
    }
    r.settings.offDelayMs = clampOffDelayMs(off->second.i);
    r.settings.clock24h = fmt->second.b;
    return r;
}

std::string serializeSettings(const Settings& s) {
    return "{\"offDelayMs\": " + std::to_string(s.offDelayMs) + ", \"clock24h\": " + (s.clock24h ? "true" : "false") +
           "}\n";
}

SettingsParse SettingsStore::load() const {
    SettingsParse r;
    int fd = ::open(path().c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);  // never follow a planted symlink
    if (fd < 0) {
        r.error = std::string("open: ") + std::strerror(errno);
        return r;
    }
    std::string buf(kMaxConfigBytes + 1, '\0');
    size_t have = 0;
    while (have < buf.size()) {
        ssize_t n = ::read(fd, &buf[have], buf.size() - have);
        if (n < 0) {
            if (errno == EINTR) continue;
            const int err = errno;
            ::close(fd);
            r.error = std::string("read: ") + std::strerror(err);
            return r;
        }
        if (n == 0) break;
        have += static_cast<size_t>(n);
    }
    ::close(fd);
    buf.resize(have);
    if (have > kMaxConfigBytes) {
        r.error = "file larger than 4096 bytes";
        return r;
    }
    return parseSettings(buf);
}

bool SettingsStore::save(const Settings& s, std::string* error) const {
    // Every failure path captures errno before any cleanup call can overwrite it.
    auto fail = [&](const char* what, int err) {
        if (error) *error = std::string(what) + ": " + std::strerror(err);
        return false;
    };
    const std::string tmp = path() + ".tmp";
    const std::string body = serializeSettings(s);

    // A stale tmp (crash before rename) or anything planted at that name is removed first; the
    // new tmp is then created exclusively and never through a symlink.
    if (::unlink(tmp.c_str()) != 0 && errno != ENOENT) return fail("unlink stale tmp", errno);
    int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0) return fail("open tmp", errno);
    auto abandon = [&](const char* what) {
        const int err = errno;
        ::close(fd);
        ::unlink(tmp.c_str());
        return fail(what, err);
    };
    size_t done = 0;
    while (done < body.size()) {
        ssize_t n = ::write(fd, body.data() + done, body.size() - done);
        if (n < 0) {
            if (errno == EINTR) continue;
            return abandon("write tmp");
        }
        if (n == 0) {
            errno = EIO;
            return abandon("write tmp");
        }
        done += static_cast<size_t>(n);
    }
    if (::fsync(fd) != 0) return abandon("fsync tmp");
    if (::close(fd) != 0) {
        const int err = errno;
        ::unlink(tmp.c_str());
        return fail("close tmp", err);
    }
    if (::rename(tmp.c_str(), path().c_str()) != 0) {
        const int err = errno;
        ::unlink(tmp.c_str());
        return fail("rename", err);
    }
    // The new file is in place but is durable only once the directory entry is. Report a
    // directory failure so the caller (LatestSettingsQueue) retries; a retry is harmless.
    int dfd = ::open(dir_.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (dfd < 0) return fail("open dir", errno);
    if (::fsync(dfd) != 0) {
        const int err = errno;
        ::close(dfd);
        return fail("fsync dir", err);
    }
    ::close(dfd);
    return true;
}

}  // namespace fytmcu
