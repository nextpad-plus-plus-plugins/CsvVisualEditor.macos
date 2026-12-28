// Tiny test harness for the CsvVisualEditor core port (xUnit tests → CHECKs).
#pragma once

#include <cstdio>
#include <functional>
#include <string>
#include <vector>

namespace minitest {

struct Registry {
    static Registry &instance() {
        static Registry registry;
        return registry;
    }
    std::vector<std::pair<std::string, std::function<void()>>> tests;
    int failures = 0;
    int checks = 0;
    const char *current = "";
};

struct Registrar {
    Registrar(const char *name, std::function<void()> fn) {
        Registry::instance().tests.emplace_back(name, std::move(fn));
    }
};

inline void checkImpl(bool ok, const char *expr, const char *file, int line) {
    auto &r = Registry::instance();
    r.checks++;
    if (!ok) {
        r.failures++;
        fprintf(stderr, "[FAIL] %s: %s (%s:%d)\n", r.current, expr, file, line);
    }
}

inline int runAll() {
    auto &r = Registry::instance();
    for (auto &test : r.tests) {
        r.current = test.first.c_str();
        try {
            test.second();
        } catch (const std::exception &e) {
            r.failures++;
            fprintf(stderr, "[FAIL] %s: unexpected exception: %s\n", r.current, e.what());
        } catch (...) {
            r.failures++;
            fprintf(stderr, "[FAIL] %s: unexpected unknown exception\n", r.current);
        }
    }
    printf("%d checks in %zu tests, %d failure(s)\n", r.checks, r.tests.size(), r.failures);
    printf("RESULT: %s\n", r.failures == 0 ? "ALL PASS" : "FAILURES");
    return r.failures == 0 ? 0 : 1;
}

}  // namespace minitest

#define TEST(name)                                                      \
    static void test_##name();                                          \
    static minitest::Registrar registrar_##name(#name, test_##name);    \
    static void test_##name()

#define CHECK(expr) minitest::checkImpl(static_cast<bool>(expr), #expr, __FILE__, __LINE__)

#define CHECK_THROWS(expr)                                   \
    do {                                                     \
        bool thrown_ = false;                                \
        try {                                                \
            (void)(expr);                                    \
        } catch (...) {                                      \
            thrown_ = true;                                  \
        }                                                    \
        minitest::checkImpl(thrown_, "throws: " #expr, __FILE__, __LINE__); \
    } while (0)
