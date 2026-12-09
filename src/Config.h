// Timing parameters (spec §5.4, /vendor/etc/fytmcu/fyt-6315.json) and persisted user settings
// (§7.4, /data/vendor/fytmcu/settings.json).
//
// Both files are parsed by a small strict parser that accepts only one flat JSON object of
// integers, booleans and null, at most 4 KiB. Anything else is a parse error and the caller falls
// back to defaults; a broken file can never crash the daemon or yield half-applied values.
#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace fytmcu {

constexpr size_t kMaxConfigBytes = 4096;

// ---- flat JSON -------------------------------------------------------------------------------

struct JsonValue {
    enum class Kind { NUL, BOOL, INT } kind = Kind::NUL;
    bool b = false;
    int64_t i = 0;
};

struct FlatJson {
    std::map<std::string, JsonValue> values;
};

// Returns nullopt (and sets *error) on any deviation: nesting, strings as values, floats,
// exponents, duplicate keys, escapes in keys, trailing bytes, more than 4 KiB, integers outside
// int32.
std::optional<FlatJson> parseFlatJson(std::string_view text, std::string* error);

// ---- timing ----------------------------------------------------------------------------------

constexpr int32_t kDefaultOffDelayMs = 3000;
constexpr int32_t kMaxOffDelayMs = 10000;
constexpr int32_t kMaxPrepTimeoutMs = 5000;
constexpr int32_t kMaxTimingValueMs = 600000;

// Gate-measured values; nullopt = not measured yet ("profile unusable").
struct TimingConfig {
    std::optional<int32_t> prepBudgetMs;        // G-MCU-2
    std::optional<int32_t> cutAfterAccOffMs;    // G-MCU-2
    std::optional<int32_t> readyDeadlineMs;     // G-MCU-2
    std::optional<int32_t> heartbeatSilenceMs;  // G-MCU-3
    std::optional<int32_t> restartGapMs;        // FM-S1

    // min(5000, cutAfterAccOffMs - offDelayMs - 2000), clamped to [0, 5000]; 5000 while unmeasured.
    int32_t prepTimeoutMs(int32_t offDelayMs) const;

    // Empty when every parameter is present and the cross-checks hold; otherwise one human-readable
    // reason per problem. `vendor.fytmcu.validated` = problems(...).empty().
    std::vector<std::string> problems(int32_t offDelayMs) const;
    bool validated(int32_t offDelayMs) const { return problems(offDelayMs).empty(); }
};

struct TimingParse {
    TimingConfig config;  // all-unmeasured on error
    std::string error;    // empty on success
};

// Schema: {"version": 1, "prepBudgetMs": int|null, "cutAfterAccOffMs": int|null,
//          "readyDeadlineMs": int|null, "heartbeatSilenceMs": int|null, "restartGapMs": int|null}
// Every key is required (null = unmeasured), unknown keys are an error, ints must be 1..600000.
TimingParse parseTimingConfig(std::string_view text);

// ---- settings --------------------------------------------------------------------------------

struct Settings {
    int32_t offDelayMs = kDefaultOffDelayMs;
    bool clock24h = true;

    bool operator==(const Settings& o) const { return offDelayMs == o.offDelayMs && clock24h == o.clock24h; }
};

int32_t clampOffDelayMs(int64_t ms);

struct SettingsParse {
    Settings settings;  // defaults on error
    std::string error;
};

// Schema: {"offDelayMs": int, "clock24h": bool}. offDelayMs is clamped to 0..10000.
SettingsParse parseSettings(std::string_view text);
std::string serializeSettings(const Settings& s);

// Crash-safe file store: remove any stale `settings.json.tmp`, create it with O_EXCL|O_NOFOLLOW,
// write, fsync, rename over `settings.json`, fsync the directory. A crash at any point leaves either
// the old or the new file; a stale .tmp is ignored by load(). load() refuses a symlinked file
// (O_NOFOLLOW). save() returns false with "<step>: <strerror(errno at that step)>" on any failure,
// including a failed directory fsync (the file may then be in place but not yet durable).
// Storage I/O: call only from the I/O thread (LatestSettingsQueue::run), never the control thread.
class SettingsStore {
  public:
    explicit SettingsStore(std::string dir) : dir_(std::move(dir)) {}
    SettingsParse load() const;               // missing / unreadable / corrupt -> defaults + error
    bool save(const Settings& s, std::string* error) const;
    std::string path() const { return dir_ + "/settings.json"; }

  private:
    std::string dir_;
};

}  // namespace fytmcu
