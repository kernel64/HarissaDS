// Built-in replacement BIOS (core/ds/hds_hle_bios.cpp, tools/hlebios/*.s):
// the C++ SWI bodies against known vectors (GBATEK's examples, round trips
// through small compressors written here, the existing CRC16), and SWIs run
// through the interpreter, so that the image's dispatcher (ARM and THUMB SWI
// numbers, system mode, return) and an assembly function with callbacks are
// covered too.
#include <stdlib.h>
#include <string.h>

#include "../../core/common/hds_crc32.h"
#include "../../core/common/hds_endian.h"
#include "../../core/common/hds_test.h"
#include "../../core/ds/hds_ds.h"

static HdsDs *hle_machine(void)
{
    HdsDs *ds = hds_ds_create();
    if (!ds) return 0;
    hds_ds_set_bios_hle(ds);
    hds_ds_reset(ds, 1);
    return ds;
}

static u8 *ram(HdsDs *ds, u32 a) { return ds->mainRam + (a & (HDS_MAIN_RAM_SIZE - 1)); }

// SWI n on the ARM9 (9) or ARM7 (7) with r0-r3, through the C++ body
static void call(HdsDs *ds, int cpu, u32 n, u32 r0, u32 r1, u32 r2, u32 r3)
{
    HdsArm *c = cpu == 9 ? &ds->arm9 : &ds->arm7;
    c->r[0] = r0;
    c->r[1] = r1;
    c->r[2] = r2;
    c->r[3] = r3;
    hds_hle_bios_swi(c, n);
}

// Runs the ARM9 from `entry` until it reaches the "b ." at `stop` (or gives up)
static int run_to(HdsDs *ds, HdsArm *c, u32 entry, u32 stop, int thumb)
{
    int i;
    hds_arm_jump(c, entry | (thumb ? 1u : 0u), 1);
    for (i = 0; i < 200000; i++)
    {
        if (c->r[15] - ((c->cpsr & HDS_PSR_T) ? 4 : 8) == stop) return 1;
        hds_arm_step(c);
    }
    (void)ds;
    return 0;
}

// Naive LZ77 (GBATEK format, displacement minDisp..4096, length 3..18; the
// 16-bit "Vram" variants need minDisp 2)
static u32 lz_compress(const u8 *in, u32 n, u8 *out, u32 minDisp)
{
    u32 o = 4, i = 0, b, f;
    hds_store_le32(out, 0x10 | (n << 8));
    while (i < n)
    {
        f = o++;
        out[f] = 0;
        for (b = 0; b < 8 && i < n; b++)
        {
            u32 best = 0, bd = 0, d, l;
            for (d = minDisp; d <= 4096 && d <= i; d++)
            {
                for (l = 0; l < 18 && i + l < n && in[i + l - d] == in[i + l]; l++) {}
                if (l > best) { best = l; bd = d; }
            }
            if (best >= 3)
            {
                u32 v = ((best - 3) << 12) | (bd - 1);
                out[f] |= (u8)(0x80 >> b);
                out[o++] = (u8)(v >> 8);
                out[o++] = (u8)v;
                i += best;
            }
            else out[o++] = in[i++];
        }
    }
    while (o & 3) out[o++] = 0;
    return o;
}

static u32 rl_compress(const u8 *in, u32 n, u8 *out)
{
    u32 o = 4, i = 0, r;
    hds_store_le32(out, 0x30 | (n << 8));
    while (i < n)
    {
        for (r = 1; i + r < n && in[i + r] == in[i] && r < 130; r++) {}
        if (r >= 3)
        {
            out[o++] = (u8)(0x80 | (r - 3));
            out[o++] = in[i];
            i += r;
        }
        else
        {
            u32 start = o++, k = 0;
            while (i < n && k < 128)
            {
                if (i + 2 < n && in[i] == in[i + 1] && in[i] == in[i + 2]) break;
                out[o++] = in[i++];
                k++;
            }
            out[start] = (u8)(k - 1);
        }
    }
    while (o & 3) out[o++] = 0;
    return o;
}

void test_hle_bios_swi(HdsTestContext *ctx)
{
    HdsDs *ds = hle_machine();
    u8 *data = (u8 *)malloc(4096), *packed = (u8 *)malloc(8192);
    u32 i, n;
    if (!ds || !data || !packed) { HDS_CHECK(ctx, 0); free(data); free(packed); hds_ds_destroy(ds); return; }

    // Div: GBATEK's example -1234 / 10 = -123, -4, |q| 123; edge cases
    call(ds, 9, 0x09, (u32)-1234, 10, 0, 0);
    HDS_CHECK_EQ(ctx, ds->arm9.r[0], (u32)-123);
    HDS_CHECK_EQ(ctx, ds->arm9.r[1], (u32)-4);
    HDS_CHECK_EQ(ctx, ds->arm9.r[3], 123);
    call(ds, 7, 0x09, 0x80000000u, 0xFFFFFFFFu, 0, 0);
    HDS_CHECK_EQ(ctx, ds->arm7.r[0], 0x80000000u);
    HDS_CHECK_EQ(ctx, ds->arm7.r[1], 0);
    HDS_CHECK_EQ(ctx, ds->arm7.r[3], 0x80000000u);
    call(ds, 9, 0x09, 7, (u32)-2, 0, 0);
    HDS_CHECK_EQ(ctx, ds->arm9.r[0], (u32)-3);
    HDS_CHECK_EQ(ctx, ds->arm9.r[1], 1);
    // Sqrt
    call(ds, 9, 0x0D, 0, 0, 0, 0);
    HDS_CHECK_EQ(ctx, ds->arm9.r[0], 0);
    call(ds, 9, 0x0D, 2u << 30, 0, 0, 0);
    HDS_CHECK_EQ(ctx, ds->arm9.r[0], 46340);   // GBATEK: Sqrt(2 shl 30) = 1.41421 shl 15
    call(ds, 9, 0x0D, 0xFFFFFFFFu, 0, 0, 0);
    HDS_CHECK_EQ(ctx, ds->arm9.r[0], 0xFFFF);
    call(ds, 9, 0x0D, 0xFFFE0001u, 0, 0, 0);
    HDS_CHECK_EQ(ctx, ds->arm9.r[0], 0xFFFF);
    call(ds, 9, 0x0D, 0xFFFE0000u, 0, 0, 0);
    HDS_CHECK_EQ(ctx, ds->arm9.r[0], 0xFFFE);

    for (i = 0; i < 4096; i++) data[i] = (u8)((i * 7 + (i >> 5) * 13) % 11 == 0 ? i : (i / 9) & 0x1F);
    // GetCRC16 against the cartridge header CRC function
    memcpy(ram(ds, 0x02100000), data, 256);
    call(ds, 9, 0x0E, 0xFFFF, 0x02100000, 256, 0);
    HDS_CHECK_EQ(ctx, ds->arm9.r[0], hds_crc16(0xFFFF, data, 256));
    HDS_CHECK_EQ(ctx, ds->arm9.r[3], hds_load_le16(data + 254));
    // IsDebugger: a retail console
    call(ds, 7, 0x0F, 5, 0, 0, 0);
    HDS_CHECK_EQ(ctx, ds->arm7.r[0], 0);

    // CpuSet 32-bit copy / 16-bit fill, CpuFastSet copy / fill
    memcpy(ram(ds, 0x02100000), data, 512);
    call(ds, 9, 0x0B, 0x02100000, 0x02110000, (1u << 26) | 33, 0);
    HDS_CHECK(ctx, !memcmp(ram(ds, 0x02110000), data, 132));
    HDS_CHECK_EQ(ctx, hds_load_le32(ram(ds, 0x02110000 + 132)), 0);
    HDS_CHECK_EQ(ctx, ds->arm9.r[1], 0x02110000 + 132);
    call(ds, 7, 0x0B, 0x02100002, 0x02111000, (1u << 24) | 5, 0);
    for (i = 0; i < 5; i++) HDS_CHECK_EQ(ctx, hds_load_le16(ram(ds, 0x02111000 + i * 2)), hds_load_le16(data + 2));
    HDS_CHECK_EQ(ctx, hds_load_le16(ram(ds, 0x0211100A)), 0);
    call(ds, 9, 0x0C, 0x02100000, 0x02112000, 53, 0);
    HDS_CHECK(ctx, !memcmp(ram(ds, 0x02112000), data, 53 * 4));
    HDS_CHECK_EQ(ctx, ds->arm9.r[0], 0x02100000 + 53 * 4);
    call(ds, 9, 0x0C, 0x02100008, 0x02113000, (1u << 24) | 9, 0);
    for (i = 0; i < 9; i++) HDS_CHECK_EQ(ctx, hds_load_le32(ram(ds, 0x02113000 + i * 4)), hds_load_le32(data + 8));
    // ARM7: a source in the BIOS is refused
    hds_store_le32(ram(ds, 0x02114000), 0x12345678);
    call(ds, 7, 0x0B, 0x100, 0x02114000, (1u << 26) | 4, 0);
    HDS_CHECK_EQ(ctx, hds_load_le32(ram(ds, 0x02114000)), 0x12345678u);

    // LZ77 / RL round trips (8-bit writes), end addresses in r0 / r1
    n = lz_compress(data, 3000, packed, 1);
    memcpy(ram(ds, 0x02120000), packed, n);
    call(ds, 9, 0x11, 0x02120000, 0x02130000, 0, 0);
    HDS_CHECK(ctx, !memcmp(ram(ds, 0x02130000), data, 3000));
    HDS_CHECK_EQ(ctx, ds->arm9.r[1], 0x02130000 + 3000);
    n = rl_compress(data, 2000, packed);
    memcpy(ram(ds, 0x02140000), packed, n);
    call(ds, 7, 0x14, 0x02140000, 0x02150000, 0, 0);
    HDS_CHECK(ctx, !memcmp(ram(ds, 0x02150000), data, 2000));
    // GBATEK's LZ77 layout by hand: "ABC", copy 6 from 3 back, "X"
    {
        static const u8 s[] = { 0x10, 10, 0, 0, 0x10, 'A', 'B', 'C', 0x30, 0x02, 'X', 0 };
        memcpy(ram(ds, 0x02160000), s, sizeof(s));
        call(ds, 9, 0x11, 0x02160000, 0x02160100, 0, 0);
        HDS_CHECK(ctx, !memcmp(ram(ds, 0x02160100), "ABCABCABCX", 10));
    }
    // Diff8bit / Diff16bit unfilter
    {
        static const u8 d8[] = { 0x81, 4, 0, 0, 10, 1, 1, 0xFF };
        static const u8 d16[] = { 0x82, 6, 0, 0, 0x00, 0x10, 0x01, 0x00, 0xFF, 0xFF };
        memcpy(ram(ds, 0x02170000), d8, sizeof(d8));
        call(ds, 9, 0x16, 0x02170000, 0x02170100, 0, 0);
        HDS_CHECK(ctx, !memcmp(ram(ds, 0x02170100), "\x0A\x0B\x0C\x0B", 4));
        memcpy(ram(ds, 0x02170200), d16, sizeof(d16));
        call(ds, 9, 0x18, 0x02170200, 0x02170300, 0, 0);
        HDS_CHECK_EQ(ctx, hds_load_le16(ram(ds, 0x02170300)), 0x1000);
        HDS_CHECK_EQ(ctx, hds_load_le16(ram(ds, 0x02170302)), 0x1001);
        HDS_CHECK_EQ(ctx, hds_load_le16(ram(ds, 0x02170304)), 0x1000);
    }
    // BitUnPack: 1 bit -> 4 bits, offset 1 on non-zero units (A5h -> 2,0,2,0,0,2,0,2)
    {
        u8 *p = ram(ds, 0x02171000);
        p[0] = 0xA5;
        p[1] = 0x01;
        hds_store_le16(p + 0x10, 2);
        p[0x12] = 1;
        p[0x13] = 4;
        hds_store_le32(p + 0x14, 1);
        call(ds, 9, 0x10, 0x02171000, 0x02171100, 0x02171010, 0);
        HDS_CHECK_EQ(ctx, hds_load_le32(ram(ds, 0x02171100)), 0x20200202u);
        HDS_CHECK_EQ(ctx, hds_load_le32(ram(ds, 0x02171104)), 0x00000002u);
        hds_store_le32(p + 0x14, 0x80000003u);   // zero flag: offset added to zeros too
        call(ds, 9, 0x10, 0x02171000, 0x02171100, 0x02171010, 0);
        HDS_CHECK_EQ(ctx, hds_load_le32(ram(ds, 0x02171100)), 0x43433434u);
    }
    // Sound tables: GBATEK's end values
    call(ds, 7, 0x1A, 0, 0, 0, 0);
    HDS_CHECK_EQ(ctx, ds->arm7.r[0], 0);
    call(ds, 7, 0x1A, 0x3F, 0, 0, 0);
    HDS_CHECK_EQ(ctx, ds->arm7.r[0], 0x7FF5);
    call(ds, 7, 0x1B, 0, 0, 0, 0);
    HDS_CHECK_EQ(ctx, ds->arm7.r[0], 0);
    call(ds, 7, 0x1B, 0x2FF, 0, 0, 0);
    HDS_CHECK_EQ(ctx, ds->arm7.r[0], 0xFF8A);
    call(ds, 7, 0x1C, 0x2D3, 0, 0, 0);
    HDS_CHECK_EQ(ctx, ds->arm7.r[0], 0x7F);
    call(ds, 7, 0x1C, 0, 0, 0, 0);
    HDS_CHECK_EQ(ctx, ds->arm7.r[0], 0);
    for (i = 1; i < 0x300; i++) HDS_CHECK(ctx, hds_hle_pitch_table[i] > hds_hle_pitch_table[i - 1]);
    for (i = 1; i < 0x40; i++) HDS_CHECK(ctx, hds_hle_sine_table[i] > hds_hle_sine_table[i - 1]);

    free(data);
    free(packed);
    hds_ds_destroy(ds);
}

// SWIs executed by the interpreter: the image's dispatcher in ARM and THUMB
// state, and SWI 12h (LZ77 through callbacks, assembly) with ARM callbacks.
void test_hle_bios_dispatch(HdsTestContext *ctx)
{
    HdsDs *ds = hle_machine();
    HdsArm *c;
    u8 *data = (u8 *)malloc(1024), *packed = (u8 *)malloc(2048);
    u32 i, n, sp;
    if (!ds || !data || !packed) { HDS_CHECK(ctx, 0); free(data); free(packed); hds_ds_destroy(ds); return; }
    c = &ds->arm9;
    // ARM: swi 09h; b .
    hds_store_le32(ram(ds, 0x02000000), 0xEF090000u);
    hds_store_le32(ram(ds, 0x02000004), 0xEAFFFFFEu);
    c->r[0] = 100;
    c->r[1] = 7;
    c->r[4] = 0x4444;
    c->r[11] = 0xBBBB;
    sp = c->r[13];
    HDS_CHECK(ctx, run_to(ds, c, 0x02000000, 0x02000004, 0));
    HDS_CHECK_EQ(ctx, c->r[0], 14);
    HDS_CHECK_EQ(ctx, c->r[1], 2);
    HDS_CHECK_EQ(ctx, c->r[3], 14);
    HDS_CHECK_EQ(ctx, c->r[4], 0x4444);
    HDS_CHECK_EQ(ctx, c->r[11], 0xBBBB);
    HDS_CHECK_EQ(ctx, c->r[13], sp);
    HDS_CHECK_EQ(ctx, c->cpsr & 0x3F, HDS_MODE_SYS);
    // THUMB: swi 0Dh; b .
    hds_store_le16(ram(ds, 0x02000010), 0xDF0D);
    hds_store_le16(ram(ds, 0x02000012), 0xE7FE);
    c->r[0] = 1000000;
    HDS_CHECK(ctx, run_to(ds, c, 0x02000010, 0x02000012, 1));
    HDS_CHECK_EQ(ctx, c->r[0], 1000);
    HDS_CHECK(ctx, (c->cpsr & HDS_PSR_T) != 0);
    // ARM7: GetPitchTable through its own image
    hds_store_le32(ram(ds, 0x02000020), 0xEF1B0000u);
    hds_store_le32(ram(ds, 0x02000024), 0xEAFFFFFEu);
    ds->arm7.r[0] = 0x2FF;
    HDS_CHECK(ctx, run_to(ds, &ds->arm7, 0x02000020, 0x02000024, 0));
    HDS_CHECK_EQ(ctx, ds->arm7.r[0], 0xFF8A);
    // SWI 12h: callbacks Open = LDR r0,[r0], Close = none, Get_8bit = LDRB r0,[r0]
    for (i = 0; i < 1024; i++) data[i] = (u8)((i / 3) ^ (i >> 6));
    n = lz_compress(data, 1000, packed, 2);
    memcpy(ram(ds, 0x02100000), packed, n);
    hds_store_le32(ram(ds, 0x02000100), 0xE5900000u);   // ldr r0, [r0]
    hds_store_le32(ram(ds, 0x02000104), 0xE12FFF1Eu);   // bx lr
    hds_store_le32(ram(ds, 0x02000108), 0xE5D00000u);   // ldrb r0, [r0]
    hds_store_le32(ram(ds, 0x0200010C), 0xE12FFF1Eu);
    hds_store_le32(ram(ds, 0x02000200), 0x02000100);
    hds_store_le32(ram(ds, 0x02000204), 0);
    hds_store_le32(ram(ds, 0x02000208), 0x02000108);
    hds_store_le32(ram(ds, 0x02000030), 0xEF120000u);
    hds_store_le32(ram(ds, 0x02000034), 0xEAFFFFFEu);
    c->r[0] = 0x02100000;
    c->r[1] = 0x02110000;
    c->r[2] = 0;
    c->r[3] = 0x02000200;
    HDS_CHECK(ctx, run_to(ds, c, 0x02000030, 0x02000034, 0));
    HDS_CHECK_EQ(ctx, c->r[0], 1000);
    HDS_CHECK(ctx, !memcmp(ram(ds, 0x02110000), data, 1000));
    free(data);
    free(packed);
    hds_ds_destroy(ds);
}
