// HarissaDS - core/common/hds_thread.h on the PC hosts: Win32 (MSVC) or
// pthreads (gcc, and the ppc64 build under qemu-ppc64). Threads are not
// pinned (hds_thread_set_cpu is ignored).
#include "../../core/common/hds_thread.h"

#include <stdlib.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

struct HdsThread
{
    HANDLE h;
    HdsThreadFn fn;
    void *arg;
};

struct HdsSignal
{
    HANDLE ev;
};

static DWORD WINAPI thread_entry(LPVOID p)
{
    HdsThread *t = (HdsThread *)p;
    t->fn(t->arg);
    return 0;
}

int hds_thread_available(void) { return 1; }

HdsThread *hds_thread_create(HdsThreadFn fn, void *arg, int role)
{
    HdsThread *t = (HdsThread *)calloc(1, sizeof(HdsThread));
    (void)role;
    if (!t) return 0;
    t->fn = fn;
    t->arg = arg;
    t->h = CreateThread(0, 256 * 1024, thread_entry, t, 0, 0);
    if (!t->h)
    {
        free(t);
        return 0;
    }
    return t;
}

void hds_thread_join(HdsThread *t)
{
    if (!t) return;
    WaitForSingleObject(t->h, INFINITE);
    CloseHandle(t->h);
    free(t);
}

HdsSignal *hds_signal_create(void)
{
    HdsSignal *s = (HdsSignal *)calloc(1, sizeof(HdsSignal));
    if (!s) return 0;
    s->ev = CreateEventA(0, FALSE, FALSE, 0);   // auto-reset, not set
    if (!s->ev)
    {
        free(s);
        return 0;
    }
    return s;
}

void hds_signal_destroy(HdsSignal *s)
{
    if (!s) return;
    CloseHandle(s->ev);
    free(s);
}

void hds_signal_post(HdsSignal *s) { SetEvent(s->ev); }
void hds_signal_wait(HdsSignal *s) { WaitForSingleObject(s->ev, INFINITE); }

long hds_atomic_inc(volatile long *p) { return InterlockedIncrement(p); }

#else
#include <pthread.h>

struct HdsThread
{
    pthread_t th;
    HdsThreadFn fn;
    void *arg;
};

struct HdsSignal
{
    pthread_mutex_t m;
    pthread_cond_t c;
    int set;
};

static void *thread_entry(void *p)
{
    HdsThread *t = (HdsThread *)p;
    t->fn(t->arg);
    return 0;
}

int hds_thread_available(void) { return 1; }

HdsThread *hds_thread_create(HdsThreadFn fn, void *arg, int role)
{
    HdsThread *t = (HdsThread *)calloc(1, sizeof(HdsThread));
    (void)role;
    if (!t) return 0;
    t->fn = fn;
    t->arg = arg;
    if (pthread_create(&t->th, 0, thread_entry, t))
    {
        free(t);
        return 0;
    }
    return t;
}

void hds_thread_join(HdsThread *t)
{
    if (!t) return;
    pthread_join(t->th, 0);
    free(t);
}

HdsSignal *hds_signal_create(void)
{
    HdsSignal *s = (HdsSignal *)calloc(1, sizeof(HdsSignal));
    if (!s) return 0;
    if (pthread_mutex_init(&s->m, 0))
    {
        free(s);
        return 0;
    }
    if (pthread_cond_init(&s->c, 0))
    {
        pthread_mutex_destroy(&s->m);
        free(s);
        return 0;
    }
    return s;
}

void hds_signal_destroy(HdsSignal *s)
{
    if (!s) return;
    pthread_cond_destroy(&s->c);
    pthread_mutex_destroy(&s->m);
    free(s);
}

void hds_signal_post(HdsSignal *s)
{
    pthread_mutex_lock(&s->m);
    s->set = 1;
    pthread_cond_signal(&s->c);
    pthread_mutex_unlock(&s->m);
}

void hds_signal_wait(HdsSignal *s)
{
    pthread_mutex_lock(&s->m);
    while (!s->set) pthread_cond_wait(&s->c, &s->m);
    s->set = 0;
    pthread_mutex_unlock(&s->m);
}

long hds_atomic_inc(volatile long *p) { return __sync_add_and_fetch(p, 1); }
#endif

void hds_thread_set_cpu(int role, int cpu)
{
    (void)role;
    (void)cpu;
}
