// Minimal self-contained test harness (no gtest needed on the host). Each TEST registers itself;
// run_tests executes all of them and returns non-zero on any failure.
#pragma once

#include <cstdio>
#include <functional>
#include <string>
#include <vector>

namespace t {

struct Case {
    const char* name;
    std::function<void()> fn;
};

inline std::vector<Case>& registry() {
    static std::vector<Case> r;
    return r;
}

inline int& failures() {
    static int f = 0;
    return f;
}

inline int& checks() {
    static int c = 0;
    return c;
}

struct Registrar {
    Registrar(const char* name, std::function<void()> fn) { registry().push_back({name, std::move(fn)}); }
};

inline void fail(const char* file, int line, const std::string& what) {
    ++failures();
    std::fprintf(stderr, "  FAIL %s:%d: %s\n", file, line, what.c_str());
}

}  // namespace t

#define T_CAT2(a, b) a##b
#define T_CAT(a, b) T_CAT2(a, b)
#define TEST(name)                                                       \
    static void name();                                                  \
    static ::t::Registrar T_CAT(reg_, name)(#name, name);                \
    static void name()

#define CHECK(cond)                                              \
    do {                                                         \
        ++::t::checks();                                         \
        if (!(cond)) ::t::fail(__FILE__, __LINE__, #cond);       \
    } while (0)

#define CHECK_EQ(a, b)                                                                      \
    do {                                                                                    \
        ++::t::checks();                                                                    \
        if (!((a) == (b))) ::t::fail(__FILE__, __LINE__, std::string(#a " == " #b));        \
    } while (0)
