"""Compiler flags that differ between GCC/Clang and clang-cl (RFD0003)."""

# clang-cl reads MSVC-style flags; -Wall there means -Weverything.
C11 = select({"@platforms//os:windows": ["/std:c11"], "//conditions:default": ["-std=c11"]})
# /Zc:__cplusplus: clang-cl otherwise reports 199711L, and gtest then takes
# its pre-C++17 paths.
CXX17 = select({"@platforms//os:windows": ["/std:c++17", "/Zc:__cplusplus"], "//conditions:default": ["-std=c++17"]})
WARNINGS = select({
    "@platforms//os:windows": ["/clang:-Wall", "-Wextra", "-Werror"],
    "//conditions:default": ["-Wall", "-Wextra", "-Werror"],
})
# The core links system libraries only (runtime_linkage_test). Windows has no
# system zlib, so there it comes from the registry.
CORE_LINKOPTS = select({
    "@platforms//os:windows": [],
    "//conditions:default": ["-lz", "-lm", "-pthread"],
})
CORE_DEPS = select({
    "@platforms//os:windows": ["@zlib", "@libbeam_host//:compiler_rt_builtins"],
    "//conditions:default": [],
})

# Tests of POSIX mechanisms themselves: dlsym(RTLD_NEXT) interposition, mmap
# guard pages, signals, terminals, fork/exec and dlopen.
POSIX_ONLY = select({
    "@platforms//os:windows": ["@platforms//:incompatible"],
    "//conditions:default": [],
})
