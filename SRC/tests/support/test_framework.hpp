// Tiny self-contained test harness (no third-party dependency yet; see
// docs/testing.md for the plan to move to a pinned framework).
#pragma once

#include <exception>
#include <functional>
#include <iostream>
#include <string>
#include <vector>

namespace p3fes::test {

struct TestCase {
    const char* name;
    std::function<void()> body;
};

inline std::vector<TestCase>& registry()
{
    static std::vector<TestCase> tests;
    return tests;
}

struct Registrar {
    Registrar(const char* name, std::function<void()> body) { registry().push_back({name, std::move(body)}); }
};

struct Failure : std::exception {
    std::string message;
    explicit Failure(std::string m) : message(std::move(m)) {}
    const char* what() const noexcept override { return message.c_str(); }
};

inline int runAll(const char* filter)
{
    int failed = 0;
    int ran = 0;
    for (const auto& t : registry()) {
        if (filter != nullptr && std::string(t.name).find(filter) == std::string::npos) {
            continue;
        }
        ++ran;
        try {
            t.body();
            std::cout << "[ PASS ] " << t.name << '\n';
        } catch (const std::exception& e) {
            ++failed;
            std::cout << "[ FAIL ] " << t.name << ": " << e.what() << '\n';
        }
    }
    std::cout << ran - failed << '/' << ran << " tests passed\n";
    return failed == 0 && ran > 0 ? 0 : 1;
}

} // namespace p3fes::test

#define P3_CAT2(a, b) a##b
#define P3_CAT(a, b) P3_CAT2(a, b)
#define TEST_CASE(name)                                                                       \
    static void P3_CAT(p3test_fn_, __LINE__)();                                               \
    static const ::p3fes::test::Registrar P3_CAT(p3test_reg_, __LINE__)(name, &P3_CAT(p3test_fn_, __LINE__)); \
    static void P3_CAT(p3test_fn_, __LINE__)()

#define CHECK(cond)                                                                            \
    do {                                                                                       \
        if (!(cond)) {                                                                         \
            throw ::p3fes::test::Failure(std::string(__FILE__) + ":" + std::to_string(__LINE__) + \
                                         ": CHECK(" #cond ") failed");                         \
        }                                                                                      \
    } while (0)

#define CHECK_EQ(a, b)                                                                         \
    do {                                                                                       \
        if (!((a) == (b))) {                                                                   \
            throw ::p3fes::test::Failure(std::string(__FILE__) + ":" + std::to_string(__LINE__) + \
                                         ": CHECK_EQ(" #a ", " #b ") failed");                 \
        }                                                                                      \
    } while (0)

#define CHECK_THROWS_AS(expr, type)                                                            \
    do {                                                                                       \
        bool p3_threw = false;                                                                 \
        try {                                                                                  \
            (void)(expr);                                                                      \
        } catch (const type&) {                                                                \
            p3_threw = true;                                                                   \
        }                                                                                      \
        if (!p3_threw) {                                                                       \
            throw ::p3fes::test::Failure(std::string(__FILE__) + ":" + std::to_string(__LINE__) + \
                                         ": expected " #type " from " #expr);                 \
        }                                                                                      \
    } while (0)
