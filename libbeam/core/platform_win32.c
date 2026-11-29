/* SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 * The platform layer on Windows (RFD0003). Built with clang-cl against the
 * MSVC runtime.
 */
#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
/* Windows 10 1803: high-resolution waitable timers, precise system time.
 * rules_cc defaults to Windows 7. */
#undef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#include <windows.h>
#include <locale.h>
#include <stdlib.h>
#include <string.h>
#include "platform.h"

#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif

_Static_assert(sizeof(BeamMutex)==sizeof(SRWLOCK),"BeamMutex is an SRWLOCK");
_Static_assert(sizeof(BeamCond)==sizeof(CONDITION_VARIABLE),"BeamCond is a CONDITION_VARIABLE");

static SRWLOCK *srw(BeamMutex *mutex) { return (SRWLOCK *)(void *)mutex; }
static CONDITION_VARIABLE *cv(BeamCond *cond) { return (CONDITION_VARIABLE *)(void *)cond; }

int beam_mutex_init(BeamMutex *mutex) { InitializeSRWLock(srw(mutex)); return 0; }
void beam_mutex_destroy(BeamMutex *mutex) { (void)mutex; }
void beam_mutex_lock(BeamMutex *mutex) { AcquireSRWLockExclusive(srw(mutex)); }
int beam_mutex_trylock(BeamMutex *mutex) { return TryAcquireSRWLockExclusive(srw(mutex))?1:0; }
void beam_mutex_unlock(BeamMutex *mutex) { ReleaseSRWLockExclusive(srw(mutex)); }

int beam_cond_init(BeamCond *cond) { InitializeConditionVariable(cv(cond)); return 0; }
void beam_cond_destroy(BeamCond *cond) { (void)cond; }
void beam_cond_wait(BeamCond *cond,BeamMutex *mutex)
{ if(!SleepConditionVariableSRW(cv(cond),srw(mutex),INFINITE,0)) abort(); }
int beam_cond_wait_until(BeamCond *cond,BeamMutex *mutex,uint64_t deadline_ns)
{
    if(deadline_ns==UINT64_MAX) { beam_cond_wait(cond,mutex); return 0; }
    uint64_t now=beam_monotonic_ns();
    if(now==UINT64_MAX || now>=deadline_ns) return BEAM_TIMED_OUT;
    /* Round up, so a wait never returns before its deadline. */
    uint64_t ms=(deadline_ns-now+UINT64_C(999999))/UINT64_C(1000000);
    if(ms>=INFINITE) ms=INFINITE-1;
    if(SleepConditionVariableSRW(cv(cond),srw(mutex),(DWORD)ms,0)) return 0;
    if(GetLastError()!=ERROR_TIMEOUT) abort();
    /* The timeout may fire a tick early against QPC; callers loop on their
     * deadline, and report a timeout only once it has really passed. */
    return beam_monotonic_ns()>=deadline_ns?BEAM_TIMED_OUT:0;
}
void beam_cond_signal(BeamCond *cond) { WakeConditionVariable(cv(cond)); }
void beam_cond_broadcast(BeamCond *cond) { WakeAllConditionVariable(cv(cond)); }

/* An auto-reset event keeps one wake until a wait takes it. Ordinary timed
 * waits round to the 15.6 ms system tick; a high-resolution waitable timer
 * (Windows 10 1803 and later) doesn't, without timeBeginPeriod changing the
 * tick for the whole machine. Go's runtime sleeps the same way. */
int beam_waiter_init(BeamWaiter *waiter)
{
    waiter->event=CreateEventW(NULL,FALSE,FALSE,NULL);
    if(!waiter->event) return -1;
    waiter->timer=CreateWaitableTimerExW(NULL,NULL,CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,TIMER_ALL_ACCESS);
    if(!waiter->timer) waiter->timer=CreateWaitableTimerExW(NULL,NULL,0,TIMER_ALL_ACCESS);
    if(!waiter->timer) { CloseHandle(waiter->event); waiter->event=NULL; return -1; }
    return 0;
}
void beam_waiter_destroy(BeamWaiter *waiter)
{
    if(waiter->timer) CloseHandle(waiter->timer);
    if(waiter->event) CloseHandle(waiter->event);
    waiter->timer=waiter->event=NULL;
}
void beam_waiter_wait(BeamWaiter *waiter,uint64_t deadline_ns)
{
    if(deadline_ns==UINT64_MAX) {
        if(WaitForSingleObject(waiter->event,INFINITE)!=WAIT_OBJECT_0) abort();
        return;
    }
    uint64_t now=beam_monotonic_ns();
    if(now==UINT64_MAX || now>=deadline_ns) return;
    /* Relative due time, negative, in 100 ns units, rounded up. */
    uint64_t ticks=(deadline_ns-now+99)/100;
    if(ticks>(uint64_t)INT64_MAX) ticks=(uint64_t)INT64_MAX;
    LARGE_INTEGER due; due.QuadPart=-(LONGLONG)ticks;
    if(!SetWaitableTimer(waiter->timer,&due,0,NULL,NULL,FALSE)) abort();
    HANDLE handles[2]={waiter->event,waiter->timer};
    DWORD woke=WaitForMultipleObjects(2,handles,FALSE,INFINITE);
    if(woke!=WAIT_OBJECT_0 && woke!=WAIT_OBJECT_0+1) abort();
    if(woke==WAIT_OBJECT_0) (void)CancelWaitableTimer(waiter->timer);
}
void beam_waiter_wake(BeamWaiter *waiter) { if(!SetEvent(waiter->event)) abort(); }

static DWORD WINAPI thread_entry(LPVOID context)
{
    BeamThread *thread=context;
    thread->start(thread->context);
    return 0;
}
/* CreateThread is safe for CRT use with the Universal CRT, which sets up a
 * thread's state lazily. */
int beam_thread_start(BeamThread *thread,void *(*start)(void *),void *context)
{
    thread->start=start; thread->context=context;
    HANDLE handle=CreateThread(NULL,0,thread_entry,thread,0,NULL);
    if(!handle) return -1;
    thread->handle=handle; return 0;
}
void beam_thread_join(BeamThread *thread)
{
    if(WaitForSingleObject((HANDLE)thread->handle,INFINITE)!=WAIT_OBJECT_0) abort();
    CloseHandle((HANDLE)thread->handle); thread->handle=NULL;
}
void beam_thread_yield(void) { SwitchToThread(); }
void beam_sleep_ns(uint64_t duration_ns)
{
    uint64_t deadline=beam_deadline_after(duration_ns),now;
    while((now=beam_monotonic_ns())<deadline) {
        uint64_t ms=(deadline-now+UINT64_C(999999))/UINT64_C(1000000);
        Sleep(ms>=INFINITE?INFINITE-1:(DWORD)ms);
    }
}

static uint64_t qpc_frequency(void)
{
    static uint64_t frequency; /* QPC's rate is fixed at boot */
    uint64_t known=__atomic_load_n(&frequency,__ATOMIC_RELAXED);
    if(known) return known;
    LARGE_INTEGER value;
    if(!QueryPerformanceFrequency(&value) || value.QuadPart<=0) return 0;
    __atomic_store_n(&frequency,(uint64_t)value.QuadPart,__ATOMIC_RELAXED);
    return (uint64_t)value.QuadPart;
}
uint64_t beam_monotonic_ns(void)
{
    uint64_t frequency=qpc_frequency();
    LARGE_INTEGER value;
    if(!frequency || !QueryPerformanceCounter(&value) || value.QuadPart<0) return UINT64_MAX;
    uint64_t counter=(uint64_t)value.QuadPart;
    /* Whole seconds and the remainder separately, so the product can't overflow. */
    uint64_t seconds=counter/frequency,rest=counter%frequency;
    if(seconds>(UINT64_MAX-UINT64_C(1000000000))/UINT64_C(1000000000)) return UINT64_MAX;
    return seconds*UINT64_C(1000000000)+rest*UINT64_C(1000000000)/frequency;
}
uint64_t beam_deadline_after(uint64_t timeout_ns)
{
    uint64_t now=beam_monotonic_ns();
    if(timeout_ns==UINT64_MAX || now==UINT64_MAX || timeout_ns>UINT64_MAX-now) return UINT64_MAX;
    return now+timeout_ns;
}
int beam_realtime_ns(uint64_t *out)
{
    /* 100 ns intervals since 1601-01-01. */
    static const uint64_t unix_epoch=UINT64_C(116444736000000000);
    FILETIME now; GetSystemTimePreciseAsFileTime(&now);
    uint64_t ticks=((uint64_t)now.dwHighDateTime<<32)|now.dwLowDateTime;
    if(ticks<unix_epoch) return 0;
    ticks-=unix_epoch;
    if(ticks>UINT64_MAX/100) return 0;
    *out=ticks*100; return 1;
}
struct tm *beam_gmtime(const time_t *time,struct tm *out) { return gmtime_s(out,time)?NULL:out; }
struct tm *beam_localtime(const time_t *time,struct tm *out) { return localtime_s(out,time)?NULL:out; }
unsigned beam_cpu_count(void)
{
    DWORD count=GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
    return count?(unsigned)count:1u;
}

/* Windows has no uselocale: switch this thread alone to a per-thread locale
 * and set its LC_NUMERIC to "C", then restore both. */
int beam_numeric_locale_init(BeamNumericLocale *locale) { locale->locale=(void *)locale; return 0; }
void beam_numeric_locale_destroy(BeamNumericLocale *locale) { locale->locale=NULL; }
int beam_numeric_locale_enter(const BeamNumericLocale *locale,BeamNumericLocaleScope *scope)
{
    (void)locale;
    int mode=_configthreadlocale(_ENABLE_PER_THREAD_LOCALE);
    if(mode==-1) return -1;
    /* The name lives in a CRT buffer that the next setlocale overwrites. */
    const char *current=setlocale(LC_NUMERIC,NULL);
    size_t length=current?strlen(current):0;
    if(!current || length>=sizeof(scope->numeric)) { (void)_configthreadlocale(mode); return -1; }
    memcpy(scope->numeric,current,length+1);
    if(!setlocale(LC_NUMERIC,"C")) { (void)_configthreadlocale(mode); return -1; }
    scope->mode=mode; return 0;
}
int beam_numeric_locale_leave(BeamNumericLocaleScope *scope)
{
    int ok=setlocale(LC_NUMERIC,scope->numeric)!=NULL;
    if(_configthreadlocale(scope->mode)==-1) ok=0;
    return ok?0:-1;
}
#endif
