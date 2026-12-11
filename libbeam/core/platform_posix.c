/* SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 * The platform layer on macOS and Linux (RFD0003).
 */
#if !defined(_WIN32)
#if defined(__APPLE__)
#define _DARWIN_C_SOURCE /* pthread_cond_timedwait_relative_np, newlocale */
#else
#define _GNU_SOURCE /* newlocale, uselocale */
#endif
#include "platform.h"
#include <errno.h>
#include <locale.h>
#include <sched.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <xlocale.h>
#include <sys/types.h>
#include <sys/event.h>
enum { WAITER_WAKE=1, WAITER_DEADLINE=2 }; /* kqueue idents */
#endif

static void checked(int status) { if(status) abort(); } /* ownership invariant */

int beam_mutex_init(BeamMutex *mutex) { return pthread_mutex_init(mutex,NULL); }
void beam_mutex_destroy(BeamMutex *mutex) { checked(pthread_mutex_destroy(mutex)); }
void beam_mutex_lock(BeamMutex *mutex) { checked(pthread_mutex_lock(mutex)); }
int beam_mutex_trylock(BeamMutex *mutex)
{
    int status=pthread_mutex_trylock(mutex);
    if(status==EBUSY) return 0;
    checked(status); return 1;
}
void beam_mutex_unlock(BeamMutex *mutex) { checked(pthread_mutex_unlock(mutex)); }

int beam_cond_init(BeamCond *cond)
{
#if defined(__APPLE__)
    return pthread_cond_init(cond,NULL); /* waits use the relative, monotonic form */
#else
    pthread_condattr_t attr;
    if(pthread_condattr_init(&attr)) return -1;
    int status=pthread_condattr_setclock(&attr,CLOCK_MONOTONIC);
    if(!status) status=pthread_cond_init(cond,&attr);
    pthread_condattr_destroy(&attr); return status;
#endif
}
void beam_cond_destroy(BeamCond *cond) { checked(pthread_cond_destroy(cond)); }
void beam_cond_wait(BeamCond *cond,BeamMutex *mutex) { checked(pthread_cond_wait(cond,mutex)); }
int beam_cond_wait_until(BeamCond *cond,BeamMutex *mutex,uint64_t deadline_ns)
{
    if(deadline_ns==UINT64_MAX) { beam_cond_wait(cond,mutex); return 0; }
    uint64_t now=beam_monotonic_ns();
    if(now==UINT64_MAX || now>=deadline_ns) return BEAM_TIMED_OUT;
#if defined(__APPLE__)
    uint64_t wait=deadline_ns-now;
    struct timespec relative={(time_t)(wait/UINT64_C(1000000000)),(long)(wait%UINT64_C(1000000000))};
    int status=pthread_cond_timedwait_relative_np(cond,mutex,&relative);
#else
    struct timespec until={(time_t)(deadline_ns/UINT64_C(1000000000)),(long)(deadline_ns%UINT64_C(1000000000))};
    int status=pthread_cond_timedwait(cond,mutex,&until);
#endif
    if(status==ETIMEDOUT) return BEAM_TIMED_OUT;
    checked(status); return 0;
}
void beam_cond_signal(BeamCond *cond) { checked(pthread_cond_signal(cond)); }
void beam_cond_broadcast(BeamCond *cond) { checked(pthread_cond_broadcast(cond)); }

#if defined(__APPLE__)
/* Darwin coalesces every ordinary timed wait (condition variables,
 * nanosleep, mach_wait_until, plain kevent timeouts) by milliseconds, more in
 * Low Power Mode. A one-shot EVFILT_TIMER with NOTE_CRITICAL fires within
 * tens of microseconds. The EVFILT_USER wake stays pending until a wait takes
 * it, so a wake before the wait is kept. */
int beam_waiter_init(BeamWaiter *waiter)
{
    waiter->queue=kqueue();
    if(waiter->queue<0) return -1;
    struct kevent wake;
    EV_SET(&wake,WAITER_WAKE,EVFILT_USER,EV_ADD|EV_CLEAR,0,0,NULL);
    if(kevent(waiter->queue,&wake,1,NULL,0,NULL)) { close(waiter->queue); waiter->queue=-1; return -1; }
    return 0;
}
void beam_waiter_destroy(BeamWaiter *waiter) { if(waiter->queue>=0) close(waiter->queue); waiter->queue=-1; }
void beam_waiter_wait(BeamWaiter *waiter,uint64_t deadline_ns)
{
    struct kevent changes[1],event; int count=0;
    if(deadline_ns!=UINT64_MAX) {
        uint64_t now=beam_monotonic_ns();
        if(now==UINT64_MAX || now>=deadline_ns) return;
        uint64_t delta=deadline_ns-now;
        if(delta>(uint64_t)INTPTR_MAX) delta=(uint64_t)INTPTR_MAX;
        EV_SET(&changes[0],WAITER_DEADLINE,EVFILT_TIMER,EV_ADD|EV_ONESHOT,
               NOTE_CRITICAL|NOTE_NSECONDS,(intptr_t)delta,NULL);
        count=1;
    }
    int events=kevent(waiter->queue,changes,count,&event,1,NULL);
    if(events<0 && errno!=EINTR) abort();
}
void beam_waiter_wake(BeamWaiter *waiter)
{
    struct kevent trigger;
    EV_SET(&trigger,WAITER_WAKE,EVFILT_USER,0,NOTE_TRIGGER,0,NULL);
    if(kevent(waiter->queue,&trigger,1,NULL,0,NULL)) abort();
}
#else
/* Linux: timed futex waits behind a monotonic condition variable fire within
 * the thread's timer slack, 50 µs by default. */
int beam_waiter_init(BeamWaiter *waiter)
{
    waiter->pending=0;
    if(pthread_mutex_init(&waiter->mutex,NULL)) return -1;
    if(beam_cond_init(&waiter->cond)) { checked(pthread_mutex_destroy(&waiter->mutex)); return -1; }
    return 0;
}
void beam_waiter_destroy(BeamWaiter *waiter)
{ checked(pthread_cond_destroy(&waiter->cond)); checked(pthread_mutex_destroy(&waiter->mutex)); }
void beam_waiter_wait(BeamWaiter *waiter,uint64_t deadline_ns)
{
    checked(pthread_mutex_lock(&waiter->mutex));
    while(!waiter->pending)
        if(beam_cond_wait_until(&waiter->cond,&waiter->mutex,deadline_ns)==BEAM_TIMED_OUT) break;
    waiter->pending=0;
    checked(pthread_mutex_unlock(&waiter->mutex));
}
void beam_waiter_wake(BeamWaiter *waiter)
{
    checked(pthread_mutex_lock(&waiter->mutex));
    waiter->pending=1; checked(pthread_cond_signal(&waiter->cond));
    checked(pthread_mutex_unlock(&waiter->mutex));
}
#endif

int beam_thread_start(BeamThread *thread,void *(*start)(void *),void *context)
{ return pthread_create(&thread->thread,NULL,start,context); }
void beam_thread_join(BeamThread *thread) { checked(pthread_join(thread->thread,NULL)); }
void beam_thread_yield(void) { sched_yield(); }
void beam_sleep_ns(uint64_t duration_ns)
{
    uint64_t deadline=beam_deadline_after(duration_ns),now;
    while((now=beam_monotonic_ns())<deadline) {
        uint64_t left=deadline-now;
        struct timespec wait={(time_t)(left/UINT64_C(1000000000)),(long)(left%UINT64_C(1000000000))};
        (void)nanosleep(&wait,NULL);
    }
}

static int clock_ns(clockid_t clock,uint64_t *out)
{
    struct timespec now;
    if(clock_gettime(clock,&now) || now.tv_sec<0 || now.tv_nsec<0 || now.tv_nsec>=1000000000L ||
       (uint64_t)now.tv_sec>(UINT64_MAX-(uint64_t)now.tv_nsec)/UINT64_C(1000000000)) return 0;
    *out=(uint64_t)now.tv_sec*UINT64_C(1000000000)+(uint64_t)now.tv_nsec;
    return 1;
}
uint64_t beam_monotonic_ns(void)
{
    uint64_t now;
#if defined(__APPLE__)
    /* Darwin's CLOCK_MONOTONIC ticks in microseconds, so two reads a GC
     * apart can be equal. OTP reads CLOCK_UPTIME_RAW there, which ticks with
     * the hardware counter (42 ns on Apple silicon). */
    return clock_ns(CLOCK_UPTIME_RAW,&now)?now:UINT64_MAX;
#else
    return clock_ns(CLOCK_MONOTONIC,&now)?now:UINT64_MAX;
#endif
}
int beam_realtime_ns(uint64_t *out) { return clock_ns(CLOCK_REALTIME,out); }
uint64_t beam_deadline_after(uint64_t timeout_ns)
{
    uint64_t now=beam_monotonic_ns();
    if(timeout_ns==UINT64_MAX || now==UINT64_MAX || timeout_ns>UINT64_MAX-now) return UINT64_MAX;
    return now+timeout_ns;
}
struct tm *beam_gmtime(const time_t *time,struct tm *out) { return gmtime_r(time,out); }
struct tm *beam_localtime(const time_t *time,struct tm *out) { return localtime_r(time,out); }
unsigned beam_cpu_count(void)
{
    long online=sysconf(_SC_NPROCESSORS_ONLN);
    return online>0?(unsigned)online:1u;
}

int beam_numeric_locale_init(BeamNumericLocale *locale)
{
    locale->locale=(void *)newlocale(LC_NUMERIC_MASK,"C",(locale_t)0);
    return locale->locale?0:-1;
}
void beam_numeric_locale_destroy(BeamNumericLocale *locale)
{ if(locale->locale) freelocale((locale_t)locale->locale); locale->locale=NULL; }
int beam_numeric_locale_enter(const BeamNumericLocale *locale,BeamNumericLocaleScope *scope)
{
    locale_t previous=uselocale((locale_t)locale->locale);
    if(previous==(locale_t)0) return -1;
    scope->previous=(void *)previous; return 0;
}
int beam_numeric_locale_leave(BeamNumericLocaleScope *scope)
{ return uselocale((locale_t)scope->previous)==(locale_t)0?-1:0; }
#endif
