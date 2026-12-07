// HarissaDS - 3D geometry engine: matrices and stacks, vertices, lighting,
// texture coordinate generation, polygon assembly, culling, clipping,
// viewport transform, polygon/vertex RAM, box/position/vector tests.
// GBATEK "DS 3D Matrix ...", "DS 3D Polygon ...", "DS 3D Texture
// Coordinates", "DS 3D Tests". FIFO, timing and I/O live in hds_gpu3d.cpp.
#include "hds_gx.h"

#include <string.h>

#include "hds_state.h"

static s32 sext(u32 v, int bits) { return (s32)(v << (32 - bits)) >> (32 - bits); }

// ---------------------------------------------------------------------------
// Commands: parameter counts and timings (GBATEK "DS 3D I/O Map")

const s8 hds_gx_param_count[128] = {
    // 00h-0Fh: NOP (no parameter, no FIFO entry), the rest invalid
    0, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
    // 10h-1Fh: matrix commands
    1, 0, 1, 1, 1, 0, 16, 12, 16, 12, 9, 3, 3, -1, -1, -1,
    // 20h-2Fh: vertex attributes, vertices
    1, 1, 1, 2, 1, 1, 1, 1, 1, 1, 1, 1, -1, -1, -1, -1,
    // 30h-3Fh: lighting
    1, 1, 1, 1, 32, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
    // 40h-4Fh: BEGIN_VTXS, END_VTXS
    1, 0, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
    // 50h: SWAP_BUFFERS
    1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
    // 60h: VIEWPORT
    1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
    // 70h-72h: tests
    3, 2, 1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
};

static const u16 s_cycles[128] = {
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    1, 17, 36, 17, 36, 19, 34, 30, 35, 31, 28, 22, 22, 0, 0, 0,
    1, 9, 1, 9, 8, 8, 8, 8, 8, 1, 1, 1, 0, 0, 0, 0,
    4, 4, 6, 1, 32, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    392, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    103, 9, 5, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
};

int hds_gx_cmd_params(int cmd)
{
    if (cmd < 0 || cmd >= 128) return -1;
    return hds_gx_param_count[cmd];
}

static int cmd_cycles(u32 attr, int mtxMode, int cmd)
{
    int c, n, i;
    if (cmd < 0 || cmd >= 128) return 1;
    c = s_cycles[cmd];
    if (cmd == 0x21)
    {
        // NORMAL: 9..12 cycles for the enabled lights (GBATEK lists four timings for five cases)
        for (n = 0, i = 0; i < 4; i++) n += (attr >> i) & 1;
        c = 9 + (n > 1 ? n - 1 : 0);
    }
    // MTX_MULT_4x4/4x3/3x3 and MTX_TRANS take 30 more cycles in mode 2
    if (mtxMode == 2 && (cmd == 0x18 || cmd == 0x19 || cmd == 0x1A || cmd == 0x1C)) c += 30;
    return c ? c : 1;
}

int hds_gx_cmd_cycles(const HdsGxGeom *g, int cmd) { return cmd_cycles(g->attr, g->mtxMode, cmd); }
int hds_gx_shadow_cycles(const HdsGxShadow *s, int cmd) { return cmd_cycles(s->attr, s->mtxMode, cmd); }

// ---------------------------------------------------------------------------
// Matrices

static void mtx_identity(s32 *m)
{
    int i;
    for (i = 0; i < 16; i++) m[i] = (i % 5) == 0 ? 0x1000 : 0;
}

void hds_gx_mtx_mult(s32 *out, const s32 *a, const s32 *b)
{
    s32 r[16];
    int i, j;
    for (i = 0; i < 4; i++)
        for (j = 0; j < 4; j++)
        {
            s64 s = (s64)a[i * 4 + 0] * b[0 + j] + (s64)a[i * 4 + 1] * b[4 + j] + (s64)a[i * 4 + 2] * b[8 + j] +
                    (s64)a[i * 4 + 3] * b[12 + j];
            r[i * 4 + j] = (s32)(s >> 12);
        }
    memcpy(out, r, sizeof(r));
}

// The clip matrix is computed when it is next used (a vertex, a test, a
// register read, a state save) from the matrices as they are then: every
// change of pos or proj marks it, so the result is the one an immediate
// update gives, without the products nobody reads.
static void update_clip(HdsGxGeom *g) { g->clipDirty = 1; }

static HDS_NOINLINE void clip_update(HdsGxGeom *g)
{
    {
        // pos x proj into clip directly (no aliasing): no temporary to copy back
        const s32 *a = g->pos, *b = g->proj;
        s32 *out = g->clip;
        int i, j;
        for (i = 0; i < 4; i++)
            for (j = 0; j < 4; j++)
            {
                s64 s = (s64)a[i * 4 + 0] * b[0 + j] + (s64)a[i * 4 + 1] * b[4 + j] + (s64)a[i * 4 + 2] * b[8 + j] +
                        (s64)a[i * 4 + 3] * b[12 + j];
                out[i * 4 + j] = (s32)(s >> 12);
            }
        g->clipDirty = 0;
    }
}

// (the check inline: a call that saves registers costs load-hit-stores on Xenon at every vertex)
static HDS_INLINE const s32 *clip_mtx(HdsGxGeom *g)
{
    if (g->clipDirty) clip_update(g);
    return g->clip;
}

const s32 *hds_gx_clip(HdsGxGeom *g) { return clip_mtx(g); }

static void mtx_load(HdsGxGeom *g, const s32 *m)
{
    switch (g->mtxMode)
    {
    case 0: memcpy(g->proj, m, 64); break;
    case 1: memcpy(g->pos, m, 64); break;
    case 2: memcpy(g->pos, m, 64); memcpy(g->vec, m, 64); break;
    default: memcpy(g->tex, m, 64); break;
    }
    if (g->mtxMode < 3) update_clip(g);
}

// C = M x C (GBATEK); MTX_SCALE leaves the vector matrix alone in mode 2.
static void mtx_mult(HdsGxGeom *g, const s32 *m, int scale)
{
    switch (g->mtxMode)
    {
    case 0: hds_gx_mtx_mult(g->proj, m, g->proj); break;
    case 1: hds_gx_mtx_mult(g->pos, m, g->pos); break;
    case 2:
        hds_gx_mtx_mult(g->pos, m, g->pos);
        if (!scale) hds_gx_mtx_mult(g->vec, m, g->vec);
        break;
    default: hds_gx_mtx_mult(g->tex, m, g->tex); break;
    }
    if (g->mtxMode < 3) update_clip(g);
}

// The four stack commands. Projection and texture stacks: one entry, 1-bit
// pointer, entry 1 mirrors entry 0 and sets the error flag. Position/vector:
// 31 entries (31 exists but sets the error flag), 6-bit pointer, 32-63
// mirror 0-31 (GBATEK "DS 3D Matrix Stack").
static void stack_op(HdsGxGeom *g, int cmd, u32 p)
{
    int idx;
    if (g->mtxMode == 0 || g->mtxMode == 3)
    {
        int *sp = g->mtxMode == 0 ? &g->projSp : &g->texSp;
        s32 *cur = g->mtxMode == 0 ? g->proj : g->tex;
        s32 *st = g->mtxMode == 0 ? g->projStack : g->texStack;
        switch (cmd)
        {
        case 0x11:   // PUSH: [S] = C, S += 1
            if (*sp & 1) g->stackError = 1;
            memcpy(st, cur, 64);
            *sp = (*sp + 1) & 1;
            break;
        case 0x12:   // POP: S -= 1 (parameter ignored), C = [S]
            *sp = (*sp - 1) & 1;
            if (*sp & 1) g->stackError = 1;
            memcpy(cur, st, 64);
            break;
        case 0x13: memcpy(st, cur, 64); break;    // STORE (parameter ignored)
        default: memcpy(cur, st, 64); break;      // RESTORE
        }
        if (g->mtxMode == 0) update_clip(g);
        return;
    }
    switch (cmd)
    {
    case 0x11:
        if (g->posSp >= 31) g->stackError = 1;
        idx = g->posSp & 31;
        memcpy(g->posStack[idx], g->pos, 64);
        memcpy(g->vecStack[idx], g->vec, 64);
        g->posSp = (g->posSp + 1) & 63;
        return;
    case 0x12:
        g->posSp = (g->posSp - sext(p, 6)) & 63;
        if (g->posSp >= 31) g->stackError = 1;
        idx = g->posSp & 31;
        memcpy(g->pos, g->posStack[idx], 64);
        memcpy(g->vec, g->vecStack[idx], 64);
        break;
    case 0x13:
        idx = p & 31;
        if (idx == 31) g->stackError = 1;
        memcpy(g->posStack[idx], g->pos, 64);
        memcpy(g->vecStack[idx], g->vec, 64);
        return;
    default:
        idx = p & 31;
        if (idx == 31) g->stackError = 1;
        memcpy(g->pos, g->posStack[idx], 64);
        memcpy(g->vec, g->vecStack[idx], 64);
        break;
    }
    update_clip(g);
}

// ---------------------------------------------------------------------------
// Shadow (hds_gx.h): the matrix mode, POLYGON_ATTR and the stack pointers /
// error flag exactly as hds_gx_geom_exec leaves them (the same rules as
// stack_op above, without the matrices).

void hds_gx_shadow_from(HdsGxShadow *s, const HdsGxGeom *g)
{
    s->mtxMode = g->mtxMode;
    s->projSp = g->projSp;
    s->texSp = g->texSp;
    s->posSp = g->posSp;
    s->stackError = g->stackError;
    s->attrPending = g->attrPending;
    s->attr = g->attr;
}

int hds_gx_shadow_same(const HdsGxShadow *s, const HdsGxGeom *g)
{
    return s->mtxMode == g->mtxMode && s->projSp == g->projSp && s->texSp == g->texSp && s->posSp == g->posSp &&
           s->stackError == g->stackError && s->attrPending == g->attrPending && s->attr == g->attr;
}

void hds_gx_shadow_exec(HdsGxShadow *s, int cmd, const u32 *p)
{
    switch (cmd)
    {
    case 0x10: s->mtxMode = (int)(p[0] & 3); return;
    case 0x29: s->attrPending = p[0]; return;
    case 0x40: s->attr = s->attrPending; return;
    case 0x11: case 0x12: case 0x13: case 0x14: break;
    default: return;
    }
    if (s->mtxMode == 0 || s->mtxMode == 3)
    {
        int *sp = s->mtxMode == 0 ? &s->projSp : &s->texSp;
        if (cmd == 0x11)
        {
            if (*sp & 1) s->stackError = 1;
            *sp = (*sp + 1) & 1;
        }
        else if (cmd == 0x12)
        {
            *sp = (*sp - 1) & 1;
            if (*sp & 1) s->stackError = 1;
        }
        return;
    }
    switch (cmd)
    {
    case 0x11:
        if (s->posSp >= 31) s->stackError = 1;
        s->posSp = (s->posSp + 1) & 63;
        return;
    case 0x12:
        s->posSp = (s->posSp - sext(p[0], 6)) & 63;
        if (s->posSp >= 31) s->stackError = 1;
        return;
    default:
        if ((p[0] & 31) == 31) s->stackError = 1;
        return;
    }
}

// ---------------------------------------------------------------------------
// Vertex attributes

// 5-bit colour to the 9-bit interpolation precision: c * 16 + 15 (0 stays 0)
static s32 c5to9(u32 c5) { return c5 ? (s32)(c5 * 16 + 15) : 0; }

static void set_color(HdsGxGeom *g, u32 c)
{
    g->cr = c5to9(c & 31);
    g->cg = c5to9((c >> 5) & 31);
    g->cb = c5to9((c >> 10) & 31);
}

static s32 tc16(s64 v) { return (s32)(s16)(u16)(v & 0xFFFF); }

static void texcoord(HdsGxGeom *g, u32 p)
{
    g->rawS = sext(p & 0xFFFF, 16);
    g->rawT = sext(p >> 16, 16);
    if ((g->texParam >> 30) == 1)
    {
        // (S T 1/16 1/16) x texture matrix, 1.11.4 result
        const s32 *m = g->tex;
        g->texS = tc16(((s64)g->rawS * m[0] + (s64)g->rawT * m[4] + m[8] + m[12]) >> 12);
        g->texT = tc16(((s64)g->rawS * m[1] + (s64)g->rawT * m[5] + m[9] + m[13]) >> 12);
    }
    else
    {
        g->texS = g->rawS;
        g->texT = g->rawT;
    }
}

// (Scalars rather than small arrays: on Xenon, an accumulator kept in a
// stack array reloads its own store at every step.)
static HDS_NOINLINE void normal(HdsGxGeom *g, u32 p)
{
    s32 n9x = sext(p, 10), n9y = sext(p >> 10, 10), n9z = sext(p >> 20, 10), nx, ny, nz;
    u32 speEmi = g->speEmi, difAmb = g->difAmb;
    s32 emiR = (s32)((speEmi >> 16) & 31), emiG = (s32)((speEmi >> 21) & 31), emiB = (s32)((speEmi >> 26) & 31);
    s32 speR = (s32)(speEmi & 31), speG = (s32)((speEmi >> 5) & 31), speB = (s32)((speEmi >> 10) & 31);
    s32 difR = (s32)(difAmb & 31), difG = (s32)((difAmb >> 5) & 31), difB = (s32)((difAmb >> 10) & 31);
    s32 ambR = (s32)((difAmb >> 16) & 31), ambG = (s32)((difAmb >> 21) & 31), ambB = (s32)((difAmb >> 26) & 31);
    s32 colR = emiR << 13, colG = emiG << 13, colB = emiB << 13;   // accumulate with 13 fractional bits
    const s32 *vec = g->vec;
    int i;
    if ((g->texParam >> 30) == 2)
    {
        // texture coordinates from the normal (before the vector matrix):
        // (Nx Ny Nz 1.0) x texture matrix with S, T in the bottom row
        const s32 *m = g->tex;
        g->texS = tc16((((s64)n9x * m[0] + (s64)n9y * m[4] + (s64)n9z * m[8]) >> 21) + g->rawS);
        g->texT = tc16((((s64)n9x * m[1] + (s64)n9y * m[5] + (s64)n9z * m[9]) >> 21) + g->rawT);
    }
    nx = (s32)(((s64)(n9x << 3) * vec[0] + (s64)(n9y << 3) * vec[4] + (s64)(n9z << 3) * vec[8]) >> 12);
    ny = (s32)(((s64)(n9x << 3) * vec[1] + (s64)(n9y << 3) * vec[5] + (s64)(n9z << 3) * vec[9]) >> 12);
    nz = (s32)(((s64)(n9x << 3) * vec[2] + (s64)(n9y << 3) * vec[6] + (s64)(n9z << 3) * vec[10]) >> 12);
    for (i = 0; i < 4; i++)
    {
        s32 d, sh, lr, lg, lb;
        u32 lc;
        if (!(g->attr & (1u << i))) continue;
        d = (s32)(-((s64)g->lightDir[i][0] * nx + (s64)g->lightDir[i][1] * ny + (s64)g->lightDir[i][2] * nz) >> 12);
        if (d < 0) d = 0;
        if (d > 0x1000) d = 0x1000;
        sh = (s32)(-((s64)g->halfDir[i][0] * nx + (s64)g->halfDir[i][1] * ny + (s64)g->halfDir[i][2] * nz) >> 12);
        if (sh < 0) sh = 0;
        if (sh > 0x1000) sh = 0x1000;
        sh = (sh * sh) >> 12;                  // shininess level, 1.12
        sh = sh >= 0x1000 ? 127 : (sh >> 5);   // table index
        sh = (speEmi & 0x8000) ? g->shininess[sh] : sh << 1;   // disabled table: linear
        lc = g->lightColor[i];
        lr = (s32)(lc & 31);
        lg = (s32)((lc >> 5) & 31);
        lb = (s32)((lc >> 10) & 31);
        // specular 5 x 5 x 8 bits (13 fractional bits), diffuse 5 x 5 x 12 bits, ambient 5 x 5 bits
        colR += speR * lr * sh;
        colR += (difR * lr * d) >> 4;
        colR += (ambR * lr) << 8;
        colG += speG * lg * sh;
        colG += (difG * lg * d) >> 4;
        colG += (ambG * lg) << 8;
        colB += speB * lb * sh;
        colB += (difB * lb * d) >> 4;
        colB += (ambB * lb) << 8;
    }
    colR >>= 13;
    colG >>= 13;
    colB >>= 13;
    g->cr = c5to9((u32)(colR > 31 ? 31 : colR));
    g->cg = c5to9((u32)(colG > 31 ? 31 : colG));
    g->cb = c5to9((u32)(colB > 31 ? 31 : colB));
}

static void light_vector(HdsGxGeom *g, u32 p)
{
    int l = (int)(p >> 30), i;
    s32 v[3];
    v[0] = sext(p, 10) << 3;
    v[1] = sext(p >> 10, 10) << 3;
    v[2] = sext(p >> 20, 10) << 3;
    for (i = 0; i < 3; i++)
        g->lightDir[l][i] = (s32)(((s64)v[0] * g->vec[0 + i] + (s64)v[1] * g->vec[4 + i] + (s64)v[2] * g->vec[8 + i]) >> 12);
    // half vector: (light + line of sight (0, 0, -1.0)) / 2
    g->halfDir[l][0] = g->lightDir[l][0] >> 1;
    g->halfDir[l][1] = g->lightDir[l][1] >> 1;
    g->halfDir[l][2] = (g->lightDir[l][2] - 0x1000) >> 1;
}

// ---------------------------------------------------------------------------
// Polygons

// Inside test against one of the six planes: 0/1 x >= -w / x <= w, 2/3 y,
// 4/5 z (near, far).
static int inside(const HdsGxVertex *v, int plane)
{
    s32 c = plane < 2 ? v->x : plane < 4 ? v->y : v->z;
    return (plane & 1) ? c <= v->w : c >= -v->w;
}

static s32 lerp(s32 a, s32 b, s64 num, s64 den) { return a + (s32)(((s64)(b - a) * num) / den); }

// The point of edge in -> out on the plane, interpolated from the inside vertex.
static void intersect(HdsGxVertex *o, const HdsGxVertex *in, const HdsGxVertex *out, int plane)
{
    s32 ci = plane < 2 ? in->x : plane < 4 ? in->y : in->z;
    s32 co = plane < 2 ? out->x : plane < 4 ? out->y : out->z;
    s64 di, dout, num, den;
    if (plane & 1) { di = (s64)in->w - ci; dout = (s64)out->w - co; }
    else { di = (s64)in->w + ci; dout = (s64)out->w + co; }
    num = di;
    den = di - dout;
    if (den == 0) den = 1;
    o->x = lerp(in->x, out->x, num, den);
    o->y = lerp(in->y, out->y, num, den);
    o->z = lerp(in->z, out->z, num, den);
    o->w = lerp(in->w, out->w, num, den);
    o->r = lerp(in->r, out->r, num, den);
    o->g = lerp(in->g, out->g, num, den);
    o->b = lerp(in->b, out->b, num, den);
    o->s = lerp(in->s, out->s, num, den);
    o->t = lerp(in->t, out->t, num, den);
    // exactly on the plane
    {
        s32 c = (plane & 1) ? o->w : -o->w;
        if (plane < 2) o->x = c;
        else if (plane < 4) o->y = c;
        else o->z = c;
    }
}

// Clips a polygon against the view volume (planes z, x, y). farClip: clip
// against the far plane too (else the caller has rejected such polygons).
// Returns the new vertex count (0: fully outside).
static int clip_polygon(HdsGxVertex *v, int n, int farClip)
{
    static const int order[6] = { 4, 5, 0, 1, 2, 3 };
    HdsGxVertex tmp[HDS_GX_POLY_MAXV + 2];
    int k, i;
    for (k = 0; k < 6; k++)
    {
        int plane = order[k], m = 0, any = 0;
        if (plane == 5 && !farClip) continue;
        for (i = 0; i < n; i++)
            if (!inside(&v[i], plane)) { any = 1; break; }
        if (!any) continue;
        for (i = 0; i < n; i++)
        {
            const HdsGxVertex *a = &v[i], *b = &v[(i + 1) % n];
            int ia = inside(a, plane), ib = inside(b, plane);
            if (ia && m < HDS_GX_POLY_MAXV) tmp[m++] = *a;
            if (ia != ib && m < HDS_GX_POLY_MAXV)
            {
                if (ia) intersect(&tmp[m], a, b, plane);
                else intersect(&tmp[m], b, a, plane);
                m++;
            }
        }
        n = m;
        if (n == 0) return 0;
        memcpy(v, tmp, sizeof(HdsGxVertex) * (size_t)n);
    }
    return n;
}

// Facing from the clip coordinates (x, y, w) of three vertices: the sign of
// the determinant, i.e. of the screen-space cross product times w0*w1*w2.
// Values are scaled down first so the products fit in 64 bits.
static HDS_INLINE int facing(const HdsGxVertex *a, const HdsGxVertex *b, const HdsGxVertex *c)
{
    s64 ax = (s64)b->x - a->x, ay = (s64)b->y - a->y, aw = (s64)b->w - a->w;
    s64 bx = (s64)c->x - a->x, by = (s64)c->y - a->y, bw = (s64)c->w - a->w;
    s64 vx = a->x, vy = a->y, vw = a->w, cx, cy, cw, m, d;
    int sh = 0;
    m = 0;
    if ((ax < 0 ? -ax : ax) > m) m = ax < 0 ? -ax : ax;
    if ((ay < 0 ? -ay : ay) > m) m = ay < 0 ? -ay : ay;
    if ((aw < 0 ? -aw : aw) > m) m = aw < 0 ? -aw : aw;
    if ((bx < 0 ? -bx : bx) > m) m = bx < 0 ? -bx : bx;
    if ((by < 0 ? -by : by) > m) m = by < 0 ? -by : by;
    if ((bw < 0 ? -bw : bw) > m) m = bw < 0 ? -bw : bw;
    while ((m >> sh) > 0x7FFF) sh++;
    ax >>= sh; ay >>= sh; aw >>= sh; bx >>= sh; by >>= sh; bw >>= sh;
    cx = ay * bw - aw * by;
    cy = aw * bx - ax * bw;
    cw = ax * by - ay * bx;
    m = 0;
    if ((vx < 0 ? -vx : vx) > m) m = vx < 0 ? -vx : vx;
    if ((vy < 0 ? -vy : vy) > m) m = vy < 0 ? -vy : vy;
    if ((vw < 0 ? -vw : vw) > m) m = vw < 0 ? -vw : vw;
    sh = 0;
    while ((m >> sh) > 0x3FFFFFFF) sh++;
    vx >>= sh; vy >>= sh; vw >>= sh;
    d = cx * vx + cy * vy + cw * vw;
    return d > 0 ? 1 : d < 0 ? -1 : 0;
}

// Screen position and depth of a vertex (clip coordinates x, y, z, w)
static HDS_INLINE void viewport_xform(const HdsGxGeom *g, s32 x, s32 y, s32 z, s32 w32, int wbuf, s32 *sx, s32 *sy, s32 *depth)
{
    s32 x1 = (s32)(g->viewport & 0xFF), y1 = (s32)((g->viewport >> 8) & 0xFF);
    s32 x2 = (s32)((g->viewport >> 16) & 0xFF), y2 = (s32)(g->viewport >> 24);
    s32 vw = (x2 - x1 + 1) & 0x1FF, vh = (y2 - y1 + 1) & 0xFF;
    s64 w = w32;
    if (w <= 0)
    {
        *sx = x1 & 0x1FF;
        *sy = (191 - y2) & 0xFF;
        *depth = 0;
        return;
    }
    *sx = (s32)((((s64)x + w) * vw) / (2 * w) + x1) & 0x1FF;
    *sy = (s32)((((s64)w - y) * vh) / (2 * w) + (191 - y2)) & 0xFF;
    if (wbuf)
        *depth = w32 > 0xFFFFFF ? 0xFFFFFF : w32;
    else
    {
        s64 zz = (((s64)z << 14) / w) + 0x3FFF;
        if (zz < 0) zz = 0;
        if (zz > 0x7FFF) zz = 0x7FFF;
        *depth = (s32)(zz << 9);
    }
}

// A polygon is complete: cull, clip, store. in[] in polygon order; `odd`:
// odd triangle of a strip (reversed winding); `strip`: a strip polygon, whose
// first two vertices are the previous one's stored ones (g->shared) when neither
// was clipped. New vertices go straight to vertex RAM (the slots after nverts:
// a rejected polygon leaves them unused); clipped ones through v[].
static HDS_INLINE void emit(HdsGxGeom *g, const HdsGxVertex *const *in, int n, int odd, int strip)
{
    HdsGxVertex v[HDS_GX_POLY_MAXV + 2];
    const HdsGxVertex *src[HDS_GX_POLY_MAXV];
    s32 sxs[HDS_GX_POLY_MAXV], sys[HDS_GX_POLY_MAXV], ws[HDS_GX_POLY_MAXV];
    u32 attr = g->attr;
    int f = facing(in[0], in[1], in[2]), fraw = f, i, clipped = 0, need, reuse, wbuf, nv0;
    HdsGxPoly *p;
    HdsGxVertex *dst;
    if (odd) f = -f;
    // line segments (no area) are always rendered
    if (f > 0 && !(attr & 0x80)) goto reject;
    if (f < 0 && !(attr & 0x40)) goto reject;
    // far plane: polygons crossing it are hidden unless POLYGON_ATTR bit 12
    if (!(attr & 0x1000))
        for (i = 0; i < n; i++)
            if (in[i]->z > in[i]->w) goto reject;
    for (i = 0; i < n && !clipped; i++)
    {
        const HdsGxVertex *a = in[i];
        if (a->x < -a->w || a->x > a->w || a->y < -a->w || a->y > a->w || a->z < -a->w || a->z > a->w) clipped = 1;
    }
    if (clipped)
    {
        for (i = 0; i < n; i++) v[i] = *in[i];
        n = clip_polygon(v, n, 1);
        if (n < 3) goto reject;
        for (i = 0; i < n; i++) src[i] = &v[i];
    }
    else
        for (i = 0; i < n; i++) src[i] = in[i];
    reuse = (strip && !clipped && g->shared[0] >= 0) ? 2 : 0;
    need = n - reuse;
    if (g->npolys >= HDS_GX_MAX_POLYS || g->nverts + need > HDS_GX_MAX_VERTS)
    {
        g->overflow = 1;
        goto reject;
    }
    wbuf = (int)((g->swapFlags >> 1) & 1);
    nv0 = g->nverts;
    dst = &g->verts[nv0];
    for (i = 0; i < reuse; i++)
    {
        const HdsGxVertex *r = &g->verts[g->shared[i]];
        sxs[i] = r->sx;
        sys[i] = r->sy;
        ws[i] = r->w;
    }
    for (i = reuse; i < n; i++)
    {
        const HdsGxVertex *a = src[i];
        HdsGxVertex *d = &dst[i - reuse];
        s32 x = a->x, y = a->y, z = a->z, w = a->w, sx, sy, depth;
        viewport_xform(g, x, y, z, w, wbuf, &sx, &sy, &depth);
        d->x = x; d->y = y; d->z = z; d->w = w;
        d->sx = sx; d->sy = sy; d->depth = depth;
        d->r = a->r; d->g = a->g; d->b = a->b;
        d->s = a->s; d->t = a->t;
        sxs[i] = sx;
        sys[i] = sy;
        ws[i] = w;
    }
    // 0-dot polygons behind DISP_1DOT_DEPTH (POLYGON_ATTR bit 13 clear)
    if (!(attr & 0x2000))
    {
        int same = 1, far = 1;
        for (i = 1; i < n; i++)
            if (sxs[i] != sxs[0] || sys[i] != sys[0]) same = 0;
        for (i = 0; i < n; i++)
            if (ws[i] <= ((s32)g->dot1Depth << 9) + 0x1FF) far = 0;
        if (same && far) goto reject;
    }
    p = &g->polys[g->npolys++];
    {
        s32 ytop = 255, ybot = 0;
        for (i = 0; i < n; i++)
        {
            p->v[i] = (u16)(i < reuse ? g->shared[i] : nv0 + i - reuse);
            if (sys[i] < ytop) ytop = sys[i];
            if (sys[i] > ybot) ybot = sys[i];
        }
        p->ytop = ytop;
        p->ybot = ybot;
    }
    g->nverts = nv0 + need;
    p->nv = (u8)n;
    p->front = f >= 0 ? 1 : 0;
    p->wbuffer = (u8)wbuf;
    p->cw = (u8)(fraw < 0);   // y up in clip space: negative = clockwise on screen
    p->attr = attr;
    p->tex = g->texParam;
    p->pltt = g->pltt;
    // shared vertices for the next strip polygon
    if (strip && !clipped)
    {
        if (g->prim == 2) { g->shared[0] = p->v[1]; g->shared[1] = p->v[2]; }
        else { g->shared[0] = p->v[3]; g->shared[1] = p->v[2]; }
    }
    else
        g->shared[0] = g->shared[1] = -1;
    return;
reject:
    g->shared[0] = g->shared[1] = -1;
}

// The vertex coordinates come as arguments (the caller has just stored them
// in g->vx/vy/vz: reading them back would be a load-hit-store on Xenon, and
// the stores into g->pend below would force reloads).
static HDS_NOINLINE void vertex(HdsGxGeom *g, s32 vx, s32 vy, s32 vz)
{
    HdsGxVertex *v;
    const s32 *m;
    const HdsGxVertex *q[4];
    int b, n, odd = 0, strip = 0;
    if ((g->texParam >> 30) == 3)
    {
        const s32 *t = g->tex;
        g->texS = tc16((((s64)vx * t[0] + (s64)vy * t[4] + (s64)vz * t[8]) >> 24) + g->rawS);
        g->texT = tc16((((s64)vx * t[1] + (s64)vy * t[5] + (s64)vz * t[9]) >> 24) + g->rawT);
    }
    if (!g->inList) return;
    m = clip_mtx(g);
    // pend[] as a ring: the polygon's vertex k is pend[(pendBase + k) & 3] (a strip moves the base
    // instead of copying its last vertices to the front)
    b = g->pendBase;
    v = &g->pend[(b + g->npend++) & 3];
    v->x = (s32)(((s64)vx * m[0] + (s64)vy * m[4] + (s64)vz * m[8] + ((s64)m[12] << 12)) >> 12);
    v->y = (s32)(((s64)vx * m[1] + (s64)vy * m[5] + (s64)vz * m[9] + ((s64)m[13] << 12)) >> 12);
    v->z = (s32)(((s64)vx * m[2] + (s64)vy * m[6] + (s64)vz * m[10] + ((s64)m[14] << 12)) >> 12);
    v->w = (s32)(((s64)vx * m[3] + (s64)vy * m[7] + (s64)vz * m[11] + ((s64)m[15] << 12)) >> 12);
    v->r = g->cr;
    v->g = g->cg;
    v->b = g->cb;
    v->s = g->texS;
    v->t = g->texT;
    v->sx = v->sy = v->depth = 0;
    g->stripN++;
    q[0] = &g->pend[b & 3];
    q[1] = &g->pend[(b + 1) & 3];
    q[2] = &g->pend[(b + 2) & 3];
    q[3] = &g->pend[(b + 3) & 3];
    // (one emit call site: inlined, one register save for both)
    n = 0;
    switch (g->prim)
    {
    case 0:
        if (g->npend == 3) { n = 3; g->npend = 0; }
        break;
    case 1:
        if (g->npend == 4) { n = 4; g->npend = 0; }
        break;
    case 2:
        if (g->npend == 3)
        {
            n = 3;
            odd = g->stripPolys & 1;
            strip = 1;
            g->stripPolys++;
            g->pendBase = (b + 1) & 3;
            g->npend = 2;
        }
        break;
    default:
        if (g->npend == 4)
        {
            // quad strip: vertices 0 1 3 2
            const HdsGxVertex *t = q[2];
            q[2] = q[3];
            q[3] = t;
            n = 4;
            strip = 1;
            g->stripPolys++;
            g->pendBase = (b + 2) & 3;
            g->npend = 2;
        }
        break;
    }
    if (n) emit(g, q, n, odd, strip);
}

// ---------------------------------------------------------------------------
// Box test: are parts of the box's faces inside the view volume?

static int box_test(HdsGxGeom *g, const u32 *p)
{
    static const u8 faces[6][4] = { { 0, 1, 3, 2 }, { 4, 5, 7, 6 }, { 0, 1, 5, 4 }, { 2, 3, 7, 6 }, { 0, 2, 6, 4 }, { 1, 3, 7, 5 } };
    s32 bx = sext(p[0], 16), by = sext(p[0] >> 16, 16), bz = sext(p[1], 16);
    s32 w = sext(p[1] >> 16, 16), h = sext(p[2], 16), d = sext(p[2] >> 16, 16);
    HdsGxVertex c[8];
    const s32 *m = hds_gx_clip(g);
    int i, f;
    memset(c, 0, sizeof(c));
    for (i = 0; i < 8; i++)
    {
        s64 x = bx + ((i & 1) ? w : 0), y = by + ((i & 2) ? h : 0), z = bz + ((i & 4) ? d : 0);
        c[i].x = (s32)((x * m[0] + y * m[4] + z * m[8] + ((s64)m[12] << 12)) >> 12);
        c[i].y = (s32)((x * m[1] + y * m[5] + z * m[9] + ((s64)m[13] << 12)) >> 12);
        c[i].z = (s32)((x * m[2] + y * m[6] + z * m[10] + ((s64)m[14] << 12)) >> 12);
        c[i].w = (s32)((x * m[3] + y * m[7] + z * m[11] + ((s64)m[15] << 12)) >> 12);
    }
    for (f = 0; f < 6; f++)
    {
        HdsGxVertex v[HDS_GX_POLY_MAXV + 2];
        int k, far = 0;
        for (k = 0; k < 4; k++)
        {
            v[k] = c[faces[f][k]];
            if (v[k].z > v[k].w) far = 1;
        }
        if (far && !(g->attr & 0x1000)) continue;
        if (clip_polygon(v, 4, 1) > 0) return 1;
    }
    return 0;
}

// ---------------------------------------------------------------------------

void hds_gx_geom_reset(HdsGxGeom *g)
{
    HdsGxPoly *polys = g->polys;
    HdsGxVertex *verts = g->verts;
    memset(g, 0, sizeof(*g));
    g->polys = polys;
    g->verts = verts;
    mtx_identity(g->proj);
    mtx_identity(g->pos);
    mtx_identity(g->vec);
    mtx_identity(g->tex);
    mtx_identity(g->clip);
    g->shared[0] = g->shared[1] = -1;
    g->dot1Depth = 0x7FFF;   // power-on value: not documented, the oracle starts "most distant"
}

// The other commands (out of line: their matrix temporaries make a long prologue)
static HDS_NOINLINE void exec_other(HdsGxGeom *g, int cmd, const u32 *p)
{
    s32 m[16];
    int i;
    switch (cmd)
    {
    case 0x10: g->mtxMode = (int)(p[0] & 3); return;
    case 0x11: case 0x12: case 0x13: case 0x14: stack_op(g, cmd, p[0]); return;
    case 0x15: mtx_identity(m); mtx_load(g, m); return;
    case 0x16: for (i = 0; i < 16; i++) m[i] = (s32)p[i]; mtx_load(g, m); return;
    case 0x17:
    case 0x19:
        for (i = 0; i < 4; i++)
        {
            m[i * 4 + 0] = (s32)p[i * 3 + 0];
            m[i * 4 + 1] = (s32)p[i * 3 + 1];
            m[i * 4 + 2] = (s32)p[i * 3 + 2];
            m[i * 4 + 3] = i == 3 ? 0x1000 : 0;
        }
        if (cmd == 0x17) mtx_load(g, m);
        else mtx_mult(g, m, 0);
        return;
    case 0x18: for (i = 0; i < 16; i++) m[i] = (s32)p[i]; mtx_mult(g, m, 0); return;
    case 0x1A:
        mtx_identity(m);
        for (i = 0; i < 3; i++)
        {
            m[i * 4 + 0] = (s32)p[i * 3 + 0];
            m[i * 4 + 1] = (s32)p[i * 3 + 1];
            m[i * 4 + 2] = (s32)p[i * 3 + 2];
        }
        mtx_mult(g, m, 0);
        return;
    case 0x1B:
        mtx_identity(m);
        m[0] = (s32)p[0];
        m[5] = (s32)p[1];
        m[10] = (s32)p[2];
        mtx_mult(g, m, 1);
        return;
    case 0x1C:
        mtx_identity(m);
        m[12] = (s32)p[0];
        m[13] = (s32)p[1];
        m[14] = (s32)p[2];
        mtx_mult(g, m, 0);
        return;
    case 0x29: g->attrPending = p[0]; return;
    case 0x2A: g->texParam = p[0]; return;
    case 0x2B: g->pltt = p[0] & 0x1FFF; return;
    case 0x30:
        g->difAmb = p[0];
        if (p[0] & 0x8000) set_color(g, p[0]);
        return;
    case 0x31: g->speEmi = p[0]; return;
    case 0x32: light_vector(g, p[0]); return;
    case 0x33: g->lightColor[p[0] >> 30] = p[0] & 0x7FFF; return;
    case 0x34:
        for (i = 0; i < 32; i++)
        {
            g->shininess[i * 4 + 0] = (u8)p[i];
            g->shininess[i * 4 + 1] = (u8)(p[i] >> 8);
            g->shininess[i * 4 + 2] = (u8)(p[i] >> 16);
            g->shininess[i * 4 + 3] = (u8)(p[i] >> 24);
        }
        return;
    case 0x40:
        g->prim = (int)(p[0] & 3);
        g->attr = g->attrPending;
        g->inList = 1;
        g->npend = 0;
        g->pendBase = 0;
        g->stripN = 0;
        g->stripPolys = 0;
        g->shared[0] = g->shared[1] = -1;
        return;
    case 0x41: return;   // END_VTXS: no effect on the hardware
    case 0x60: g->viewport = p[0]; return;
    case 0x70: g->boxResult = box_test(g, p); return;
    case 0x71:
    {
        const s32 *c = hds_gx_clip(g);
        g->vx = sext(p[0], 16);
        g->vy = sext(p[0] >> 16, 16);
        g->vz = sext(p[1], 16);
        for (i = 0; i < 4; i++)
            g->posResult[i] = (s32)(((s64)g->vx * c[i] + (s64)g->vy * c[4 + i] + (s64)g->vz * c[8 + i] +
                                     ((s64)c[12 + i] << 12)) >> 12);
        return;
    }
    case 0x72:
    {
        s32 v[3];
        v[0] = sext(p[0], 10) << 3;
        v[1] = sext(p[0] >> 10, 10) << 3;
        v[2] = sext(p[0] >> 20, 10) << 3;
        for (i = 0; i < 3; i++)
            g->vecResult[i] = (s32)(((s64)v[0] * g->vec[0 + i] + (s64)v[1] * g->vec[4 + i] + (s64)v[2] * g->vec[8 + i]) >> 12);
        return;
    }
    default: return;   // SWAP_BUFFERS is handled by the FIFO side (hds_gpu3d.cpp)
    }
}

// The frequent commands (colour, normal, texture coordinates, vertices) dispatched here; the rest in exec_other
void hds_gx_geom_exec(HdsGxGeom *g, int cmd, const u32 *p)
{
    switch (cmd)
    {
    case 0x20: set_color(g, p[0]); return;
    case 0x21: normal(g, p[0]); return;
    case 0x22: texcoord(g, p[0]); return;
    case 0x23:
        {
            s32 x = sext(p[0], 16), y = sext(p[0] >> 16, 16), z = sext(p[1], 16);
            g->vx = x;
            g->vy = y;
            g->vz = z;
            vertex(g, x, y, z);
        }
        return;
    case 0x24:
        {
            s32 x = sext(p[0], 10) << 6, y = sext(p[0] >> 10, 10) << 6, z = sext(p[0] >> 20, 10) << 6;
            g->vx = x;
            g->vy = y;
            g->vz = z;
            vertex(g, x, y, z);
        }
        return;
    case 0x25: g->vx = sext(p[0], 16); g->vy = sext(p[0] >> 16, 16); vertex(g, g->vx, g->vy, g->vz); return;
    case 0x26: g->vx = sext(p[0], 16); g->vz = sext(p[0] >> 16, 16); vertex(g, g->vx, g->vy, g->vz); return;
    case 0x27: g->vy = sext(p[0], 16); g->vz = sext(p[0] >> 16, 16); vertex(g, g->vx, g->vy, g->vz); return;
    case 0x28:
        {
            s32 x = sext((u32)(g->vx + sext(p[0], 10)), 16), y = sext((u32)(g->vy + sext(p[0] >> 10, 10)), 16);
            s32 z = sext((u32)(g->vz + sext(p[0] >> 20, 10)), 16);
            g->vx = x;
            g->vy = y;
            g->vz = z;
            vertex(g, x, y, z);
        }
        return;
    default: exec_other(g, cmd, p); return;
    }
}

// ---------------------------------------------------------------------------
// Save states

void hds_gx_verts_state(HdsStateIO *io, HdsGxVertex *v, u32 n)
{
    u32 i;
    for (i = 0; i < n; i++)
    {
        HdsGxVertex *x = &v[i];
        hds_sio_s32(io, &x->x);
        hds_sio_s32(io, &x->y);
        hds_sio_s32(io, &x->z);
        hds_sio_s32(io, &x->w);
        hds_sio_s32(io, &x->sx);
        hds_sio_s32(io, &x->sy);
        hds_sio_s32(io, &x->depth);
        hds_sio_s32(io, &x->r);
        hds_sio_s32(io, &x->g);
        hds_sio_s32(io, &x->b);
        hds_sio_s32(io, &x->s);
        hds_sio_s32(io, &x->t);
    }
}

void hds_gx_polys_state(HdsStateIO *io, HdsGxPoly *p, u32 n)
{
    u32 i, k;
    for (i = 0; i < n; i++)
    {
        HdsGxPoly *q = &p[i];
        int nv = q->nv;
        hds_sio_range(io, &nv, 0, HDS_GX_POLY_MAXV);
        if (hds_sio_loading(io)) q->nv = (u8)nv;
        for (k = 0; k < HDS_GX_POLY_MAXV; k++)
        {
            int v = q->v[k];
            hds_sio_range(io, &v, 0, HDS_GX_MAX_VERTS - 1);
            if (hds_sio_loading(io)) q->v[k] = (u16)v;
        }
        hds_sio_u8(io, &q->front);
        hds_sio_u8(io, &q->wbuffer);
        hds_sio_u8(io, &q->cw);
        hds_sio_u32(io, &q->attr);
        hds_sio_u32(io, &q->tex);
        hds_sio_u32(io, &q->pltt);
        hds_sio_s32(io, &q->ytop);
        hds_sio_s32(io, &q->ybot);
    }
}

void hds_gx_geom_state(HdsStateIO *io, HdsGxGeom *g)
{
    int i;
    hds_sio_s32s(io, g->proj, 16);
    hds_sio_s32s(io, g->pos, 16);
    hds_sio_s32s(io, g->vec, 16);
    hds_sio_s32s(io, g->tex, 16);
    if (io->mode == HDS_SIO_SAVE) hds_gx_clip(g);   // saved up to date
    hds_sio_s32s(io, g->clip, 16);
    if (hds_sio_loading(io)) g->clipDirty = 0;
    hds_sio_s32s(io, g->projStack, 16);
    hds_sio_s32s(io, g->texStack, 16);
    for (i = 0; i < 32; i++) hds_sio_s32s(io, g->posStack[i], 16);
    for (i = 0; i < 32; i++) hds_sio_s32s(io, g->vecStack[i], 16);
    hds_sio_range(io, &g->projSp, 0, 1);
    hds_sio_range(io, &g->posSp, 0, 63);
    hds_sio_range(io, &g->texSp, 0, 1);
    hds_sio_range(io, &g->mtxMode, 0, 3);
    hds_sio_int(io, &g->stackError);
    hds_sio_s32(io, &g->vx);
    hds_sio_s32(io, &g->vy);
    hds_sio_s32(io, &g->vz);
    hds_sio_s32(io, &g->cr);
    hds_sio_s32(io, &g->cg);
    hds_sio_s32(io, &g->cb);
    hds_sio_s32(io, &g->rawS);
    hds_sio_s32(io, &g->rawT);
    hds_sio_s32(io, &g->texS);
    hds_sio_s32(io, &g->texT);
    hds_sio_u32(io, &g->difAmb);
    hds_sio_u32(io, &g->speEmi);
    for (i = 0; i < 4; i++) hds_sio_s32s(io, g->lightDir[i], 3);
    for (i = 0; i < 4; i++) hds_sio_s32s(io, g->halfDir[i], 3);
    hds_sio_u32s(io, g->lightColor, 4);
    hds_sio_raw(io, g->shininess, 128);
    hds_sio_u32(io, &g->attrPending);
    hds_sio_u32(io, &g->attr);
    hds_sio_u32(io, &g->texParam);
    hds_sio_u32(io, &g->pltt);
    hds_sio_range(io, &g->prim, 0, 3);
    hds_sio_int(io, &g->inList);
    if (g->pendBase)
    {
        // (the state holds them in polygon order)
        HdsGxVertex t[4];
        for (i = 0; i < 4; i++) t[i] = g->pend[(g->pendBase + i) & 3];
        memcpy(g->pend, t, sizeof(t));
        g->pendBase = 0;
    }
    hds_gx_verts_state(io, g->pend, 4);
    hds_sio_range(io, &g->npend, 0, 3);
    hds_sio_int(io, &g->stripN);
    hds_sio_int(io, &g->stripPolys);
    hds_sio_range(io, &g->shared[0], -1, HDS_GX_MAX_VERTS - 1);
    hds_sio_range(io, &g->shared[1], -1, HDS_GX_MAX_VERTS - 1);
    hds_sio_u32(io, &g->viewport);
    hds_sio_u16(io, &g->dot1Depth);
    hds_sio_u32(io, &g->swapFlags);
    hds_sio_int(io, &g->overflow);
    hds_sio_s32s(io, g->posResult, 4);
    hds_sio_s32s(io, g->vecResult, 3);
    hds_sio_int(io, &g->boxResult);
}
