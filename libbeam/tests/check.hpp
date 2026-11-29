// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Leandro Ostera <leandro@ostera.io>
//
// Checks for the C++ test programs, each of which runs as one Cargo test
// (RFD0009): CHECK records a failure and goes on, REQUIRE ends the program,
// and libbeam_check::exit_status() is what main returns.
#ifndef LIBBEAM_TESTS_CHECK_HPP
#define LIBBEAM_TESTS_CHECK_HPP

#include <cstdlib>
#include <iostream>
#include <sstream>

namespace libbeam_check {
inline int& failures() {
    static int count = 0;
    return count;
}
// While positive, failures are counted but not printed: fails() expects one.
inline int& quiet() {
    static int depth = 0;
    return depth;
}
inline void fail(const char* file, int line, const std::string& what) {
    ++failures();
    if (quiet() == 0) std::cerr << file << ':' << line << ": check failed: " << what << '\n';
}
// Whether `check` records at least one failure; those failures don't count.
template<class F> bool fails(F&& check) {
    const int before = failures();
    ++quiet();
    check();
    --quiet();
    const bool failed = failures() > before;
    failures() = before;
    return failed;
}
inline int exit_status() {
    if (failures() == 0) return 0;
    std::cerr << failures() << " check(s) failed\n";
    return 1;
}
template<class A, class B> std::string compared(const char* text, const A& a, const B& b) {
    std::ostringstream out;
    out << text << " (" << a << " vs " << b << ')';
    return out.str();
}
}  // namespace libbeam_check

#define CHECK(condition) \
    ((condition) ? (void)0 : libbeam_check::fail(__FILE__, __LINE__, #condition))
#define CHECK_EQ(a, b) \
    (((a) == (b)) ? (void)0 : libbeam_check::fail(__FILE__, __LINE__, libbeam_check::compared(#a " == " #b, (a), (b))))
#define REQUIRE(condition)                                              \
    do {                                                                \
        if (!(condition)) {                                             \
            libbeam_check::fail(__FILE__, __LINE__, #condition);        \
            std::exit(1);                                               \
        }                                                               \
    } while (0)

#endif
