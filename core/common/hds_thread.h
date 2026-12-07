// HarissaDS - a minimal worker-thread interface for the core. The core only
// declares it; each platform implements it (platform/host/hds_thread_host.cpp:
// Win32 or pthreads; platform/xbox360/xb_thread.cpp: XDK, with the hardware
// thread pinned by role). Results never depend on it: a core unit that uses a
// worker also has a synchronous path, taken when hds_thread_available() is 0
// or the worker cannot be created.
//
// Memory ordering: hds_signal_post / hds_signal_wait are full barriers.
// Data published without them uses hds_atomic.h (hds_lwsync / hds_sync).
#ifndef HDS_THREAD_H
#define HDS_THREAD_H

struct HdsThread;
struct HdsSignal;

typedef void (*HdsThreadFn)(void *arg);

// What a worker does; the platform picks its hardware thread from it.
#define HDS_THREAD_ROLE_GX3D 1   // 3D rasterizer (hds_gpu3d.cpp)
#define HDS_THREAD_ROLE_GX2D 2   // 2D engines' worker (hds_gpu2d.cpp)
#define HDS_THREAD_ROLE_GXGEOM 3 // 3D geometry engine (hds_gpu3d.cpp)
#define HDS_THREAD_ROLE_GX3D_B 4 // 3D rasterizer helpers (hds_gpu3d.cpp, gxthreads=2-3)
#define HDS_THREAD_ROLE_GX3D_C 5
#define HDS_THREAD_ROLE_REWIND 6 // the player's rewind buffer (hds_rewind.cpp): delta coding of states
#define HDS_THREAD_ROLES 7

// 1 when this build can run worker threads.
int hds_thread_available(void);
// Starts fn(arg) on a new thread. NULL on failure (or no threads).
HdsThread *hds_thread_create(HdsThreadFn fn, void *arg, int role);
// Waits until fn has returned, then frees the thread.
void hds_thread_join(HdsThread *t);
// Hardware thread for a role (Xbox 360: 0-5, XSetThreadProcessor); -1 = the
// platform's default. Applies to threads created afterwards. Ignored where
// the platform does not pin threads.
void hds_thread_set_cpu(int role, int cpu);

// An auto-reset event: post sets it (a post with nobody waiting is kept for
// the next wait; several posts before a wait count as one), wait blocks
// until it is set and clears it. Waiting never spins.
HdsSignal *hds_signal_create(void);
void hds_signal_destroy(HdsSignal *s);
void hds_signal_post(HdsSignal *s);
void hds_signal_wait(HdsSignal *s);

// Atomic *p += 1, returning the new value; a full barrier on both sides
// (what the other threads wrote before their increments is visible after).
long hds_atomic_inc(volatile long *p);

#endif
