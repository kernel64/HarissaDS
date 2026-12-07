// The trace hash (core/common/hds_hash) and the reference comparisons
// (tests/ref): image statistics and the SalsaDS result block.
#include <stdlib.h>
#include <string.h>

#include "../../core/common/hds_endian.h"
#include "../../core/common/hds_hash.h"
#include "../../core/common/hds_test.h"
#include "../ref/hds_ref.h"

void test_hash(HdsTestContext *ctx)
{
    static const u8 a[1] = { 'a' };
    static const u8 foobar[6] = { 'f', 'o', 'o', 'b', 'a', 'r' };
    // Published FNV-1a 64 test vectors.
    HDS_CHECK_EQ(ctx, hds_fnv1a64(HDS_FNV_BASIS, a, 0), 0xCBF29CE484222325ull);
    HDS_CHECK_EQ(ctx, hds_fnv1a64(HDS_FNV_BASIS, a, 1), 0xAF63DC4C8601EC8Cull);
    HDS_CHECK_EQ(ctx, hds_fnv1a64(HDS_FNV_BASIS, foobar, 6), 0x85944171F73967E8ull);
    // Incremental = one shot.
    HDS_CHECK_EQ(ctx, hds_fnv1a64(hds_fnv1a64(HDS_FNV_BASIS, foobar, 2), foobar + 2, 4), 0x85944171F73967E8ull);
}

void test_ref_compare(HdsTestContext *ctx)
{
    static u8 a[8 * 4 * 3], b[8 * 4 * 3], pic[16 * 8 * 3];
    HdsImgStats st;
    u32 i;
    for (i = 0; i < sizeof(a); i++) a[i] = (u8)(i % 64);
    memcpy(b, a, sizeof(a));
    HDS_CHECK_EQ(ctx, hds_ref_compare_rgb6(a, b, 8, 4, &st), 0);
    HDS_CHECK_EQ(ctx, st.hist[0], 32);
    HDS_CHECK_EQ(ctx, st.firstX, -1);
    b[(1 * 8 + 3) * 3 + 1] ^= 1;     // pixel (3,1): green off by one
    b[(2 * 8 + 5) * 3 + 2] = (u8)(a[(2 * 8 + 5) * 3 + 2] > 32 ? 0 : 63);   // pixel (5,2): large error
    HDS_CHECK_EQ(ctx, hds_ref_compare_rgb6(a, b, 8, 4, &st), 2);
    HDS_CHECK_EQ(ctx, st.firstX, 3);
    HDS_CHECK_EQ(ctx, st.firstY, 1);
    HDS_CHECK_EQ(ctx, st.hist[0], 30);
    HDS_CHECK_EQ(ctx, st.hist[1], 1);
    HDS_CHECK_EQ(ctx, st.hist[4], 1);
    HDS_CHECK(ctx, st.maxError >= 16);
    hds_ref_diff_picture(a, b, 8, 4, pic);
    HDS_CHECK_EQ(ctx, pic[((2 * 16) + 6) * 3], 255);        // (3,1) at 2x: red
    HDS_CHECK_EQ(ctx, pic[((2 * 16) + 6) * 3 + 1], 16);
    HDS_CHECK_EQ(ctx, pic[0], pic[1]);                       // equal pixels: grey
    {
        u8 c6[3] = { 0, 32, 63 }, c8[3];
        hds_ref_rgb6_to_rgb8(c6, c8, 1);
        HDS_CHECK_EQ(ctx, c8[0], 0);
        HDS_CHECK_EQ(ctx, c8[1], 130);
        HDS_CHECK_EQ(ctx, c8[2], 255);
    }
}

void test_ref_salsa(HdsTestContext *ctx)
{
    const u32 size = 4u << 20;
    u8 *ram = (u8 *)calloc(size, 1), *b;
    HdsSalsaResult r;
    if (!ram) { HDS_CHECK(ctx, ram != 0); return; }
    HDS_CHECK_EQ(ctx, hds_ref_salsa_read(ram, size, HDS_SALSA_ARM9_ADDR, &r), 0);   // no block
    b = ram + (HDS_SALSA_ARM9_ADDR - 0x02000000u);
    hds_store_le32(b + 0x00, HDS_SALSA_MAGIC);
    hds_store_le32(b + 0x04, 1);
    hds_store_le32(b + 0x08, 1);       // finished
    hds_store_le32(b + 0x0C, 120);     // checks
    hds_store_le32(b + 0x10, 2);       // failed
    hds_store_le32(b + 0x28, 2);       // FAIL
    hds_store_le32(b + 0x40, 3);       // fail log [0]
    hds_store_le32(b + 0x44, 77);
    hds_store_le32(b + 0x48, 0x10);
    hds_store_le32(b + 0x4C, 0x20);
    hds_store_le32(b + 0x144, 9);      // diverge log [0]
    HDS_CHECK_EQ(ctx, hds_ref_salsa_read(ram, size, HDS_SALSA_ARM9_ADDR, &r), 1);
    HDS_CHECK(ctx, r.present);
    HDS_CHECK_EQ(ctx, r.total, 120);
    HDS_CHECK_EQ(ctx, r.verdict, 2);
    HDS_CHECK_EQ(ctx, r.nFails, 2);
    HDS_CHECK_EQ(ctx, r.fails[0].group, 3);
    HDS_CHECK_EQ(ctx, r.fails[0].id, 77);
    HDS_CHECK_EQ(ctx, r.fails[0].want, 0x20);
    HDS_CHECK_EQ(ctx, r.nDiverge, 1);
    HDS_CHECK_EQ(ctx, r.diverges[0].id, 9);
    HDS_CHECK_EQ(ctx, hds_ref_salsa_read(ram, 0x1000, HDS_SALSA_ARM9_ADDR, &r), -1);   // dump too small
    free(ram);
}
