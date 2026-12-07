// Sound unit: the fast path (cached mixer, per-format channel loops) against
// the reference path, on random channel and capture setups. Both machines get
// the same memory and register writes; every output sample, every SOUNDxCNT /
// SNDCAPxCNT read and the memory the captures write must be the same.
#include <string.h>

#include "../../core/common/hds_test.h"
#include "../../core/ds/hds_ds.h"
#include "../../core/ds/hds_spu.h"

static u32 spu_rand(u32 *s)
{
    u32 x = *s;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *s = x;
    return x;
}

static void spu_write2(HdsDs **m, u32 addr, u32 v, int size)
{
    hds_spu_io_write(m[0], addr, v, size);
    hds_spu_io_write(m[1], addr, v, size);
}

// A random address for sample data or a capture buffer: mostly a small main
// RAM area (so that captures and channels meet), sometimes ARM7 WRAM, rarely
// the I/O area (the reference path's ordered steps).
static u32 spu_addr(u32 *r)
{
    u32 k = spu_rand(r) % 100;
    if (k < 3) return 0x04000400u + (spu_rand(r) % 0x120u & ~3u);
    if (k < 12) return 0x03800000u + (spu_rand(r) % 0x2000u & ~3u);
    return 0x02000000u + (spu_rand(r) % 0x1000u & ~3u);
}

static void spu_channel_setup(HdsDs **m, u32 *r, int n)
{
    u32 base = 0x04000400u + (u32)n * 16, tmr, cnt;
    u32 k = spu_rand(r) % 4;
    // timers: one sample an output period, faster, much faster, or slower
    tmr = k == 0 ? 0xFE00u : k == 1 ? 0xFF00u + (spu_rand(r) & 0xFF) : k == 2 ? 0xF000u + (spu_rand(r) & 0xFFF)
        : (spu_rand(r) & 0xFFFF);
    spu_write2(m, base + 4, spu_addr(r), 4);
    spu_write2(m, base + 8, tmr | ((spu_rand(r) % 6) << 16), 4);
    spu_write2(m, base + 12, spu_rand(r) % 24, 4);
    cnt = spu_rand(r) & 0x7F7F837Fu;   // volume, divider, hold, panning, duty, repeat, format
    if (spu_rand(r) & 1) cnt |= 0x7F;
    spu_write2(m, base, cnt | 0x80000000u, 4);
}

void test_spu_fast(HdsTestContext *ctx)
{
    HdsDs *m[2];
    u32 r = 0x2468ACE1u;
    int trial, i, j;
    m[0] = hds_ds_create();
    m[1] = hds_ds_create();
    if (!m[0] || !m[1])
    {
        HDS_CHECK(ctx, 0);
        if (m[0]) hds_ds_destroy(m[0]);
        if (m[1]) hds_ds_destroy(m[1]);
        return;
    }
    hds_spu_set_fast(m[0], 0);
    hds_spu_set_fast(m[1], 1);
    for (trial = 0; trial < 60; trial++)
    {
        int bad = 0, n;
        hds_spu_reset(m[0]);
        hds_spu_reset(m[1]);
        for (i = 0; i < 0x1200; i++) m[0]->mainRam[i] = (u8)spu_rand(&r);
        for (i = 0; i < 0x2000; i++) m[0]->wram7[i] = (u8)spu_rand(&r);
        memcpy(m[1]->mainRam, m[0]->mainRam, 0x1200);
        memcpy(m[1]->wram7, m[0]->wram7, 0x2000);
        spu_write2(m, 0x04000500, 0x8000u | (spu_rand(&r) & 0x3F7F), 2);
        spu_write2(m, 0x04000504, spu_rand(&r) & 0x3FF, 2);
        for (n = 0; n < 16; n++)
            if (spu_rand(&r) % 10 < 7) spu_channel_setup(m, &r, n);
        for (n = 0; n < 2; n++)
            if (spu_rand(&r) & 1)
            {
                spu_write2(m, 0x04000510 + (u32)n * 8, spu_addr(&r), 4);
                spu_write2(m, 0x04000514 + (u32)n * 8, 1 + spu_rand(&r) % 32, 2);
                spu_write2(m, 0x04000508 + (u32)n, 0x80u | (spu_rand(&r) & 0x0F), 1);
            }
        for (i = 0; i < 400 && !bad; i++)
        {
            s16 o[2][2];
            u32 k = spu_rand(&r) % 100;
            if (k < 2) spu_channel_setup(m, &r, (int)(spu_rand(&r) & 15));          // (re)start
            else if (k < 4) spu_write2(m, 0x04000400 + (spu_rand(&r) & 15) * 16, spu_rand(&r) & 0xFF7F837Fu, 4);
            else if (k < 5) spu_write2(m, 0x04000508 + (spu_rand(&r) & 1), spu_rand(&r) & 0x8F, 1);
            else if (k < 6) spu_write2(m, 0x04000500, spu_rand(&r) & 0xBF7F, 2);
            hds_spu_event(m[0]);
            hds_spu_event(m[1]);
            HDS_CHECK_EQ(ctx, hds_spu_take(m[0], o[0], 1), 1);
            HDS_CHECK_EQ(ctx, hds_spu_take(m[1], o[1], 1), 1);
            if (o[0][0] != o[1][0] || o[0][1] != o[1][1]) bad = 1;
            for (j = 0; j < 16; j++)
                if (hds_spu_io_read(m[0], 0x04000400 + (u32)j * 16, 4) != hds_spu_io_read(m[1], 0x04000400 + (u32)j * 16, 4)) bad = 2;
            if (hds_spu_io_read(m[0], 0x04000508, 2) != hds_spu_io_read(m[1], 0x04000508, 2)) bad = 3;
        }
        if (memcmp(m[0]->mainRam, m[1]->mainRam, 0x1200) || memcmp(m[0]->wram7, m[1]->wram7, 0x2000)) bad = 4;
        if (bad) hds_test_fail_u64(ctx, __FILE__, __LINE__, "spu fast path differs (trial, kind)", (u64)trial, (u64)bad);
        ctx->checks++;
    }
    hds_ds_destroy(m[0]);
    hds_ds_destroy(m[1]);
}
