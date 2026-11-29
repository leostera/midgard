# RFD0003 - A platform layer for Linux and Windows

- Feature Name: `platform-layer`
- Status: Implemented
- Author: Leandro Ostera
- Start Date: 2026-11-28
- Updated: 2026-11-28

## Summary

libbeam builds and runs only on macOS and Linux today, and has only been
measured on macOS. This RFD puts everything libbeam needs from the operating
system behind one small internal header, `core/platform.h`, with two
implementations: POSIX (macOS, Linux) and Win32. It also makes the build,
the tests and the scheduler benchmark run on Linux x86-64 and on Windows x64
with clang-cl. Nothing in the public API changes.

## Motivation

midgard runs Isolates on whatever machines its users have. RFD0001 and RFD0002
made the Engine multithreaded and event-driven on top of pthreads, a Darwin
kqueue and `clock_gettime`. The Engine core is otherwise plain C11. Today:

- **Linux** has every primitive, but nobody has run the suite there. The one
  Linux-only path is the timekeeper's monotonic condition variable. The build
  also needs Erlang and Elixir on the host.
- **Windows** has none of the primitives as written:
  - no pthreads, no `clock_gettime`, no `newlocale`/`uselocale`;
  - no kqueue;
  - MSVC's `cl` doesn't accept the GCC `__atomic` builtins the scheduler uses;
  - every ordinary timed wait rounds to the 15.6 ms system tick, so the
    timekeeper as written would fire timers up to 15 ms late.

The OS surface is small. It's all the uses outside `executor.c` and
`world.c`, which together have about 140:

| need | where | POSIX | Win32 |
|---|---|---|---|
| mutex, trylock | world, inbox, Engine, run queues, idle | `pthread_mutex_*` | SRW lock |
| condition variable, timed wait | host waits, freezes, parking | `pthread_cond_*`, monotonic clock | `CONDITION_VARIABLE` |
| a worker's precise sleep and wake | the timekeeper, parking | Darwin kqueue `NOTE_CRITICAL`; Linux monotonic condition variable | high-resolution waitable timer and an event |
| threads, yield | workers | `pthread_create`/`join`, `sched_yield` | `_beginthreadex`, `WaitForSingleObject`, `SwitchToThread` |
| monotonic and wall clocks | `runtime_clock.c`, `i_perf_counter`, the scheduler | `clock_gettime` | `QueryPerformanceCounter`, `GetSystemTimePreciseAsFileTime` |
| CPU count | `engine.c` | `sysconf` | `GetActiveProcessorCount(ALL_PROCESSOR_GROUPS)` |
| C numeric locale for float text | `bif_numeric.c`, `engine.c` | `newlocale`/`uselocale` | `_configthreadlocale` and `setlocale` |

## Goals

- **One internal header** for every OS primitive. Nothing else in `core/`
  includes `pthread.h`, `sys/event.h`, `time.h` for clocks, or `windows.h`.
- **Linux x86-64 and arm64:** the whole suite passes, normal and under TSan,
  and the scheduler benchmark runs.
- **Windows x64:**
  - the core, the C++ API and the suite build with clang-cl and pass;
  - the benchmark runs;
  - timers keep the RFD0002 targets: ≤ 0.2 ms mean lateness and ≤ 1 core for
    1000 ticking Isolates.
- **No change to behaviour or API on macOS**, and no measurable change in the
  scheduler benchmark there.

## Non-goals

- MinGW or MSVC `cl`. clang-cl reads the code as it is: GCC atomics,
  `_Thread_local` and C11. It links against the MSVC runtime, as V8 and
  Chromium build on Windows.
- Windows on arm64, 32-bit targets, and processor groups beyond 64 threads.
  Workers stay unpinned.
- Making libbeam a security boundary.

## Guide-level explanation

Code in `core/` that needs the OS calls `beam_mutex_lock`, `beam_cond_wait`,
`beam_monotonic_ns`, `beam_thread_start` and so on. Each type is a plain C
struct sized for its platform, so it still embeds in worlds and workers
without an allocation, exactly as `pthread_mutex_t` does today.

A worker sleeps on a `BeamWaiter`: `beam_waiter_wait(waiter, deadline_ns)`
and `beam_waiter_wake(waiter)`. A wake that comes before the wait is never
lost. The scheduler stops caring how each OS sleeps precisely: the Darwin
kqueue, the Linux condition variable and the Windows waitable timer all live
behind the waiter. The `in_kevent` special case in `executor.c` goes away.

## Reference-level explanation

**Files.**

- `core/platform.h`: types and declarations.
- `core/platform_posix.c`: macOS and Linux, compiled where `_WIN32` isn't
  defined.
- `core/platform_win32.c`: Windows.

Each `.c` file compiles to nothing on the other platform, so the Bazel glob
stays as it is.

**Mutexes and conditions.**

- `BeamMutex` is `pthread_mutex_t`, or an `SRWLOCK` on Windows.
- `BeamCond` is `pthread_cond_t`, or a `CONDITION_VARIABLE`. The POSIX one
  waits on `CLOCK_MONOTONIC`, or with Darwin's relative wait.
- `beam_cond_wait_until(cond, mutex, deadline_ns)` takes a monotonic
  deadline, as `beam_cond_wait_until` does today. On Windows the timeout
  rounds up to whole milliseconds and to the system tick. That's fine for
  host waits, whose deadlines are "at least". Workers never use it for
  precise sleeps: those go through the waiter.
- Init can fail on POSIX and never fails on Windows. The existing
  failure-path tests stay POSIX-only: they interpose `pthread_*` with
  `dlsym(RTLD_NEXT)`, which only exists there.

**Waiters.** `BeamWaiter` replaces a worker's condition variable and its
kqueue.

- `beam_waiter_wait(waiter, deadline_ns)` returns when woken, at the deadline,
  or spuriously. Callers loop on their own condition, as they already do.
- `beam_waiter_wake(waiter)` makes the next or current wait return, once.
- **Darwin:** a per-waiter kqueue, with an `EVFILT_USER` wake and a one-shot
  `EVFILT_TIMER NOTE_CRITICAL`, as RFD0002 found necessary.
- **Linux:** a mutex, a monotonic condition variable and a `pending` flag.
  Linux timed futex waits have 50 µs of slack by default, within the timer
  slack the scheduler already allows.
- **Windows:** an auto-reset event for wakes, and a timer from
  `CreateWaitableTimerExW(CREATE_WAITABLE_TIMER_HIGH_RESOLUTION)`. Both are
  waited on with `WaitForMultipleObjects`. Only the high-resolution timer
  escapes the 15.6 ms tick without `timeBeginPeriod`, which would change the
  whole machine's tick.

The idle mutex still guards `parked`. A waker now calls `beam_waiter_wake`
instead of signalling a condition variable or triggering a kqueue.

**Threads.**

- `beam_thread_start` uses `pthread_create`, or `CreateThread`. The UCRT
  sets up its per-thread state lazily, so `_beginthreadex` isn't needed.
- `beam_sleep_ns` is `nanosleep`, or the waiter's high-resolution timer.
- Joining is `pthread_join`, or `WaitForSingleObject` plus `CloseHandle`.
- `beam_thread_yield` is `sched_yield`, or `SwitchToThread`.
- `_Thread_local` stays: clang-cl supports it.

**Clocks.**

- `beam_monotonic_ns` reads `QueryPerformanceCounter`, scaled by a frequency
  read once.
- Wall time reads `GetSystemTimePreciseAsFileTime`, converted from the 1601
  epoch. `runtime_clock.c` and the `i_perf_counter` opcode call these instead
  of `clock_gettime`.
- `beam_gmtime` and `beam_localtime` wrap `gmtime_r`/`localtime_r`, or
  `gmtime_s`/`localtime_s`.

**Numeric locale.** `BeamNumericLocale` wraps `locale_t`.

- `beam_numeric_locale_enter` and `beam_numeric_locale_leave` bracket float
  parsing and formatting, as `uselocale` does today.
- On Windows, entering sets `_configthreadlocale(_ENABLE_PER_THREAD_LOCALE)`,
  saves the thread's `LC_NUMERIC` and sets `"C"`. Leaving restores both. The
  saved name is copied before `setlocale(LC_NUMERIC, "C")`, which reuses the
  CRT's buffer.

**Build.**

- **Compiler flags** live in `bazel/copts.bzl`: `C11` and `CXX17` select
  `/std:c11` and `/std:c++17 /Zc:__cplusplus` under clang-cl (without the
  latter gtest takes its pre-C++17 paths). `.bazelrc` turns on
  `--enable_platform_specific_config`, registers the clang-cl toolchain for
  `build:windows`, and passes `-Wall -Wextra -Werror` through `/clang:`.
- **Link flags:** `CORE_LINKOPTS` keeps `-lz -lm -pthread` on POSIX, where
  `runtime_linkage_test` checks the system zlib. Windows links zlib from the
  Bazel Central Registry, plus LLVM's `clang_rt.builtins`, which holds the
  128-bit division helpers (`__udivti3`, `__umodti3`) that bignum division
  needs and that clang-cl doesn't link by itself.
- **Genrules** run in Git for Windows' bash (`BAZEL_SH`).
- **`host_tools`** writes bash wrappers at the same labels for `erl.exe`,
  `erlc.exe`, `escript.exe`, Elixir's POSIX script (with OTP's `bin` on
  `PATH`), Perl (with `PERLIO=:unix:perlio`, so Strawberry Perl writes LF)
  and `llvm-nm`. Directory symlinks need privileges on Windows.
- **Line endings:** `.gitattributes` checks text out with LF everywhere, and
  leaves `beam/` byte-identical to upstream.
- **POSIX-only tests** are marked with `target_compatible_with = POSIX_ONLY`:
  `dlsym(RTLD_NEXT)` interposition, `mmap` guard pages, signals, terminals,
  `dlopen`, and the HTTP example's socket bridge.

**Hosts.** Erlang/OTP 29 and Elixir ≥ 1.21 on every platform. Elixir 1.20's
`Enum` and `URI` still import the removed `Dict` module, which the fixture
closure loads; `host_tools` refuses older Elixir with that reason.

## Implementation notes

Bringing the suite up on Linux and Windows found bugs that macOS hid:

- **Lambda names.** `code.c` read a lambda's name atom after the direct load
  path had already rebound the field, so `erlang:fun_info(F, name)` returned
  garbage, and Linux crashed on it. The name is now bound once, after decode,
  on both paths.
- **Timekeeper race.** `engine->timekeeper` was written under the idle mutex
  and read without it. TSan on macOS found it; it's now an atomic store.
- **TSan and fences.** GCC refuses `atomic_thread_fence` under
  `-fsanitize=thread`. TSan builds use a sequentially consistent RMW on one
  shared word instead, which TSan models.
- **`process.h`.** The core header shadowed the UCRT's `<process.h>`, which
  `<thread>` includes. It is now `beam_process.h`.
- **`re` options.** Elixir 1.21's `Regex` passes `report_errors`, which the
  `re` BIFs now accept.
- **x86-64 JIT.** OTP's JIT compiles unary plus as `X + 0`, which turns
  `-0.0` into `+0.0`; the interpreter, and libbeam, return `-0.0`. The oracle
  test accepts the JIT's answer on x86-64 only.
- **Dispatch asserts.** OTP's instructions assert that a jump target holds a
  valid opcode, reading it before anything checked the PC. On malformed
  guest code that's an out-of-bounds read in debug builds; macOS happened to
  find a small word there, Windows didn't. Dispatch already checks every PC
  and opcode before running it, so the asserts now only type-check.
- **Replaced `operator new`.** Two tests inject allocation failures by
  replacing `operator new`. In a shared test library that copy loses to GCC's
  `libtsan.so`, so those tests link statically.
- **MSVC's debug STL** allocates an iterator proxy inside `noexcept`
  constructors, so an injected failure there terminates. Windows builds use
  `_ITERATOR_DEBUG_LEVEL=0` everywhere.
- **Text output.** The CRT's text mode writes `\n` as `\r\n`. The test harness
  reads children's output as text; the process fixture, which checks exact
  bytes, writes in binary mode.
- **Host OTP time units.** On Windows OTP counts `native` and `perf_counter`
  in 100 ns ticks. libbeam pins both to nanoseconds everywhere, and the OTP
  oracle checks that pin only on hosts that share it.
- **Tests** sleep with `beam_sleep_ns`, identify the host thread with a
  `_Thread_local` flag instead of `pthread_self`, and make temporary
  directories with `std::filesystem`. `runfile` finds a binary's `.exe`.

## Testing

- Every existing test, on macOS, Linux and Windows, normal everywhere and
  under TSan on macOS and Linux.
- The `pthread_*` failure-injection tests stay POSIX-only.
- New `platform_test`:
  - a wake before a wait isn't lost;
  - a waiter wakes within 1 ms of a deadline 20 ms away;
  - a timed condition wait never returns early;
  - both clocks never go backwards;
  - the numeric locale round-trips `1.5`, whatever the process's locale.
- `bench/scheduler` on each platform. Each machine stores its runs under
  `bench/results/`, with its OS and CPU.

## Rollout

1. Run the suite on Linux as it is, and fix what fails.
2. Add the platform layer on POSIX only, moving every caller to it. macOS and
   Linux pass, and the macOS benchmark doesn't move.
3. Add `platform_win32.c`, the build configuration and `host_tools` changes.
   Make the suite pass on Windows.
4. Benchmarks on Linux and Windows, compared with macOS.

Steps 2 and 3 are separate commits, so the POSIX refactor can be reviewed
and measured alone.

## Prior art

- **OTP** keeps its own ethread layer (`erts/lib_src/common/ethread.c`,
  `pthread/ethread.c`, `win/ethread.c`), with mutexes, condition variables,
  events and thread start. Its schedulers sleep on an `ethr_event`, a futex
  on Linux and an `Event` on Windows. That's the model for `BeamWaiter`.
- **V8**'s `base/platform/` has the same split: `platform-posix.cc`,
  `platform-win32.cc`, `ConditionVariable` on `CONDITION_VARIABLE` and
  `Mutex` on `SRWLOCK`.
- **Go** uses high-resolution waitable timers on Windows since Go 1.16
  (`runtime/os_windows.go`, `createHighResTimer`), for the same 15.6 ms
  reason.

## Drawbacks

- A layer to maintain, and a second compiler configuration in CI.
- SRW locks are unfair, like Darwin's pthread mutexes. The "host control
  first" yield from RFD0002 covers that already.

## Alternatives

- **MinGW with winpthreads.** It would compile the pthread code unchanged,
  but winpthreads still waits at tick resolution, Bazel supports MinGW poorly,
  and debuggers and profilers on Windows expect the MSVC ABI.
- **C11 `<threads.h>`.** It is missing on macOS, and it has no monotonic timed
  waits or precise sleeps.

## Unresolved questions

- Whether TSan's Windows support is usable at all. ASan is, and could stand
  in for it there.
- Genrules run `erlc` on Windows through Git's bash as they are; no
  `cmd_bat` variants were needed.
