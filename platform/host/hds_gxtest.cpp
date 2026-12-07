// HarissaDS - hdstest --gx-hwdata: compares the 3D engine (geometry engine +
// rasterizer, driven directly) with hardware-recorded data.
//
//   hdstest --gx-hwdata polyraster ROM [--verbose-test N]
//       Jakly's polyrastertest (MIT): the test table and the hardware data
//       file are read from the release ROM itself (v1.0.2-b layout: 132-byte
//       test entries, 40-byte extended entries, data right after the table).
//       Reports PASS / FAIL per test, with the test's rules: no missing
//       pixel, no extra pixel, and the colour bits the test records.
//   hdstest --gx-hwdata interp DIR [--step N]
//       StrikerX3's nds-interp captures (TL/TR/BL/BR.bin from data.7z): a
//       wire-frame line from a screen corner to every (x, y); per scanline
//       the first span seen in the captured area. Reports exact-match counts.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../core/common/hds_endian.h"
#include "../../core/ds/hds_gx.h"

static u8 *load(const char *path, u32 *size)
{
    FILE *f = fopen(path, "rb");
    long n;
    u8 *p;
    if (!f) return 0;
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    fseek(f, 0, SEEK_SET);
    p = (u8 *)malloc((size_t)n + 1);
    if (p && fread(p, 1, (size_t)n, f) != (size_t)n) { free(p); p = 0; }
    fclose(f);
    *size = (u32)n;
    return p;
}

// ---- a minimal 3D context: geometry engine + rasterizer ----
struct Gx
{
    HdsGxGeom g;
    HdsGxRaster *ras;
    HdsGxRenderIn in;
    u32 frame[256 * 192];
};

static Gx *gx_new(void)
{
    Gx *x = (Gx *)calloc(1, sizeof(Gx));
    x->g.polys = (HdsGxPoly *)calloc(HDS_GX_MAX_POLYS, sizeof(HdsGxPoly));
    x->g.verts = (HdsGxVertex *)calloc(HDS_GX_MAX_VERTS, sizeof(HdsGxVertex));
    x->ras = hds_gx_raster_create();
    return x;
}

static void gx_free(Gx *x)
{
    free(x->g.polys);
    free(x->g.verts);
    hds_gx_raster_destroy(x->ras);
    free(x);
}

static void gx_reset(Gx *x)
{
    hds_gx_geom_reset(&x->g);
    memset(&x->in, 0, sizeof(x->in));
}

static void cmd1(Gx *x, int c, u32 p) { hds_gx_geom_exec(&x->g, c, &p); }
static void cmd2(Gx *x, int c, u32 p0, u32 p1)
{
    u32 p[2];
    p[0] = p0;
    p[1] = p1;
    hds_gx_geom_exec(&x->g, c, p);
}

static void gx_render(Gx *x)
{
    x->in.polys = x->g.polys;
    x->in.npolys = x->g.npolys;
    x->in.verts = x->g.verts;
    hds_gx_render(x->ras, &x->in, x->frame);
}

// The 15-bit colour a display capture of the 3D layer would store.
static u32 cap15(u32 p) { return ((p & 63) >> 1) | ((((p >> 6) & 63) >> 1) << 5) | ((((p >> 12) & 63) >> 1) << 10); }

// ---------------------------------------------------------------------------
// polyrastertest

struct Bits
{
    const u8 *d;
    u32 size, pos;   // bit position
};

static u32 bits(Bits *b, int n)
{
    u32 v = 0;
    while (n--)
    {
        u32 byte = b->pos >> 3;
        int bit = byte < b->size ? (b->d[byte] >> (7 - (b->pos & 7))) & 1 : 0;
        v = (v << 1) | (u32)bit;
        b->pos++;
    }
    return v;
}

#define PRT_TABLE 0x1E7C8u
#define PRT_EXT 0x1E6B0u
#define PRT_DATA 0x20F7Cu
#define PRT_COUNT 77
#define PRT_SIZE 132

static void prt_vertices(Gx *x, const u8 *v, const u8 *colors)
{
    int nv = (s16)hds_load_le16(v + 18) != -512 ? 4 : 3, i;
    cmd1(x, 0x40, nv == 4 ? 1 : 0);
    for (i = 0; i < nv; i++)
    {
        const u8 *p = v + i * 6;
        cmd1(x, 0x20, hds_load_le16(colors + i * 2));
        cmd2(x, 0x23, hds_load_le16(p) | ((u32)hds_load_le16(p + 2) << 16), hds_load_le16(p + 4));
    }
}

static int polyraster(const char *romPath, int verboseTest)
{
    u32 size = 0, version;
    u8 *rom = load(romPath, &size);
    Gx *x;
    Bits b;
    int t, pass = 0;
    if (!rom || size < PRT_DATA + 2) { fprintf(stderr, "cannot read %s\n", romPath); return 2; }
    if ((s16)hds_load_le16(rom + PRT_TABLE) != -32 || hds_load_le32(rom + PRT_TABLE + 24) != 0x001F00C0u)
    {
        fprintf(stderr, "%s: not polyrastertest v1.0.2-b (test table not found)\n", romPath);
        return 2;
    }
    b.d = rom + PRT_DATA;
    b.size = size - PRT_DATA;
    b.pos = 0;
    version = bits(&b, 16);
    if (version != 2) { fprintf(stderr, "data version %u\n", version); return 2; }
    x = gx_new();
    for (t = 0; t < PRT_COUNT; t++)
    {
        const u8 *e = rom + PRT_TABLE + t * PRT_SIZE;
        u32 attr = hds_load_le32(e + 24);
        u16 disp = hds_load_le16(e + 36);
        u8 flush = e[38];
        u32 viewport = hds_load_le32(e + 40);
        int colorMode = e[128], ext = hds_load_le16(e + 130), i, y, bad = 0, firstBad = -1, firstX = -1;
        int multispan = !(attr & (31u << 16)) || ext > 0;
        u32 mask = colorMode == 1 ? 0x1F : colorMode == 2 ? 0x3FF : 0x7FFF;
        const char *why = "";
        gx_reset(x);
        x->g.swapFlags = flush & 3;
        cmd1(x, 0x60, viewport);
        cmd1(x, 0x10, 0);
        {
            u32 m[16];
            for (i = 0; i < 16; i++) m[i] = hds_load_le32(e + 44 + i * 4);
            hds_gx_geom_exec(&x->g, 0x16, m);
        }
        cmd1(x, 0x10, 2);
        cmd1(x, 0x15, 0);
        cmd1(x, 0x29, attr);
        prt_vertices(x, e, e + 28);
        if (ext > 0)
        {
            const u8 *xe = rom + PRT_EXT + (u32)(ext - 1) * 40;
            int np = hds_load_le16(xe), k;
            for (k = 0; k < np && k < 1; k++)
            {
                const u8 *pg = xe + 4 + k * 36;
                cmd1(x, 0x29, hds_load_le32(pg + 24));
                prt_vertices(x, pg, pg + 28);
            }
        }
        x->in.manualSort = flush & 1;
        x->in.regs.disp3dcnt = disp;
        for (i = 0; i < 8; i++) x->in.regs.edgeColor[i] = hds_load_le16(e + 108 + i * 2);
        x->in.regs.clearColor = (31u << 16) | ((u32)(e[124] & 63) << 24);
        x->in.regs.clearDepth = hds_load_le16(e + 126) & 0x7FFF;
        gx_render(x);
        for (y = 0; y < 192; y++)
        {
            int want[256];
            for (i = 0; i < 256; i++) want[i] = -1;
            if (bits(&b, 1))
            {
                for (;;)
                {
                    int s = (int)bits(&b, 8), en = (int)bits(&b, 8), k;
                    for (k = s; k <= en; k++) want[k] = colorMode ? (int)bits(&b, colorMode * 5) : 0x7FFF;
                    if (!multispan) break;
                    if (!bits(&b, 1)) break;
                }
            }
            for (i = 0; i < 256; i++)
            {
                u32 got = cap15(x->frame[y * 256 + i]);
                int err = 0;
                if (want[i] < 0) { if (got) { err = 1; } }
                else if (!got) err = 2;
                else if (colorMode && (got & mask) != (u32)want[i]) err = 3;
                if (err)
                {
                    if (!bad) { why = err == 1 ? "extra" : err == 2 ? "missing" : "colour"; firstBad = y; firstX = i; }
                    bad++;
                }
                if (verboseTest == t + 1 && err == 3 && bad <= 12)
                    printf("  colour at %d,%d: got %04X want %04X\n", i, y, got & mask, (u32)want[i]);
            }
            if (verboseTest == t + 1)
            {
                int k;
                char line[257];
                for (k = 0; k < 256; k++)
                {
                    u32 got = cap15(x->frame[y * 256 + k]);
                    line[k] = want[k] < 0 ? (got ? '+' : '.') : (!got ? '-' : (colorMode && (got & mask) != (u32)want[k]) ? 'c' : '#');
                }
                line[256] = 0;
                if (strspn(line, ".") != 256) printf("%3d %s\n", y, line);
            }
        }
        if (!bad) pass++;
        printf("test %2d %s", t + 1, bad ? "FAIL" : "PASS");
        if (bad) printf("  %d pixels, first %s at %d,%d", bad, why, firstX, firstBad);
        printf("\n");
    }
    printf("polyrastertest: %d / %d tests pass\n", pass, PRT_COUNT);
    gx_free(x);
    free(rom);
    return 0;
}

// ---------------------------------------------------------------------------
// nds-interp line captures

static int interp_file(Gx *x, const char *dir, const char *name, int step, long *totalLines, long *okLines,
                       long *totalTargets, long *okTargets)
{
    char path[1024];
    u32 size = 0, pos;
    u8 *d;
    int type, minX, maxX, minY, maxY, cx, cy, shown = 0;
    long lines = 0, ok = 0, targets = 0, okT = 0;
    sprintf(path, "%s/%s.bin", dir, name);
    d = load(path, &size);
    if (!d) { printf("%s: missing\n", path); return 1; }
    type = d[0];
    minX = hds_load_le16(d + 1);
    maxX = hds_load_le16(d + 3);
    minY = d[5];
    maxY = d[6];
    pos = 7;
    cx = (type & 1) ? 256 : 0;
    cy = (type & 2) ? 192 : 0;
    // record r (2-byte label, then spans) holds the capture of target r - 1
    // in loop order (record 0: label (0, 0), nothing drawn yet: skipped); a
    // last block without label holds the last target
    {
        long nT = (long)(maxX - minX + 1) * (maxY - minY + 1), r;
        for (r = 0; r <= nT; r++)
        {
            int px, py, sy, ey, y, sx0, ex0, allOk = 1, test;
            long ti = r == 0 ? 0 : r - 1;
            if (r < nT)
            {
                if (pos + 2 > size) goto done;
                pos += 2;
            }
            px = minX + (int)(ti % (maxX - minX + 1));
            py = minY + (int)(ti / (maxX - minX + 1));
            if (r == 0) { px = 0; py = 0; }            sy = (type & 2) ? py : 0;
            ey = (type & 2) ? 191 : py;
            if (sy > 191) sy = 191;
            if (ey > 191) ey = 191;
            sx0 = (type & 1) ? (px < 255 ? px : 255) : 0;
            ex0 = (type & 1) ? 255 : (px < 255 ? px : 255);
            test = r > 0 && ((px + py) % step) == 0;
            if (test)
            {
                // the generator's scene: a wire-frame line from the corner to (px, py),
                // clip matrix diag(1, 1, 1, 3), 96 units per pixel
                s32 vx0 = (-128 + cx) * 96, vy0 = (96 - cy) * 128, vx2 = (-128 + px) * 96, vy2 = (96 - py) * 128;
                u32 m[16];
                int i;
                gx_reset(x);
                cmd1(x, 0x60, 0xBFFF0000u);
                cmd1(x, 0x10, 0);
                for (i = 0; i < 16; i++) m[i] = (i % 5) ? 0 : (i == 15 ? 0x3000u : 0x1000u);
                hds_gx_geom_exec(&x->g, 0x16, m);
                cmd1(x, 0x10, 2);
                cmd1(x, 0x15, 0);
                cmd1(x, 0x29, 0x000000C0u);   // alpha 0 (wire-frame), both sides
                cmd1(x, 0x40, 0);
                cmd1(x, 0x20, 0x7FFF);
                cmd2(x, 0x23, ((u32)vx0 & 0xFFFF) | ((u32)vy0 << 16), 0);
                cmd2(x, 0x23, ((u32)vx0 & 0xFFFF) | ((u32)vy0 << 16), 0);
                cmd2(x, 0x23, ((u32)vx2 & 0xFFFF) | ((u32)vy2 << 16), 0);
                x->in.regs.disp3dcnt = 0x0008;   // blending on (generator: glEnable(GL_BLEND))
                x->in.regs.clearColor = (31u << 16) | (63u << 24);
                x->in.regs.clearDepth = 0x7FFF;
                gx_render(x);
            }
            for (y = sy; y <= ey; y++)
            {
                int found, first, last, gf = 0, gfirst = sx0, glast = ex0, k;
                if (pos + 3 > size) goto done;
                found = d[pos];
                first = d[pos + 1];
                last = d[pos + 2];
                pos += 3;
                if (!test) continue;
                for (k = sx0; k <= ex0; k++)
                {
                    u32 c = cap15(x->frame[y * 256 + k]);
                    if (!gf) { if (c) { gf = 1; gfirst = k; } }
                    else if (!c) { glast = k - 1; break; }
                }
                lines++;
                if (gf == found && (!found || (gfirst == first && glast == last))) ok++;
                else
                {
                    allOk = 0;
                    if (shown < 8)
                    {
                        printf("  %s %3dx%-3d y=%3d: got %d %d-%d, hw %d %d-%d\n", name, px, py, y, gf, gfirst, glast, found, first, last);
                        shown++;
                    }
                }
            }
            if (test)
            {
                targets++;
                if (allOk) okT++;
            }
        }
    }
done:
    printf("%s: %ld / %ld scanlines exact, %ld / %ld lines fully exact\n", name, ok, lines, okT, targets);
    *totalLines += lines;
    *okLines += ok;
    *totalTargets += targets;
    *okTargets += okT;
    free(d);
    return 0;
}

static int interp(const char *dir, int step)
{
    static const char *names[4] = { "TL", "TR", "BL", "BR" };
    long tl = 0, ol = 0, tt = 0, ot = 0;
    int i;
    Gx *x = gx_new();
    for (i = 0; i < 4; i++) interp_file(x, dir, names[i], step, &tl, &ol, &tt, &ot);
    printf("nds-interp: %ld / %ld scanlines exact (%.4f%%), %ld / %ld lines fully exact\n", ol, tl,
           tl ? 100.0 * (double)ol / (double)tl : 0.0, ot, tt);
    gx_free(x);
    return 0;
}

int hds_gxtest_main(int argc, char **argv)
{
    int i, step = 1, verboseTest = 0;
    for (i = 2; i < argc; i++)
    {
        if (!strcmp(argv[i], "--step") && i + 1 < argc) step = atoi(argv[++i]);
        if (!strcmp(argv[i], "--verbose-test") && i + 1 < argc) verboseTest = atoi(argv[++i]);
    }
    if (step < 1) step = 1;
    if (argc >= 4 && !strcmp(argv[2], "polyraster")) return polyraster(argv[3], verboseTest);
    if (argc >= 4 && !strcmp(argv[2], "interp")) return interp(argv[3], step);
    printf("usage: hdstest --gx-hwdata polyraster ROM [--verbose-test N]\n"
           "       hdstest --gx-hwdata interp DIR [--step N]\n");
    return 2;
}
