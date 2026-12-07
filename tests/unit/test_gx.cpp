// HarissaDS - unit tests of the 3D engine: fixed-point matrices, stacks,
// polygon RAM counts after culling / clipping / strips, tests, texture
// decoding, and the edge model against spans captured on hardware
// (StrikerX3's nds-interp dataset, TL.bin).
#include <stdlib.h>
#include <string.h>

#include "../../core/common/hds_test.h"
#include "../../core/ds/hds_gx.h"

struct GxT
{
    HdsGxGeom g;
    HdsGxRaster *ras;
    HdsGxRenderIn in;
    u32 *frame;
};

static GxT *gxt_new(void)
{
    GxT *t = (GxT *)calloc(1, sizeof(GxT));
    t->g.polys = (HdsGxPoly *)calloc(HDS_GX_MAX_POLYS, sizeof(HdsGxPoly));
    t->g.verts = (HdsGxVertex *)calloc(HDS_GX_MAX_VERTS, sizeof(HdsGxVertex));
    t->ras = hds_gx_raster_create();
    t->frame = (u32 *)calloc(256 * 192, 4);
    hds_gx_geom_reset(&t->g);
    return t;
}

static void gxt_free(GxT *t)
{
    free(t->g.polys);
    free(t->g.verts);
    hds_gx_raster_destroy(t->ras);
    free(t->frame);
    free(t);
}

static void c1(GxT *t, int cmd, u32 p) { hds_gx_geom_exec(&t->g, cmd, &p); }
static void vtx(GxT *t, s32 x, s32 y, s32 z)
{
    u32 p[2];
    p[0] = ((u32)x & 0xFFFF) | ((u32)y << 16);
    p[1] = (u32)z & 0xFFFF;
    hds_gx_geom_exec(&t->g, 0x23, p);
}

// ---------------------------------------------------------------------------

void test_gx_matrix(HdsTestContext *ctx)
{
    s32 a[16], b[16], r[16];
    int i;
    GxT *t = gxt_new();
    u32 m[16];
    for (i = 0; i < 16; i++)
    {
        a[i] = (i % 5) ? 0 : 0x2000;   // 2.0 identity
        b[i] = (s32)(i * 0x123 - 0x800);
    }
    hds_gx_mtx_mult(r, a, b);
    for (i = 0; i < 16; i++) HDS_CHECK_EQ(ctx, (u32)r[i], (u32)(b[i] * 2));
    // truncation toward minus infinity (arithmetic shift of the 64-bit sum)
    a[0] = 1; a[5] = 1; a[10] = 1; a[15] = 1;
    b[0] = -1;
    hds_gx_mtx_mult(r, a, b);
    HDS_CHECK_EQ(ctx, (u32)r[0], 0xFFFFFFFFu);
    // geometry engine: clip = position x projection; MTX_SCALE keeps the vector matrix (mode 2)
    c1(t, 0x10, 0);
    for (i = 0; i < 16; i++) m[i] = (i % 5) ? 0 : 0x1000;
    m[14] = (u32)-0x1000;
    hds_gx_geom_exec(&t->g, 0x16, m);
    c1(t, 0x10, 2);
    {
        u32 s[3];
        s[0] = 0x2000; s[1] = 0x3000; s[2] = 0x800;
        hds_gx_geom_exec(&t->g, 0x1B, s);
        s[0] = 0x1000; s[1] = 0; s[2] = 0;
        hds_gx_geom_exec(&t->g, 0x1C, s);
    }
    HDS_CHECK_EQ(ctx, (u32)t->g.pos[0], 0x2000u);
    HDS_CHECK_EQ(ctx, (u32)t->g.pos[12], 0x2000u);   // translation scaled by the scale before it
    HDS_CHECK_EQ(ctx, (u32)t->g.vec[0], 0x1000u);    // scale not applied to the vector matrix
    HDS_CHECK_EQ(ctx, (u32)t->g.vec[12], 0x1000u);
    HDS_CHECK_EQ(ctx, (u32)hds_gx_clip(&t->g)[14], (u32)-0x1000);   // (computed when read)
    // POS_TEST: (x, y, z, 1) x clip
    {
        u32 p[2];
        p[0] = 0x1000 | (0x800u << 16);
        p[1] = 0x400;
        hds_gx_geom_exec(&t->g, 0x71, p);
        HDS_CHECK_EQ(ctx, (u32)t->g.posResult[0], 0x4000u);   // 1.0 * 2 + 2.0
        HDS_CHECK_EQ(ctx, (u32)t->g.posResult[1], 0x1800u);   // 0.5 * 3
        HDS_CHECK_EQ(ctx, (u32)t->g.posResult[3], 0x1000u);
    }
    gxt_free(t);
}

void test_gx_stacks(HdsTestContext *ctx)
{
    GxT *t = gxt_new();
    int i;
    c1(t, 0x10, 2);
    for (i = 0; i < 31; i++) c1(t, 0x11, 0);
    HDS_CHECK_EQ(ctx, t->g.posSp, 31);
    HDS_CHECK_EQ(ctx, t->g.stackError, 0);
    c1(t, 0x11, 0);                      // 32nd push: entry 31, error, pointer 32 (level shows 0)
    HDS_CHECK_EQ(ctx, t->g.stackError, 1);
    HDS_CHECK_EQ(ctx, t->g.posSp & 31, 0);
    t->g.stackError = 0;
    c1(t, 0x12, 0x21);                   // POP -31: 32 + 31 = 63 -> error (entry 31 mirror range)
    HDS_CHECK_EQ(ctx, t->g.posSp, 63);
    HDS_CHECK_EQ(ctx, t->g.stackError, 1);
    t->g.stackError = 0;
    c1(t, 0x13, 30);
    HDS_CHECK_EQ(ctx, t->g.stackError, 0);
    c1(t, 0x13, 31);
    HDS_CHECK_EQ(ctx, t->g.stackError, 1);
    // projection stack: one entry, 1-bit pointer
    t->g.stackError = 0;
    c1(t, 0x10, 0);
    c1(t, 0x11, 0);
    HDS_CHECK_EQ(ctx, t->g.projSp, 1);
    HDS_CHECK_EQ(ctx, t->g.stackError, 0);
    c1(t, 0x11, 0);
    HDS_CHECK_EQ(ctx, t->g.projSp, 0);
    HDS_CHECK_EQ(ctx, t->g.stackError, 1);
    gxt_free(t);
}

// The emulation thread's shadow of the timing / GXSTAT fields (geometry
// worker, hds_gpu3d.cpp) equals the engine's after every command of random
// streams of stack, mode, attribute and list commands among others, and so
// does the command timing.
void test_gx_shadow(HdsTestContext *ctx)
{
    static const u8 cmds[] = { 0x10, 0x10, 0x11, 0x11, 0x12, 0x12, 0x13, 0x14, 0x15, 0x18, 0x1C, 0x21, 0x29, 0x40, 0x41, 0x23 };
    GxT *t = gxt_new();
    HdsGxShadow s;
    u32 x = 12345;
    int i, k, bad = 0, badCycles = 0;
    hds_gx_shadow_from(&s, &t->g);
    for (i = 0; i < 20000; i++)
    {
        u32 p[32];
        int cmd;
        x ^= x << 13; x ^= x >> 17; x ^= x << 5;
        cmd = cmds[x & 15];
        for (k = 0; k < 32; k++)
        {
            x ^= x << 13; x ^= x >> 17; x ^= x << 5;
            p[k] = cmd == 0x23 ? x & 0x0FFF0FFF : x;   // small vertices
        }
        if (cmd == 0x18) for (k = 0; k < 16; k++) p[k] = (k % 5) == 0 ? 0x1000 : 0;
        if (hds_gx_shadow_cycles(&s, cmd) != hds_gx_cmd_cycles(&t->g, cmd)) badCycles++;
        hds_gx_shadow_exec(&s, cmd, p);
        hds_gx_geom_exec(&t->g, cmd, p);
        if (!hds_gx_shadow_same(&s, &t->g)) { bad++; hds_gx_shadow_from(&s, &t->g); }
        if ((i & 1023) == 0) t->g.npolys = t->g.nverts = 0;   // (RAM never full)
    }
    HDS_CHECK_EQ(ctx, bad, 0);
    HDS_CHECK_EQ(ctx, badCycles, 0);
    gxt_free(t);
}

// Polygon and vertex counts after one BEGIN_VTXS list (identity matrices).
static u32 scene(GxT *t, u32 attr, int prim, const s32 (*v)[3], int n)
{
    int p0 = t->g.npolys, v0 = t->g.nverts, i;
    c1(t, 0x29, attr);
    c1(t, 0x40, (u32)prim);
    for (i = 0; i < n; i++) vtx(t, v[i][0], v[i][1], v[i][2]);
    return ((u32)(t->g.npolys - p0) << 16) | (u32)(t->g.nverts - v0);
}

void test_gx_clipping(HdsTestContext *ctx)
{
    static const s32 tri[3][3] = { { -0x800, -0x800, 0 }, { 0x800, -0x800, 0 }, { 0, 0x800, 0 } };
    static const s32 triCw[3][3] = { { -0x800, -0x800, 0 }, { 0, 0x800, 0 }, { 0x800, -0x800, 0 } };
    static const s32 right[3][3] = { { 0x800, -0x800, 0 }, { 0x1800, -0x800, 0 }, { 0x800, 0x800, 0 } };
    static const s32 corner[3][3] = { { -0x1800, -0x1800, 0 }, { 0x800, -0x800, 0 }, { -0x800, 0x800, 0 } };
    static const s32 huge[3][3] = { { -0x7000, -0x7000, 0 }, { 0x7000, -0x7000, 0 }, { 0, 0x7000, 0 } };
    static const s32 far[3][3] = { { -0x800, -0x800, 0x1800 }, { 0x800, -0x800, 0 }, { 0, 0x800, 0 } };
    static const s32 out[3][3] = { { 0x1400, -0x800, 0 }, { 0x1800, -0x800, 0 }, { 0x1600, 0x800, 0 } };
    static const s32 strip[5][3] = { { -0x800, -0x800, 0 }, { 0x800, -0x800, 0 }, { -0x800, 0, 0 }, { 0x800, 0, 0 }, { -0x800, 0x800, 0 } };
    static const s32 qstrip[6][3] = { { -0x800, -0x800, 0 }, { 0x800, -0x800, 0 }, { -0x800, 0, 0 }, { 0x800, 0, 0 },
                                      { -0x800, 0x800, 0 }, { 0x800, 0x800, 0 } };
    GxT *t = gxt_new();
    c1(t, 0x60, 0xBFFF0000u);
    HDS_CHECK_EQ(ctx, scene(t, 0x001F00C0, 0, tri, 3), 0x10003u);
    HDS_CHECK_EQ(ctx, scene(t, 0x001F0040, 0, tri, 3), 0u);        // counter-clockwise = front: back only hides it
    HDS_CHECK_EQ(ctx, scene(t, 0x001F0080, 0, triCw, 3), 0u);
    HDS_CHECK_EQ(ctx, scene(t, 0x001F0040, 0, triCw, 3), 0x10003u);
    HDS_CHECK_EQ(ctx, scene(t, 0x001F00C0, 0, out, 3), 0u);
    HDS_CHECK_EQ(ctx, scene(t, 0x001F00C0, 0, right, 3), 0x10004u);
    HDS_CHECK_EQ(ctx, scene(t, 0x001F00C0, 0, corner, 3), 0x10005u);
    HDS_CHECK_EQ(ctx, scene(t, 0x001F00C0, 0, huge, 3), 0x10004u);
    HDS_CHECK_EQ(ctx, scene(t, 0x001F00C0, 0, far, 3), 0u);           // far plane: hidden...
    HDS_CHECK_EQ(ctx, scene(t, 0x001F10C0, 0, far, 3), 0x10004u);     // ...or clipped with bit 12
    HDS_CHECK_EQ(ctx, scene(t, 0x001F00C0, 2, strip, 5), 0x30005u);   // strip vertices stored once
    HDS_CHECK_EQ(ctx, scene(t, 0x001F00C0, 3, qstrip, 6), 0x20006u);
    // clipped vertices lie on the plane
    {
        const HdsGxVertex *v = &t->g.verts[t->g.nverts - 1];
        HDS_CHECK(ctx, v->sx >= 0 && v->sx <= 256 && v->sy >= 0 && v->sy <= 192);
    }
    gxt_free(t);
}

void test_gx_texture(HdsTestContext *ctx)
{
    static u8 img[0x20000], img1[0x20000], pal[0x4000];
    HdsGxRenderIn in;
    HdsGxTexel tx;
    memset(&in, 0, sizeof(in));
    memset(img, 0, sizeof(img));
    memset(img1, 0, sizeof(img1));
    memset(pal, 0, sizeof(pal));
    in.texImage[0] = img;
    in.texImage[1] = img1;
    in.texPal[0] = pal;
    // palette: colour 1 = pure red (31), colour 2 = 15 blue
    pal[2] = 0x1F; pal[3] = 0;
    pal[4] = 0x00; pal[5] = 15 << 2;
    // A3I5 texel: index 1, alpha 5 -> 5 * 4 + 2 = 22
    img[0] = (u8)(1 | (5 << 5));
    hds_gx_tex_fetch(&in, (1u << 26), 0, 0, 0, &tx);
    HDS_CHECK_EQ(ctx, tx.r, 63);
    HDS_CHECK_EQ(ctx, tx.a, 22);
    // 4-colour: second texel of byte 0 (bits 2-3) = 2; palette base in 8-byte units
    img[0] = (u8)(2 << 2);
    hds_gx_tex_fetch(&in, (2u << 26), 0, 1, 0, &tx);
    HDS_CHECK_EQ(ctx, tx.b, 31);
    // colour 0 transparent (bit 29)
    hds_gx_tex_fetch(&in, (2u << 26) | (1u << 29), 0, 0, 0, &tx);
    HDS_CHECK_EQ(ctx, tx.a, 0);
    // 4x4 compressed, mode 1: texel 2 = (colour 0 + colour 1) / 2, texel 3 transparent
    img[0] = 2 | (3 << 2);                              // first row: texels 2, 3
    img1[0] = 0; img1[1] = 1 << 6;                      // palette offset 0, mode 1
    pal[0] = 0; pal[1] = 0;                             // colour 0: black; colour 1: red 31
    hds_gx_tex_fetch(&in, (5u << 26), 0, 0, 0, &tx);
    HDS_CHECK_EQ(ctx, tx.r, 31);                        // 15 -> 6-bit 31
    hds_gx_tex_fetch(&in, (5u << 26), 0, 1, 0, &tx);
    HDS_CHECK_EQ(ctx, tx.a, 0);
    // direct colour: alpha bit 15
    img[0x100] = 0x00; img[0x101] = 0x80;
    hds_gx_tex_fetch(&in, (7u << 26) | (0x100 >> 3), 0, 0, 0, &tx);
    HDS_CHECK_EQ(ctx, tx.a, 31);
    HDS_CHECK_EQ(ctx, tx.r, 0);
}

// Hardware spans (StrikerX3 nds-interp, TL.bin): wire-frame line from the
// top-left corner to (69, 49), whose X-major slope has the famous one-pixel
// gap on row 38, and to (200, 30).
static const s16 s_line69x49[49][2] = {
    { 0, 0 }, { 1, 2 }, { 3, 3 }, { 4, 5 }, { 6, 6 }, { 7, 7 }, { 8, 9 }, { 10, 10 }, { 11, 12 }, { 13, 13 },
    { 14, 14 }, { 15, 16 }, { 17, 17 }, { 18, 19 }, { 20, 20 }, { 21, 22 }, { 23, 23 }, { 24, 24 }, { 25, 26 },
    { 27, 27 }, { 28, 29 }, { 30, 30 }, { 31, 31 }, { 32, 33 }, { 34, 34 }, { 35, 36 }, { 37, 37 }, { 38, 38 },
    { 39, 40 }, { 41, 41 }, { 42, 43 }, { 44, 44 }, { 45, 45 }, { 46, 47 }, { 48, 48 }, { 49, 50 }, { 51, 51 },
    { 52, 52 }, { 54, 54 }, { 55, 55 }, { 56, 57 }, { 58, 58 }, { 59, 60 }, { 61, 61 }, { 62, 62 }, { 63, 64 },
    { 65, 65 }, { 66, 67 }, { 68, 68 },
};
static const s16 s_line200x30[30][2] = {
    { 0, 6 }, { 7, 12 }, { 13, 19 }, { 20, 26 }, { 27, 32 }, { 33, 39 }, { 40, 46 }, { 47, 52 }, { 53, 59 }, { 60, 66 },
    { 67, 72 }, { 73, 79 }, { 80, 86 }, { 87, 92 }, { 93, 99 }, { 100, 106 }, { 107, 112 }, { 113, 119 }, { 120, 126 },
    { 127, 132 }, { 133, 139 }, { 140, 146 }, { 147, 152 }, { 153, 159 }, { 160, 166 }, { 167, 172 }, { 173, 179 },
    { 180, 186 }, { 187, 192 }, { 193, 199 },
};

static void line_check(HdsTestContext *ctx, int px, int py, const s16 (*spans)[2], int rows)
{
    GxT *t = gxt_new();
    u32 m[16];
    int i, y;
    c1(t, 0x60, 0xBFFF0000u);
    c1(t, 0x10, 0);
    for (i = 0; i < 16; i++) m[i] = (i % 5) ? 0 : (i == 15 ? 0x3000u : 0x1000u);
    hds_gx_geom_exec(&t->g, 0x16, m);
    c1(t, 0x10, 2);
    c1(t, 0x15, 0);
    c1(t, 0x29, 0xC0);
    c1(t, 0x40, 0);
    c1(t, 0x20, 0x7FFF);
    vtx(t, -128 * 96, 96 * 128, 0);
    vtx(t, -128 * 96, 96 * 128, 0);
    vtx(t, (-128 + px) * 96, (96 - py) * 128, 0);
    t->in.polys = t->g.polys;
    t->in.npolys = t->g.npolys;
    t->in.verts = t->g.verts;
    t->in.regs.disp3dcnt = 8;
    t->in.regs.clearDepth = 0x7FFF;
    hds_gx_render(t->ras, &t->in, t->frame);
    for (y = 0; y <= rows; y++)
    {
        int first = -1, last = -1, x;
        for (x = 0; x < 256; x++)
            if (t->frame[y * 256 + x] & 0x3FFFF)
            {
                if (first < 0) first = x;
                last = x;
            }
            else if (first >= 0) break;
        if (y < rows)
        {
            HDS_CHECK_EQ(ctx, first, spans[y][0]);
            HDS_CHECK_EQ(ctx, last, spans[y][1]);
        }
        else
            HDS_CHECK_EQ(ctx, first, -1);   // the bottom row is not drawn
    }
    gxt_free(t);
}

void test_gx_edges(HdsTestContext *ctx)
{
    line_check(ctx, 69, 49, s_line69x49, 49);
    line_check(ctx, 200, 30, s_line200x30, 30);
}

// ---------------------------------------------------------------------------
// Scanline-order rendering (hds_gx_render_lines, used by the threaded 3D
// unit): lines are announced in order 0-191, and a line announced final never
// changes afterwards (edge marking, fog and anti-aliasing on, overlapping
// polygons of several IDs and depths, a shadow mask and volume).

struct LineSnap
{
    u32 *out;
    u32 *snap;
    int next;
    int bad;
};

static void snap_line(void *user, int y)
{
    LineSnap *s = (LineSnap *)user;
    if (y != s->next) s->bad++;
    s->next = y + 1;
    memcpy(s->snap + y * 256, s->out + y * 256, 256 * 4);
}

static void tri(GxT *t, u32 attr, int x0, int y0, int x1, int y1, int x2, int y2, s32 z)
{
    c1(t, 0x29, attr);
    c1(t, 0x40, 0);
    vtx(t, (-128 + x0) * 96, (96 - y0) * 128, z);
    vtx(t, (-128 + x1) * 96, (96 - y1) * 128, z);
    vtx(t, (-128 + x2) * 96, (96 - y2) * 128, z);
}

void test_gx_lines(HdsTestContext *ctx)
{
    GxT *t = gxt_new();
    u32 m[16], *ref = (u32 *)calloc(256 * 192, 4), *snap = (u32 *)calloc(256 * 192, 4);
    LineSnap s;
    int i;
    c1(t, 0x60, 0xBFFF0000u);
    c1(t, 0x10, 0);
    for (i = 0; i < 16; i++) m[i] = (i % 5) ? 0 : (i == 15 ? 0x3000u : 0x1000u);
    hds_gx_geom_exec(&t->g, 0x16, m);
    c1(t, 0x10, 2);
    c1(t, 0x15, 0);
    c1(t, 0x20, 0x7FFF);
    tri(t, 0x80C0u | (31u << 16) | (1u << 24), 10, 5, 200, 40, 60, 180, 0x100);
    c1(t, 0x20, 0x001F);
    tri(t, 0x80C0u | (31u << 16) | (2u << 24), 250, 0, 30, 100, 220, 191, -0x200);
    c1(t, 0x20, 0x03E0);
    tri(t, 0x00C0u | (16u << 16) | (3u << 24), 0, 60, 255, 90, 120, 150, -0x400);
    tri(t, 0x00F0u | (31u << 16), 40, 20, 240, 120, 100, 170, 0x300);          // shadow mask
    tri(t, 0x00F0u | (31u << 16) | (5u << 24), 40, 20, 240, 120, 100, 170, -0x500);   // shadow
    t->in.polys = t->g.polys;
    t->in.npolys = t->g.npolys;
    t->in.verts = t->g.verts;
    t->in.regs.disp3dcnt = 0x08 | 0x10 | 0x20 | 0x80 | (2 << 8);
    t->in.regs.clearDepth = 0x7FFF;
    t->in.regs.clearColor = 0x001F0000u | (7u << 24) | 0x8000u;
    t->in.regs.fogColor = 0x001F7C00u;
    t->in.regs.fogOffset = 0x7000;
    for (i = 0; i < 32; i++) t->in.regs.fogTable[i] = (u8)(i * 4);
    for (i = 0; i < 8; i++) t->in.regs.edgeColor[i] = (u16)(0x1234 * (i + 1) & 0x7FFF);
    HDS_CHECK(ctx, t->g.npolys == 5);
    hds_gx_render(t->ras, &t->in, ref);
    s.out = t->frame;
    s.snap = snap;
    s.next = 0;
    s.bad = 0;
    hds_gx_render_lines(t->ras, &t->in, t->frame, snap_line, &s);
    HDS_CHECK_EQ(ctx, s.bad, 0);
    HDS_CHECK_EQ(ctx, s.next, 192);
    HDS_CHECK(ctx, memcmp(snap, t->frame, 256 * 192 * 4) == 0);   // final when announced
    HDS_CHECK(ctx, memcmp(ref, t->frame, 256 * 192 * 4) == 0);    // same as a plain render
    {
        int colours = 0;
        for (i = 1; i < 256 * 192; i++) colours += t->frame[i] != t->frame[i - 1];
        HDS_CHECK(ctx, colours > 1000);   // the scene is not empty
    }
    free(ref);
    free(snap);
    gxt_free(t);
}