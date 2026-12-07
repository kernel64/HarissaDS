// GPU 2D path (core/ds/hds_g2d.h): the integer -> float bits conversion the
// GPU data is written with (no FPU on the CPU side) against the FPU's.
#include <string.h>

#include "../../core/common/hds_test.h"
#include "../../core/ds/hds_g2d.h"

static u32 fpu_bits(s32 v)
{
    float f = (float)v;
    u32 b;
    memcpy(&b, &f, 4);
    return b;
}

void test_g2d(HdsTestContext *ctx)
{
    s32 v;
    u32 bad = 0, k, x = 12345;
    for (v = -70000; v <= 70000; v++)
        if (hds_g2d_i(v) != fpu_bits(v)) bad++;
    for (k = 0; k < 24; k++)
    {
        s32 p = (s32)(1u << k);
        if (hds_g2d_i(p) != fpu_bits(p) || hds_g2d_i(p - 1) != fpu_bits(p - 1) || hds_g2d_i(-p) != fpu_bits(-p)) bad++;
    }
    for (k = 0; k < 100000; k++)
    {
        // a sample of the whole range (|v| < 2^24)
        x = x * 1664525u + 1013904223u;
        v = (s32)(x >> 8) * ((x & 1) ? -1 : 1);
        if (hds_g2d_i(v) != fpu_bits(v)) bad++;
    }
    HDS_CHECK_EQ(ctx, bad, 0u);
    HDS_CHECK_EQ(ctx, hds_g2d_i(16777215), 0x4B7FFFFFu);
    HDS_CHECK_EQ(ctx, hds_g2d_i(-1), 0xBF800000u);
}
