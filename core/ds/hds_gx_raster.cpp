// HarissaDS - 3D rendering engine (software, scanline order per polygon).
//
// Polygon edges follow the hardware slope model of StrikerX3's nds-interp
// research (MIT licence, Copyright (c) 2021 Ivan Roberto de Oliveira; see
// CREDITS.md / THIRD_PARTY.md): 18-bit fractional X, reciprocal of the
// height first, +0.5 bias and 9 dropped bits on X-major spans, negative
// slopes mirrored. Fill rules, edge swapping, attribute interpolation and
// the rest come from GBATEK "DS 3D ..." chapters and the hardware datasets
// (polyrastertest, nds-interp, nds-attrinterp, nds-aa); decisions that go
// beyond GBATEK are logged in docs/REFERENCE.md.
//
// Pure function of its HdsGxRenderIn: no access to the machine state.
//
// Scanline order: every polygon is set up first, then each line is drawn
// with the spans of all the polygons crossing it, in rendering order, and
// finished (edge marking, fog, anti-aliasing) once the line below it is
// drawn, so lines come out top to bottom while the rest is still rendering
// (hds_gpu3d.cpp runs it on another hardware thread). Pixels only depend on
// their own buffer entries in rendering order (edge marking reads its
// neighbours' final depth / ID), so the output is the same as drawing whole
// polygons one after the other. The idea of a per-scanline pass one line
// behind the rasterization comes from melonDS's software renderer
// (GPU3D_Soft.cpp RenderPolygons / ScanlineFinalPass, GPL-3.0: studied,
// not copied).
#include "hds_gx.h"
#include "../common/hds_thread.h"
#include "../common/hds_endian.h"
#include "../common/hds_prof.h"

#include <stdlib.h>
#include <string.h>

#define SW 256
#define SH 192

enum
{
    F_TRANS = 1,      // last write was a translucent pixel
    F_FOG = 2,        // fog enable
    F_EDGE = 4,       // edge of an opaque polygon (edge marking)
    F_STENCIL = 8     // shadow mask hit
};

struct PolyLine;

struct HdsGxRaster
{
    u32 color[SW * SH];
    s32 depth[SW * SH];
    u8 opaqueId[SW * SH];
    u8 transId[SW * SH];
    u8 flags[SW * SH];
    u32 below[SW * SH];      // anti-aliasing: what an opaque edge pixel covered ...
    s32 belowDepth[SW * SH]; // ... and its depth: pixels behind the edge are drawn there (pixel_test)
    u8 cov[SW * SH];         // anti-aliasing coverage of the top pixel (31 = full)
    u8 belowFlags[SW * SH];  // the layer under an edge: F_TRANS, F_FOG ...
    u8 belowTransId[SW * SH];// ... and its translucent polygon ID
    u16 order[HDS_GX_MAX_POLYS];
    u16 sortTmp[HDS_GX_MAX_POLYS];
    // scanline order: polygon set-ups and the per-line list of entries
    // (polygons, and stencil clears, as SEQ_CLEAR | n) in rendering order
    PolyLine *pl;            // HDS_GX_MAX_POLYS, indexed by rendering position
    u16 seq[HDS_GX_MAX_POLYS * 2];
    u16 bucketItem[HDS_GX_MAX_POLYS * 2];   // sequence positions by first line
    int bucketStart[SH + 1];
    u16 act[2][HDS_GX_MAX_POLYS * 2];       // active sequence positions, ascending
    int nseq;
};

#define SEQ_CLEAR 0x8000u

HdsGxStats *hds_gx_stats;   // gxbench only (hds_gx.h)

static HDS_INLINE u32 pack(int r, int g, int b, int a) { return (u32)r | ((u32)g << 6) | ((u32)b << 12) | ((u32)a << 18); }
static int c5to6(int c) { return c ? c * 2 + 1 : 0; }

u32 *hds_gx_dbg_shade;
static u32 s_dbgShade[3];   // shade()'s inputs for pixel_write (hds_gx_dbg_shade)

// ---------------------------------------------------------------------------
// Edge slopes (port of the nds-interp model, see the file header)

#define FRAC 18
#define ONE (1 << FRAC)
#define BIAS (ONE >> 1)
#define LOWMASK 0x1FF   // the 9 bits dropped at the end of X-major spans

struct Slope
{
    s32 x0f;            // X0 << 18 (minus 1 on negative slopes, +/- bias on X-major and diagonal ones)
    s32 y0, y1;
    s32 dx;             // X step per scanline
    int neg, xmajor, diag;
    int ia, ib;         // vertices at Y0 and Y1
};

static void slope_setup(Slope *s, s32 x0, s32 y0, s32 x1, s32 y1, int i0, int i1)
{
    s32 w, h;
    if (y1 < y0)
    {
        s32 t = x0; x0 = x1; x1 = t;
        t = y0; y0 = y1; y1 = t;
        t = i0; i0 = i1; i1 = t;
    }
    s->ia = i0;
    s->ib = i1;
    s->x0f = x0 << FRAC;
    s->y0 = y0;
    s->y1 = y1;
    s->neg = x1 < x0;
    if (s->neg)
    {
        s->x0f--;
        w = x0 - x1;
    }
    else
        w = x1 - x0;
    h = y1 - y0;
    s->xmajor = w > h;
    s->diag = w == h;
    if (s->xmajor || s->diag) s->x0f += s->neg ? -BIAS : BIAS;
    s->dx = h ? w * (ONE / h) : w * ONE;   // reciprocal first, as the hardware
}

static HDS_INLINE s32 slope_xstart(const Slope *s, s32 y)
{
    s32 d = (y - s->y0) * s->dx;
    return s->neg ? s->x0f - d : s->x0f + d;
}

static HDS_INLINE s32 slope_xend(const Slope *s, s32 y)
{
    s32 r = slope_xstart(s, y);
    if (s->xmajor)
    {
        if (s->neg) r = r + (LOWMASK - (r & LOWMASK)) - s->dx + ONE;
        else r = (r & ~LOWMASK) + s->dx - ONE;
    }
    return r;
}

static int same_slope(const Slope *a, const Slope *b)
{
    return a->x0f == b->x0f && a->y0 == b->y0 && a->y1 == b->y1 && a->dx == b->dx && a->neg == b->neg;
}

// ---------------------------------------------------------------------------
// Attribute interpolation: perspective-correct with 16-bit W values,
// factor precision 9 bits along edges and 8 bits along spans; linear when
// both W are equal.

struct Interp
{
    s32 x0, xmax, x;
    s32 w0, w1;
    int bits, linear;
    s32 f;
};

static void interp_setup(Interp *ip, s32 x0, s32 x1, s32 w0, s32 w1, int bits)
{
    ip->x0 = x0;
    ip->xmax = x1 - x0;
    ip->w0 = w0;
    ip->w1 = w1;
    ip->bits = bits;
    ip->linear = w0 == w1;
    ip->x = 0;
    ip->f = 0;
}

static HDS_INLINE void interp_at(Interp *ip, s32 x)
{
    ip->x = x - ip->x0;
    if (!ip->linear && ip->xmax)
    {
        s64 num = (s64)ip->x * ip->w0, den = num + (s64)(ip->xmax - ip->x) * ip->w1;
        ip->f = den ? (s32)((num << ip->bits) / den) : 0;
    }
}

static HDS_INLINE s32 interp_lin(const Interp *ip, s32 a0, s32 a1)
{
    if (ip->xmax == 0 || a0 == a1) return a0;
    return a0 + (s32)(((s64)(a1 - a0) * ip->x) / ip->xmax);
}

// Span interpolation without a 64-bit division per pixel (same results as
// interp_at / interp_lin): the perspective factor in 32 bits while x * W << 8
// fits (W are 16-bit, so spans up to 256 pixels wide, 0 <= x <= xmax), and
// a linear attribute stepped along the span as a quotient and a remainder.
static HDS_INLINE void span_at(Interp *ip, s32 x)
{
    ip->x = x - ip->x0;
    if (!ip->linear && ip->xmax)
    {
        if (ip->xmax <= 256 && (u32)ip->x <= (u32)ip->xmax && ip->bits == 8)
        {
            u32 num = (u32)ip->x * (u32)ip->w0, den = num + (u32)(ip->xmax - ip->x) * (u32)ip->w1;
            ip->f = den ? (s32)((num << 8) / den) : 0;
        }
        else
        {
            s64 num = (s64)ip->x * ip->w0, den = num + (s64)(ip->xmax - ip->x) * ip->w1;
            ip->f = den ? (s32)((num << ip->bits) / den) : 0;
        }
    }
}

// The span's perspective factor at xr = x - x0 (what span_at stores), and an
// attribute there (what interp_attr gives after span_at), as values: the
// per-pixel loops keep them in registers. Linear attributes divide in 32
// bits while the product fits.
static HDS_INLINE s32 span_f_v(s32 xmax, int linear, s32 w0, s32 w1, int bits, s32 xr)
{
    if (linear || !xmax) return 0;
    if (xmax <= 256 && (u32)xr <= (u32)xmax && bits == 8)
    {
        u32 num = (u32)xr * (u32)w0, den = num + (u32)(xmax - xr) * (u32)w1;
        return den ? (s32)((num << 8) / den) : 0;
    }
    {
        s64 num = (s64)xr * w0, den = num + (s64)(xmax - xr) * w1;
        return den ? (s32)((num << bits) / den) : 0;
    }
}

static HDS_INLINE s32 attr_v_v(s32 xmax, int linear, int bits, s32 xr, s32 f, s32 a0, s32 a1)
{
    if (xmax == 0 || a0 == a1) return a0;
    if (linear)
    {
        s32 d = a1 - a0;
        if ((u32)(d + 0x100000) <= 0x200000u && (u32)xr < 0x800u) return a0 + (d * xr) / xmax;
        return a0 + (s32)(((s64)d * xr) / xmax);
    }
    if (a0 < a1) return a0 + (s32)(((s64)(a1 - a0) * f) >> bits);
    return a1 + (s32)(((s64)(a0 - a1) * ((1 << bits) - f)) >> bits);
}

static HDS_INLINE s32 span_f(const Interp *ip, s32 xr) { return span_f_v(ip->xmax, ip->linear, ip->w0, ip->w1, ip->bits, xr); }

static HDS_INLINE s32 attr_v(const Interp *ip, s32 xr, s32 f, s32 a0, s32 a1)
{
    return attr_v_v(ip->xmax, ip->linear, ip->bits, xr, f, a0, a1);
}

// a0 + trunc((a1 - a0) * x / xmax) for x = x0, x0 + 1, ... (x0 >= 0)
struct LinStep
{
    s32 a0, q, r;       // value - a0 = sign * q, remainder r of |a1 - a0| * x / xmax
    s32 dq, dr, xmax;   // |a1 - a0| / xmax and its remainder
    int neg;
};

static HDS_INLINE void lin_setup(LinStep *l, const Interp *ip, s32 a0, s32 a1, s32 x)
{
    s64 d = (s64)a1 - a0, n;
    l->a0 = a0;
    l->neg = d < 0;
    if (d < 0) d = -d;
    l->xmax = ip->xmax;
    if (ip->xmax == 0 || d == 0)
    {
        l->q = l->r = l->dq = l->dr = 0;
        l->xmax = 1;
        return;
    }
    n = d * (s64)x;
    l->q = (s32)(n / ip->xmax);
    l->r = (s32)(n % ip->xmax);
    l->dq = (s32)(d / ip->xmax);
    l->dr = (s32)(d % ip->xmax);
}

static HDS_INLINE s32 lin_value(const LinStep *l) { return l->neg ? l->a0 - l->q : l->a0 + l->q; }

static HDS_INLINE void lin_next(LinStep *l)
{
    l->q += l->dq;
    l->r += l->dr;
    if (l->r >= l->xmax)
    {
        l->r -= l->xmax;
        l->q++;
    }
}

static HDS_INLINE s32 interp_attr(const Interp *ip, s32 a0, s32 a1)
{
    if (ip->xmax == 0 || a0 == a1) return a0;
    if (ip->linear) return interp_lin(ip, a0, a1);
    if (a0 < a1) return a0 + (s32)(((s64)(a1 - a0) * ip->f) >> ip->bits);
    return a1 + (s32)(((s64)(a0 - a1) * ((1 << ip->bits) - ip->f)) >> ip->bits);
}

// ---------------------------------------------------------------------------
// Polygon set-up

struct PV
{
    s32 x, y;           // screen
    s32 w;              // W normalised to 16 bits for this polygon
    s32 z;              // depth (Z or W)
    s32 r, g, b, s, t;
};

struct Edge
{
    int cur, next, dir;
    Slope sl;
};

struct Attr
{
    s32 w, z, r, g, b, s, t;
};

struct Ctx
{
    HdsGxRaster *ras;
    const HdsGxRenderIn *in;
    const HdsGxPoly *p;
    u16 disp;
    int alpha;          // polygon alpha (31 for wire-frames)
    int wire;
    int mode;
    int id;
    int textured;
    int fullEdges;
    int wbuf;
    u32 tex, pltt;
    int texW, texH;
    // span_inside (the specialised inside-span loop): fastFmt -1 when the polygon cannot use it, else its
    // texture format (0 untextured); the texture image / palette as direct pointers (the whole range read lies
    // in one mapped bank), wrap / flip as masks
    int fastFmt;
    int fastOpt;                    // hds_gx_raster_fast when the polygon was set up
    const u8 *timg, *tpal, *tidx;   // tidx: a 4x4 texture's palette index words
    const u32 *trow;                // row -> texel (or 4x4 block) offset: s_shl
    int tlw, tlh, c0t;
    s32 sMask, tMask, sFlip, tFlip, sBit, tBit;
    int sRep, tRep;
};

static void edge_calc(Edge *e, const PV *v, int n, int bot, s32 y)
{
    while (e->cur != bot && y >= v[e->next].y)
    {
        e->cur = e->next;
        e->next = (e->next + e->dir + n) % n;
    }
    slope_setup(&e->sl, v[e->cur].x, v[e->cur].y, v[e->next].x, v[e->next].y, e->cur, e->next);
}

// (fast, hds_gx_raster_fast bit 6: a perspective edge's seven attributes from three 64-bit multiplications
// instead of seven with a branch each. interp_attr's two cases are both a0 + floor((a1 - a0) * f / 512):
// a1 + floor((a0 - a1) * (512 - f) / 512) = a1 + (a0 - a1) + floor((a1 - a0) * f / 512). Each difference
// offset to be non-negative in its own field of a factor, the offset times f taken off after: W and depth,
// the three colours, s and t; only while the differences and f are within the fields' bounds)
static void edge_attr(const Slope *sl, int left, const PV *v, s32 y, int wbuf, Attr *o, int fast)
{
    const PV *a = &v[sl->ia], *b = &v[sl->ib];
    int adj = ((sl->xmajor || sl->diag) && (left == sl->neg)) ? 1 : 0;
    Interp ip;
    if (fast && wbuf && a->w != b->w && sl->y1 != sl->y0)
    {
        const s32 x = y - (sl->y0 - adj), xmax = sl->y1 - sl->y0;
        const s64 num = (s64)x * a->w, den = num + (s64)(xmax - x) * b->w;
        const s32 f = den ? (s32)((num << 9) / den) : 0;
        const s32 dw = b->w - a->w, dz = b->z - a->z, dr = b->r - a->r, dg = b->g - a->g, db = b->b - a->b;
        const s32 ds = b->s - a->s, dt = b->t - a->t;
        if ((u32)f <= 512u && (u32)(dw + 0x10000) < 0x20000u && (u32)(dz + 0x1000000) < 0x2000000u &&
            (((u32)(dr + 512) | (u32)(dg + 512) | (u32)(db + 512)) < 1024u) &&
            (((u32)(ds + 0x10000) | (u32)(dt + 0x10000)) < 0x20000u))
        {
            const u64 uf = (u64)(u32)f;
            const u64 mzw = ((((u64)(u32)(dz + 0x1000000)) << 27) | (u32)(dw + 0x10000)) * uf;
            const u64 mc = ((((u64)(u32)(dr + 512)) << 42) | (((u64)(u32)(dg + 512)) << 21) | (u32)(db + 512)) * uf;
            const u64 mst = ((((u64)(u32)(ds + 0x10000)) << 32) | (u32)(dt + 0x10000)) * uf;
            const u32 offc = (u32)f << 9, offst = (u32)f << 16;
            o->w = a->w + ((s32)(((u32)mzw & 0x7FFFFFFu) - offst) >> 9);
            o->z = a->z + (s32)(((s64)(mzw >> 27) - ((s64)f << 24)) >> 9);
            o->r = a->r + ((s32)((u32)(mc >> 42) - offc) >> 9);
            o->g = a->g + ((s32)(((u32)(mc >> 21) & 0x1FFFFFu) - offc) >> 9);
            o->b = a->b + ((s32)(((u32)mc & 0x1FFFFFu) - offc) >> 9);
            o->s = a->s + ((s32)((u32)(mst >> 32) - offst) >> 9);
            o->t = a->t + ((s32)((u32)mst - offst) >> 9);
            return;
        }
    }
    interp_setup(&ip, sl->y0 - adj, sl->y1 - adj, a->w, b->w, 9);
    interp_at(&ip, y);
    o->w = interp_attr(&ip, a->w, b->w);
    o->z = wbuf ? interp_attr(&ip, a->z, b->z) : interp_lin(&ip, a->z, b->z);
    o->r = interp_attr(&ip, a->r, b->r);
    o->g = interp_attr(&ip, a->g, b->g);
    o->b = interp_attr(&ip, a->b, b->b);
    o->s = interp_attr(&ip, a->s, b->s);
    o->t = interp_attr(&ip, a->t, b->t);
}

// Unit test: edge_attr's three-multiplication version against the plain one on n random edges (W-buffered);
// the number of edges with a different result
u32 hds_gx_dbg_edge_attr_check(u32 seed, int n)
{
    u32 bad = 0, r = seed;
    int i, k;
    for (i = 0; i < n; i++)
    {
        PV v[2];
        Slope sl;
        Attr p, q;
        s32 y;
        int left;
        for (k = 0; k < 2; k++)
        {
            u32 q0, q1, q2, q3;
            r = r * 1664525u + 1013904223u; q0 = r >> 8;
            r = r * 1664525u + 1013904223u; q1 = r >> 8;
            r = r * 1664525u + 1013904223u; q2 = r >> 8;
            r = r * 1664525u + 1013904223u; q3 = r >> 8;
            v[k].x = (s32)(q0 & 255);
            v[k].y = (s32)((q0 >> 8) % 192);
            v[k].w = (i & 7) == 7 && k ? v[0].w + (s32)(q1 & 3) : (s32)(q1 & 0xFFFF);
            v[k].z = (s32)(q2 & 0xFFFFFF);
            v[k].r = (s32)(q3 & 511);
            v[k].g = (s32)((q3 >> 9) & 511);
            v[k].b = (s32)(((q3 >> 18) ^ q0) & 511);
            r = r * 1664525u + 1013904223u; q0 = r >> 8;
            r = r * 1664525u + 1013904223u; q1 = r >> 8;
            // texture coordinates: 16 bits signed, some wider (the plain path for both then)
            v[k].s = (s32)(q0 & 0xFFFF) - 0x8000;
            v[k].t = (s32)(q1 & 0xFFFF) - 0x8000;
            if ((i & 63) == 63) v[k].s *= 5;
        }
        if (v[0].y == v[1].y) v[1].y++;
        slope_setup(&sl, v[0].x, v[0].y, v[1].x, v[1].y, 0, 1);
        r = r * 1664525u + 1013904223u;
        y = sl.y0 + (s32)((r >> 8) % (u32)(sl.y1 - sl.y0 + 1));
        left = (int)((r >> 4) & 1);
        edge_attr(&sl, left, v, y, 1, &p, 0);
        edge_attr(&sl, left, v, y, 1, &q, 1);
        if (memcmp(&p, &q, sizeof(p))) bad++;
    }
    return bad;
}

// ---------------------------------------------------------------------------
// Anti-aliasing coverage of an edge pixel (0-31). An approximation of the
// hardware (docs/REFERENCE.md): horizontal and vertical edges are solid,
// diagonals half; Y-major edges use the fractional X of the edge on the
// scanline, X-major edges a ramp along their span on the scanline rising
// towards the polygon's inside (GBATEK "Anti-Aliasing"; gradient directions
// as described by StrikerX3's nds-aa research).
static HDS_INLINE int aa_ramp(int left, int x, s32 xs, s32 xe)
{
    s32 n = xe - xs + 1;
    int r;
    if (n <= 0) return 31;
    r = (int)(((2 * (x - xs) + 1) * 32) / (2 * n));
    if (r > 31) r = 31;
    return left ? r : 31 - r;
}

static int aa_coverage(const Slope *s, int left, s32 y, int x, s32 xs, s32 xe)
{
    if (s->dx == 0 || s->y1 == s->y0) return 31;
    if (s->diag) return 16;
    if (!s->xmajor)
    {
        int f = (int)((slope_xstart(s, y) & (ONE - 1)) >> (FRAC - 5));
        return left ? 31 - f : f;
    }
    return aa_ramp(left, x, xs, xe);
}

// Final anti-aliasing pass: edge pixels mix with the layer under them (a translucent pixel drawn on an edge too:
// it was blended into both layers, melonDS 1.1).
static void antialias_line(HdsGxRaster *ras, int y)
{
    int i;
    for (i = y * SW; i < (y + 1) * SW; i++)
    {
        u32 t, b;
        int k;
        if (ras->cov[i] >= 31) continue;
        k = ras->cov[i];
        t = ras->color[i];
        b = ras->below[i];
        if (((b >> 18) & 31) == 0)
            ras->color[i] = (t & 0x3FFFF) | ((u32)k << 18);   // over nothing: the edge pixel becomes translucent
        else
        {
            int rr = (int)(((t & 63) * (u32)k + (b & 63) * (u32)(31 - k)) / 31);
            int gg = (int)((((t >> 6) & 63) * (u32)k + ((b >> 6) & 63) * (u32)(31 - k)) / 31);
            int bb = (int)((((t >> 12) & 63) * (u32)k + ((b >> 12) & 63) * (u32)(31 - k)) / 31);
            ras->color[i] = pack(rr, gg, bb, 31);
        }
    }
}

// ---------------------------------------------------------------------------
// Pixel colour (GBATEK "DS 3D Texture Blending")
//
// The per-pixel path keeps everything in registers: values in and out (no
// results through pointers or structures, whose stores and reloads are
// load-hit-stores on Xenon), the texture fetch inlined here (the same
// arithmetic as hds_gx_tex_fetch in hds_gx_tex.cpp), colours packed
// R | G << 8 | B << 16 | A << 24 (6-bit components, 5-bit alpha).

static HDS_INLINE u32 rgba(int r, int g, int b, int a) { return (u32)r | ((u32)g << 8) | ((u32)b << 16) | ((u32)a << 24); }

static int wrap_coord(s32 c, int size, int repeat, int flip)
{
    if (repeat)
    {
        if (flip && (c & size)) return (size - 1) - (c & (size - 1));
        return c & (size - 1);
    }
    return c < 0 ? 0 : c >= size ? size - 1 : c;
}

// The texel a pixel's texture coordinates (1.11.4) pick, wrapped / clamped / flipped as TEXIMAGE_PARAM says.
static HDS_INLINE int texel_s(u32 tp, int texW, s32 s) { return wrap_coord(s >> 4, texW, (int)((tp >> 16) & 1), (int)((tp >> 18) & 1)); }
static HDS_INLINE int texel_t(u32 tp, int texH, s32 t) { return wrap_coord(t >> 4, texH, (int)((tp >> 17) & 1), (int)((tp >> 19) & 1)); }

void hds_gx_texel_coords(u32 texParam, s32 s, s32 t, int *ss, int *tt)
{
    *ss = texel_s(texParam, 8 << ((texParam >> 20) & 7), s);
    *tt = texel_t(texParam, 8 << ((texParam >> 23) & 7), t);
}

static HDS_INLINE u32 tx_img8(const HdsGxRenderIn *in, u32 addr)
{
    const u8 *p;
    addr &= 0x7FFFF;
    p = in->texImage[addr >> 17];
    return p ? p[addr & 0x1FFFF] : 0;
}

static HDS_INLINE u32 tx_img16(const HdsGxRenderIn *in, u32 addr)
{
    const u8 *p;
    addr &= 0x7FFFE;
    p = in->texImage[addr >> 17];
    return p ? hds_load_le16(p + (addr & 0x1FFFF)) : 0;
}

static HDS_INLINE u32 tx_pal16(const HdsGxRenderIn *in, u32 addr)
{
    const u8 *p;
    addr &= 0x1FFFE;
    if (addr >= 0x18000) return 0;
    p = in->texPal[addr >> 14];
    return p ? hds_load_le16(p + (addr & 0x3FFF)) : 0;
}

// BGR555 to packed 6-bit components with alpha a
static HDS_INLINE u32 tx_rgb(u32 c, int a)
{
    u32 r = c & 31, g = (c >> 5) & 31, b = (c >> 10) & 31;
    r = r ? r * 2 + 1 : 0;
    g = g ? g * 2 + 1 : 0;
    b = b ? b * 2 + 1 : 0;
    return r | (g << 8) | (b << 16) | ((u32)a << 24);
}

// Colour blend of two palette colours per 5-bit component: (c0 * k0 + c1 * k1) / 8
static u32 tx_mix(u32 c0, u32 c1, int k0, int k1)
{
    u32 r = 0;
    int sh;
    for (sh = 0; sh < 15; sh += 5)
    {
        int a = (int)((c0 >> sh) & 31), b = (int)((c1 >> sh) & 31);
        r |= (u32)((a * k0 + b * k1) / 8) << sh;
    }
    return r;
}

static u32 tx_4x4(const HdsGxRenderIn *in, u32 base, u32 w, u32 pltt, int s, int t)
{
    u32 addr = base + (((u32)t >> 2) * (w >> 2) + ((u32)s >> 2)) * 4;
    u32 word = tx_img16(in, addr) | (tx_img16(in, addr + 2) << 16);
    u32 tx = (word >> (((u32)t & 3) * 8 + ((u32)s & 3) * 2)) & 3;
    u32 slot = (addr >> 17) & 3;
    u32 pi = tx_img16(in, 0x20000 + ((addr & 0x1FFFF) >> 1) + (slot == 2 ? 0x10000 : 0));
    u32 pbase = pltt * 16 + (pi & 0x3FFF) * 4, mode = pi >> 14, c;
    if (tx < 2) c = tx_pal16(in, pbase + tx * 2);
    else if (tx == 2)
    {
        if (mode == 1) c = tx_mix(tx_pal16(in, pbase), tx_pal16(in, pbase + 2), 4, 4);
        else if (mode == 3) c = tx_mix(tx_pal16(in, pbase), tx_pal16(in, pbase + 2), 5, 3);
        else c = tx_pal16(in, pbase + 4);
    }
    else
    {
        if (mode == 2) c = tx_pal16(in, pbase + 6);
        else if (mode == 3) c = tx_mix(tx_pal16(in, pbase), tx_pal16(in, pbase + 2), 3, 5);
        else return tx_rgb(0, 0);
    }
    return tx_rgb(c, 31);
}

static HDS_INLINE u32 tx_fetch(const HdsGxRenderIn *in, u32 tp, u32 pltt, int s, int t)
{
    int fmt = (int)((tp >> 26) & 7);
    u32 w = 8u << ((tp >> 20) & 7);
    u32 base = (tp & 0xFFFF) << 3, idx, b;
    u32 texel = (u32)t * w + (u32)s;
    int c0t = (int)((tp >> 29) & 1);
    switch (fmt)
    {
    case 1:   // A3I5
        b = tx_img8(in, base + texel);
        return tx_rgb(tx_pal16(in, pltt * 16 + (b & 31) * 2), (int)((b >> 5) * 4 + (b >> 6)));
    case 2:   // 4 colours
        b = tx_img8(in, base + (texel >> 2));
        idx = (b >> ((texel & 3) * 2)) & 3;
        return tx_rgb(tx_pal16(in, pltt * 8 + idx * 2), idx == 0 && c0t ? 0 : 31);
    case 3:   // 16 colours
        b = tx_img8(in, base + (texel >> 1));
        idx = (texel & 1) ? b >> 4 : b & 15;
        return tx_rgb(tx_pal16(in, pltt * 16 + idx * 2), idx == 0 && c0t ? 0 : 31);
    case 4:   // 256 colours
        idx = tx_img8(in, base + texel);
        return tx_rgb(tx_pal16(in, pltt * 16 + idx * 2), idx == 0 && c0t ? 0 : 31);
    case 5:   // 4x4 compressed
        return tx_4x4(in, base, w, pltt, s, t);
    case 6:   // A5I3
        b = tx_img8(in, base + texel);
        return tx_rgb(tx_pal16(in, pltt * 16 + (b & 7) * 2), (int)(b >> 3));
    case 7:   // direct colour
        b = tx_img16(in, base + texel * 2);
        return tx_rgb(b, (b & 0x8000) ? 31 : 0);
    default:
        return rgba(63, 63, 63, 31);
    }
}

// The polygon's colour at a pixel, packed. The polygon's constants come as values (span_fast keeps
// them in registers); dbg: also record the inputs for hds_gx_dbg_shade.
static HDS_INLINE u32 shade_v(const HdsGxRenderIn *in, int mode, int textured, int va, int highlight, u32 tp, u32 pltt,
                              int texW, int texH, s32 r9, s32 g9, s32 b9, s32 s, s32 t, int dbg)
{
    int vr = r9 >> 3, vg = g9 >> 3, vb = b9 >> 3;
    int r = vr, g = vg, b = vb, a = va;
    if (dbg)
    {
        s_dbgShade[0] = s_dbgShade[2] = 0;
        s_dbgShade[1] = (u32)vr | ((u32)vg << 6) | ((u32)vb << 12);
    }
    int txr = 63, txg = 63, txb = 63, txa = 31;
    if (textured)
    {
        u32 tx;
        int ss = texel_s(tp, texW, s), tt = texel_t(tp, texH, t);
        tx = tx_fetch(in, tp, pltt, ss, tt);
        if (dbg)
        {
            s_dbgShade[0] = tx;
            s_dbgShade[2] = (u32)ss | ((u32)tt << 16);
        }
        txr = (int)(tx & 63);
        txg = (int)((tx >> 8) & 63);
        txb = (int)((tx >> 16) & 63);
        txa = (int)(tx >> 24);
    }
    switch (mode)
    {
    case 1:   // decal
        if (textured)
        {
            if (txa == 0) { r = vr; g = vg; b = vb; }
            else if (txa == 31) { r = txr; g = txg; b = txb; }
            else
            {
                // 5-bit alpha weights (GBATEK writes /64 with 63-At; its own
                // exceptions at At = 0 / 31 fit this form, as the oracle does)
                r = (txr * txa + vr * (31 - txa)) >> 5;
                g = (txg * txa + vg * (31 - txa)) >> 5;
                b = (txb * txa + vb * (31 - txa)) >> 5;
            }
        }
        break;
    case 2:   // toon / highlight: the vertex red picks a toon table colour
    {
        u32 tc = in->regs.toon[vr >> 1];
        int sr = c5to6((int)(tc & 31)), sg = c5to6((int)((tc >> 5) & 31)), sb = c5to6((int)((tc >> 10) & 31));
        if (highlight)
        {
            // highlight: the vertex red is the intensity of all three
            // components (modulation), then the toon colour is added
            r = g = b = vr;
            if (textured)
            {
                r = ((txr + 1) * (vr + 1) - 1) >> 6;
                g = ((txg + 1) * (vr + 1) - 1) >> 6;
                b = ((txb + 1) * (vr + 1) - 1) >> 6;
                a = ((txa + 1) * (va + 1) - 1) >> 5;
            }
            r += sr; g += sg; b += sb;
            if (r > 63) r = 63;
            if (g > 63) g = 63;
            if (b > 63) b = 63;
        }
        else if (textured)
        {
            r = ((txr + 1) * (sr + 1) - 1) >> 6;
            g = ((txg + 1) * (sg + 1) - 1) >> 6;
            b = ((txb + 1) * (sb + 1) - 1) >> 6;
            a = ((txa + 1) * (va + 1) - 1) >> 5;
        }
        else { r = sr; g = sg; b = sb; }
        break;
    }
    default:  // modulation (0) and shadow (3)
        if (textured)
        {
            r = ((txr + 1) * (vr + 1) - 1) >> 6;
            g = ((txg + 1) * (vg + 1) - 1) >> 6;
            b = ((txb + 1) * (vb + 1) - 1) >> 6;
            a = ((txa + 1) * (va + 1) - 1) >> 5;
        }
        break;
    }
    return rgba(r, g, b, a);
}

static HDS_INLINE u32 shade(const Ctx *c, s32 r9, s32 g9, s32 b9, s32 s, s32 t)
{
    return shade_v(c->in, c->mode, c->textured, c->alpha, c->disp & 2, c->tex, c->pltt, c->texW, c->texH, r9, g9, b9, s, t,
                   hds_gx_dbg_shade != 0);
}

// A polygon's pixel, first part: depth test and the shadow stencil. Non-zero
// when the pixel goes on to be shaded (pixel_write, with this value), whose
// attributes are only interpolated then: 1 the pixel itself, 2 the pixel under
// an anti-aliased edge. With anti-aliasing, a pixel that fails against a
// partly covering opaque edge pixel is tested against what that edge covered
// and drawn there (so a polygon drawn after a nearer one still shows through
// its edges; Super Mario 64 DS's drawing toy: thin black quads drawn before
// the paper behind them). Behaviour as in melonDS 1.1's software renderer
// (docs/REFERENCE.md); the layer under an edge keeps colour and depth only.
static HDS_INLINE int px_test(HdsGxRaster *ras, int p, s32 z, u32 attr, int aa, int mode, int id)
{
    s32 dz = ras->depth[p];
    int pass;
    if (attr & 0x4000) pass = (z - dz) >= -0x200 && (z - dz) <= 0x200;
    else pass = z < dz;
    if (!pass && aa && mode != 3 && ras->cov[p] < 31)
    {
        dz = ras->belowDepth[p];
        if (attr & 0x4000) pass = (z - dz) >= -0x200 && (z - dz) <= 0x200;
        else pass = z < dz;
        return pass ? 2 : 0;
    }
    if (mode == 3)
    {
        if (id == 0)
        {
            // shadow mask: flag the pixels where the volume is behind the scene
            if (!pass) ras->flags[p] |= F_STENCIL;
            return 0;
        }
        if (!(ras->flags[p] & F_STENCIL)) return 0;
        ras->flags[p] &= ~F_STENCIL;
        if (ras->opaqueId[p] == id) return 0;
    }
    return pass;
}

static HDS_INLINE int pixel_test(const Ctx *c, int p, s32 z)
{
    return px_test(c->ras, p, z, c->p->attr, c->disp & 0x10, c->mode, c->id);
}

u16 *hds_gx_dbg_polymap;

// A translucent pixel blended into the layer under an anti-aliased edge (melonDS 1.1's second layer): the same-ID
// rule against that layer's translucent ID, depth written with the polygon's depth-write flag, the fog flag kept
// only when both have it.
static void below_translucent(const Ctx *c, int p, s32 z, int r, int g, int b, int a)
{
    HdsGxRaster *ras = c->ras;
    u32 attr = c->p->attr, d = ras->below[p];
    int da = (int)((d >> 18) & 31);
    if ((ras->belowFlags[p] & F_TRANS) && ras->belowTransId[p] == c->id) return;
    if ((c->disp & 8) && da)
    {
        r = (r * (a + 1) + (int)(d & 63) * (31 - a)) >> 5;
        g = (g * (a + 1) + (int)((d >> 6) & 63) * (31 - a)) >> 5;
        b = (b * (a + 1) + (int)((d >> 12) & 63) * (31 - a)) >> 5;
        if (da > a) a = da;
    }
    ras->below[p] = pack(r, g, b, a);
    if (attr & 0x800) ras->belowDepth[p] = z;
    ras->belowTransId[p] = (u8)c->id;
    ras->belowFlags[p] |= F_TRANS;
    if (!(attr & 0x8000)) ras->belowFlags[p] &= ~F_FOG;
}

// The rest (alpha test, blending, buffers), for a pixel that passed, with its colour. The polygon's
// constants as values (c only for the rare paths); dbg: the debug maps may be on.
static HDS_INLINE void px_write(const Ctx *c, HdsGxRaster *ras, int p, s32 z, u32 col, int edge, int cov, int layer, u32 attr,
                                u16 disp, int alphaRef, int mode, int id, int dbg)
{
    int r = (int)(col & 63), g = (int)((col >> 8) & 63), b = (int)((col >> 16) & 63), a = (int)(col >> 24);
    if (a == 0) return;
    if ((disp & 4) && a <= alphaRef) return;
    if (layer == 2)
    {
        // under an anti-aliased edge (pixel_test): an opaque texel replaces that layer, a translucent one is
        // blended into it
        if (a == 31)
        {
            ras->below[p] = pack(r, g, b, 31);
            ras->belowDepth[p] = z;
            ras->belowFlags[p] = (u8)((attr & 0x8000) ? F_FOG : 0);
        }
        else
            below_translucent(c, p, z, r, g, b, a);
        return;
    }
    if (a == 31)
    {
        if (cov < 31)
        {
            // anti-aliasing: keep what the edge covers (with its translucent ID and fog flag)
            ras->below[p] = ras->color[p];
            ras->belowDepth[p] = ras->depth[p];
            ras->belowFlags[p] = (u8)(ras->flags[p] & (F_TRANS | F_FOG));
            ras->belowTransId[p] = ras->transId[p];
        }
        ras->cov[p] = (u8)cov;
        ras->color[p] = pack(r, g, b, 31);
        ras->depth[p] = z;
        ras->opaqueId[p] = (u8)id;
        ras->flags[p] = (u8)(((attr & 0x8000) ? F_FOG : 0) | (edge ? F_EDGE : 0));
        if (dbg && hds_gx_dbg_polymap) hds_gx_dbg_polymap[p] = (u16)(c->p - c->in->polys);
        if (dbg && hds_gx_dbg_shade)
        {
            hds_gx_dbg_shade[p * 3 + 0] = s_dbgShade[0];
            hds_gx_dbg_shade[p * 3 + 1] = s_dbgShade[1];
            hds_gx_dbg_shade[p * 3 + 2] = s_dbgShade[2];
        }
        return;
    }
    // a translucent pixel on an anti-aliased edge is blended into the layer under it too (melonDS 1.1); not
    // shadows (they never reach that layer here)
    if ((disp & 0x10) && ras->cov[p] < 31 && mode != 3) below_translucent(c, p, z, r, g, b, a);
    if ((ras->flags[p] & F_TRANS) && ras->transId[p] == id) return;
    {
        u32 d = ras->color[p];
        int da = (int)((d >> 18) & 31);
        if ((disp & 8) && da)
        {
            r = (r * (a + 1) + (int)(d & 63) * (31 - a)) >> 5;
            g = (g * (a + 1) + (int)((d >> 6) & 63) * (31 - a)) >> 5;
            b = (b * (a + 1) + (int)((d >> 12) & 63) * (31 - a)) >> 5;
            if (da > a) a = da;
        }
        ras->color[p] = pack(r, g, b, a);
    }
    if (attr & 0x800) ras->depth[p] = z;
    ras->transId[p] = (u8)id;
    ras->flags[p] |= F_TRANS;
    if (dbg && hds_gx_dbg_polymap) hds_gx_dbg_polymap[p] = (u16)(0x8000 | (c->p - c->in->polys));
    if (!(attr & 0x8000)) ras->flags[p] &= ~F_FOG;
}

static HDS_INLINE void pixel_write(const Ctx *c, int p, s32 z, u32 col, int edge, int cov, int layer)
{
    px_write(c, c->ras, p, z, col, edge, cov, layer, c->p->attr, c->disp, c->in->regs.alphaRef, c->mode, c->id, 1);
}

static int is_translucent(const HdsGxPoly *p, u16 disp)
{
    int a = (int)((p->attr >> 16) & 31), fmt = (int)((p->tex >> 26) & 7);
    if (a > 0 && a < 31) return 1;
    return (disp & 1) && (fmt == 1 || fmt == 6);
}

// A polygon set up for scanline drawing: its vertices (W normalised), edges
// and context, and the lines it covers.
struct PolyLine
{
    PV v[HDS_GX_POLY_MAXV];
    int n, bot, tall;
    s32 ytop, ybot;
    s32 yend;           // lines ytop .. yend - 1 are drawn
    Edge L, R;
    Ctx c;
};

static void fast_setup(Ctx *c);

// Returns 0 when the polygon draws nothing.
static int poly_setup(PolyLine *pl, HdsGxRaster *ras, const HdsGxRenderIn *in, const HdsGxPoly *poly)
{
    PV *v = pl->v;
    int n = poly->nv, i, top = 0, bot = 0, cw;
    s32 maxw = 0;
    int wshift = 0;
    Ctx *c = &pl->c;
    pl->yend = pl->ytop = 0;
    if (n < 3) return 0;
    c->ras = ras;
    c->in = in;
    c->p = poly;
    c->disp = in->regs.disp3dcnt;
    c->alpha = (int)((poly->attr >> 16) & 31);
    c->wire = c->alpha == 0;
    if (c->wire) c->alpha = 31;
    c->mode = (int)((poly->attr >> 4) & 3);
    c->id = (int)((poly->attr >> 24) & 63);
    c->tex = poly->tex;
    c->pltt = poly->pltt;
    c->textured = (c->disp & 1) && ((poly->tex >> 26) & 7) != 0;
    c->texW = 8 << ((poly->tex >> 20) & 7);
    c->texH = 8 << ((poly->tex >> 23) & 7);
    c->wbuf = poly->wbuffer;
    c->fullEdges = c->wire || ((c->disp & 8) && is_translucent(poly, c->disp)) || (c->disp & 0x30);
    fast_setup(c);

    for (i = 0; i < n; i++)
    {
        const HdsGxVertex *s = &in->verts[poly->v[i]];
        v[i].x = s->sx;
        v[i].y = s->sy;
        v[i].z = s->depth;
        v[i].r = s->r;
        v[i].g = s->g;
        v[i].b = s->b;
        v[i].s = s->s;
        v[i].t = s->t;
        v[i].w = s->w;
        if (s->w > maxw) maxw = s->w;
        if (v[i].y < v[top].y) top = i;
        if (v[i].y > v[bot].y) bot = i;
    }
    // W values reduced to 16 bits per polygon (4-bit steps)
    while ((maxw >> wshift) > 0xFFFF) wshift += 4;
    if (wshift)
        for (i = 0; i < n; i++) v[i].w >>= wshift;
    else
    {
        int ls = 0;
        while (maxw && (maxw << (ls + 4)) <= 0xFFFF) ls += 4;
        for (i = 0; i < n; i++) v[i].w <<= ls;
    }
    pl->n = n;
    pl->bot = bot;
    pl->ytop = v[top].y;
    pl->ybot = v[bot].y;
    pl->tall = pl->ytop != pl->ybot;
    // the winding comes from the geometry engine: first three vertices in
    // clip coordinates, i.e. at sub-pixel precision (polyrastertest "second
    // vertex" tests); clipping keeps it
    cw = poly->cw;
    pl->L.dir = cw ? -1 : 1;
    pl->R.dir = -pl->L.dir;
    pl->L.cur = pl->R.cur = top;
    pl->L.next = (top + pl->L.dir + n) % n;
    pl->R.next = (top + pl->R.dir + n) % n;
    edge_calc(&pl->L, v, n, bot, pl->ytop);
    edge_calc(&pl->R, v, n, bot, pl->ytop);
    // lines: a tall polygon stops before its bottom vertex, a flat one draws
    // its only line (a flat one above the screen draws nothing)
    pl->yend = pl->tall ? pl->ybot : pl->ytop + 1;
    if (pl->yend > SH) pl->yend = SH;
    if (!pl->tall && pl->ytop < 0) pl->yend = pl->ytop;
    return pl->yend > pl->ytop;
}

// A polygon's span on one line: the edges' pixel ranges, which parts are
// drawn, the attributes at both ends and the interpolation across. Everything
// the line's pixels depend on: poly_line's pixel loop (span_pixels) and the
// GPU's span records (hds_gx_span_records) are both made from it.
struct Span
{
    const Slope *ls, *rs;
    s32 xls, xle, xrs, xre;
    int lleft, drawL, drawR, drawI;
    int flat;            // single-scanline polygon: every visited pixel drawn, as an edge
    s32 xstart, xlast;   // pixels visited: xstart .. xlast (none when xlast < xstart)
    Attr al, ar;
    Interp xi;
};

// Line y of a polygon; lines are given in increasing order from ytop (not
// necessarily every one: a later line moves the edges on as far as needed,
// with the same result as going through each line). L and R: the edges'
// state, poly_setup's at ytop at first (pl->L/R, or a thread's copy).
// Returns 0 when the line draws nothing (above the screen; the edges still move on).
static HDS_INLINE int poly_span(PolyLine *pl, Edge *L, Edge *R, s32 y, Span *sp)
{
    const PV *v = pl->v;
    const Ctx *c = &pl->c;
    int n = pl->n, bot = pl->bot, tall = pl->tall;
    const Slope *ls, *rs;
    s32 fxls, fxle, fxrs, fxre, xls, xle, xrs, xre;
    int lleft = 1, rleft = 0, rvert;
    if (tall)
    {
        if (L->cur != bot && y >= v[L->next].y) edge_calc(L, v, n, bot, y);
        if (R->cur != bot && y >= v[R->next].y) edge_calc(R, v, n, bot, y);
    }
    ls = &L->sl;
    rs = &R->sl;
    rvert = rs->dx == 0;
    fxls = slope_xstart(ls, y);
    fxle = ls->dx ? slope_xend(ls, y) : fxls;
    fxrs = slope_xstart(rs, y);
    fxre = rs->dx ? slope_xend(rs, y) : fxrs;
    if (ls->neg) { s32 t = fxls; fxls = fxle; fxle = t; }
    if (rs->neg) { s32 t = fxrs; fxrs = fxre; fxre = t; }
    xls = fxls >> FRAC;
    xle = fxle >> FRAC;
    xrs = fxrs >> FRAC;
    xre = fxre >> FRAC;
    if (!tall)
    {
        // single-scanline polygon: everything from the left of both edge
        // spans to the right of both is drawn (polyrastertest "horizontal
        // line polygons": the two edges from the top vertex, never the third)
        s32 a = xls < xrs ? xls : xrs, e = xle > xre ? xle : xre;
        edge_attr(ls, 1, v, y, c->wbuf, &sp->al, c->fastOpt & 64);
        edge_attr(rs, 0, v, y, c->wbuf, &sp->ar, c->fastOpt & 64);
        interp_setup(&sp->xi, a, e + 1, sp->al.w, sp->ar.w, 8);
        sp->ls = ls;
        sp->rs = rs;
        sp->xls = a;
        sp->xle = e;
        sp->xrs = e + 1;
        sp->xre = e;
        sp->lleft = 1;
        sp->drawL = sp->drawR = sp->drawI = 1;
        sp->flat = 1;
        sp->xstart = a < 0 ? 0 : a;
        sp->xlast = e < SW - 1 ? e : SW - 1;
        return 1;
    }
    if (xls > xrs || xle > xre)
    {
        // swapped edges: the spans break
        const Slope *ts = ls; ls = rs; rs = ts;
        lleft = 0;
        rleft = 1;
        {
            s32 t;
            t = xls; xls = xrs; xrs = t;
            t = xle; xle = xre; xre = t;
        }
        xls = xle;
        xre = xrs;
        if (xls > xrs)
        {
            s32 t = xls; xls = xrs; xrs = t;
            t = xle; xle = xre; xre = t;
        }
    }
    if (y < 0) return 0;
    edge_attr(ls, lleft, v, y, c->wbuf, &sp->al, c->fastOpt & 64);
    edge_attr(rs, rleft, v, y, c->wbuf, &sp->ar, c->fastOpt & 64);
    interp_setup(&sp->xi, xls, xre + (rs->dx != 0 ? 1 : 0), sp->al.w, sp->ar.w, 8);

    if (c->fullEdges || y == SH - 1 || same_slope(ls, rs))
        sp->drawL = sp->drawR = 1;   // also line polygons: both edges are the same segment
    else
    {
        sp->drawL = ls->neg || !ls->xmajor;
        // a vertical right edge is filled; after a swap the hardware checks the
        // original right edge (now left) and then fills a Y-major right edge
        sp->drawR = (!rs->neg && rs->xmajor) || (rvert && !rs->xmajor);
    }
    sp->drawI = !c->wire || y == pl->ytop || y == pl->ybot - 1;
    if (rvert)
    {
        // vertical right edges are drawn one pixel to the left; after a
        // swap the original right edge (now on the left) is the one moved
        if (lleft) { xrs--; xre--; }
        else { xls--; xle--; }
    }
    if (xrs < xle + 1) xrs = xle + 1;
    sp->ls = ls;
    sp->rs = rs;
    sp->xls = xls;
    sp->xle = xle;
    sp->xrs = xrs;
    sp->xre = xre;
    sp->lleft = lleft;
    sp->flat = 0;
    sp->xstart = xls < 0 ? 0 : xls;
    {
        s32 e = xre > xle ? xre : xle;
        sp->xlast = e < SW - 1 ? e : SW - 1;
    }
    return 1;
}

// The pixels of a span: px.test(p, z) (non-zero: the pixel goes on, as
// pixel_test) then px.write(p, z, r, g, b, s, t, edge, cov, layer) with the
// attributes interpolated there. The rasterizer's pixel loop (RasterPx) and
// the diagnostic walk (hds_gx_dbg_poly_pixels) are this same code.
template <class Px>
static HDS_INLINE void span_pixels(const Ctx *c, const Span *sp, const PolyLine *pl, s32 y, Px &px, s32 xfrom, s32 xto,
                                   int line)
{
    const Interp &xi = sp->xi;
    const Attr &al = sp->al, &ar = sp->ar;
    LinStep zl;
    s32 zq, zr;
    s32 x = xfrom, xlast = xto;
    int layer;
    u32 nTest = 0, nShade = 0;
    lin_setup(&zl, &xi, al.z, ar.z, x - xi.x0);
    zq = zl.q;
    zr = zl.r;
    if (sp->flat)
    {
        for (; x <= xlast; x++)
        {
            s32 z = zl.neg ? zl.a0 - zq : zl.a0 + zq, xr = x - xi.x0, f = 0;
            int p = y * SW + x;
            zq += zl.dq;
            zr += zl.dr;
            if (zr >= zl.xmax) { zr -= zl.xmax; zq++; }
            if (c->wbuf)
            {
                f = span_f(&xi, xr);
                z = attr_v(&xi, xr, f, al.z, ar.z);
            }
            nTest++;
            layer = px.test(p, z);
            if (!layer) continue;
            nShade++;
            if (!c->wbuf) f = span_f(&xi, xr);
            px.write(p, z, attr_v(&xi, xr, f, al.r, ar.r), attr_v(&xi, xr, f, al.g, ar.g), attr_v(&xi, xr, f, al.b, ar.b),
                     attr_v(&xi, xr, f, al.s, ar.s), attr_v(&xi, xr, f, al.t, ar.t), 1, 31, layer);
        }
    }
    else
    {
        const Slope *ls = sp->ls, *rs = sp->rs;
        s32 xls = sp->xls, xle = sp->xle, xrs = sp->xrs, xre = sp->xre;
        int drawL = sp->drawL, drawR = sp->drawR, drawI = sp->drawI, lleft = sp->lleft;
        s32 ytop = pl->ytop, ybot = pl->ybot;
        for (; x <= xlast; x++)
        {
            int edge, cov, in_l = x <= xle, in_r = x >= xrs, p;
            s32 z = zl.neg ? zl.a0 - zq : zl.a0 + zq, xr = x - xi.x0, f = 0;
            zq += zl.dq;
            zr += zl.dr;
            if (zr >= zl.xmax) { zr -= zl.xmax; zq++; }
            if (in_l) { if (!drawL) continue; }
            else if (in_r) { if (!drawR) continue; }
            else if (!drawI) continue;
            p = y * SW + x;
            if (c->wbuf)
            {
                f = span_f(&xi, xr);
                z = attr_v(&xi, xr, f, al.z, ar.z);
            }
            nTest++;
            layer = px.test(p, z);
            if (!layer) continue;
            nShade++;
            edge = in_l || in_r || y == ytop || y == ybot - 1;
            cov = 31;
            if ((c->disp & 0x10) && (in_l || in_r))
                cov = in_l ? aa_coverage(ls, 1, y, x, xls, xle) : aa_coverage(rs, 0, y, x, xrs, xre);
            if ((c->disp & 0x10) && cov == 31 && !lleft && ((in_l && ls->dx == 0) || (in_r && rs->dx == 0)))
                cov = 0;   // swapped polygons: vertical edges get the inverted (zero) coverage (polyrastertest)
            if (!c->wbuf) f = span_f(&xi, xr);
            px.write(p, z, attr_v(&xi, xr, f, al.r, ar.r), attr_v(&xi, xr, f, al.g, ar.g), attr_v(&xi, xr, f, al.b, ar.b),
                     attr_v(&xi, xr, f, al.s, ar.s), attr_v(&xi, xr, f, al.t, ar.t), edge, cov, layer);
        }
    }
    if (hds_gx_stats) { hds_gx_stats->polyLines += line; hds_gx_stats->tested += nTest; hds_gx_stats->shaded += nShade; }
}

// The rasterizer's pixels: depth / stencil test, then colour and buffers.
struct RasterPx
{
    const Ctx *c;
    HDS_INLINE int test(int p, s32 z) { return pixel_test(c, p, z); }
    HDS_INLINE void write(int p, s32 z, s32 r, s32 g, s32 b, s32 s, s32 t, int edge, int cov, int layer)
    {
        pixel_write(c, p, z, shade(c, r, g, b, s, t), edge, cov, layer);
    }
};

// ---------------------------------------------------------------------------
// The specialised inside-span loop (same results as span_pixels; hds_gx_raster_fast, default on).
//
// span_pixels pays per pixel for what is constant per polygon or per span: which span part the pixel is in,
// the depth test kind, W-buffering, the texture format, wrap / flip, the slot lookup of every texture and
// palette read, and attr_v's cases. span_fast draws the span's edge parts with span_pixels and its inside
// part with span_inside<WBUF, FMT>: perspective factor without multiplications (numerator and denominator
// stepped), attributes a0 + (d * f >> 8) (equal to attr_v's two cases: a1 + (a0 - a1)(256 - f) >> 8 =
// a0 + floor((a1 - a0) f / 256)), wrap / flip with masks, direct texture and palette pointers, modulation
// from tables. Xenon (in-order) pays for instructions and mispredicted branches, not memory here
// (CLAUDE.md, rasterizer cost study).

//
// hds_gx_raster_fast (same results for every value; A/B checks): bit 0 the inside loops, bit 1 the spans' edge
// parts and spans without an inside part (span_fast_parts), bit 2 the layer under an edge shaded with the fast
// texture path, bit 3 the translucent write's blend as one multiplication, bit 4 the fog pass without
// divisions (fog_line_fast), bit 5 shadow polygons' spans (span_shadow), bit 6 an edge's attributes from three
// multiplications (edge_attr), bit 7 the opaque pixels of edge parts written in line (edge_cov_push).
int hds_gx_raster_fast = HDS_GX_RASTER_FAST_ALL;

static u8 s_mod6[64 * 64];   // ((t + 1) * (v + 1) - 1) >> 6
static u8 s_mod5[32 * 32];   // ((t + 1) * (v + 1) - 1) >> 5
// (A shift by a register amount is microcoded on Xenon: tables instead)
static u8 s_idx2[256 * 4];     // [b * 4 + k] = (b >> 2k) & 3: texel k of a 2-bit texture byte
static u32 s_shl[11][1024];    // [n][v] = v << n

struct ModTables
{
    ModTables()
    {
        int a, b;
        for (a = 0; a < 64; a++)
            for (b = 0; b < 64; b++) s_mod6[a * 64 + b] = (u8)(((a + 1) * (b + 1) - 1) >> 6);
        for (a = 0; a < 32; a++)
            for (b = 0; b < 32; b++) s_mod5[a * 32 + b] = (u8)(((a + 1) * (b + 1) - 1) >> 5);
        for (a = 0; a < 256; a++)
            for (b = 0; b < 4; b++) s_idx2[a * 4 + b] = (u8)((a >> (2 * b)) & 3);
        for (a = 0; a < 11; a++)
            for (b = 0; b < 1024; b++) s_shl[a][b] = (u32)b << a;
    }
};
static ModTables s_modTables;

static int log2i(int v) { int n = 0; while ((1 << n) < v) n++; return n; }

// The direct pointer to bytes [addr, addr + n) of a texture memory map (slot size 1 << sh), or 0 when they do
// not lie in one mapped slot below lim.
static const u8 *fast_ptr(const u8 *const *map, u32 addr, u32 n, int sh, u32 lim)
{
    if (addr + n > lim || (addr >> sh) != ((addr + n - 1) >> sh) || !map[addr >> sh]) return 0;
    return map[addr >> sh] + (addr & ((1u << sh) - 1));
}

static void fast_setup(Ctx *c)
{
    u32 tp = c->tex, base = (tp & 0xFFFF) << 3, texels;
    int fmt = c->textured ? (int)((tp >> 26) & 7) : 0;
    static const u8 bpp[8] = { 0, 8, 2, 4, 8, 2, 8, 16 };
    c->fastFmt = -1;
    c->fastOpt = hds_gx_raster_fast;
    if (c->mode == 3) return;
    c->tlw = log2i(c->texW);
    c->tlh = log2i(c->texH);
    c->sMask = c->texW - 1;
    c->tMask = c->texH - 1;
    c->sRep = (int)((tp >> 16) & 1);
    c->tRep = (int)((tp >> 17) & 1);
    c->sFlip = ((tp >> 18) & 1) ? c->sMask : 0;
    c->tFlip = ((tp >> 19) & 1) ? c->tMask : 0;
    c->sBit = c->texW;
    c->tBit = c->texH;
    c->trow = s_shl[fmt == 5 ? c->tlw - 2 : c->tlw];
    c->c0t = (int)((tp >> 29) & 1);
    c->timg = c->tpal = c->tidx = 0;
    texels = (u32)c->texW * (u32)c->texH;
    if (fmt == 5)
    {
        // block words and their index words (tx_4x4's addresses) as direct pointers; colours through tx_pal16
        u32 slot = (base >> 17) & 3;
        c->timg = fast_ptr(c->in->texImage, base, texels / 4, 17, 0x80000);
        if (!c->timg) return;
        c->tidx = fast_ptr(c->in->texImage, 0x20000 + ((base & 0x1FFFF) >> 1) + (slot == 2 ? 0x10000 : 0),
                           texels / 8, 17, 0x80000);
        if (!c->tidx) return;
    }
    else if (fmt)
    {
        c->timg = fast_ptr(c->in->texImage, base, texels * bpp[fmt] / 8, 17, 0x80000);
        if (!c->timg) return;
        if (fmt != 7)
        {
            static const u16 palBytes[8] = { 0, 64, 8, 32, 512, 0, 16, 0 };
            u32 pb = fmt == 2 ? c->pltt * 8 : c->pltt * 16;
            c->tpal = fast_ptr(c->in->texPal, pb, palBytes[fmt], 14, 0x18000);
            if (!c->tpal) return;
        }
    }
    c->fastFmt = fmt;
}

static HDS_INLINE u32 fast_pal(const u8 *pal, u32 idx) { return hds_load_le16(pal + idx * 2); }

// BGR555 to R | G << 8 | B << 16 at 6 bits (c ? 2c + 1 : 0 per component) with alpha a, without branches
static HDS_INLINE u32 fast_rgb(u32 c, u32 a)
{
    u32 x = (c & 0x1F) | ((c & 0x3E0) << 3) | ((c & 0x7C00) << 6);
    return (x << 1) | (((x + 0x1F1F1F) >> 5) & 0x010101) | (a << 24);
}

static HDS_INLINE s32 fast_wrap(s32 c, s32 bit, s32 mask, s32 flip, int rep)
{
    // repeat: the coordinate's bit above the mask says "mirrored" (flip is 0 without mirroring)
    if (rep) return (c & mask) ^ (((s32)(0 - (c & bit)) >> 31) & flip);
    return c < 0 ? 0 : c > mask ? mask : c;
}

// The colours of the last 4x4 block read in a span (tx_4x4's results; ~0 = not decoded yet)
struct Tx4Cache
{
    u32 blk, pbase, mode;
    u32 col[4];
};

static HDS_INLINE void tx4_reset(Tx4Cache *k) { k->blk = 0xFFFFFFFFu; }

// (pbase / mode as values: read back from k right after tx4_texel stored them would be load-hit-stores)
static u32 tx4_colour(const Ctx *c, Tx4Cache *k, u32 tx, u32 pbase, u32 mode)
{
    const HdsGxRenderIn *in = c->in;
    u32 col;
    if (tx < 2) col = tx_rgb(tx_pal16(in, pbase + tx * 2), 31);
    else if (tx == 2)
    {
        if (mode == 1) col = tx_rgb(tx_mix(tx_pal16(in, pbase), tx_pal16(in, pbase + 2), 4, 4), 31);
        else if (mode == 3) col = tx_rgb(tx_mix(tx_pal16(in, pbase), tx_pal16(in, pbase + 2), 5, 3), 31);
        else col = tx_rgb(tx_pal16(in, pbase + 4), 31);
    }
    else
    {
        if (mode == 2) col = tx_rgb(tx_pal16(in, pbase + 6), 31);
        else if (mode == 3) col = tx_rgb(tx_mix(tx_pal16(in, pbase), tx_pal16(in, pbase + 2), 3, 5), 31);
        else col = tx_rgb(0, 0);
    }
    k->col[tx] = col;
    return col;
}

static HDS_INLINE u32 tx4_texel(const Ctx *c, Tx4Cache *k, int ss, int tt)
{
    u32 blk = c->trow[(u32)tt >> 2] + ((u32)ss >> 2), col;
    // (the block's row tt & 3 is its byte tt & 3: the word is little-endian)
    u32 tx = s_idx2[((u32)c->timg[blk * 4 + ((u32)tt & 3)] << 2) | ((u32)ss & 3)];
    if (blk != k->blk)
    {
        u32 pi = hds_load_le16(c->tidx + blk * 2), pbase = c->pltt * 16 + (pi & 0x3FFF) * 4, mode = pi >> 14;
        k->blk = blk;
        k->pbase = pbase;
        k->mode = mode;
        k->col[0] = k->col[1] = k->col[2] = k->col[3] = 0xFFFFFFFFu;
        return tx4_colour(c, k, tx, pbase, mode);
    }
    col = k->col[tx];
    return col != 0xFFFFFFFFu ? col : tx4_colour(c, k, tx, k->pbase, k->mode);
}

template <int FMT>
static HDS_INLINE u32 fast_texel(const Ctx *c, Tx4Cache *k, s32 s, s32 t)
{
    int ss = (int)fast_wrap(s >> 4, c->sBit, c->sMask, c->sFlip, c->sRep);
    int tt = (int)fast_wrap(t >> 4, c->tBit, c->tMask, c->tFlip, c->tRep);
    u32 texel, b, idx, sel;
    if (FMT == 5) return tx4_texel(c, k, ss, tt);
    texel = c->trow[tt] + (u32)ss;
    switch (FMT)
    {
    case 1:
        b = c->timg[texel];
        return fast_rgb(fast_pal(c->tpal, b & 31), (b >> 5) * 4 + (b >> 6));
    case 2:
        b = c->timg[texel >> 2];
        idx = s_idx2[(b << 2) | (texel & 3)];
        return fast_rgb(fast_pal(c->tpal, idx), idx == 0 && c->c0t ? 0 : 31);
    case 3:
        b = c->timg[texel >> 1];
        sel = 0u - (texel & 1);
        idx = (((b >> 4) & sel) | (b & ~sel)) & 15;
        return fast_rgb(fast_pal(c->tpal, idx), idx == 0 && c->c0t ? 0 : 31);
    case 4:
        idx = c->timg[texel];
        return fast_rgb(fast_pal(c->tpal, idx), idx == 0 && c->c0t ? 0 : 31);
    case 6:
        b = c->timg[texel];
        return fast_rgb(fast_pal(c->tpal, b & 7), b >> 3);
    case 7:
        b = hds_load_le16(c->timg + texel * 2);
        return fast_rgb(b, (b & 0x8000) ? 31 : 0);
    default:
        return rgba(63, 63, 63, 31);
    }
}

// shade_v's colour combination with the texel fetched (modulation from the tables), in the colour buffer's
// format (pack)
template <int FMT>
static HDS_INLINE u32 fast_shade(const Ctx *c, Tx4Cache *k, int mode, int va, s32 r9, s32 g9, s32 b9, s32 s, s32 t)
{
    int vr = r9 >> 3, vg = g9 >> 3, vb = b9 >> 3;
    int r = vr, g = vg, b = vb, a = va;
    int txr = 63, txg = 63, txb = 63, txa = 31;
    if (FMT)
    {
        u32 tx = fast_texel<FMT>(c, k, s, t);
        txr = (int)(tx & 63);
        txg = (int)((tx >> 8) & 63);
        txb = (int)((tx >> 16) & 63);
        txa = (int)(tx >> 24);
    }
    if (mode == 0)
    {
        if (FMT)
        {
            r = s_mod6[txr * 64 + vr];
            g = s_mod6[txg * 64 + vg];
            b = s_mod6[txb * 64 + vb];
            a = s_mod5[txa * 32 + va];
        }
    }
    else if (mode == 1)
    {
        if (FMT)
        {
            if (txa == 0) { r = vr; g = vg; b = vb; }
            else if (txa == 31) { r = txr; g = txg; b = txb; }
            else
            {
                r = (txr * txa + vr * (31 - txa)) >> 5;
                g = (txg * txa + vg * (31 - txa)) >> 5;
                b = (txb * txa + vb * (31 - txa)) >> 5;
            }
        }
    }
    else
    {
        u32 tc = c->in->regs.toon[vr >> 1];
        int sr = c5to6((int)(tc & 31)), sg = c5to6((int)((tc >> 5) & 31)), sb = c5to6((int)((tc >> 10) & 31));
        if (c->disp & 2)
        {
            r = g = b = vr;
            if (FMT)
            {
                r = s_mod6[txr * 64 + vr];
                g = s_mod6[txg * 64 + vr];
                b = s_mod6[txb * 64 + vr];
                a = s_mod5[txa * 32 + va];
            }
            r += sr; g += sg; b += sb;
            if (r > 63) r = 63;
            if (g > 63) g = 63;
            if (b > 63) b = 63;
        }
        else if (FMT)
        {
            r = s_mod6[txr * 64 + sr];
            g = s_mod6[txg * 64 + sg];
            b = s_mod6[txb * 64 + sb];
            a = s_mod5[txa * 32 + va];
        }
        else { r = sr; g = sg; b = sb; }
    }
    return pack(r, g, b, a);
}

// fast_shade for a polygon's format taken at run time (edge parts, the layer under an edge: a few pixels a
// line), as shade's colour (rgba)
static HDS_NOINLINE u32 fast_shade_any(const Ctx *c, s32 r9, s32 g9, s32 b9, s32 s, s32 t)
{
    Tx4Cache k;
    const int mode = c->mode, va = c->alpha;
    u32 col;
    switch (c->fastFmt)
    {
    case 1: col = fast_shade<1>(c, &k, mode, va, r9, g9, b9, s, t); break;
    case 2: col = fast_shade<2>(c, &k, mode, va, r9, g9, b9, s, t); break;
    case 3: col = fast_shade<3>(c, &k, mode, va, r9, g9, b9, s, t); break;
    case 4: col = fast_shade<4>(c, &k, mode, va, r9, g9, b9, s, t); break;
    case 5: memset(&k, 0xFF, sizeof(k)); col = fast_shade<5>(c, &k, mode, va, r9, g9, b9, s, t); break;
    case 6: col = fast_shade<6>(c, &k, mode, va, r9, g9, b9, s, t); break;
    case 7: col = fast_shade<7>(c, &k, mode, va, r9, g9, b9, s, t); break;
    default: col = fast_shade<0>(c, &k, mode, va, r9, g9, b9, s, t); break;
    }
    return rgba((int)(col & 63), (int)((col >> 6) & 63), (int)((col >> 12) & 63), (int)(col >> 18));
}

// The rare paths of the fast loops, out of line (the loops keep their state in registers that way).
// The layer under an anti-aliased edge for a pixel of the inside part that failed the depth test (coverage
// below 31 there; no shadow polygon): px_test's second comparison first (most pixels stop there), then the
// colour; 1 when shaded
static HDS_INLINE int under_test(const Ctx *c, int p, s32 z)
{
    s32 dz = c->ras->belowDepth[p];
    if (c->p->attr & 0x4000) return (z - dz) >= -0x200 && (z - dz) <= 0x200;
    return z < dz;
}

static HDS_INLINE void under_write(const Ctx *c, int p, s32 z, s32 r9, s32 g9, s32 b9, s32 s, s32 t, int edge)
{
    u32 col = (c->fastOpt & 4) ? fast_shade_any(c, r9, g9, b9, s, t) : shade(c, r9, g9, b9, s, t);
    px_write(c, c->ras, p, z, col, edge, 31, 2, c->p->attr, c->disp, c->in->regs.alphaRef, c->mode, c->id, 0);
}

static HDS_NOINLINE int fast_under(const Ctx *c, int p, s32 z, s32 r9, s32 g9, s32 b9, s32 s, s32 t, int edge)
{
    if (!under_test(c, p, z)) return 0;
    under_write(c, p, z, r9, g9, b9, s, t, edge);
    return 1;
}

// The same from a perspective span's factor
static HDS_NOINLINE int fast_under_f(const Ctx *c, const Span *sp, int p, s32 z, s32 f, int edge)
{
    const Attr *al = &sp->al, *ar = &sp->ar;
    if (!under_test(c, p, z)) return 0;
    under_write(c, p, z, al->r + (((ar->r - al->r) * f) >> 8), al->g + (((ar->g - al->g) * f) >> 8),
                al->b + (((ar->b - al->b) * f) >> 8), al->s + (((ar->s - al->s) * f) >> 8),
                al->t + (((ar->t - al->t) * f) >> 8), edge);
    return 1;
}

// Packed colour components (6 bits at 0, 6, 12; with a4, 5 more at 18) spread to 16-bit lanes and back
static HDS_INLINE u64 lanes3(u32 c) { return (u64)(c & 0x3F) | ((u64)(c & 0xFC0) << 10) | ((u64)(c & 0x3F000) << 20); }
static HDS_INLINE u64 lanes4(u32 c) { return lanes3(c) | ((u64)(c & 0x7C0000) << 30); }

// The translucent blend (c * (a + 1) + d * (31 - a)) >> 5 of the three components of two packed colours in
// one multiplication (Xenon's multiplier is slow and not pipelined): per lane
// (c + 64 - d) * (a + 1) + d * 32 - 64 * (a + 1), every term non-negative and below 2^16
static HDS_INLINE u32 blend_pack(u32 c, u32 d, int a)
{
    u64 e = (u64)(u32)(a + 1), k = e << 6;
    u64 t = (lanes3(c) + 0x0000004000400040ull - lanes3(d)) * e + (lanes3(d) << 5) - (k | (k << 16) | (k << 32));
    return (u32)((t >> 5) & 0x3F) | (u32)((t >> 15) & 0xFC0) | (u32)((t >> 25) & 0x3F000);
}

u32 hds_gx_dbg_blend_pack(u32 c, u32 d, int a) { return blend_pack(c, d, a); }

// An edge part's anti-aliasing coverage for a write of the fast loops: one value, or (covc < 0) aa_coverage's
// ramp along an X-major edge's span
struct EdgePart
{
    const Slope *es;
    int left, covc;
    s32 exs, exe, y;
};

static HDS_INLINE void edge_part(EdgePart *ep, const Ctx *c, const Span *sp, s32 y, int left)
{
    const Slope *es = left ? sp->ls : sp->rs;
    ep->es = es;
    ep->left = left;
    ep->y = y;
    ep->exs = left ? sp->xls : sp->xrs;
    ep->exe = left ? sp->xle : sp->xre;
    ep->covc = 31;
    if (c->disp & 0x10)
    {
        if (es->xmajor && !es->diag && es->dx != 0 && es->y1 != es->y0) ep->covc = -1;
        else
        {
            ep->covc = aa_coverage(es, left, y, 0, ep->exs, ep->exe);
            if (ep->covc == 31 && !sp->lleft && es->dx == 0) ep->covc = 0;   // swapped polygons' vertical edges
        }
    }
}

// A run of a span's pixels for the fast loops: xa .. xb, all drawn: an edge part (ep, edge 1) or the inside part
struct SpanSeg
{
    s32 xa, xb;
    int edge;
    const EdgePart *ep;
};

// A pixel of a fast loop that passed and is not written in line: a colour (pack) that is not opaque, an
// alpha test that may reject it, an edge part's pixel with a coverage below 31. px_write's translucent case
// (the same for every part of the span) on the packed colour; the rest through px_write.
static HDS_NOINLINE void fast_write_slow(const Ctx *c, int p, s32 z, u32 col, int edge, const EdgePart *ep)
{
    HdsGxRaster *ras = c->ras;
    const u32 attr = c->p->attr;
    const u16 disp = c->disp;
    const int id = c->id;
    int a = (int)(col >> 18);
    if (a == 31 || !(c->fastOpt & 8))
    {
        int cov = 31;
        if (ep) cov = ep->covc >= 0 ? ep->covc : aa_coverage(ep->es, ep->left, ep->y, p - ep->y * SW, ep->exs, ep->exe);
        px_write(c, ras, p, z, rgba((int)(col & 63), (int)((col >> 6) & 63), (int)((col >> 12) & 63), a),
                 edge, cov, 1, attr, disp, c->in->regs.alphaRef, c->mode, id, 0);
        return;
    }
    if ((disp & 4) && a <= c->in->regs.alphaRef) return;
    if ((disp & 0x10) && ras->cov[p] < 31)
        below_translucent(c, p, z, (int)(col & 63), (int)((col >> 6) & 63), (int)((col >> 12) & 63), a);
    {
        u32 fl = ras->flags[p], d;
        int da;
        if ((fl & F_TRANS) && ras->transId[p] == id) return;
        d = ras->color[p];
        da = (int)((d >> 18) & 31);
        col &= 0x3FFFF;
        if ((disp & 8) && da)
        {
            col = blend_pack(col, d, a);
            if (da > a) a = da;
        }
        ras->color[p] = col | ((u32)a << 18);
        if (attr & 0x800) ras->depth[p] = z;
        ras->transId[p] = (u8)id;
        fl |= F_TRANS;
        if (!(attr & 0x8000)) fl &= ~(u32)F_FOG;
        ras->flags[p] = (u8)fl;
    }
}

// An opaque pixel on an edge part whose coverage is not always 31 (px_write's first lines): the coverage,
// and what the edge covers kept as the layer under it. A leaf (no register saved): the call from the fast
// loops costs little, where fast_write_slow's saved and reloaded twelve registers for every edge pixel.
static HDS_NOINLINE u32 edge_cov_push(HdsGxRaster *ras, int p, const EdgePart *ep)
{
    int cov = ep->covc;
    if (cov < 0) cov = aa_ramp(ep->left, p - ep->y * SW, ep->exs, ep->exe);
    if (cov < 31)
    {
        ras->below[p] = ras->color[p];
        ras->belowDepth[p] = ras->depth[p];
        ras->belowFlags[p] = (u8)(ras->flags[p] & (F_TRANS | F_FOG));
        ras->belowTransId[p] = ras->transId[p];
    }
    return (u32)cov;
}

// px_write for a pixel that passed (layer 1): the opaque case in line.
// opaqueIn: the alpha test lets alpha 31 through, and the segment's coverage is 31 or epPush is set (an edge
// part whose opaque pixels take their coverage from edge_cov_push); oflags: the flags an opaque pixel gets
#define FAST_WRITE(col_) do { \
        u32 fwc_ = (col_); \
        if ((fwc_ >> 18) == 31 && opaqueIn) \
        { \
            ras->cov[p] = epPush ? (u8)edge_cov_push(ras, p, epPush) : (u8)31; \
            ras->color[p] = fwc_; \
            ras->depth[p] = z; \
            ras->opaqueId[p] = (u8)id; \
            ras->flags[p] = oflags; \
        } \
        else if (fwc_ >> 18) fast_write_slow(c, p, z, fwc_, edge, ep); \
    } while (0)

// A linear span's attribute n stepped along x: v = a0 + trunc((a1 - a0) * xr / xmax) (C division: the same
// magnitude for both signs), in one 64-bit accumulator: the high word is v (or ~v when the attribute decreases:
// it then grows with the magnitude too), the low word the division's remainder r as r - xmax (mod 2^32). Adding
// the step (quotient in the high word, remainder in the low word) carries into the high word exactly when
// r reaches xmax; the low word then holds the new r (bit 31 clear, xmax <= 2^31) and takes - xmax again.
// No branch, one register of state (on Xenon the scalar version's temporaries went to the stack).
#define LIN_DECL(n) u64 n##A = 0, n##D = 0; s32 n##nm = 0
#define LIN_SETUP(n, a0_, a1_, xr_, xmax_) do { \
        s64 d_ = (s64)(a1_) - (a0_), n_; \
        s32 v_; \
        int neg_ = d_ < 0; \
        if (neg_) d_ = -d_; \
        n_ = d_ * (s64)(xr_); \
        n##nm = neg_ ? -1 : 0; \
        v_ = neg_ ? (a0_) - (s32)(n_ / (xmax_)) : (a0_) + (s32)(n_ / (xmax_)); \
        n##A = ((u64)(u32)(v_ ^ n##nm) << 32) | (u32)((u32)(n_ % (xmax_)) - (u32)(xmax_)); \
        n##D = ((u64)(u32)(d_ / (xmax_)) << 32) | (u32)(d_ % (xmax_)); \
    } while (0)
#define LIN_VALUE(n) ((s32)(u32)(n##A >> 32) ^ n##nm)
#define LIN_STEP(n, bias_) do { \
        n##A += n##D; \
        n##A += (bias_) & (((n##A >> 31) & 1) - 1); \
    } while (0)

// The segments seg[0 .. nseg - 1] (increasing x) of a linear span (both ends at the same W: attr_v's linear
// case); see span_inside.
template <int FMT>
static void span_inside_lin(const Ctx *c, const Span *sp, s32 y, const SpanSeg *seg, int nseg, u32 *nShadeOut)
{
    HdsGxRaster *ras = c->ras;
    // (the span's attributes as scalars: copies of the two structures were stored and read back at once, a
    // chain of load-hit-stores for every polygon line on Xenon)
    const s32 alz = sp->al.z, alr = sp->al.r, alg = sp->al.g, alb = sp->al.b, als = sp->al.s, alt = sp->al.t;
    const s32 arz = sp->ar.z, arr = sp->ar.r, arg = sp->ar.g, arb = sp->ar.b, ars = sp->ar.s, art = sp->ar.t;
    const s32 x0 = sp->xi.x0, xmax = sp->xi.xmax;
    const int cvar = ((arr - alr) | (arg - alg) | (arb - alb)) != 0;
    const u32 attr = c->p->attr;
    const int aa = (c->disp & 0x10) != 0, mode = c->mode, va = c->alpha, id = c->id;
    // the depth test as one unsigned comparison of z - depth + zbias: "equal" (within 200h) or "less" (the
    // difference negative: depths are 24-bit values)
    const u32 zbias = (attr & 0x4000) ? 0x200u : 0x80000000u, zlim = (attr & 0x4000) ? 0x400u : 0x7FFFFFFFu;
    const int opaqueOk = !((c->disp & 4) && c->in->regs.alphaRef >= 31);
    const u32 fogFlag = (attr & 0x8000) ? F_FOG : 0;
    const int pBase = y * SW + x0;
    const u64 bias = (u32)(0u - (u32)xmax);   // - xmax in the accumulators' low word
    LIN_DECL(z);
    LIN_DECL(s);
    LIN_DECL(t);
    Tx4Cache tx4;
    u32 nShade = 0;
    int k, pNext = -1;
    tx4_reset(&tx4);
    for (k = 0; k < nseg; k++)
    {
        const EdgePart *const ep = seg[k].ep;
        const int edge = seg[k].edge, pEnd = y * SW + seg[k].xb;
        const EdgePart *const epPush = (ep && ep->covc != 31 && (c->fastOpt & 128)) ? ep : 0;
        const int opaqueIn = opaqueOk && (!ep || ep->covc == 31 || epPush);
        const u8 oflags = (u8)(fogFlag | (edge ? F_EDGE : 0));
        int p = y * SW + seg[k].xa;
        if (p != pNext)
        {
            // (a segment right after the previous one goes on from its accumulators)
            LIN_SETUP(z, alz, arz, seg[k].xa - x0, xmax);
            LIN_SETUP(s, als, ars, seg[k].xa - x0, xmax);
            LIN_SETUP(t, alt, art, seg[k].xa - x0, xmax);
        }
        for (; p <= pEnd; p++)
        {
            s32 z = LIN_VALUE(z), s = LIN_VALUE(s), t = LIN_VALUE(t), dzb, r9 = alr, g9 = alg, b9 = alb;
            int pass;
            LIN_STEP(z, bias);
            LIN_STEP(s, bias);
            LIN_STEP(t, bias);
            dzb = ras->depth[p];
            pass = (u32)(z - dzb + zbias) <= zlim;
            if (!pass && (!aa || ras->cov[p] >= 31)) continue;
            if (cvar)
            {
                s32 xr = p - pBase;
                r9 = attr_v_v(xmax, 1, 8, xr, 0, alr, arr);
                g9 = attr_v_v(xmax, 1, 8, xr, 0, alg, arg);
                b9 = attr_v_v(xmax, 1, 8, xr, 0, alb, arb);
            }
            if (!pass)
            {
                nShade += (u32)fast_under(c, p, z, r9, g9, b9, s, t, edge);
                continue;
            }
            nShade++;
            FAST_WRITE(fast_shade<FMT>(c, &tx4, mode, va, r9, g9, b9, s, t));
        }
        pNext = p;
    }
    *nShadeOut += nShade;
}

// The segments seg[0 .. nseg - 1] (increasing x) of a span: its inside part (all drawn, coverage 31) and / or
// its edge parts (edge flag, the edge's coverage: their opaque writes go through fast_write_slow unless the
// coverage is 31). Preconditions (span_fast_parts): a perspective span (not linear) at most 256 wide, every
// segment with xa - x0 >= 0 and xb - x0 <= xmax, colour / texture coordinate differences below 2^22, no shadow
// polygon.
// The pixel loop's state is p, the factor's numerator and denominator (stepped) and, without W-buffering,
// the linear depth: few enough for registers (on the stack, each pixel paid load-hit-stores on Xenon).
template <int WBUF, int FMT>
static void span_inside(const Ctx *c, const Span *sp, s32 y, const SpanSeg *seg, int nseg, u32 *nShadeOut)
{
    HdsGxRaster *ras = c->ras;
    // (the span's attributes as scalars: copies of the two structures were stored and read back at once, a
    // chain of load-hit-stores for every polygon line on Xenon)
    const s32 alz = sp->al.z, alr = sp->al.r, alg = sp->al.g, alb = sp->al.b, als = sp->al.s, alt = sp->al.t;
    const s32 arz = sp->ar.z;
    const s32 x0 = sp->xi.x0, xmax = sp->xi.xmax;
    const u32 w0 = (u32)sp->xi.w0, w1 = (u32)sp->xi.w1, dden = w0 - w1;
    u32 num = 0, den = 0;
    const s32 dr = sp->ar.r - alr, dg = sp->ar.g - alg, db = sp->ar.b - alb, ds = sp->ar.s - als, dt = sp->ar.t - alt;
    const s64 dz = (s64)arz - alz;
    const int cvar = (dr | dg | db) != 0;
    // d * f for several attributes from one 64-bit multiplication (Xenon's multiplier is not pipelined): each
    // difference offset to be non-negative in its own field, the offset times f taken off after.
    // Colours: 21-bit fields when every difference is in [-1024, 1024) (else three multiplications);
    // s / t: 32-bit fields (span_fast's fits22 bound: (d + 2^22) * 256 < 2^31)
    const int cpack = (u32)(dr + 1024) < 2048u && (u32)(dg + 1024) < 2048u && (u32)(db + 1024) < 2048u;
    const u64 cmul = cpack ? ((u64)(u32)(dr + 1024) << 42) | ((u64)(u32)(dg + 1024) << 21) | (u32)(db + 1024) : 0;
    const u64 stmul = ((u64)(u32)(ds + 0x400000) << 32) | (u32)(dt + 0x400000);
    const u32 attr = c->p->attr;
    const int aa = (c->disp & 0x10) != 0, mode = c->mode, va = c->alpha, id = c->id;
    // the depth test as one unsigned comparison of z - depth + zbias: "equal" (within 200h) or "less" (the
    // difference negative: depths are 24-bit values)
    const u32 zbias = (attr & 0x4000) ? 0x200u : 0x80000000u, zlim = (attr & 0x4000) ? 0x400u : 0x7FFFFFFFu;
    const int opaqueOk = !((c->disp & 4) && c->in->regs.alphaRef >= 31);
    const u32 fogFlag = (attr & 0x8000) ? F_FOG : 0;
    Tx4Cache tx4;
    s32 zcur = 0, zstep = 0, zsg = 0, zr = 0, zdr = 0, zxmax = 1;
    u32 nShade = 0;
    int k, pNext = -1;
    tx4_reset(&tx4);
    for (k = 0; k < nseg; k++)
    {
        const EdgePart *const ep = seg[k].ep;
        const int edge = seg[k].edge, pEnd = y * SW + seg[k].xb;
        const EdgePart *const epPush = (ep && ep->covc != 31 && (c->fastOpt & 128)) ? ep : 0;
        const int opaqueIn = opaqueOk && (!ep || ep->covc == 31 || epPush);
        const u8 oflags = (u8)(fogFlag | (edge ? F_EDGE : 0));
        int p = y * SW + seg[k].xa;
        if (p != pNext)
        {
            // (a segment right after the previous one goes on from its state)
            const s32 xr0 = seg[k].xa - x0;
            num = (u32)xr0 * w0;
            den = num + (u32)(xmax - xr0) * w1;
            if (!WBUF)
            {
                // the linear depth as its value, signed step and remainder (lin_value / lin_next)
                LinStep zl;
                lin_setup(&zl, &sp->xi, alz, arz, xr0);
                zsg = zl.neg ? -1 : 1;
                zcur = zl.a0 + zsg * zl.q;
                zstep = zsg * zl.dq;
                zr = zl.r;
                zdr = zl.dr;
                zxmax = zl.xmax;
            }
        }
        for (; p <= pEnd; p++)
        {
            // (stepped first: when the compiler keeps them on the stack, the next pixel's loads come long after
            // these stores)
            const u32 n = num, d = den;
            s32 z, f = 0, dzb;
            int pass;
            num = n + w0;
            den = d + dden;
            if (WBUF)
            {
                f = d ? (s32)((n << 8) / d) : 0;
                z = alz + (s32)((dz * f) >> 8);
            }
            else
            {
                s32 m_;
                z = zcur;
                zcur += zstep;
                zr += zdr;
                m_ = (zxmax - 1 - zr) >> 31;
                zr -= zxmax & m_;
                zcur += zsg & m_;
            }
            dzb = ras->depth[p];
            pass = (u32)(z - dzb + zbias) <= zlim;
            if (!pass)
            {
                if (!aa || ras->cov[p] >= 31) continue;
                if (!WBUF) f = d ? (s32)((n << 8) / d) : 0;
                nShade += (u32)fast_under_f(c, sp, p, z, f, edge);
                continue;
            }
            if (!WBUF) f = d ? (s32)((n << 8) / d) : 0;
            nShade++;
            {
                s32 r9 = alr, g9 = alg, b9 = alb, s = 0, t = 0;
                if (cvar)
                {
                    if (cpack)
                    {
                        u64 m3 = cmul * (u32)f;
                        u32 off = (u32)f << 10;
                        r9 += (s32)((u32)(m3 >> 42) - off) >> 8;
                        g9 += (s32)(((u32)(m3 >> 21) & 0x1FFFFF) - off) >> 8;
                        b9 += (s32)(((u32)m3 & 0x1FFFFF) - off) >> 8;
                    }
                    else
                    {
                        r9 += (dr * f) >> 8;
                        g9 += (dg * f) >> 8;
                        b9 += (db * f) >> 8;
                    }
                }
                if (FMT)
                {
                    u64 m2 = stmul * (u32)f;
                    u32 off = (u32)f << 22;
                    s = als + ((s32)((u32)(m2 >> 32) - off) >> 8);
                    t = alt + ((s32)((u32)m2 - off) >> 8);
                }
                FAST_WRITE(fast_shade<FMT>(c, &tx4, mode, va, r9, g9, b9, s, t));
            }
        }
        pNext = p;
    }
    *nShadeOut += nShade;
}

typedef void (*SpanInsideFn)(const Ctx *, const Span *, s32, const SpanSeg *, int, u32 *);

static const SpanInsideFn s_spanInside[2][8] = {
    { span_inside<0, 0>, span_inside<0, 1>, span_inside<0, 2>, span_inside<0, 3>,
      span_inside<0, 4>, span_inside<0, 5>, span_inside<0, 6>, span_inside<0, 7> },
    { span_inside<1, 0>, span_inside<1, 1>, span_inside<1, 2>, span_inside<1, 3>,
      span_inside<1, 4>, span_inside<1, 5>, span_inside<1, 6>, span_inside<1, 7> },
};

static const SpanInsideFn s_spanInsideLin[8] = {
    span_inside_lin<0>, span_inside_lin<1>, span_inside_lin<2>, span_inside_lin<3>,
    span_inside_lin<4>, span_inside_lin<5>, span_inside_lin<6>, span_inside_lin<7>,
};

static HDS_INLINE int fits22(s32 d) { return (u32)(d + 0x400000) < 0x800000u; }

// span_pixels out of line for the dispatchers below: with the general loop inlined (three times) they were
// too big for the compiler to keep anything in registers on Xenon (every local stored and loaded back)
static HDS_NOINLINE void span_general(const Ctx *c, const Span *sp, const PolyLine *pl, s32 y, s32 xfrom, s32 xto, int line)
{
    RasterPx px;
    px.c = c;
    span_pixels(c, sp, pl, y, px, xfrom, xto, line);
}

// A span as its three parts, each visited pixel in exactly one (span_pixels's in_l / in_r; xrs > xle): the left
// edge part xs .. min(xle, xl), the inside part max(xle + 1, xs) .. min(xrs - 1, xl), the right edge part
// max(xrs, xs) .. xl. The drawn parts go to the fast loop as segments in one call (an edge pixel costs about
// what an inside pixel does; through span_pixels, three times that on Xenon); a part outside the
// interpolation's range (xr < 0 or > xmax: 64-bit factors) with span_pixels. 0 when the span as a whole does
// not meet the fast loops' conditions (the caller draws it with span_pixels).
static HDS_NOINLINE int span_fast_parts(const Ctx *c, const Span *sp, const PolyLine *pl, s32 y)
{
    const Interp *xi = &sp->xi;
    const s32 xs = sp->xstart, xl = sp->xlast, x0 = xi->x0, xmax = xi->xmax;
    const s32 lb = sp->xle < xl ? sp->xle : xl, ra = sp->xrs > xs ? sp->xrs : xs;
    const s32 ia = sp->xle + 1 > xs ? sp->xle + 1 : xs, ib = sp->xrs - 1 < xl ? sp->xrs - 1 : xl;
    SpanSeg seg[3];
    EdgePart epl, epr;
    int n = 0;
    u32 nShade = 0, nTest = 0;
    if (sp->flat || xmax <= 0 || xi->bits != 8) return 0;
    if (!xi->linear)
    {
        if (xmax > 256) return 0;
        if (!fits22(sp->ar.r - sp->al.r) || !fits22(sp->ar.g - sp->al.g) || !fits22(sp->ar.b - sp->al.b) ||
            !fits22(sp->ar.s - sp->al.s) || !fits22(sp->ar.t - sp->al.t))
            return 0;
    }
    if (xs <= lb && sp->drawL)
    {
        if (xs - x0 >= 0 && lb - x0 <= xmax)
        {
            edge_part(&epl, c, sp, y, 1);
            seg[n].xa = xs;
            seg[n].xb = lb;
            seg[n].edge = 1;
            seg[n].ep = &epl;
            n++;
            nTest += (u32)(lb - xs + 1);
        }
        else
            span_general(c, sp, pl, y, xs, lb, 0);
    }
    if (ia <= ib && sp->drawI)
    {
        if (ia - x0 >= 0 && ib - x0 <= xmax)
        {
            seg[n].xa = ia;
            seg[n].xb = ib;
            seg[n].edge = y == pl->ytop || y == pl->ybot - 1;
            seg[n].ep = 0;
            n++;
            nTest += (u32)(ib - ia + 1);
        }
        else
            span_general(c, sp, pl, y, ia, ib, 0);
    }
    if (ra <= xl && sp->drawR)
    {
        if (ra - x0 >= 0 && xl - x0 <= xmax)
        {
            edge_part(&epr, c, sp, y, 0);
            seg[n].xa = ra;
            seg[n].xb = xl;
            seg[n].edge = 1;
            seg[n].ep = &epr;
            n++;
            nTest += (u32)(xl - ra + 1);
        }
        else
            span_general(c, sp, pl, y, ra, xl, 0);
    }
    if (n)
    {
        if (xi->linear) s_spanInsideLin[c->fastFmt](c, sp, y, seg, n, &nShade);
        else s_spanInside[c->wbuf ? 1 : 0][c->fastFmt](c, sp, y, seg, n, &nShade);
    }
    if (hds_gx_stats)
    {
        hds_gx_stats->tested += nTest;
        hds_gx_stats->fastTested += nTest;
        hds_gx_stats->shaded += nShade;
        hds_gx_stats->polyLines++;
    }
    return 1;
}

// The same with span_pixels for the edge parts and only for spans with an inside part (hds_gx_raster_fast
// without bit 1).
static HDS_NOINLINE int span_fast(const Ctx *c, const Span *sp, const PolyLine *pl, s32 y)
{
    const Interp *xi = &sp->xi;
    s32 xs = sp->xstart, xl = sp->xlast, ia, ib;
    SpanSeg seg;
    u32 nShade = 0;
    if (sp->flat || !sp->drawI || xi->xmax <= 0 || xi->bits != 8) return 0;
    ia = sp->xle + 1 > xs ? sp->xle + 1 : xs;
    ib = sp->xrs - 1 < xl ? sp->xrs - 1 : xl;
    if (ib < ia) return 0;
    if (ia - xi->x0 < 0 || ib - xi->x0 > xi->xmax) return 0;
    if (!xi->linear)
    {
        if (xi->xmax > 256) return 0;
        if (!fits22(sp->ar.r - sp->al.r) || !fits22(sp->ar.g - sp->al.g) || !fits22(sp->ar.b - sp->al.b) ||
            !fits22(sp->ar.s - sp->al.s) || !fits22(sp->ar.t - sp->al.t))
            return 0;
    }
    seg.xa = ia;
    seg.xb = ib;
    seg.edge = y == pl->ytop || y == pl->ybot - 1;
    seg.ep = 0;
    if (xs < ia) span_general(c, sp, pl, y, xs, ia - 1, 0);
    if (hds_gx_stats) { hds_gx_stats->tested += (u32)(ib - ia + 1); hds_gx_stats->fastTested += (u32)(ib - ia + 1); }
    if (xi->linear) s_spanInsideLin[c->fastFmt](c, sp, y, &seg, 1, &nShade);
    else s_spanInside[c->wbuf ? 1 : 0][c->fastFmt](c, sp, y, &seg, 1, &nShade);
    if (hds_gx_stats) { hds_gx_stats->shaded += nShade; hds_gx_stats->polyLines++; }
    if (ib < xl) span_general(c, sp, pl, y, ib + 1, xl, 0);
    return 1;
}

// a0 + trunc(d * xr / xmax): a linear attribute at xr (lin_setup / lin_next's value there), 0 <= xr, 0 < xmax
static HDS_INLINE s32 lin_at(s32 a0, s64 d, s32 xr, s32 xmax)
{
    if (d >= 0)
    {
        if (d < 0x1000000 && (u32)xr <= 256u) return a0 + (s32)(((u32)d * (u32)xr) / (u32)xmax);
        return a0 + (s32)((d * xr) / xmax);
    }
    d = -d;
    if (d < 0x1000000 && (u32)xr <= 256u) return a0 - (s32)(((u32)d * (u32)xr) / (u32)xmax);
    return a0 - (s32)((d * xr) / xmax);
}

// A shadow polygon's span (hds_gx_raster_fast bit 5); 0 when not handled (the caller draws it with span_pixels).
// A shadow (polygon ID not 0) only does something on pixels where its mask left the stencil flag (px_test):
// span_pixels for the runs of such pixels. A mask (ID 0) only needs the depth, and only where the flag is not
// set yet: the span's parts as in span_fast_parts, each drawn part inside the interpolation's range.
static HDS_NOINLINE int span_shadow(const Ctx *c, const Span *sp, const PolyLine *pl, s32 y)
{
    HdsGxRaster *ras = c->ras;
    const Interp *xi = &sp->xi;
    const s32 xs = sp->xstart, xl = sp->xlast, x0 = xi->x0, xmax = xi->xmax;
    u8 *flags = ras->flags + y * SW;
    if (c->id != 0)
    {
        s32 x = xs;
        u32 skipped = 0;
        while (x <= xl)
        {
            s32 x1;
            if (!(flags[x] & F_STENCIL)) { x++; skipped++; continue; }
            x1 = x;
            while (x1 < xl && (flags[x1 + 1] & F_STENCIL)) x1++;
            span_general(c, sp, pl, y, x, x1, 0);
            x = x1 + 1;
        }
        if (hds_gx_stats) { hds_gx_stats->polyLines++; hds_gx_stats->tested += skipped; hds_gx_stats->fastTested += skipped; }
        return 1;
    }
    if (sp->flat || xmax <= 0 || xi->bits != 8 || (!xi->linear && xmax > 256)) return 0;
    {
        const s32 lb = sp->xle < xl ? sp->xle : xl, ra = sp->xrs > xs ? sp->xrs : xs;
        const s32 ia = sp->xle + 1 > xs ? sp->xle + 1 : xs, ib = sp->xrs - 1 < xl ? sp->xrs - 1 : xl;
        const s32 pa[3] = { xs, ia, ra }, pb[3] = { lb, ib, xl };
        const int draw[3] = { sp->drawL, sp->drawI, sp->drawR };
        const s32 az = sp->al.z;
        const s64 dz = (s64)sp->ar.z - az;
        const u32 w0 = (u32)xi->w0, w1 = (u32)xi->w1;
        const int persp = c->wbuf && !xi->linear, equal = (c->p->attr & 0x4000) != 0;
        const s32 *depth = ras->depth + y * SW;
        u32 nTest = 0;
        int k;
        for (k = 0; k < 3; k++)
        {
            s32 x;
            if (!draw[k] || pa[k] > pb[k]) continue;
            if (pa[k] - x0 < 0 || pb[k] - x0 > xmax)
            {
                span_general(c, sp, pl, y, pa[k], pb[k], 0);
                continue;
            }
            nTest += (u32)(pb[k] - pa[k] + 1);
            for (x = pa[k]; x <= pb[k]; x++)
            {
                s32 z, dd;
                if (flags[x] & F_STENCIL) continue;
                if (persp)
                {
                    const u32 num = (u32)(x - x0) * w0, den = num + (u32)(xmax - (x - x0)) * w1;
                    const s32 f = den ? (s32)((num << 8) / den) : 0;
                    z = az + (s32)((dz * f) >> 8);
                }
                else
                    z = lin_at(az, dz, x - x0, xmax);
                dd = z - depth[x];
                // the volume behind the scene here: the mask's flag
                if (equal ? (dd < -0x200 || dd > 0x200) : dd >= 0) flags[x] |= F_STENCIL;
            }
        }
        if (hds_gx_stats) { hds_gx_stats->polyLines++; hds_gx_stats->tested += nTest; hds_gx_stats->fastTested += nTest; }
    }
    return 1;
}

// One line of a polygon (see poly_span).
static void poly_line(PolyLine *pl, Edge *L, Edge *R, s32 y)
{
    Span sp;
    if (!poly_span(pl, L, R, y, &sp)) return;
    if (!hds_gx_dbg_polymap && !hds_gx_dbg_shade)
    {
        if (pl->c.fastFmt >= 0)
        {
            if (pl->c.fastOpt & 2)
            {
                if (span_fast_parts(&pl->c, &sp, pl, y)) return;
            }
            else if ((pl->c.fastOpt & 1) && span_fast(&pl->c, &sp, pl, y))
                return;
        }
        else if (pl->c.mode == 3 && (pl->c.fastOpt & 32) && span_shadow(&pl->c, &sp, pl, y))
            return;
    }
    span_general(&pl->c, &sp, pl, y, sp.xstart, sp.xlast, 1);
}

// ---------------------------------------------------------------------------

static s32 expand_depth(u32 d) { d &= 0x7FFF; return (s32)(d * 0x200 + ((d + 1) / 0x8000) * 0x1FF); }

static void clear_line(HdsGxRaster *ras, const HdsGxRenderIn *in, int y)
{
    const HdsGxRenderRegs *rg = &in->regs;
    u32 cc = rg->clearColor;
    u8 id = (u8)((cc >> 24) & 63);
    int i, row = y * SW;
    if (hds_gx_dbg_polymap)
        for (i = row; i < row + SW; i++) hds_gx_dbg_polymap[i] = 0xFFFF;
    if (rg->disp3dcnt & 0x4000)
    {
        // rear-plane bitmap: colour in texture slot 2, depth in slot 3
        int xo = rg->clearOffset & 0xFF, yo = (rg->clearOffset >> 8) & 0xFF, x;
        for (x = 0; x < SW; x++)
        {
            u32 off = ((u32)((y + yo) & 255) * 256 + (u32)((x + xo) & 255)) * 2;
            u32 c = hds_gx_tex_image16(in, 0x40000 + off), d = hds_gx_tex_image16(in, 0x60000 + off);
            i = row + x;
            ras->color[i] = pack(c5to6((int)(c & 31)), c5to6((int)((c >> 5) & 31)), c5to6((int)((c >> 10) & 31)),
                                 (c & 0x8000) ? 31 : 0);
            ras->depth[i] = expand_depth(d);
            ras->opaqueId[i] = id;
            ras->transId[i] = 0;
            ras->flags[i] = (u8)((d & 0x8000) ? F_FOG : 0);
            ras->cov[i] = 31;
        }
        return;
    }
    {
        u32 c = pack(c5to6((int)(cc & 31)), c5to6((int)((cc >> 5) & 31)), c5to6((int)((cc >> 10) & 31)), (int)((cc >> 16) & 31));
        s32 d = expand_depth(rg->clearDepth);
        u8 f = (u8)((cc & 0x8000) ? F_FOG : 0);
        for (i = row; i < row + SW; i++)
        {
            ras->color[i] = c;
            ras->depth[i] = d;
        }
        memset(ras->opaqueId + row, id, SW);
        memset(ras->transId + row, 0, SW);
        memset(ras->flags + row, f, SW);
        memset(ras->cov + row, 31, SW);
    }
}

// Edge marking: edges of opaque polygons next to a pixel of another polygon
// ID that is farther away (GBATEK "Edge Marking"). Screen borders compare
// with the rear plane's ID and depth. Reads the depth / ID of the lines above
// and below (final once the line below is drawn; edge marking, fog and
// anti-aliasing change neither).
static void edge_mark_line(HdsGxRaster *ras, const HdsGxRenderIn *in, int y)
{
    const HdsGxRenderRegs *rg = &in->regs;
    u8 cid = (u8)((rg->clearColor >> 24) & 63);
    s32 cd = expand_depth(rg->clearDepth);
    int x;
    for (x = 0; x < SW; x++)
    {
        int p = y * SW + x, k, mark = 0;
        u8 id;
        s32 d;
        if (!(ras->flags[p] & F_EDGE)) continue;
        id = ras->opaqueId[p];
        d = ras->depth[p];
        for (k = 0; k < 4 && !mark; k++)
        {
            int nx = x + (k == 0 ? -1 : k == 1 ? 1 : 0), ny = y + (k == 2 ? -1 : k == 3 ? 1 : 0);
            u8 nid;
            s32 nd;
            if (nx < 0 || nx >= SW || ny < 0 || ny >= SH) { nid = cid; nd = cd; }
            else { nid = ras->opaqueId[ny * SW + nx]; nd = ras->depth[ny * SW + nx]; }
            if (nid != id && d < nd) mark = 1;
        }
        if (mark)
        {
            u32 ec = rg->edgeColor[id >> 3];
            ras->cov[p] = 31;   // edge-marked pixels are not anti-aliased (GBATEK)
            ras->color[p] = (ras->color[p] & (31u << 18)) |
                            pack(c5to6((int)(ec & 31)), c5to6((int)((ec >> 5) & 31)), c5to6((int)((ec >> 10) & 31)), 0);
        }
    }
}

// One pixel of the fog pass: colour c (pack) at depth `depth`, for a pixel with the fog flag.
static HDS_INLINE u32 fog_pixel(const HdsGxRenderRegs *rg, s32 step, s32 off, int fr, int fg, int fb, int fa, int alphaOnly,
                                u32 c, s32 depth)
{
    s32 z = depth >> 9, k = z - off - step;   // distance past the first boundary
    int d, a = fa, ca;
    if (k < 0)
    {
        d = rg->fogTable[0] & 127;
        a = 31;   // GBATEK: fog alpha acts as 31 before the first boundary
    }
    else if (step == 0 || k / step >= 31)
        d = rg->fogTable[31] & 127;
    else
    {
        int idx = (int)(k / step), d0 = rg->fogTable[idx] & 127, d1 = rg->fogTable[idx + 1] & 127;
        d = d0 + (int)(((s32)(d1 - d0) * (k % step)) / step);
    }
    if (d >= 127) d = 128;
    ca = (int)((c >> 18) & 31);
    ca = (a * d + ca * (128 - d)) >> 7;
    if (alphaOnly) return (c & 0x3FFFF) | ((u32)ca << 18);
    {
        int r = (int)(c & 63), g = (int)((c >> 6) & 63), b = (int)((c >> 12) & 63);
        r = (fr * d + r * (128 - d)) >> 7;
        g = (fg * d + g * (128 - d)) >> 7;
        b = (fb * d + b * (128 - d)) >> 7;
        return pack(r, g, b, ca);
    }
}

static void fog_line(HdsGxRaster *ras, const HdsGxRenderIn *in, int y)
{
    const HdsGxRenderRegs *rg = &in->regs;
    int shift = (rg->disp3dcnt >> 8) & 15, alphaOnly = (rg->disp3dcnt >> 6) & 1, i;
    s32 step = 0x400 >> shift, off = rg->fogOffset & 0x7FFF;
    int fr = c5to6((int)(rg->fogColor & 31)), fg = c5to6((int)((rg->fogColor >> 5) & 31));
    int fb = c5to6((int)((rg->fogColor >> 10) & 31)), fa = (int)((rg->fogColor >> 16) & 31);
    for (i = y * SW; i < (y + 1) * SW; i++)
    {
        if (ras->flags[i] & F_FOG) ras->color[i] = fog_pixel(rg, step, off, fr, fg, fb, fa, alphaOnly, ras->color[i], ras->depth[i]);
        // and the layer under an anti-aliased edge (melonDS 1.1)
        if ((rg->disp3dcnt & 0x10) && ras->cov[i] < 31 && (ras->belowFlags[i] & F_FOG))
            ras->below[i] = fog_pixel(rg, step, off, fr, fg, fb, fa, alphaOnly, ras->below[i], ras->belowDepth[i]);
    }
}

// The fog pass without divisions and with one multiplication for the four components (hds_gx_raster_fast
// bit 4; fog_pixel's results). The boundaries' step is a power of two (400h >> shift); a line's constants:
struct FogFast
{
    s32 step, off;
    int sh;             // log2(step)
    int alphaOnly;
    u64 kf[2], f7[2];   // per fog alpha (0: before the first boundary = 31, 1: the register's):
                        // 64 - colour and colour << 7 in 16-bit lanes (r, g, b, a)
    u8 dens[33];
};

static void fog_fast_setup(FogFast *ff, const HdsGxRenderRegs *rg)
{
    int shift = (rg->disp3dcnt >> 8) & 15, i;
    u32 fc = pack(c5to6((int)(rg->fogColor & 31)), c5to6((int)((rg->fogColor >> 5) & 31)),
                  c5to6((int)((rg->fogColor >> 10) & 31)), 0);
    ff->step = 0x400 >> shift;
    ff->off = rg->fogOffset & 0x7FFF;
    ff->sh = 10 - shift;
    ff->alphaOnly = (rg->disp3dcnt >> 6) & 1;
    for (i = 0; i < 2; i++)
    {
        u64 f = lanes4(fc | ((u32)(i ? (rg->fogColor >> 16) & 31 : 31) << 18));
        ff->kf[i] = 0x0040004000400040ull - f;
        ff->f7[i] = f << 7;
    }
    for (i = 0; i < 32; i++) ff->dens[i] = (u8)(rg->fogTable[i] & 127);
    ff->dens[32] = ff->dens[31];
}

// (c * (128 - d) + f * d) >> 7 per component as lanes of (c + 64 - f) * e + f * 128 - 64 * e, e = 128 - d:
// every term non-negative and below 2^16
static HDS_INLINE u32 fog_pixel_fast(const FogFast *ff, u32 c, s32 depth)
{
    s32 k = (depth >> 9) - ff->off - ff->step;
    int d, sel = 1;
    u64 e, ke, t;
    if (k < 0)
    {
        d = ff->dens[0];
        sel = 0;
    }
    else if (ff->step == 0 || (k >> ff->sh) >= 31)
        d = ff->dens[31];
    else
    {
        int idx = (int)(k >> ff->sh), d0 = ff->dens[idx];
        s32 m = (s32)(ff->dens[idx + 1] - d0) * (k & (ff->step - 1));
        d = d0 + (int)((m + ((m >> 31) & (ff->step - 1))) >> ff->sh);   // the division's truncation
    }
    if (d == 0) return c;
    if (d >= 127) d = 128;
    e = (u64)(u32)(128 - d);
    ke = e << 6;
    ke |= ke << 16;
    ke |= ke << 32;
    t = (lanes4(c) + ff->kf[sel]) * e + ff->f7[sel] - ke;
    if (ff->alphaOnly) return (c & 0x3FFFF) | (u32)((t >> 37) & 0x7C0000);
    return (u32)((t >> 7) & 0x3F) | (u32)((t >> 17) & 0xFC0) | (u32)((t >> 27) & 0x3F000) | (u32)((t >> 37) & 0x7C0000);
}

static void fog_line_fast(HdsGxRaster *ras, const HdsGxRenderIn *in, int y)
{
    FogFast ff;
    const u8 *flags = ras->flags + y * SW, *cov = ras->cov + y * SW, *bflags = ras->belowFlags + y * SW;
    u32 *color = ras->color + y * SW, *below = ras->below + y * SW;
    const s32 *depth = ras->depth + y * SW, *bdepth = ras->belowDepth + y * SW;
    const int aa = (in->regs.disp3dcnt & 0x10) != 0;
    int x;
    fog_fast_setup(&ff, &in->regs);
    for (x = 0; x < SW; x++)
    {
        if (flags[x] & F_FOG) color[x] = fog_pixel_fast(&ff, color[x], depth[x]);
        // and the layer under an anti-aliased edge (melonDS 1.1)
        if (aa && cov[x] < 31 && (bflags[x] & F_FOG)) below[x] = fog_pixel_fast(&ff, below[x], bdepth[x]);
    }
}

u32 hds_gx_dbg_fog_pixel_fast(const HdsGxRenderRegs *rg, u32 color, s32 depth)
{
    FogFast ff;
    fog_fast_setup(&ff, rg);
    return fog_pixel_fast(&ff, color, depth);
}

u32 hds_gx_dbg_fog_pixel(const HdsGxRenderRegs *rg, u32 color, s32 depth)
{
    int shift = (rg->disp3dcnt >> 8) & 15;
    return fog_pixel(rg, 0x400 >> shift, rg->fogOffset & 0x7FFF, c5to6((int)(rg->fogColor & 31)),
                     c5to6((int)((rg->fogColor >> 5) & 31)), c5to6((int)((rg->fogColor >> 10) & 31)),
                     (int)((rg->fogColor >> 16) & 31), (rg->disp3dcnt >> 6) & 1, color, depth);
}

// The final passes of line y (in the order of the hardware: edge marking,
// fog, anti-aliasing), then its output.
static void finish_line(HdsGxRaster *ras, const HdsGxRenderIn *in, int y, u32 *out, HdsGxLineFn lineDone, void *user)
{
    u16 disp = in->regs.disp3dcnt;
    if (disp & 0x20) edge_mark_line(ras, in, y);
    if (disp & 0x80)
    {
        if (hds_gx_raster_fast & 16) fog_line_fast(ras, in, y);
        else fog_line(ras, in, y);
    }
    if (disp & 0x10) antialias_line(ras, y);
    memcpy(out + y * SW, ras->color + y * SW, SW * sizeof(u32));
    if (lineDone) lineDone(user, y);
}

HdsGxRaster *hds_gx_raster_create(void)
{
    HdsGxRaster *r = (HdsGxRaster *)calloc(1, sizeof(HdsGxRaster));
    if (!r) return 0;
    r->pl = (PolyLine *)calloc(HDS_GX_MAX_POLYS, sizeof(PolyLine));
    if (!r->pl)
    {
        free(r);
        return 0;
    }
    return r;
}

void hds_gx_raster_destroy(HdsGxRaster *r)
{
    if (!r) return;
    free(r->pl);
    free(r);
}

// The frame's set-up: rendering order, polygon set-ups, the sequence of
// each line (polygons and stencil clears) and its entries by first line.
int hds_gx_poly_translucent(const HdsGxPoly *p, u16 disp3dcnt) { return is_translucent(p, disp3dcnt); }

// The rendering order (hds_gx.h): opaque polygons, then translucent ones,
// each group sorted by (ybot, ytop) (translucent ones unless manual sorting).
int hds_gx_render_order(const HdsGxRenderIn *in, u16 *order, u16 *tmp, int *nopaqueOut)
{
    int i, n = 0, nopaque, j;
    u16 disp = in->regs.disp3dcnt;
    // order: opaque polygons sorted by bottom then top Y; translucent ones
    // after them, sorted the same way unless manual sorting
    for (i = 0; i < in->npolys; i++)
        if (!is_translucent(&in->polys[i], disp)) order[n++] = (u16)i;
    nopaque = n;
    for (i = 0; i < in->npolys; i++)
        if (is_translucent(&in->polys[i], disp)) order[n++] = (u16)i;
    // stable sort on (ybot, ytop): two counting passes (ytop, then ybot) when
    // both are in 0-255 (the geometry engine's screen extents), else an
    // insertion sort; both give the same order
    for (j = 0; j < 2; j++)
    {
        int lo = j ? nopaque : 0, hi = j ? n : nopaque, a, inRange = 1;
        if (j && in->manualSort) break;
        for (a = lo; a < hi && inRange; a++)
        {
            const HdsGxPoly *pa = &in->polys[order[a]];
            inRange = (u32)pa->ytop <= 255u && (u32)pa->ybot <= 255u;
        }
        if (inRange && hi - lo > 1)
        {
            int pass;
            for (pass = 0; pass < 2; pass++)
            {
                int cnt[257], v;
                u16 *src = pass ? tmp : order + lo, *dst = pass ? order + lo : tmp;
                memset(cnt, 0, sizeof(cnt));
                for (a = 0; a < hi - lo; a++)
                {
                    const HdsGxPoly *pa = &in->polys[src[a]];
                    cnt[(pass ? pa->ybot : pa->ytop) + 1]++;
                }
                for (v = 0; v < 256; v++) cnt[v + 1] += cnt[v];
                for (a = 0; a < hi - lo; a++)
                {
                    const HdsGxPoly *pa = &in->polys[src[a]];
                    dst[cnt[pass ? pa->ybot : pa->ytop]++] = src[a];
                }
            }
            continue;
        }
        for (a = lo + 1; a < hi; a++)
        {
            u16 k = order[a];
            const HdsGxPoly *pk = &in->polys[k];
            int b = a - 1;
            while (b >= lo)
            {
                const HdsGxPoly *pb = &in->polys[order[b]];
                if (pb->ybot < pk->ybot || (pb->ybot == pk->ybot && pb->ytop <= pk->ytop)) break;
                order[b + 1] = order[b];
                b--;
            }
            order[b + 1] = k;
        }
    }
    if (nopaqueOut) *nopaqueOut = nopaque;
    return n;
}

static void render_setup(HdsGxRaster *ras, const HdsGxRenderIn *in)
{
    int i, n, nseq = 0, y;
    int lastMask = 0;
    n = hds_gx_render_order(in, ras->order, ras->sortTmp, 0);
    // the sequence of each line: polygons in rendering order, with the
    // stencil clears (a shadow mask polygon after non-mask shadow ones clears
    // the whole stencil) where they fall
    for (i = 0; i < n; i++)
    {
        const HdsGxPoly *p = &in->polys[ras->order[i]];
        int mask = ((p->attr >> 4) & 3) == 3 && ((p->attr >> 24) & 63) == 0;
        if (mask && !lastMask) ras->seq[nseq++] = (u16)(SEQ_CLEAR | (u32)i);
        if (((p->attr >> 4) & 3) == 3) lastMask = mask;
        if (poly_setup(&ras->pl[i], ras, in, p)) ras->seq[nseq++] = (u16)i;
    }
    // entries by first line (counting sort, stable: each line's new entries
    // in sequence order); stencil clears apply to every line
    for (y = 0; y <= SH; y++) ras->bucketStart[y] = 0;
    for (i = 0; i < nseq; i++)
    {
        int first = (ras->seq[i] & SEQ_CLEAR) ? 0 : ras->pl[ras->seq[i]].ytop;
        ras->bucketStart[(first < 0 ? 0 : first) + 1]++;
    }
    for (y = 0; y < SH; y++) ras->bucketStart[y + 1] += ras->bucketStart[y];
    {
        int fill[SH];
        for (y = 0; y < SH; y++) fill[y] = ras->bucketStart[y];
        for (i = 0; i < nseq; i++)
        {
            int first = (ras->seq[i] & SEQ_CLEAR) ? 0 : ras->pl[ras->seq[i]].ytop;
            ras->bucketItem[fill[first < 0 ? 0 : first]++] = (u16)i;
        }
    }
    ras->nseq = nseq;
}

// Line y's drawing: the clear, then the active entries in sequence order
// (edges: the polygons' own, or a thread's copies indexed by position).
static void draw_line(HdsGxRaster *ras, const HdsGxRenderIn *in, const u16 *act, int nact, Edge *L, Edge *R, int y)
{
    int k;
    clear_line(ras, in, y);
    for (k = 0; k < nact; k++)
    {
        u16 e = ras->seq[act[k]];
        if (e & SEQ_CLEAR)
        {
            int x;
            for (x = y * SW; x < (y + 1) * SW; x++) ras->flags[x] &= ~F_STENCIL;
        }
        else if (L)
            poly_line(&ras->pl[e], &L[e], &R[e], y);
        else
            poly_line(&ras->pl[e], &ras->pl[e].L, &ras->pl[e].R, y);
    }
}

void hds_gx_render_lines(HdsGxRaster *ras, const HdsGxRenderIn *in, u32 *out, HdsGxLineFn lineDone, void *user)
{
    int nact = 0, cur = 0, y;
    u64 t0 = hds_gx_stats ? hds_prof_clock() : 0, t1;
    render_setup(ras, in);
    if (hds_gx_stats) { t1 = hds_prof_clock(); hds_gx_stats->setup += t1 - t0; t0 = t1; }
    for (y = 0; y < SH; y++)
    {
        const u16 *prev = ras->act[cur];
        u16 *next = ras->act[cur ^ 1];
        int a = 0, b = ras->bucketStart[y], be = ras->bucketStart[y + 1], m = 0;
        // merge the entries still active with those starting here
        while (a < nact || b < be)
        {
            u16 s;
            if (b >= be || (a < nact && prev[a] < ras->bucketItem[b])) s = prev[a++];
            else
            {
                s = ras->bucketItem[b++];
                if (!(ras->seq[s] & SEQ_CLEAR))
                {
                    // a polygon starting above the screen: its edges walk the lines above
                    PolyLine *pl = &ras->pl[ras->seq[s]];
                    s32 yy;
                    for (yy = pl->ytop; yy < 0 && yy < pl->yend; yy++) poly_line(pl, &pl->L, &pl->R, yy);
                }
            }
            if (!(ras->seq[s] & SEQ_CLEAR) && ras->pl[ras->seq[s]].yend <= y) continue;   // finished
            next[m++] = s;
        }
        nact = m;
        cur ^= 1;
        if (hds_gx_stats) { t1 = hds_prof_clock(); hds_gx_stats->merge += t1 - t0; t0 = t1; }
        draw_line(ras, in, next, nact, 0, 0, y);
        if (hds_gx_stats) { t1 = hds_prof_clock(); hds_gx_stats->draw += t1 - t0; t0 = t1; }
        if (y > 0) finish_line(ras, in, y - 1, out, lineDone, user);
        if (hds_gx_stats) { t1 = hds_prof_clock(); hds_gx_stats->finish += t1 - t0; t0 = t1; }
    }
    finish_line(ras, in, SH - 1, out, lineDone, user);
}

void hds_gx_render(HdsGxRaster *ras, const HdsGxRenderIn *in, u32 *out)
{
    hds_gx_render_lines(ras, in, out, 0, 0);
}

// ---------------------------------------------------------------------------
// Several threads on one frame (see hds_gx.h). Pixels of different lines
// never touch each other's buffer entries and a polygon's edges on a line
// only depend on that line (poly_line), so each thread draws its blocks with
// its own copy of the edges and its own active lists; the set-up is the
// lead's. The final passes of a line read the depth / IDs of the lines above
// and below once drawn: a block's inner lines are finished by its thread,
// the two lines at a border between blocks by the second of the two threads
// to have drawn its side (an atomic count per border): nobody waits.

struct HdsGxRasterThread
{
    Edge L[HDS_GX_MAX_POLYS], R[HDS_GX_MAX_POLYS];
    u16 act[2][HDS_GX_MAX_POLYS * 2];
};

HdsGxRasterThread *hds_gx_raster_thread_create(void)
{
    return (HdsGxRasterThread *)calloc(1, sizeof(HdsGxRasterThread));
}

void hds_gx_raster_thread_destroy(HdsGxRasterThread *t) { free(t); }

void hds_gx_mt_setup(HdsGxRaster *ras, const HdsGxRenderIn *in, HdsGxMt *mt)
{
    int b;
    render_setup(ras, in);
    for (b = 0; b < HDS_GX_MT_BLOCKS; b++) mt->border[b] = 0;
    mt->next = 0;
}

// Entry s of the sequence: its first line (stencil clears: 0)
static HDS_INLINE int entry_first(const HdsGxRaster *ras, int s)
{
    int first = (ras->seq[s] & SEQ_CLEAR) ? 0 : ras->pl[ras->seq[s]].ytop;
    return first < 0 ? 0 : first;
}

// A polygon entering a thread's active list: poly_setup's edges (at ytop)
static HDS_INLINE void entry_edges(const HdsGxRaster *ras, HdsGxRasterThread *t, int s)
{
    u16 e = ras->seq[s];
    if (e & SEQ_CLEAR) return;
    t->L[e] = ras->pl[e].L;
    t->R[e] = ras->pl[e].R;
}

static void block_draw(HdsGxRaster *ras, const HdsGxRenderIn *in, HdsGxRasterThread *t, int y0, int y1)
{
    int nact = 0, cur = 0, s, y, nseq = ras->nseq;
    u16 *act = t->act[0];
    // the entries active on line y0, in sequence order
    for (s = 0; s < nseq; s++)
    {
        if (entry_first(ras, s) > y0) continue;
        if (!(ras->seq[s] & SEQ_CLEAR) && ras->pl[ras->seq[s]].yend <= y0) continue;
        entry_edges(ras, t, s);
        act[nact++] = (u16)s;
    }
    draw_line(ras, in, act, nact, t->L, t->R, y0);
    for (y = y0 + 1; y < y1; y++)
    {
        const u16 *prev = t->act[cur];
        u16 *next = t->act[cur ^ 1];
        int a = 0, b = ras->bucketStart[y], be = ras->bucketStart[y + 1], m = 0;
        while (a < nact || b < be)
        {
            u16 e;
            if (b >= be || (a < nact && prev[a] < ras->bucketItem[b])) e = prev[a++];
            else
            {
                e = ras->bucketItem[b++];
                entry_edges(ras, t, e);
            }
            if (!(ras->seq[e] & SEQ_CLEAR) && ras->pl[ras->seq[e]].yend <= y) continue;
            next[m++] = e;
        }
        nact = m;
        cur ^= 1;
        draw_line(ras, in, next, nact, t->L, t->R, y);
    }
}

int hds_gx_mt_step(HdsGxRaster *ras, const HdsGxRenderIn *in, HdsGxRasterThread *t, HdsGxMt *mt, u32 *out,
                   HdsGxLineFn lineDone, void *user)
{
    int blk, y0, y1, y;
    if (mt->abort || mt->next >= HDS_GX_MT_BLOCKS) return 0;
    blk = (int)hds_atomic_inc(&mt->next) - 1;
    if (blk >= HDS_GX_MT_BLOCKS) return 0;
    y0 = blk * HDS_GX_MT_BLOCK;
    y1 = y0 + HDS_GX_MT_BLOCK;
    block_draw(ras, in, t, y0, y1);
    // inner lines (the screen's first and last lines have no neighbour block)
    for (y = blk ? y0 + 1 : 0; y < (y1 < SH ? y1 - 1 : SH); y++) finish_line(ras, in, y, out, lineDone, user);
    // borders: the second side drawn finishes both lines
    if (blk && hds_atomic_inc(&mt->border[blk]) == 2)
    {
        finish_line(ras, in, y0 - 1, out, lineDone, user);
        finish_line(ras, in, y0, out, lineDone, user);
    }
    if (y1 < SH && hds_atomic_inc(&mt->border[blk + 1]) == 2)
    {
        finish_line(ras, in, y1 - 1, out, lineDone, user);
        finish_line(ras, in, y1, out, lineDone, user);
    }
    return 1;
}

void hds_gx_mt_run(HdsGxRaster *ras, const HdsGxRenderIn *in, HdsGxRasterThread *t, HdsGxMt *mt, int index,
                   int threads, u32 *out, HdsGxLineFn lineDone, void *user)
{
    (void)index;
    (void)threads;
    while (hds_gx_mt_step(ras, in, t, mt, out, lineDone, user)) {}
}

// ---------------------------------------------------------------------------
// GPU span records (hds_gx.h): poly_span's results, packed for a shader that
// redoes span_pixels's per-pixel arithmetic exactly in 32-bit floats.

#define SPAN_F(v) (0x4B000000u | (u32)(v))   // the float 2^23 + v (0 <= v < 2^23)

static HDS_INLINE s32 clamp_edge(s32 v) { return v < -1 ? -1 : v > SW ? SW : v; }

// The anti-aliasing coverage of one edge span of a line (span_pixels: aa_coverage and the swapped vertical
// edges' zero), as a record word: the constant coverage, or 1 << 21 | n << 10 | (xs + 16) for the ramp of an
// X-major edge, ((2 * (x - xs) + 1) * 32) / (2 * n), inverted on the right. *ok cleared when it does not fit.
static u32 cov_word(const Ctx *c, const Span *sp, int left, s32 y, int *ok)
{
    const Slope *s = left ? sp->ls : sp->rs;
    s32 xs = left ? sp->xls : sp->xrs, xe = left ? sp->xle : sp->xre, n = xe - xs + 1;
    int cov;
    if (!(c->disp & 0x10) || sp->flat) return 31;
    if (s->dx == 0 || s->y1 == s->y0) cov = 31;
    else if (s->diag) cov = 16;
    else if (!s->xmajor)
    {
        int f = (int)((slope_xstart(s, y) & (ONE - 1)) >> (FRAC - 5));
        cov = left ? 31 - f : f;
    }
    else if (n <= 0) cov = 31;
    else
    {
        if (xs < -16 || xs >= 1008 || n >= 1024) { *ok = 0; return 31; }
        return (1u << 21) | ((u32)n << 10) | (u32)(xs + 16);
    }
    if (cov == 31 && !sp->lleft && s->dx == 0) cov = 0;
    return (u32)cov;
}

int hds_gx_span_records(const HdsGxRenderIn *in, int index, u32 *out, int maxRecs, HdsGxSpanInfo *info, u32 *spans)
{
    PolyLine pl;
    s32 y, y0;
    int n = 0;
    info->y0 = 0;
    info->lines = 0;
    info->xmin = SW;
    info->xmax = -1;
    info->bad = 0;
    if (!poly_setup(&pl, 0, in, &in->polys[index])) return 0;
    y0 = pl.ytop < 0 ? 0 : pl.ytop;
    if (pl.yend - y0 > maxRecs) return -1;
    for (y = pl.ytop; y < pl.yend; y++)
    {
        Span sp;
        u32 *w;
        s32 x0, xm, xs, xe;
        int vis, ok;
        u32 covL, covR;
        if (!poly_span(&pl, &pl.L, &pl.R, y, &sp)) continue;   // (lines above the screen: the edges move on)
        w = out + n * HDS_GX_SPAN_WORDS;
        n++;
        x0 = sp.xi.x0;
        xm = sp.xi.xmax;
        vis = sp.xlast >= sp.xstart;
        ok = x0 >= -16 && x0 < 1008 && xm >= 0 && xm < 1024 && (u32)sp.al.z < 0x1000000u && (u32)sp.ar.z < 0x1000000u &&
             (u32)sp.al.r < 512u && (u32)sp.ar.r < 512u && (u32)sp.al.g < 512u && (u32)sp.ar.g < 512u && (u32)sp.al.b < 512u &&
             (u32)sp.ar.b < 512u && (u32)(sp.al.s + 32768) < 65536u && (u32)(sp.ar.s + 32768) < 65536u &&
             (u32)(sp.al.t + 32768) < 65536u && (u32)(sp.ar.t + 32768) < 65536u && (u32)sp.xi.w0 < 65536u && (u32)sp.xi.w1 < 65536u;
        covL = cov_word(&pl.c, &sp, 1, y, &ok);
        covR = cov_word(&pl.c, &sp, 0, y, &ok);
        if (!ok)
        {
            int k;
            if (vis) info->bad++;   // outside the record's ranges: not drawn
            if (spans) spans[n - 1] = 0;
            for (k = 0; k < HDS_GX_SPAN_WORDS; k++) w[k] = SPAN_F(0);
            continue;
        }
        xs = vis ? sp.xstart : 0;
        xe = vis ? sp.xlast + 1 : 0;
        if (spans) spans[n - 1] = (u32)xs | ((u32)xe << 16);
        if (vis)
        {
            if (xs < info->xmin) info->xmin = xs;
            if (xe - 1 > info->xmax) info->xmax = xe - 1;
        }
        w[0] = SPAN_F((u32)(x0 + 16) | ((u32)xm << 10));
        w[1] = SPAN_F(sp.xi.w0);
        w[2] = SPAN_F(sp.xi.w1);
        w[3] = SPAN_F((u32)xs | ((u32)xe << 8) | ((u32)sp.drawL << 17) | ((u32)sp.drawR << 18) | ((u32)sp.drawI << 19) |
                      ((u32)(sp.flat || y == pl.ytop || y == pl.ybot - 1) << 20));
        w[4] = SPAN_F((u32)(clamp_edge(sp.xle) + 1) | ((u32)(clamp_edge(sp.xrs) + 1) << 9));
        w[5] = SPAN_F(((u32)sp.al.z & 0xFFFu) | ((u32)sp.al.r << 12));
        w[6] = SPAN_F(((u32)sp.al.z >> 12) | ((u32)sp.ar.r << 12));
        w[7] = SPAN_F(((u32)sp.ar.z & 0xFFFu) | ((u32)sp.al.g << 12));
        w[8] = SPAN_F(((u32)sp.ar.z >> 12) | ((u32)sp.ar.g << 12));
        w[9] = SPAN_F((u32)(sp.al.s + 32768));
        w[10] = SPAN_F((u32)(sp.ar.s + 32768));
        w[11] = SPAN_F((u32)(sp.al.t + 32768));
        w[12] = SPAN_F((u32)(sp.ar.t + 32768));
        w[13] = SPAN_F((u32)sp.al.b | ((u32)sp.ar.b << 9));
        w[14] = SPAN_F(covL);
        w[15] = SPAN_F(covR);
    }
    info->y0 = y0;
    info->lines = n;
    return n;
}

// The diagnostic walk: the rasterizer's own per-line and per-pixel code, every covered pixel reported.
struct DbgPx
{
    HdsGxSpanPixelFn fn;
    void *user;
    int poly;
    s32 y;
    HDS_INLINE int test(int p, s32 z) { (void)p; (void)z; return 1; }
    HDS_INLINE void write(int p, s32 z, s32 r, s32 g, s32 b, s32 s, s32 t, int edge, int cov, int layer)
    {
        HdsGxSpanPixel q;
        (void)layer;
        q.cov = cov;
        q.edge = edge;
        q.poly = poly;
        q.x = p - y * SW;
        q.y = y;
        q.z = z;
        q.r = r;
        q.g = g;
        q.b = b;
        q.s = s;
        q.t = t;
        fn(user, &q);
    }
};

void hds_gx_dbg_poly_pixels(const HdsGxRenderIn *in, int index, HdsGxSpanPixelFn fn, void *user)
{
    PolyLine pl;
    DbgPx px;
    s32 y;
    if (!poly_setup(&pl, 0, in, &in->polys[index])) return;
    px.fn = fn;
    px.user = user;
    px.poly = index;
    // as hds_gx_render_lines: every line from ytop (those above the screen only move the edges on)
    for (y = pl.ytop; y < pl.yend; y++)
    {
        Span sp;
        if (!poly_span(&pl, &pl.L, &pl.R, y, &sp)) continue;
        px.y = y;
        span_pixels(&pl.c, &sp, &pl, y, px, sp.xstart, sp.xlast, 1);
    }
}
