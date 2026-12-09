// Timing-config validation (§5.4) and the crash-safe settings store (§7.4).
#include <fcntl.h>
#include <sys/stat.h>
#include <stdlib.h>
#include <unistd.h>

#include <string>

#include "Config.h"
#include "TestMain.h"

using namespace fytmcu;

namespace {

const char* kMeasured =
    R"({"version": 1, "prepBudgetMs": 4000, "cutAfterAccOffMs": 12000, "readyDeadlineMs": 5000,
        "heartbeatSilenceMs": 10000, "restartGapMs": 2000})";

const char* kUnmeasured =
    R"({"version": 1, "prepBudgetMs": null, "cutAfterAccOffMs": null, "readyDeadlineMs": null,
        "heartbeatSilenceMs": null, "restartGapMs": null})";

std::string tempDir() {
    char tmpl[] = "/tmp/fytmcud-test-XXXXXX";
    char* d = mkdtemp(tmpl);
    return d ? std::string(d) : std::string();
}

void writeFile(const std::string& path, const std::string& body) {
    int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) return;
    ssize_t n = ::write(fd, body.data(), body.size());
    (void)n;
    ::close(fd);
}

}  // namespace

TEST(flat_json_accepts_only_flat_int_bool_null) {
    std::string err;
    auto j = parseFlatJson(R"( { "a": 1, "b_2": -3, "c": true, "d": false, "e": null } )", &err);
    CHECK(j.has_value());
    if (j) {
        CHECK_EQ(j->values.size(), 5u);
        CHECK(j->values["b_2"].i == -3);
    }
    CHECK(parseFlatJson("{}", &err).has_value());
    const char* bad[] = {
        "", "[]", "{", "}", R"({"a": 1,})", R"({"a" 1})", R"({"a": "x"})", R"({"a": 1.5})", R"({"a": 1e3})",
        R"({"a": 01})", R"({"a": {"b": 1}})", R"({"a": [1]})", R"({"a": 1, "a": 2})", R"({"a\n": 1})",
        R"({"": 1})", R"({"a": 1} x)", R"({"a": 99999999999})", R"({"a": 2147483648})", R"({"a": tru})",
        R"({"a": -})",
    };
    for (const char* b : bad) {
        err.clear();
        bool ok = parseFlatJson(b, &err).has_value();
        if (ok) std::fprintf(stderr, "    unexpectedly parsed: %s\n", b);
        CHECK(!ok);
    }
    CHECK(!parseFlatJson(std::string("{\"a\": 1}\0", 9), &err).has_value());
    CHECK(!parseFlatJson(std::string(5000, ' ') + "{}", &err).has_value());
}

TEST(timing_measured_config_validates) {
    TimingParse p = parseTimingConfig(kMeasured);
    CHECK(p.error.empty());
    CHECK(p.config.validated(kDefaultOffDelayMs));
    CHECK_EQ(p.config.prepTimeoutMs(3000), 5000);  // min(5000, 12000 - 3000 - 2000)
    CHECK_EQ(p.config.prepTimeoutMs(8000), 2000);
}

TEST(timing_unmeasured_is_unvalidated_with_reasons) {
    TimingParse p = parseTimingConfig(kUnmeasured);
    CHECK(p.error.empty());
    CHECK(!p.config.validated(3000));
    CHECK_EQ(p.config.problems(3000).size(), 5u);
    CHECK_EQ(p.config.prepTimeoutMs(3000), 5000);
    // Default-constructed (no file) is the same.
    CHECK_EQ(TimingConfig{}.problems(3000).size(), 5u);
}

TEST(timing_cross_checks) {
    TimingConfig t = parseTimingConfig(kMeasured).config;
    t.restartGapMs = 4000;  // 4000 + 1000 < 10000 / 2 fails
    CHECK(!t.validated(3000));
    t.restartGapMs = 3999;
    CHECK(t.validated(3000));
    t.cutAfterAccOffMs = 5000;  // 5000 - 3000 - 2000 = 0: no prep time
    CHECK(!t.validated(3000));
    CHECK_EQ(t.prepTimeoutMs(3000), 0);
    CHECK_EQ(t.prepTimeoutMs(10000), 0);  // clamped, never negative
}

TEST(timing_rejects_bad_files) {
    const char* bad[] = {
        R"({"version": 2, "prepBudgetMs": null, "cutAfterAccOffMs": null, "readyDeadlineMs": null, "heartbeatSilenceMs": null, "restartGapMs": null})",
        R"({"prepBudgetMs": null, "cutAfterAccOffMs": null, "readyDeadlineMs": null, "heartbeatSilenceMs": null, "restartGapMs": null})",
        R"({"version": 1, "cutAfterAccOffMs": null, "readyDeadlineMs": null, "heartbeatSilenceMs": null, "restartGapMs": null})",
        R"({"version": 1, "prepBudgetMs": 0, "cutAfterAccOffMs": null, "readyDeadlineMs": null, "heartbeatSilenceMs": null, "restartGapMs": null})",
        R"({"version": 1, "prepBudgetMs": 600001, "cutAfterAccOffMs": null, "readyDeadlineMs": null, "heartbeatSilenceMs": null, "restartGapMs": null})",
        R"({"version": 1, "prepBudgetMs": true, "cutAfterAccOffMs": null, "readyDeadlineMs": null, "heartbeatSilenceMs": null, "restartGapMs": null})",
        R"({"version": 1, "prepBudgetMs": null, "cutAfterAccOffMs": null, "readyDeadlineMs": null, "heartbeatSilenceMs": null, "restartGapMs": null, "extra": 1})",
        "garbage",
    };
    for (const char* b : bad) {
        TimingParse p = parseTimingConfig(b);
        CHECK(!p.error.empty());
        CHECK(!p.config.validated(3000));  // errors fall back to "unmeasured", never half-applied
        CHECK(!p.config.prepBudgetMs.has_value());
    }
}

TEST(settings_parse_and_defaults) {
    SettingsParse s = parseSettings(R"({"offDelayMs": 5000, "clock24h": false})");
    CHECK(s.error.empty());
    CHECK(s.settings.offDelayMs == 5000 && !s.settings.clock24h);
    CHECK_EQ(parseSettings(R"({"offDelayMs": 50000, "clock24h": true})").settings.offDelayMs, 10000);
    CHECK_EQ(parseSettings(R"({"offDelayMs": -1, "clock24h": true})").settings.offDelayMs, 0);
    for (const char* b : {"", "{", R"({"offDelayMs": 5000})", R"({"offDelayMs": true, "clock24h": true})",
                          R"({"offDelayMs": 5000, "clock24h": 1})", R"({"offDelayMs": 5000, "clock24h": true, "x": 1})"}) {
        SettingsParse p = parseSettings(b);
        CHECK(!p.error.empty());
        CHECK(p.settings == Settings{});
    }
    Settings x{1234, false};
    CHECK(parseSettings(serializeSettings(x)).settings == x);
}

TEST(settings_store_round_trip_and_crash_cases) {
    std::string dir = tempDir();
    CHECK(!dir.empty());
    SettingsStore store(dir);

    SettingsParse missing = store.load();
    CHECK(!missing.error.empty());
    CHECK(missing.settings == Settings{});

    std::string err;
    CHECK(store.save(Settings{7000, false}, &err));
    SettingsParse back = store.load();
    CHECK(back.error.empty());
    CHECK(back.settings == (Settings{7000, false}));
    CHECK(::access((dir + "/settings.json.tmp").c_str(), F_OK) != 0);  // no tmp left behind

    // Crash after writing the tmp file but before rename: the old file is still the one read.
    writeFile(dir + "/settings.json.tmp", R"({"offDelayMs": 1, "clock24h": tr)");
    CHECK(store.load().settings == (Settings{7000, false}));
    // The next save replaces the stale tmp.
    CHECK(store.save(Settings{2000, true}, &err));
    CHECK(store.load().settings == (Settings{2000, true}));

    // Torn / corrupt / oversized main file: defaults, never a crash.
    writeFile(store.path(), R"({"offDelayMs": 20)");
    CHECK(store.load().settings == Settings{});
    writeFile(store.path(), std::string(5000, '{'));
    SettingsParse big = store.load();
    CHECK(!big.error.empty() && big.settings == Settings{});
    writeFile(store.path(), std::string("\xff\xfe\x00\x01", 4));
    CHECK(store.load().settings == Settings{});

    // Unwritable directory: save reports an error and leaves nothing half-written.
    SettingsStore nowhere("/nonexistent-fytmcud-dir");
    CHECK(!nowhere.save(Settings{}, &err));
    CHECK(!err.empty());

    ::unlink(store.path().c_str());
    ::unlink((dir + "/settings.json.tmp").c_str());
    ::rmdir(dir.c_str());
}

// Review L1.
TEST(settings_store_never_writes_through_symlinks) {
    std::string dir = tempDir();
    SettingsStore store(dir);
    const std::string victim = dir + "/victim";
    writeFile(victim, "keep");
    // A symlink planted at the tmp name is removed, not followed.
    CHECK(::symlink(victim.c_str(), (dir + "/settings.json.tmp").c_str()) == 0);
    std::string err;
    CHECK(store.save(Settings{1500, true}, &err));
    char buf[16] = {};
    int fd = ::open(victim.c_str(), O_RDONLY);
    ssize_t n = ::read(fd, buf, sizeof buf - 1);
    ::close(fd);
    CHECK_EQ(std::string(buf, n > 0 ? static_cast<size_t>(n) : 0), std::string("keep"));
    CHECK(store.load().settings == (Settings{1500, true}));

    // A symlinked settings.json is refused on load (defaults), not followed.
    ::unlink(store.path().c_str());
    writeFile(victim, R"({"offDelayMs": 9000, "clock24h": false})");
    CHECK(::symlink(victim.c_str(), store.path().c_str()) == 0);
    SettingsParse p = store.load();
    CHECK(!p.error.empty());
    CHECK(p.settings == Settings{});

    ::unlink(store.path().c_str());
    ::unlink(victim.c_str());
    ::rmdir(dir.c_str());
}

TEST(settings_store_errors_report_the_failing_step_errno) {
    std::string err;
    SettingsStore nowhere("/nonexistent-fytmcud-dir");
    CHECK(!nowhere.save(Settings{}, &err));
    CHECK(err.find("open tmp") == 0);
    CHECK(err.find("No such file") != std::string::npos);

    // Read-only directory: creating the tmp fails with EACCES (skipped when running as root).
    if (::geteuid() != 0) {
        std::string dir = tempDir();
        CHECK(::chmod(dir.c_str(), 0500) == 0);
        SettingsStore ro(dir);
        CHECK(!ro.save(Settings{}, &err));
        CHECK(err.find("Permission denied") != std::string::npos);
        ::chmod(dir.c_str(), 0700);
        ::rmdir(dir.c_str());
    }
}
