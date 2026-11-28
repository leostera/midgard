/* SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 * The platform layer's contracts (RFD0003), on the real OS primitives.
 */
#include "platform.h"
#include <locale.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;
#define CHECK(condition) do { if(!(condition)) { \
    fprintf(stderr,"CHECK %s:%d: %s\n",__FILE__,__LINE__,#condition); ++failures; } } while(0)

static const uint64_t MS=UINT64_C(1000000);

/* A wake before the wait is kept: the wait returns at once, and only once. */
static void waiter_keeps_an_early_wake(void)
{
    BeamWaiter waiter;
    CHECK(!beam_waiter_init(&waiter));
    beam_waiter_wake(&waiter);
    uint64_t start=beam_monotonic_ns();
    beam_waiter_wait(&waiter,beam_deadline_after(5000*MS));
    CHECK(beam_monotonic_ns()-start<1000*MS);
    beam_waiter_destroy(&waiter);
}

/* Deadlines are precise: no rounding to a scheduler tick (15.6 ms on
 * Windows). Waits may return early, so callers loop; the best of several
 * overshoots stays well under a tick even on a loaded machine. */
static void waiter_meets_deadlines(void)
{
    BeamWaiter waiter;
    CHECK(!beam_waiter_init(&waiter));
    uint64_t best=UINT64_MAX;
    for(int round=0;round<5;++round) {
        uint64_t deadline=beam_deadline_after(20*MS),now;
        while((now=beam_monotonic_ns())<deadline) beam_waiter_wait(&waiter,deadline);
        if(now-deadline<best) best=now-deadline;
    }
    printf("waiter best overshoot %llu us\n",(unsigned long long)(best/1000));
    CHECK(best<5*MS);
    beam_waiter_destroy(&waiter);
}

typedef struct { BeamWaiter *waiter; int *flag; } Waker;
static void *wake_later(void *context)
{
    Waker *waker=context;
    BeamWaiter sleeper; CHECK(!beam_waiter_init(&sleeper));
    beam_waiter_wait(&sleeper,beam_deadline_after(10*MS)); /* let the main thread sleep first */
    beam_waiter_destroy(&sleeper);
    __atomic_store_n(waker->flag,1,__ATOMIC_SEQ_CST);
    beam_waiter_wake(waker->waiter);
    return NULL;
}
/* A wake from another thread ends a wait with no deadline. */
static void waiter_wakes_across_threads(void)
{
    BeamWaiter waiter; int flag=0;
    CHECK(!beam_waiter_init(&waiter));
    Waker waker={&waiter,&flag}; BeamThread thread;
    CHECK(!beam_thread_start(&thread,wake_later,&waker));
    while(!__atomic_load_n(&flag,__ATOMIC_SEQ_CST)) beam_waiter_wait(&waiter,UINT64_MAX);
    beam_thread_join(&thread);
    beam_waiter_destroy(&waiter);
}

/* A timed condition wait never reports a timeout before its deadline. */
static void cond_never_times_out_early(void)
{
    BeamMutex mutex; BeamCond cond;
    CHECK(!beam_mutex_init(&mutex)); CHECK(!beam_cond_init(&cond));
    beam_mutex_lock(&mutex);
    uint64_t deadline=beam_deadline_after(5*MS);
    while(beam_cond_wait_until(&cond,&mutex,deadline)!=BEAM_TIMED_OUT) {}
    CHECK(beam_monotonic_ns()>=deadline);
    beam_mutex_unlock(&mutex);
    CHECK(beam_mutex_trylock(&mutex)); beam_mutex_unlock(&mutex);
    beam_cond_destroy(&cond); beam_mutex_destroy(&mutex);
}

static void clocks_move_forward(void)
{
    uint64_t previous=beam_monotonic_ns(),wall=0;
    CHECK(previous!=UINT64_MAX);
    for(int i=0;i<10000;++i) { uint64_t now=beam_monotonic_ns(); CHECK(now>=previous); previous=now; }
    CHECK(beam_realtime_ns(&wall));
    CHECK(wall>UINT64_C(1700000000)*UINT64_C(1000000000)); /* after 2023 */
    CHECK(beam_cpu_count()>=1);
}

/* Floats print and parse with '.', whatever locale the host process set. */
static void numeric_locale_is_c(void)
{
    static const char *const commas[]={"de_DE.UTF-8","de_DE","German_Germany.1252","de-DE",NULL};
    for(const char *const *name=commas;*name;++name) if(setlocale(LC_NUMERIC,*name)) break;
    BeamNumericLocale locale; BeamNumericLocaleScope scope;
    CHECK(!beam_numeric_locale_init(&locale));
    CHECK(!beam_numeric_locale_enter(&locale,&scope));
    char text[32]; snprintf(text,sizeof(text),"%.1f",1.5);
    CHECK(!strcmp(text,"1.5"));
    CHECK(strtod("2.25",NULL)==2.25);
    CHECK(!beam_numeric_locale_leave(&scope));
    beam_numeric_locale_destroy(&locale);
    setlocale(LC_NUMERIC,"C");
}

int main(void)
{
    waiter_keeps_an_early_wake();
    waiter_meets_deadlines();
    waiter_wakes_across_threads();
    cond_never_times_out_early();
    clocks_move_forward();
    numeric_locale_is_c();
    if(failures) return 1;
    printf("PLATFORM_OK\n");
    return 0;
}
