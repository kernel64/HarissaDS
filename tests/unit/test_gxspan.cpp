// HarissaDS - GPU exact 3D path: span records + the shader kernel's math
// (hds_gx_span_twin.cpp) against the software rasterizer's own pixel loop
// (hds_gx_dbg_poly_pixels), pixel by pixel: coverage, depth, colour, texture
// coordinates and texel coordinates, for every polygon of a job and every
// pixel of the screen on each record line. Also used by hdstest --span-check
// on real frames (gx_span_check).
#include "unit_tests.h"

#include <stdio.h>
#include "../../core/common/hds_log.h"
#include <stdlib.h>
#include <string.h>

#include "../../core/ds/hds_gx.h"
#include "test_gxspan.h"


static s32 zclamp(s32 z) { return z < 0 ? 0 : z > 0xFFFFFF ? 0xFFFFFF : z; }

struct RefPx
{
    u32 stamp;
    s32 z, r, g, b, s, t;
    int cov, edge;
};

struct CheckCtx
{
    RefPx *ref;   // 256 x 192
    u32 stamp;
};

static void collect(void *user, const HdsGxSpanPixel *p)
{
    CheckCtx *c = (CheckCtx *)user;
    RefPx *r;
    if ((u32)p->x >= 256u || (u32)p->y >= 192u) return;
    r = &c->ref[p->y * 256 + p->x];
    r->stamp = c->stamp;
    r->z = p->z;
    r->r = p->r;
    r->g = p->g;
    r->b = p->b;
    r->s = p->s;
    r->t = p->t;
    r->cov = p->cov;
    r->edge = p->edge;
}

// Every polygon of the job (rcp mode as set): adds to st. Returns the mismatch count.
u64 gx_span_check(const HdsGxRenderIn *in, GxSpanCheckStats *st)
{
    static CheckCtx c;
    static u32 rec[192 * HDS_GX_SPAN_WORDS];
    u64 bad0 = st->missing + st->extra + st->outside + st->depth + st->colour + st->texcoord + st->texel + st->cov + st->edge;
    int i;
    if (!c.ref) c.ref = (RefPx *)calloc(256 * 192, sizeof(RefPx));
    if (!c.ref) return 1;
    for (i = 0; i < in->npolys; i++)
    {
        const HdsGxPoly *p = &in->polys[i];
        HdsGxSpanInfo info;
        int n, k, x, y, any = 0;
        c.stamp++;
        hds_gx_dbg_poly_pixels(in, i, collect, &c);
        n = hds_gx_span_records(in, i, rec, 192, &info, 0);
        if (n < 0) n = 0;
        st->bad += info.bad;
        st->records += (u64)n;
        // rasterizer pixels outside the records' lines / extent (the GPU's rectangle)
        for (y = 0; y < 192; y++)
            for (x = 0; x < 256; x++)
            {
                if (c.ref[y * 256 + x].stamp != c.stamp) continue;
                any = 1;
                if (y < info.y0 || y >= info.y0 + n || x < info.xmin || x > info.xmax) st->outside++;
            }
        if (any) st->polys++;
        for (k = 0; k < n; k++)
        {
            y = info.y0 + k;
            for (x = 0; x < 256; x++)
            {
                const RefPx *r = &c.ref[y * 256 + x];
                int inRef = r->stamp == c.stamp;
                HdsGxSpanModel m;
                hds_gx_span_model(rec + k * HDS_GX_SPAN_WORDS, x, p->wbuffer, &m);
                if (!inRef)
                {
                    if (m.covered) st->extra++;
                    continue;
                }
                if (!m.covered)
                {
                    st->missing++;
                    continue;
                }
                st->pixels++;
                if (m.big) st->big++;
                if ((u32)r->z > 0xFFFFFFu) st->zrange++;
                if (zclamp(m.z) != zclamp(r->z)) st->depth++;
                if (m.r != r->r || m.g != r->g || m.b != r->b) st->colour++;
                if (m.s != r->s || m.t != r->t) st->texcoord++;
                if (m.cov != r->cov) st->cov++;
                if (m.edge != r->edge) st->edge++;
                {
                    int s0, t0, s1, t1;
                    hds_gx_texel_coords(p->tex, r->s, r->t, &s0, &t0);
                    hds_gx_span_model_texel(p->tex, m.s, m.t, &s1, &t1);
                    if (s0 != s1 || t0 != t1) st->texel++;
                }
            }
        }
    }
    return st->missing + st->extra + st->outside + st->depth + st->colour + st->texcoord + st->texel + st->cov + st->edge - bad0;
}

void gx_span_report(const char *name, const GxSpanCheckStats *st)
{
    HDS_INFO("[spancheck] %s: %llu polygons, %llu records, %llu pixels; mismatches: %llu missing, %llu extra, %llu outside, "
           "%llu depth, %llu colour, %llu texcoord, %llu texel, %llu coverage, %llu edge; %llu past the exact range, %llu lines left out\n",
           name, (unsigned long long)st->polys, (unsigned long long)st->records, (unsigned long long)st->pixels,
           (unsigned long long)st->missing, (unsigned long long)st->extra, (unsigned long long)st->outside,
           (unsigned long long)st->depth, (unsigned long long)st->colour, (unsigned long long)st->texcoord,
           (unsigned long long)st->texel, (unsigned long long)st->cov, (unsigned long long)st->edge, (unsigned long long)st->big, (unsigned long long)st->bad, (unsigned long long)st->zrange);
}

// ---------------------------------------------------------------------------
// Random polygons

static u32 s_rng;
static u32 rnd(void)
{
    s_rng ^= s_rng << 13;
    s_rng ^= s_rng >> 17;
    s_rng ^= s_rng << 5;
    return s_rng;
}
static s32 rnd_in(s32 lo, s32 hi) { return lo + (s32)(rnd() % (u32)(hi - lo + 1)); }

static void random_job(HdsGxRenderIn *in, HdsGxPoly *polys, HdsGxVertex *verts, int npolys)
{
    int i, nv = 0;
    memset(in, 0, sizeof(*in));
    in->polys = polys;
    in->verts = verts;
    in->npolys = npolys;
    in->regs.disp3dcnt = (u16)(rnd() & 0x3B);   // texture, blending, anti-aliasing, edge marking bits
    for (i = 0; i < npolys; i++)
    {
        HdsGxPoly *p = &polys[i];
        int n = (rnd() & 1) ? 3 : 4, k, kind = (int)(rnd() % 4);
        s32 cx = rnd_in(-20, 300), cy = rnd_in(0, 191), rad = kind == 0 ? rnd_in(0, 3) : kind == 1 ? rnd_in(1, 20) : rnd_in(1, 140);
        int wexp = (int)(rnd() % 24) + 1, wbuf = (int)(rnd() & 1);
        memset(p, 0, sizeof(*p));
        p->nv = (u8)n;
        // convex: corners at increasing angles (a few kept on one line / point: degenerate cases)
        for (k = 0; k < n; k++)
        {
            HdsGxVertex *v = &verts[nv];
            static const int ang[8][2] = { { 100, 0 }, { 71, 71 }, { 0, 100 }, { -71, 71 }, { -100, 0 }, { -71, -71 }, { 0, -100 }, { 71, -71 } };
            int a = (k * 8 / n + (int)(rnd() % 2)) & 7;
            memset(v, 0, sizeof(*v));
            v->sx = cx + ang[a][0] * rad / 100 + rnd_in(-2, 2);
            v->sy = cy + ang[a][1] * rad / 100 + rnd_in(-2, 2);
            if (v->sx < 0) v->sx = 0;
            if (v->sx > 511) v->sx = 511;
            if (v->sy < 0) v->sy = 0;
            if (v->sy > 191) v->sy = 191;
            v->w = (s32)(rnd() & ((1u << wexp) - 1)) | 1;
            if (rnd() % 4 == 0 && k) v->w = verts[nv - 1].w;   // equal W: linear spans
            v->depth = wbuf ? (v->w > 0xFFFFFF ? 0xFFFFFF : v->w) : (s32)(rnd() & 0xFFFFFF);
            v->r = (s32)(rnd() % 64) << 3;
            v->g = (s32)(rnd() % 64) << 3;
            v->b = (s32)(rnd() % 64) << 3;
            v->s = (s32)(s16)rnd();
            v->t = (s32)(s16)rnd();
            if (rnd() & 1) { v->s >>= 4; v->t >>= 4; }
            p->v[k] = (u16)nv++;
        }
        {
            // winding from the screen positions (rarely the wrong one: swapped edges)
            const HdsGxVertex *a = &verts[p->v[0]], *b = &verts[p->v[1]], *c = &verts[p->v[2]];
            s32 cross = (b->sx - a->sx) * (c->sy - a->sy) - (b->sy - a->sy) * (c->sx - a->sx);
            p->cw = (u8)(cross > 0);
            if (rnd() % 8 == 0) p->cw ^= 1;
        }
        p->wbuffer = (u8)wbuf;
        p->attr = (rnd() & 0x3F0000FFu & ~0x30u) | ((rnd() & 3) << 4) | (rnd() % 3 == 0 ? 0 : (rnd() & 0x1F0000u));
        p->tex = rnd() & 0x3FFFFFFFu;
        p->ytop = 191;
        p->ybot = 0;
        for (k = 0; k < n; k++)
        {
            s32 y = verts[p->v[k]].sy;
            if (y < p->ytop) p->ytop = y;
            if (y > p->ybot) p->ybot = y;
        }
    }
}

void test_gx_span_exact(HdsTestContext *ctx)
{
    static HdsGxPoly polys[256];
    static HdsGxVertex verts[256 * 4];
    static const int modes[3] = { 0, 1, -1 };
    HdsGxRenderIn in;
    int round, m;
    s_rng = 0x2545F491u;
    for (m = 0; m < 3; m++)
    {
        GxSpanCheckStats st;
        u64 bad = 0;
        memset(&st, 0, sizeof(st));
        hds_gx_span_rcp_mode = modes[m];
        s_rng = 0x2545F491u;
        for (round = 0; round < 6; round++)
        {
            random_job(&in, polys, verts, 256);
            bad += gx_span_check(&in, &st);
        }
        if (bad || st.bad || !st.pixels || m == 0)
        {
            char name[32];
            sprintf(name, "random rcp %d", modes[m]);
            gx_span_report(name, &st);
        }
        HDS_CHECK(ctx, bad == 0);
        HDS_CHECK(ctx, st.pixels > 10000);
    }
    hds_gx_span_rcp_mode = 0;
}

// The fog pass: the packing pass's math (twin) against the rasterizer's fog_pixel, random registers and pixels,
// and every depth step around the table for a few register sets.
void test_gx_fog_exact(HdsTestContext *ctx)
{
    HdsGxRenderRegs rg;
    u32 bad = 0, badFast = 0, n = 0;
    int round, i;
    s_rng = 0x9E3779B9u;
    memset(&rg, 0, sizeof(rg));
    for (round = 0; round < 400; round++)
    {
        rg.disp3dcnt = (u16)(rnd() & 0xFFFF);
        if (round < 16) rg.disp3dcnt = (u16)((rg.disp3dcnt & ~0xF00) | (round << 8));   // every shift
        rg.fogColor = rnd() & 0x1F7FFF;
        rg.fogOffset = (u16)(round % 5 == 0 ? rnd() & 0x7FFF : rnd() & 0x1FFF);
        for (i = 0; i < 32; i++) rg.fogTable[i] = (u8)(round % 3 == 0 ? rnd() : (i * 4 + (rnd() & 3)));
        for (i = 0; i < 6000; i++)
        {
            u32 c = rnd() & 0x7FFFFF;
            s32 z = i < 3000 ? (s32)(rnd() & 0xFFFFFF) : (s32)((((u32)rg.fogOffset << 9) + (rnd() & 0x3FFFFF)) & 0xFFFFFF);
            if (i < 4) z = i < 2 ? i * 0xFFFFFF : (s32)((u32)rg.fogOffset << 9) - 1 + (i - 2);
            if (z < 0) z = 0;
            n++;
            if (hds_gx_dbg_fog_pixel_fast(&rg, c, z) != hds_gx_dbg_fog_pixel(&rg, c, z))
            {
                if (badFast < 4)
                    HDS_INFO("[fogcheck] disp %04x offset %04x colour %06x depth %06x: fast %06x, rasterizer %06x\n", rg.disp3dcnt,
                             rg.fogOffset, c, (u32)z, hds_gx_dbg_fog_pixel_fast(&rg, c, z), hds_gx_dbg_fog_pixel(&rg, c, z));
                badFast++;
            }
            if (hds_gx_fog_model(&rg, c, z) != hds_gx_dbg_fog_pixel(&rg, c, z))
            {
                if (bad < 4)
                    HDS_INFO("[fogcheck] disp %04x offset %04x colour %06x depth %06x: model %06x, rasterizer %06x\n", rg.disp3dcnt,
                             rg.fogOffset, c, (u32)z, hds_gx_fog_model(&rg, c, z), hds_gx_dbg_fog_pixel(&rg, c, z));
                bad++;
            }
        }
    }
    // every depth >> 9 (the fog's resolution), one colour
    for (round = 0; round < 12; round++)
    {
        rg.disp3dcnt = (u16)(0x80 | (round << 8));
        rg.fogOffset = (u16)(round * 0x900);
        for (i = 0; i < 0x8000; i++)
        {
            s32 z = (s32)(i << 9) | (s32)(rnd() & 0x1FF);
            n++;
            if (hds_gx_fog_model(&rg, 0x7A5A5Au, z) != hds_gx_dbg_fog_pixel(&rg, 0x7A5A5Au, z)) bad++;
            if (hds_gx_dbg_fog_pixel_fast(&rg, 0x7A5A5Au, z) != hds_gx_dbg_fog_pixel(&rg, 0x7A5A5Au, z)) badFast++;
        }
    }
    HDS_CHECK(ctx, bad == 0);
    HDS_CHECK(ctx, badFast == 0);
    // the rasterizer's one-multiplication translucent blend: every (colour, destination, alpha) of a component
    // in each of the three positions, the other two random
    {
        int a, c, d, k;
        u32 badBlend = 0;
        for (a = 0; a < 32; a++)
            for (c = 0; c < 64; c++)
                for (d = 0; d < 64; d++)
                    for (k = 0; k < 3; k++)
                    {
                        u32 pc = rnd() & 0x3FFFF, pd = rnd() & 0x7FFFFF, want = 0, got;
                        int j;
                        pc = (pc & ~(63u << (6 * k))) | ((u32)c << (6 * k));
                        pd = (pd & ~(63u << (6 * k))) | ((u32)d << (6 * k));
                        for (j = 0; j < 3; j++)
                        {
                            u32 cc = (pc >> (6 * j)) & 63, dd = (pd >> (6 * j)) & 63;
                            want |= ((cc * (u32)(a + 1) + dd * (u32)(31 - a)) >> 5) << (6 * j);
                        }
                        got = hds_gx_dbg_blend_pack(pc, pd, a);
                        if (got != want) badBlend++;
                    }
        HDS_CHECK(ctx, badBlend == 0);
        HDS_CHECK(ctx, hds_gx_dbg_edge_attr_check(0x1234567u, 400000) == 0);
    }
    HDS_CHECK(ctx, n > 2000000);
}

// The anti-aliasing mix (twin) against antialias_line's integer formula, every case
void test_gx_aa_mix(HdsTestContext *ctx)
{
    int t, k, b, bad = 0;
    for (t = 0; t < 64; t++)
        for (k = 0; k < 32; k++)
            for (b = 0; b < 64; b++)
                if (hds_gx_aa_mix_model(t, k, b) != (t * k + b * (31 - k)) / 31) bad++;
    HDS_CHECK(ctx, bad == 0);
}
