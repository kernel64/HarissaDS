// Rewind buffer (core/common/hds_rewind.cpp).
#include <stdlib.h>
#include <string.h>

#include "../../core/common/hds_rewind.h"
#include "../../core/common/hds_test.h"
#include "../../core/common/hds_thread.h"

static u32 s_seed;
static u32 rnd(void)
{
    s_seed = s_seed * 1103515245u + 12345u;
    return s_seed >> 8;
}

// State k: a base pattern with a few changed places, the size varying a little.
static u32 make_state(u8 *buf, int k)
{
    u32 size = 70000 + (u32)(k % 5) * 37, i;
    int c;
    for (i = 0; i < size; i++) buf[i] = (u8)(i * 13 + (i >> 11));
    s_seed = (u32)k * 7919u + 1;
    for (c = 0; c < 20 + k % 7; c++)
    {
        u32 at = rnd() % size, len = 1 + rnd() % 40;
        for (i = at; i < at + len && i < size; i++) buf[i] = (u8)rnd();
    }
    return size;
}

static u8 *copy_of(const u8 *p, u32 n)
{
    u8 *c = (u8 *)malloc(n);
    memcpy(c, p, n);
    return c;
}

// A copy of state st in a buffer from hds_rewind_spare when there is one (spare mode), pushed.
static int push_state(HdsRewind *r, const u8 *st, u32 n, int spare)
{
    u8 *b;
    u32 cap;
    if (!spare) return hds_rewind_push(r, copy_of(st, n), n);
    while (!hds_rewind_ready(r)) {}
    b = hds_rewind_spare(r, &cap);
    if (cap < n)
    {
        b = (u8 *)realloc(b, n);
        cap = n;
    }
    memcpy(b, st, n);
    return hds_rewind_push_buf(r, b, n, cap);
}

// States 0..39 pushed (state 20 twice), taken back in reverse order.
static void round_trip(HdsTestContext *ctx, int worker, int spare)
{
    static u8 st[71000], x[71000];
    HdsRewind *r = hds_rewind_create(64u << 20);
    const u8 *p;
    u32 size, n, dropped = 0;
    int k, ok = 1, v;
    if (worker && hds_rewind_set_worker(r, 1) != 0) worker = 0;
    for (k = 0; k < 40; k++)
    {
        n = make_state(st, k);
        while ((v = push_state(r, st, n, spare)) == 1) dropped++;   // busy: dropped, push it again
        HDS_CHECK_EQ(ctx, v, 0);
        if (k == 20)
        {
            while ((v = push_state(r, st, n, spare)) == 1) dropped++;
            HDS_CHECK_EQ(ctx, v, 0);
        }
    }
    HDS_CHECK_EQ(ctx, hds_rewind_count(r), 41u);
    HDS_CHECK(ctx, hds_rewind_bytes(r) < 41u * 70000u / 4u);   // deltas are small
    for (k = 39; k >= 0; k--)
    {
        n = make_state(x, k);
        if (hds_rewind_pop(r, &p, &size) != 0 || size != n || memcmp(p, x, n) != 0) ok = 0;
        if (k == 20 && (hds_rewind_pop(r, &p, &size) != 0 || size != n || memcmp(p, x, n) != 0)) ok = 0;
    }
    HDS_CHECK(ctx, ok);
    HDS_CHECK_EQ(ctx, hds_rewind_pop(r, &p, &size), -1);
    HDS_CHECK_EQ(ctx, hds_rewind_count(r), 0u);
    hds_rewind_destroy(r);
    (void)dropped;
}

void test_rewind(HdsTestContext *ctx)
{
    static u8 st[71000], code[100000], x[71000];
    HdsRewind *r;
    const u8 *p;
    u32 size, n, len;
    int k;

    // delta coding round trip, including runs at the ends and tiny differences
    memset(st, 0, sizeof(st));
    memset(x, 0, sizeof(x));
    x[0] = 1; x[9] = 2; x[10] = 3; x[70999] = 4; x[5000] = 5; x[5008] = 6;
    len = hds_rewind_delta_encode(st, sizeof(st), x, sizeof(x), code, sizeof(code));
    HDS_CHECK(ctx, len > 0 && len < 64);
    HDS_CHECK_EQ(ctx, hds_rewind_delta_apply(st, sizeof(st), code, len), 0);
    HDS_CHECK(ctx, memcmp(st, x, sizeof(st)) == 0);
    HDS_CHECK_EQ(ctx, hds_rewind_delta_encode(st, sizeof(st), x, sizeof(x), code, sizeof(code)), 0u);   // the same: nothing
    // different sizes: the longer one's tail
    x[100] ^= 9;
    len = hds_rewind_delta_encode(st, 1000, x, 1100, code, sizeof(code));
    HDS_CHECK(ctx, len != ~0u && len > 100);
    HDS_CHECK_EQ(ctx, hds_rewind_delta_apply(st, 1100, code, len), 0);
    HDS_CHECK(ctx, memcmp(st, x, 1100) == 0);
    HDS_CHECK_EQ(ctx, hds_rewind_delta_encode(st, 1000, x, 1100, code, 8), ~0u);   // does not fit
    memcpy(st, x, sizeof(st));
    code[0] = 0; code[1] = 32;   // a literal longer than the code: refused
    HDS_CHECK_EQ(ctx, hds_rewind_delta_apply(st, sizeof(st), code, 2), -1);
    code[0] = 0x80; code[1] = 0x80; code[2] = 0x10; code[3] = 1; code[4] = 7;   // past the end of the state
    HDS_CHECK_EQ(ctx, hds_rewind_delta_apply(st, sizeof(st), code, 5), -1);

    round_trip(ctx, 0, 0);
    round_trip(ctx, 1, 0);   // the same through the worker (inline where there are no threads)
    round_trip(ctx, 0, 1);   // state buffers reused (hds_rewind_spare / push_buf)
    round_trip(ctx, 1, 1);

    // a small capacity keeps the newest states only
    r = hds_rewind_create(90000);
    for (k = 0; k < 40; k++)
    {
        n = make_state(st, k);
        hds_rewind_push(r, copy_of(st, n), n);
    }
    HDS_CHECK(ctx, hds_rewind_count(r) > 2 && hds_rewind_count(r) < 40);
    HDS_CHECK(ctx, hds_rewind_bytes(r) <= 90000u);
    n = make_state(x, 39);
    HDS_CHECK(ctx, hds_rewind_pop(r, &p, &size) == 0 && size == n && memcmp(p, x, n) == 0);
    n = make_state(x, 38);
    HDS_CHECK(ctx, hds_rewind_pop(r, &p, &size) == 0 && size == n && memcmp(p, x, n) == 0);
    hds_rewind_clear(r);
    HDS_CHECK_EQ(ctx, hds_rewind_count(r), 0u);
    hds_rewind_destroy(r);
}
