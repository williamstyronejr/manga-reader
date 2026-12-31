// Threads, locks and condition variables for Windows and POSIX. (C11 has
// <threads.h>, but macOS does not ship it.)
#ifndef THREAD_H
#define THREAD_H

#include <stdbool.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <process.h>
#include <windows.h>

typedef HANDLE Thread;
typedef SRWLOCK Mutex;
typedef CONDITION_VARIABLE Condition;
#define MUTEX_INIT SRWLOCK_INIT
#define CONDITION_INIT CONDITION_VARIABLE_INIT
#define THREAD_FUNCTION(name) static unsigned __stdcall name(void *arg)

static inline bool thread_start(Thread *t, unsigned(__stdcall *function)(void *), void *arg)
{
    *t = (HANDLE)_beginthreadex(NULL, 0, function, arg, 0, NULL);
    return *t != NULL;
}
static inline void thread_join(Thread t)
{
    WaitForSingleObject(t, INFINITE);
    CloseHandle(t);
}
static inline void mutex_lock(Mutex *m) { AcquireSRWLockExclusive(m); }
static inline void mutex_unlock(Mutex *m) { ReleaseSRWLockExclusive(m); }
static inline void condition_wait(Condition *c, Mutex *m)
{
    SleepConditionVariableSRW(c, m, INFINITE, 0);
}
static inline void condition_wait_for(Condition *c, Mutex *m, int milliseconds)
{
    SleepConditionVariableSRW(c, m, (DWORD)milliseconds, 0);
}
static inline void condition_wake_all(Condition *c) { WakeAllConditionVariable(c); }
// For background work: lets the calling thread give way to everything else.
static inline void thread_lower_priority(void)
{
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
}
static inline void thread_sleep(int milliseconds) { Sleep((DWORD)milliseconds); }
static inline int cpu_count(void)
{
    SYSTEM_INFO info;
    GetSystemInfo(&info);
    return (int)info.dwNumberOfProcessors;
}
#else
#include <pthread.h>
#include <time.h>
#include <unistd.h>
#ifdef __APPLE__
#include <pthread/qos.h>
#else
#include <sys/resource.h>
#endif

typedef pthread_t Thread;
typedef pthread_mutex_t Mutex;
typedef pthread_cond_t Condition;
#define MUTEX_INIT PTHREAD_MUTEX_INITIALIZER
#define CONDITION_INIT PTHREAD_COND_INITIALIZER
#define THREAD_FUNCTION(name) static void *name(void *arg)

static inline bool thread_start(Thread *t, void *(*function)(void *), void *arg)
{
    return pthread_create(t, NULL, function, arg) == 0;
}
static inline void thread_join(Thread t) { pthread_join(t, NULL); }
static inline void mutex_lock(Mutex *m) { pthread_mutex_lock(m); }
static inline void mutex_unlock(Mutex *m) { pthread_mutex_unlock(m); }
static inline void condition_wait(Condition *c, Mutex *m) { pthread_cond_wait(c, m); }
static inline void condition_wait_for(Condition *c, Mutex *m, int milliseconds)
{
    struct timespec until;
    clock_gettime(CLOCK_REALTIME, &until);
    until.tv_nsec += milliseconds % 1000 * 1000000L;
    until.tv_sec += milliseconds / 1000 + until.tv_nsec / 1000000000L;
    until.tv_nsec %= 1000000000L;
    pthread_cond_timedwait(c, m, &until);
}
static inline void condition_wake_all(Condition *c) { pthread_cond_broadcast(c); }
static inline void thread_lower_priority(void)
{
#ifdef __APPLE__
    pthread_set_qos_class_self_np(QOS_CLASS_UTILITY, 0);
#else
    setpriority(PRIO_PROCESS, 0, 10); // on Linux this means just this thread
#endif
}
static inline void thread_sleep(int milliseconds) // less than a second
{
    nanosleep(&(struct timespec){0, milliseconds * 1000000L}, NULL);
}
static inline int cpu_count(void) { return (int)sysconf(_SC_NPROCESSORS_ONLN); }
#endif

#endif
