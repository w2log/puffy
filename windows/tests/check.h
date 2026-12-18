#pragma once

// A tiny test harness, so the project needs no test framework.

#include <cmath>
#include <functional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace check {

struct Failure : std::runtime_error {
    using std::runtime_error::runtime_error;
};

struct Test {
    const char* name;
    void (*run)();
};

inline std::vector<Test>& registry() {
    static std::vector<Test> tests;
    return tests;
}

[[noreturn]] inline void fail(const char* file, int line, const std::string& what) {
    std::ostringstream message;
    message << file << ":" << line << ": " << what;
    throw Failure(message.str());
}

}  // namespace check

#define TEST(name)                                                                              \
    static void name();                                                                         \
    static const bool name##_registered = (check::registry().push_back({#name, name}), true);   \
    static void name()

#define CHECK(condition)                                                    \
    do {                                                                    \
        if (!(condition)) check::fail(__FILE__, __LINE__, "CHECK(" #condition ")"); \
    } while (0)

#define CHECK_NEAR(actual, expected, tolerance)                                                      \
    do {                                                                                             \
        const double check_a = (actual), check_e = (expected);                                       \
        if (std::abs(check_a - check_e) > (tolerance)) {                                             \
            check::fail(__FILE__, __LINE__, #actual " is " + std::to_string(check_a) + ", expected " + \
                                                std::to_string(check_e));                            \
        }                                                                                            \
    } while (0)

#define CHECK_THROWS(ExceptionType, expression, predicate)                                     \
    do {                                                                                       \
        bool check_threw = false;                                                              \
        try {                                                                                  \
            (void)(expression);                                                                \
        } catch (const ExceptionType& error) {                                                 \
            check_threw = true;                                                                \
            if (!(predicate(error))) check::fail(__FILE__, __LINE__, std::string("wrong error: ") + error.what()); \
        }                                                                                      \
        if (!check_threw) check::fail(__FILE__, __LINE__, #expression " didn't throw");       \
    } while (0)
