/* SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 * Everything libbeam needs from the operating system (RFD0003): mutexes,
 * condition variables, threads, a precise per-thread sleep, clocks, the CPU
 * count and the C numeric locale. POSIX (macOS, Linux) is platform_posix.c,
 * Windows is platform_win32.c. Nothing else in core/ includes pthread.h,
 * windows.h or calls clock_gettime.
 *
 * Every type is a plain struct sized for its platform, so it embeds in worlds
 * and workers without an allocation. Init may fail (nonzero) on POSIX and
 * never fails on Windows. Lock, unlock, wait, signal and destroy abort on
 * failure: they only fail on misuse, which is an ownership bug.
 */
#ifndef LIBBEAM_CORE_PLATFORM_H
#define LIBBEAM_CORE_PLATFORM_H
/* A host-driven Engine has no threads of its own: its one worker is the host's
 * thread, which runs the worker's loop whenever it waits on a call or a
 * reclamation (executor.c). WebAssembly without threads gets one, with
 * Emscripten's pthread stubs: locks always succeed, waits return at once and
 * no thread starts. Define BEAM_HOST_DRIVEN to build one anywhere. */
#if !defined(BEAM_HOST_DRIVEN) && defined(__EMSCRIPTEN__) && !defined(__EMSCRIPTEN_PTHREADS__)
#define BEAM_HOST_DRIVEN 1
#endif
#include <stddef.h>
#include <stdint.h>
#include <time.h>
#if !defined(_WIN32)
#include <pthread.h>
#endif

#if defined(_WIN32)
/* Layout-compatible with SRWLOCK and CONDITION_VARIABLE: one pointer each. */
typedef struct { void *opaque; } BeamMutex;
typedef struct { void *opaque; } BeamCond;
typedef struct { void *handle; void *(*start)(void *); void *context; } BeamThread;
typedef struct { void *event, *timer; } BeamWaiter;
#else
typedef pthread_mutex_t BeamMutex;
typedef pthread_cond_t BeamCond;
typedef struct { pthread_t thread; } BeamThread;
#if defined(__APPLE__)
typedef struct { int queue; } BeamWaiter;
#else
typedef struct { pthread_mutex_t mutex; pthread_cond_t cond; int pending; } BeamWaiter;
#endif
#endif

int beam_mutex_init(BeamMutex *);
void beam_mutex_destroy(BeamMutex *);
void beam_mutex_lock(BeamMutex *);
/* Returns 1 when it took the lock, 0 when another thread holds it. */
int beam_mutex_trylock(BeamMutex *);
void beam_mutex_unlock(BeamMutex *);

/* Timed waits run on the monotonic clock, the clock of every world deadline. */
int beam_cond_init(BeamCond *);
void beam_cond_destroy(BeamCond *);
void beam_cond_wait(BeamCond *,BeamMutex *);
/* Waits until deadline_ns (monotonic), or forever at UINT64_MAX. Returns 0
 * when signalled or woken spuriously, BEAM_TIMED_OUT at the deadline. Never
 * early, but on Windows it may be late by up to the system tick: precise
 * sleeps go through a BeamWaiter. */
enum { BEAM_TIMED_OUT=1 };
int beam_cond_wait_until(BeamCond *,BeamMutex *,uint64_t deadline_ns);
void beam_cond_signal(BeamCond *);
void beam_cond_broadcast(BeamCond *);

/* One thread's place to sleep. A wake before the wait is kept, once, so none
 * is lost; waits may also return spuriously, so callers loop on their own
 * condition. Deadlines are precise to tens of microseconds on every platform:
 * a Darwin NOTE_CRITICAL kqueue timer, a Linux monotonic futex wait, a
 * Windows high-resolution waitable timer. */
int beam_waiter_init(BeamWaiter *);
void beam_waiter_destroy(BeamWaiter *);
void beam_waiter_wait(BeamWaiter *,uint64_t deadline_ns);
void beam_waiter_wake(BeamWaiter *);

/* Returns nonzero if the thread could not start. */
int beam_thread_start(BeamThread *,void *(*start)(void *),void *context);
void beam_thread_join(BeamThread *);
void beam_thread_yield(void);
/* Sleeps at least duration_ns, at the OS's ordinary (coarse) resolution. For
 * polling hosts and tests; workers sleep on a BeamWaiter. */
void beam_sleep_ns(uint64_t duration_ns);

/* Monotonic nanoseconds; UINT64_MAX if the clock fails. */
uint64_t beam_monotonic_ns(void);
/* Saturating now + timeout_ns. */
uint64_t beam_deadline_after(uint64_t timeout_ns);
/* Nanoseconds since the Unix epoch; 0 (and *out untouched) if it fails. */
int beam_realtime_ns(uint64_t *out);
/* Calendar time on this thread, without the shared static buffers of
 * gmtime/localtime. NULL if the time can't be represented. */
struct tm *beam_gmtime(const time_t *,struct tm *);
struct tm *beam_localtime(const time_t *,struct tm *);
/* Online logical processors, at least 1. */
unsigned beam_cpu_count(void);

/* The C numeric locale, for parsing and printing floats exactly whatever the
 * host process set. Enter and leave bracket the calls on one thread. */
typedef struct { void *locale; } BeamNumericLocale;
#if defined(_WIN32)
/* The thread's locale mode and LC_NUMERIC name, restored on leave. Names fit
 * LOCALE_NAME_MAX_LENGTH (85) plus a code page. */
typedef struct { int mode; char numeric[128]; } BeamNumericLocaleScope;
#else
typedef struct { void *previous; } BeamNumericLocaleScope;
#endif
int beam_numeric_locale_init(BeamNumericLocale *);
void beam_numeric_locale_destroy(BeamNumericLocale *);
/* Return nonzero on failure, as uselocale's (locale_t)0 did. */
int beam_numeric_locale_enter(const BeamNumericLocale *,BeamNumericLocaleScope *);
int beam_numeric_locale_leave(BeamNumericLocaleScope *);
#endif
