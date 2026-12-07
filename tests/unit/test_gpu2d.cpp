// 2D engines: colour expansion, special effects, master brightness, capture
// blending, window evaluation, OBJ sizes, and one rendered text BG line.
// Expected values from GBATEK ("LCD I/O Color Special Effects", "DS Video
// Stuff" MASTER_BRIGHT, "DS Window Glitches", "DS Video Capture ...") with
// the rounding the reference shows (docs/REFERENCE.md, decisions log).
#include <string.h>

#include "../../core/common/hds_endian.h"
#include "../../core/common/hds_test.h"
#include "../../core/ds/hds_gpu2d.h"

static u32 grey(u32 c) { return c | (c << 6) | (c << 12); }

static void test_colours(HdsTestContext *ctx)
{
    HDS_CHECK_EQ(ctx, hds2d_expand(0x7FFF), grey(62));
    HDS_CHECK_EQ(ctx, hds2d_expand(0x001F), 62u);
    HDS_CHECK_EQ(ctx, hds2d_expand(0x03E0), 62u << 6);
    HDS_CHECK_EQ(ctx, hds2d_expand(0x7C00), 62u << 12);
    HDS_CHECK_EQ(ctx, hds2d_reduce(hds2d_expand(0x1234)), 0x1234u);
    HDS_CHECK_EQ(ctx, hds2d_reduce(grey(63)), 0x7FFFu);
}

static void test_effects(HdsTestContext *ctx)
{
    // alpha blending: (a * EVA + b * EVB + 8) >> 4 per 6-bit channel, clamped to 63
    HDS_CHECK_EQ(ctx, hds2d_blend(grey(62), 0, 8, 8), grey(31));
    HDS_CHECK_EQ(ctx, hds2d_blend(grey(62), grey(62), 16, 16), grey(63));
    HDS_CHECK_EQ(ctx, hds2d_blend(grey(40), grey(20), 31, 0), grey(40));   // EVA > 16 counts as 16
    HDS_CHECK_EQ(ctx, hds2d_blend(62, 62u << 6, 4, 12), 16u | (47u << 6));
    // brightness
    HDS_CHECK_EQ(ctx, hds2d_brighten(0, 16), grey(63));
    HDS_CHECK_EQ(ctx, hds2d_brighten(grey(30), 0), grey(30));
    HDS_CHECK_EQ(ctx, hds2d_brighten(grey(30), 8), grey(47));
    HDS_CHECK_EQ(ctx, hds2d_darken(grey(62), 8), grey(31));
    HDS_CHECK_EQ(ctx, hds2d_darken(grey(62), 20), 0u);
    // 3D over a 2nd target with the 3D alpha (A + 1) / 32
    HDS_CHECK_EQ(ctx, hds2d_blend3d(grey(63), 31, 0), grey(63));
    HDS_CHECK_EQ(ctx, hds2d_blend3d(grey(63), 15, 0), grey(31));
    {
        // the lane version against the per-channel formula: every alpha, pseudo-random colours (high bits set too)
        u32 seed = 12345, i;
        int a, k;
        for (a = 0; a < 32; a++)
            for (i = 0; i < 2000; i++)
            {
                u32 c, b, want = 0;
                seed = seed * 1103515245u + 12345u; c = seed ^ (seed >> 7);
                seed = seed * 1103515245u + 12345u; b = seed ^ (seed >> 9);
                if (i == 0) { c = HDS2D_RGB; b = HDS2D_RGB; }
                for (k = 0; k < 18; k += 6)
                    want |= (u32)((((c >> k) & 63) * (a + 1) + ((b >> k) & 63) * (31 - a)) >> 5) << k;
                if (hds2d_blend3d(c, a, b) != want) { HDS_CHECK_EQ(ctx, hds2d_blend3d(c, a, b), want); return; }
            }
    }
}

static void test_master(HdsTestContext *ctx)
{
    HDS_CHECK_EQ(ctx, hds2d_master(grey(40), 0x0008), grey(40));       // mode 0: off
    HDS_CHECK_EQ(ctx, hds2d_master(grey(40), 0xC008), grey(40));       // mode 3: reserved
    HDS_CHECK_EQ(ctx, hds2d_master(0, 0x4010), grey(63));              // up 16/16: white
    HDS_CHECK_EQ(ctx, hds2d_master(0, 0x401F), grey(63));              // factors > 16 count as 16
    HDS_CHECK_EQ(ctx, hds2d_master(grey(62), 0x8010), 0u);             // down 16/16: black
    HDS_CHECK_EQ(ctx, hds2d_master(grey(31), 0x4008), grey(47));
    HDS_CHECK_EQ(ctx, hds2d_master(grey(62), 0x8008), grey(31));
}

static void test_capture_blend(HdsTestContext *ctx)
{
    u32 red = 0x801F, blue = 0x8000 | (31u << 10);
    HDS_CHECK_EQ(ctx, hds2d_capture_blend(red, blue, 16, 16), 0x801Fu | (31u << 10));
    HDS_CHECK_EQ(ctx, hds2d_capture_blend(red, blue, 8, 0), 0x800Fu);
    HDS_CHECK_EQ(ctx, hds2d_capture_blend(red & 0x7FFF, blue, 16, 0), 0u);          // alpha 0 source counts as black
    HDS_CHECK_EQ(ctx, hds2d_capture_blend(0x8010, 0x8010, 16, 16), 0x801Fu);        // clamped to 31
    {
        // the lane version gives the same results (random colours, every EVA / EVB)
        u32 seed = 12345u, i;
        int bad = 0;
        for (i = 0; i < 200000; i++)
        {
            u32 a, b;
            int eva, evb;
            seed = seed * 1664525u + 1013904223u;
            a = seed >> 16;
            seed = seed * 1664525u + 1013904223u;
            b = seed >> 16;
            eva = (int)(i & 31);
            evb = (int)((i >> 5) & 31);
            if (hds2d_capture_blend_fast(a, b, (u32)(eva > 16 ? 16 : eva), (u32)(evb > 16 ? 16 : evb)) != hds2d_capture_blend(a, b, eva, evb)) bad++;
        }
        HDS_CHECK_EQ(ctx, bad, 0);
    }
}

static void test_windows(HdsTestContext *ctx)
{
    HDS_CHECK(ctx, hds2d_win_x((10 << 8) | 20, 10));
    HDS_CHECK(ctx, hds2d_win_x((10 << 8) | 20, 19));
    HDS_CHECK(ctx, !hds2d_win_x((10 << 8) | 20, 20));
    HDS_CHECK(ctx, !hds2d_win_x((10 << 8) | 20, 9));
    HDS_CHECK(ctx, hds2d_win_x(5 << 8, 255));          // X2 = 0: right edge
    HDS_CHECK(ctx, !hds2d_win_x(0, 0));                // X1 = X2 = 0: no window
    HDS_CHECK(ctx, !hds2d_win_x(0, 128));
    HDS_CHECK(ctx, hds2d_win_x((200 << 8) | 50, 10));  // X1 > X2 wraps around
    HDS_CHECK(ctx, !hds2d_win_x((200 << 8) | 50, 100));
    HDS_CHECK(ctx, hds2d_win_x((200 << 8) | 50, 210));
    HDS_CHECK_EQ(ctx, hds2d_win_v(0, (5 << 8) | 10, 5), 1);
    HDS_CHECK_EQ(ctx, hds2d_win_v(1, (5 << 8) | 10, 7), 1);
    HDS_CHECK_EQ(ctx, hds2d_win_v(1, (5 << 8) | 10, 10), 0);
    HDS_CHECK_EQ(ctx, hds2d_win_v(0, (5 << 8) | 10, 0x105), 1);   // only the low 8 bits of the line
}

static void test_obj_sizes(HdsTestContext *ctx)
{
    int w, h;
    hds2d_obj_size(0, 3, &w, &h);
    HDS_CHECK(ctx, w == 64 && h == 64);
    hds2d_obj_size(1, 0, &w, &h);
    HDS_CHECK(ctx, w == 16 && h == 8);
    hds2d_obj_size(1, 3, &w, &h);
    HDS_CHECK(ctx, w == 64 && h == 32);
    hds2d_obj_size(2, 1, &w, &h);
    HDS_CHECK(ctx, w == 8 && h == 32);
    hds2d_obj_size(3, 0, &w, &h);
    HDS_CHECK(ctx, w == 0 && h == 0);
}

// Engine A, BG0 text 4bpp from VRAM A (BG), tile 1 = colour 2 at its left
// half, colour 0 (transparent) at its right half: red / backdrop stripes.
static void test_text_line(HdsTestContext *ctx)
{
    HdsDs *ds = hds_ds_create();
    int i;
    if (!ds) { HDS_CHECK(ctx, ds != 0); return; }
    ds->vramcnt[0] = 0x81;   // A: engine A BG at 6000000h
    hds_vram_remap(ds);
    hds_gpu2d_reset(ds);
    for (i = 0; i < 8; i++) hds_store_le32(ds->vram + 32 + i * 4, 0x00002222u);   // tile 1, rows of 2,2,2,2,0,0,0,0
    for (i = 0; i < 32 * 32; i++) hds_store_le16(ds->vram + 0x800 + i * 2, 1);
    hds_store_le16(ds->palette + 0, 0x7C00);     // backdrop blue
    hds_store_le16(ds->palette + 4, 0x001F);     // colour 2 red
    ds->powcnt1 = 0x8003;                        // engine A on, on the top screen
    ds->io2dA[0] = 0x00010100;                   // graphics display, BG0
    ds->io2dA[2] = 0x0100;                       // BG0CNT: screen base 1 (800h), char base 0
    ds->io2dA[4] = 2;                            // BG0HOFS = 2
    hds_gpu2d_line(ds, 0);
    HDS_CHECK_EQ(ctx, ds->screen[0][0], 62);     // x 0 -> tile x 2: red
    HDS_CHECK_EQ(ctx, ds->screen[0][2], 0);
    HDS_CHECK_EQ(ctx, ds->screen[0][2 * 3 + 0], 0);   // x 2 -> tile x 4: backdrop
    HDS_CHECK_EQ(ctx, ds->screen[0][2 * 3 + 2], 62);
    HDS_CHECK_EQ(ctx, ds->screen[0][6 * 3 + 0], 62);  // x 6 -> next tile x 0
    // master brightness down 16/16 on engine A: black
    ds->io2dA[0x6C >> 2] = 0x8010;
    hds_gpu2d_line(ds, 1);
    HDS_CHECK_EQ(ctx, ds->screen[0][256 * 3 + 0], 0);
    HDS_CHECK_EQ(ctx, ds->screen[0][256 * 3 + 2 * 3 + 2], 0);
    // display off: white, master brightness not applied
    ds->io2dA[0] = 0x00000100;
    hds_gpu2d_line(ds, 2);
    HDS_CHECK_EQ(ctx, ds->screen[0][2 * 256 * 3], 63);
    hds_ds_destroy(ds);
}

void test_gpu2d(HdsTestContext *ctx)
{
    test_colours(ctx);
    test_effects(ctx);
    test_master(ctx);
    test_capture_blend(ctx);
    test_windows(ctx);
    test_obj_sizes(ctx);
    test_text_line(ctx);
}
