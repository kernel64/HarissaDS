// HarissaDS - core/common/hds_thread.h on the Xbox 360 (XDK). Each worker is
// pinned to a hardware thread chosen by its role (XSetThreadProcessor).
// Hardware threads: 0-1 core 0, 2-3 core 1, 4-5 core 2. The emulation runs on
// the title's main thread (0); XAudio2 uses its default processor
// (XboxThread4 | XboxThread5). The 3D rasterizer therefore goes to thread 2:
// a core of its own, so it does not share core 0's pipeline with the CPUs'
// emulation.
#include <xtl.h>

#include <stdlib.h>

#include "../../core/common/hds_thread.h"

// default hardware threads: 3D on 2 (core 1), the 2D engines' worker on 1
// (core 0's other thread: 0 runs the emulation; 4 and 5 XAudio); the geometry
// engine on 4; the rasterizer's helpers (gxthreads=2-3) on 5 and 3; the rewind buffer's delta
// coding on 3 too (idle with the GPU 3D renderer; on 1 it slowed the emulation thread's core)
static const int s_cpuDefault[HDS_THREAD_ROLES] = { -1, 2, 1, 4, 5, 3, 3 };
static int s_cpu[HDS_THREAD_ROLES] = { -1, 2, 1, 4, 5, 3, 3 };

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

void hds_thread_set_cpu(int role, int cpu)
{
    if (role < 0 || role >= HDS_THREAD_ROLES) return;
    s_cpu[role] = cpu >= 0 && cpu <= 5 ? cpu : s_cpuDefault[role];
}

HdsThread *hds_thread_create(HdsThreadFn fn, void *arg, int role)
{
    HdsThread *t = (HdsThread *)calloc(1, sizeof(HdsThread));
    int cpu = role >= 0 && role < HDS_THREAD_ROLES ? s_cpu[role] : -1;
    if (!t) return 0;
    t->fn = fn;
    t->arg = arg;
    t->h = CreateThread(0, 256 * 1024, thread_entry, t, CREATE_SUSPENDED, 0);
    if (!t->h)
    {
        free(t);
        return 0;
    }
    if (cpu >= 0) XSetThreadProcessor(t->h, (DWORD)cpu);
    ResumeThread(t->h);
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
    s->ev = CreateEvent(0, FALSE, FALSE, 0);   // auto-reset, not set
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

// InterlockedIncrement is lwarx/stwcx. only: the barriers around it
long hds_atomic_inc(volatile long *p)
{
    long v;
    __sync();
    v = InterlockedIncrement(p);
    __sync();
    return v;
}
