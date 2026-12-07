// HarissaDS - unit test of the platform's worker-thread interface
// (core/common/hds_thread.h): a worker and the test thread hand a counter
// back and forth through two signals, the data published with hds_lwsync.
// Skipped where the platform has no threads.
#include <stdlib.h>

#include "../../core/common/hds_atomic.h"
#include "../../core/common/hds_test.h"
#include "../../core/common/hds_thread.h"

#define PINGS 2000

struct PingPong
{
    HdsSignal *ping, *pong;
    volatile u32 value;
    u32 data[64];
    volatile int bad;
};

static void pong_main(void *arg)
{
    PingPong *p = (PingPong *)arg;
    int i, k;
    for (i = 0; i < PINGS; i++)
    {
        hds_signal_wait(p->ping);
        for (k = 0; k < 64; k++)
            if (p->data[k] != p->value + (u32)k) p->bad++;
        for (k = 0; k < 64; k++) p->data[k] = p->value * 3u + (u32)k;
        hds_lwsync();
        p->value = p->value + 1;
        hds_signal_post(p->pong);
    }
}

void test_thread(HdsTestContext *ctx)
{
    PingPong *p;
    HdsThread *t;
    int i, k, bad = 0;
    if (!hds_thread_available()) return;
    p = (PingPong *)calloc(1, sizeof(PingPong));
    p->ping = hds_signal_create();
    p->pong = hds_signal_create();
    HDS_CHECK(ctx, p->ping && p->pong);
    if (!p->ping || !p->pong) return;
    t = hds_thread_create(pong_main, p, HDS_THREAD_ROLE_GX3D);
    HDS_CHECK(ctx, t != 0);
    if (t)
    {
        for (i = 0; i < PINGS; i++)
        {
            u32 v = p->value;
            for (k = 0; k < 64; k++) p->data[k] = v + (u32)k;
            hds_signal_post(p->ping);
            hds_signal_wait(p->pong);
            hds_lwsync();
            if (p->value != v + 1) bad++;
            for (k = 0; k < 64; k++)
                if (p->data[k] != v * 3u + (u32)k) bad++;
        }
        hds_thread_join(t);
        HDS_CHECK_EQ(ctx, bad, 0);
        HDS_CHECK_EQ(ctx, p->bad, 0);
        HDS_CHECK_EQ(ctx, (int)p->value, PINGS);
    }
    // a post with nobody waiting is kept for the next wait
    hds_signal_post(p->ping);
    hds_signal_wait(p->ping);
    hds_signal_destroy(p->ping);
    hds_signal_destroy(p->pong);
    free(p);
}
