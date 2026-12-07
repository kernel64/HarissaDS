// Unit tests for core/common: type sizes and endian helpers.
#include "../../core/common/hds_types.h"
#include "../../core/common/hds_endian.h"
#include "../../core/common/hds_test.h"
#include "../../core/common/hds_crc32.h"
#include "../../core/common/hds_prof.h"
#include "../../core/common/hds_mem.h"

#include <stdlib.h>

#include <string.h>

// The catalogued check values of "123456789": CRC-32 (zlib) CBF43926, the DS
// CRC-16 from 0xFFFF (CRC-16/MODBUS) 4B37, from 0 (CRC-16/ARC) BB3D.
void test_crc(HdsTestContext *ctx)
{
    static const u8 s[9] = { '1', '2', '3', '4', '5', '6', '7', '8', '9' };
    HDS_CHECK_EQ(ctx, hds_crc32(0, s, 9), 0xCBF43926u);
    HDS_CHECK_EQ(ctx, hds_crc16(0xFFFF, s, 9), 0x4B37);
    HDS_CHECK_EQ(ctx, hds_crc16(0, s, 9), 0xBB3D);
    HDS_CHECK_EQ(ctx, hds_crc16(0x1234, s, 0), 0x1234);
}

void test_types(HdsTestContext *ctx)
{
    HDS_CHECK_EQ(ctx, sizeof(u8), 1);
    HDS_CHECK_EQ(ctx, sizeof(u16), 2);
    HDS_CHECK_EQ(ctx, sizeof(u32), 4);
    HDS_CHECK_EQ(ctx, sizeof(u64), 8);
    HDS_CHECK_EQ(ctx, sizeof(s64), 8);
    {
        u8 byte = 0x80;
        HDS_CHECK_EQ(ctx, (s32)(s8)byte, -128);
    }
    HDS_CHECK_EQ(ctx, (u64)(s64)(s32)0x80000000u, 0xFFFFFFFF80000000ull);
    // Arithmetic shift of negative values is relied on by the CPU core.
    HDS_CHECK_EQ(ctx, (u64)((s64)-16 >> 2), (u64)(s64)-4);
    HDS_CHECK_EQ(ctx, (u32)((s32)0x80000000 >> 31), 0xFFFFFFFFu);
}

void test_host_byte_order(HdsTestContext *ctx)
{
    u32 v = 0x11223344u;
    u8 b[4];
    memcpy(b, &v, 4);
#if HDS_HOST_BIG_ENDIAN
    HDS_CHECK_EQ(ctx, b[0], 0x11);
#else
    HDS_CHECK_EQ(ctx, b[0], 0x44);
#endif
}

void test_bswap(HdsTestContext *ctx)
{
    HDS_CHECK_EQ(ctx, hds_bswap16(0x1234), 0x3412);
    HDS_CHECK_EQ(ctx, hds_bswap32(0x11223344u), 0x44332211u);
    HDS_CHECK_EQ(ctx, hds_bswap64(0x0102030405060708ull), 0x0807060504030201ull);
}

void test_endian_loads(HdsTestContext *ctx)
{
    // Guest memory is DS byte order: the first byte is the least significant.
    // The first word is an ARM "b" at the cartridge entry (EA00002E).
    static const u8 mem[16] = { 0x2E, 0x00, 0x00, 0xEA, 0x56, 0xCF, 0x00, 0x0F,
                                0xDE, 0xAD, 0xBE, 0xEF, 0x01, 0x23, 0x45, 0x67 };
    int off;
    HDS_CHECK_EQ(ctx, hds_load_le32(mem), 0xEA00002Eu);
    HDS_CHECK_EQ(ctx, hds_load_le16(mem + 4), 0xCF56);
    HDS_CHECK_EQ(ctx, hds_load_le64(mem + 8), 0x67452301EFBEADDEull);
    HDS_CHECK_EQ(ctx, hds_load_be32(mem + 8), 0xDEADBEEFu);
    HDS_CHECK_EQ(ctx, hds_load_be16(mem + 4), 0x56CF);
    HDS_CHECK_EQ(ctx, hds_load_be64(mem + 8), 0xDEADBEEF01234567ull);
    // Fast and reference paths agree at every (also unaligned) offset.
    for (off = 0; off <= 8; off++)
    {
        HDS_CHECK_EQ(ctx, hds_load_le16(mem + off), hds_ref_load_le16(mem + off));
        HDS_CHECK_EQ(ctx, hds_load_le32(mem + off), hds_ref_load_le32(mem + off));
        HDS_CHECK_EQ(ctx, hds_load_le64(mem + off), hds_ref_load_le64(mem + off));
        HDS_CHECK_EQ(ctx, hds_load_be16(mem + off), hds_ref_load_be16(mem + off));
        HDS_CHECK_EQ(ctx, hds_load_be32(mem + off), hds_ref_load_be32(mem + off));
        HDS_CHECK_EQ(ctx, hds_load_be64(mem + off), hds_ref_load_be64(mem + off));
    }
}

void test_endian_stores(HdsTestContext *ctx)
{
    u8 a[16], b[16];
    int off;
    for (off = 0; off <= 8; off++)
    {
        memset(a, 0xAA, sizeof(a));
        memset(b, 0xAA, sizeof(b));
        hds_store_be64(a + off, 0x0102030405060708ull);
        hds_ref_store_be64(b + off, 0x0102030405060708ull);
        HDS_CHECK(ctx, memcmp(a, b, sizeof(a)) == 0);
        HDS_CHECK_EQ(ctx, a[off], 0x01);
        HDS_CHECK_EQ(ctx, a[off + 7], 0x08);

        hds_store_be32(a + off, 0xCAFEF00Du);
        hds_ref_store_be32(b + off, 0xCAFEF00Du);
        HDS_CHECK(ctx, memcmp(a, b, sizeof(a)) == 0);

        hds_store_be16(a + off, 0xBEEF);
        hds_ref_store_be16(b + off, 0xBEEF);
        HDS_CHECK(ctx, memcmp(a, b, sizeof(a)) == 0);
        HDS_CHECK_EQ(ctx, hds_load_be16(a + off), 0xBEEF);

        hds_store_le64(a + off, 0x0102030405060708ull);
        hds_ref_store_le64(b + off, 0x0102030405060708ull);
        HDS_CHECK(ctx, memcmp(a, b, sizeof(a)) == 0);
        HDS_CHECK_EQ(ctx, a[off], 0x08);
        HDS_CHECK_EQ(ctx, a[off + 7], 0x01);

        hds_store_le32(a + off, 0xCAFEF00Du);
        hds_ref_store_le32(b + off, 0xCAFEF00Du);
        HDS_CHECK(ctx, memcmp(a, b, sizeof(a)) == 0);
        HDS_CHECK_EQ(ctx, a[off], 0x0D);

        hds_store_le16(a + off, 0xBEEF);
        hds_ref_store_le16(b + off, 0xBEEF);
        HDS_CHECK(ctx, memcmp(a, b, sizeof(a)) == 0);
        HDS_CHECK_EQ(ctx, hds_load_le16(a + off), 0xBEEF);
    }
}

// The section profiler (hds_prof.h) on a hand-driven clock: exclusive time,
// nesting through the macros, frames, the log line, and no effect when off.
static u64 s_fakeClock;

void test_prof(HdsTestContext *ctx)
{
    HdsProfStats st;
    char line[512];
    s_fakeClock = 1000;
    hds_prof_set_manual_clock(&s_fakeClock, 1000);   // 1 tick = 1 ms
    hds_prof_enable(1);
    s_fakeClock += 3;                                   // other: 3
    {
        HDS_PROF_BEGIN(a, HDS_PROF_ARM9);
        s_fakeClock += 10;                              // arm9: 10
        {
            HDS_PROF_BEGIN(b, HDS_PROF_DMA);
            s_fakeClock += 4;                           // dma: 4 (not arm9)
            HDS_PROF_END(b);
        }
        s_fakeClock += 2;                               // arm9: 12
        HDS_PROF_END(a);
    }
    s_fakeClock += 1;                                   // other: 4
    hds_prof_frame();
    hds_prof_frame();
    hds_prof_get(&st, 1);
    HDS_CHECK_EQ(ctx, st.frames, 2u);
    HDS_CHECK_EQ(ctx, st.ticks[HDS_PROF_OTHER], 4u);
    HDS_CHECK_EQ(ctx, st.ticks[HDS_PROF_ARM9], 12u);
    HDS_CHECK_EQ(ctx, st.ticks[HDS_PROF_DMA], 4u);
    HDS_CHECK_EQ(ctx, st.entries[HDS_PROF_ARM9], 2u);   // entered, then back from the DMA
    HDS_CHECK_EQ(ctx, st.entries[HDS_PROF_DMA], 1u);
    hds_prof_format(&st, line, sizeof(line));
    HDS_CHECK(ctx, strcmp(line, "2 frames, 10.00 ms/frame | other 2.00 | arm9 6.00 | dma 2.00") == 0);
    hds_prof_format(&st, line, 12);
    HDS_CHECK(ctx, strlen(line) == 11);
    hds_prof_get(&st, 0);                               // cleared by the reset above
    HDS_CHECK_EQ(ctx, st.frames, 0u);
    HDS_CHECK_EQ(ctx, st.ticks[HDS_PROF_ARM9], 0u);
    hds_prof_enable(0);
    {
        HDS_PROF_BEGIN(c, HDS_PROF_SPU);                // off: nothing switched
        HDS_CHECK_EQ(ctx, c, -1);
        s_fakeClock += 50;
        HDS_PROF_END(c);
    }
    hds_prof_get(&st, 0);
    HDS_CHECK_EQ(ctx, st.ticks[HDS_PROF_SPU], 0u);
    HDS_CHECK_EQ(ctx, st.frames, 0u);
}

// Allocation poisoning (hds_mem.h): the patterns, the seeded sequence, off.
void test_mem_poison(HdsTestContext *ctx)
{
    u8 *a, *b;
    u8 first[8];
    int i, same = 1;
    hds_mem_set_poison(3, 0);
    a = (u8 *)hds_malloc(64);
    HDS_CHECK(ctx, a != 0);
    if (a)
    {
        for (i = 0; i < 64; i++) same &= a[i] == 0xCD;
        HDS_CHECK(ctx, same);
        hds_mem_set_poison(2, 0);
        hds_mem_poison(a, 8);
        HDS_CHECK_EQ(ctx, a[0], 0xFF);
        HDS_CHECK_EQ(ctx, a[8], 0xCD);
        // the random pattern: the same bytes for the same seed
        hds_mem_set_poison(4, 1234);
        hds_mem_poison(a, 8);
        memcpy(first, a, 8);
        hds_mem_set_poison(4, 1234);
        b = (u8 *)hds_malloc(8);
        HDS_CHECK(ctx, b && !memcmp(first, b, 8));
        free(b);
        // off: left as it is
        hds_mem_set_poison(0, 0);
        a[0] = 0x5A;
        hds_mem_poison(a, 8);
        HDS_CHECK_EQ(ctx, a[0], 0x5A);
        free(a);
    }
    hds_mem_set_poison(0, 0);
}
