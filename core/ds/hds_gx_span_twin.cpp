// HarissaDS - the GPU exact 3D path's per-pixel span math on the CPU: the
// shader kernel (hds_gx_span_kernel.hlsl) compiled as C++ (hds_gx.h).
#include "hds_gx.h"

#include <math.h>
#include <string.h>

int hds_gx_span_rcp_mode;

namespace gxsk
{
struct float4
{
    float x, y, z, w;
    float4() : x(0), y(0), z(0), w(0) {}
    float4(float a, float b, float c, float d) : x(a), y(b), z(c), w(d) {}
};

// The GPU's reciprocal is approximate: the twin's is correctly rounded, or
// off by one ulp either way, or by a relative 2^-16 either way (the kernel's
// results must not depend on it).
static float rcp_model(float d)
{
    volatile float r = 1.0f / d;
    float o = r;
    u32 b;
    memcpy(&b, &o, 4);
    switch (hds_gx_span_rcp_mode)
    {
    case 1: b++; memcpy(&o, &b, 4); break;
    case -1: b--; memcpy(&o, &b, 4); break;
    case 2: o = o * (1.0f + 1.0f / 65536.0f); break;
    case -2: o = o * (1.0f - 1.0f / 65536.0f); break;
    default: break;
    }
    return o;
}

#define FLOOR(x) floorf(x)
#define RCP(x) rcp_model(x)
#include "hds_gx_span_kernel.hlsl"
#undef FLOOR
#undef RCP

static float word(u32 w)
{
    float f;
    memcpy(&f, &w, 4);
    return f;
}
}

void hds_gx_span_model(const u32 *rec, int x, int wbuf, HdsGxSpanModel *o)
{
    using namespace gxsk;
    float4 R0(word(rec[0]), word(rec[1]), word(rec[2]), word(rec[3]));
    float4 R1(word(rec[4]), word(rec[5]), word(rec[6]), word(rec[7]));
    float4 R2(word(rec[8]), word(rec[9]), word(rec[10]), word(rec[11]));
    float4 R3(word(rec[12]), word(rec[13]), word(rec[14]), word(rec[15]));
    float fx = (float)x;
    float4 I, a, c;
    o->covered = sk_covered(R0, R1, fx) > 0.5f;
    o->big = 0;
    o->z = o->r = o->g = o->b = o->s = o->t = 0;
    o->cov = 31;
    o->edge = 0;
    if (!o->covered) return;
    I = sk_interp(R0, fx);
    a = sk_zst(I, R1, R2, R3, wbuf ? 1.0f : 0.0f);
    c = sk_rgb(I, R1, R2, R3);
    o->big = sk_big(R0, fx) > 0.5f;
    o->cov = (int)sk_cov(R1, R3, fx);
    o->edge = sk_edge(R0, R1, fx) > 0.5f;
    o->z = (s32)a.x;
    o->s = (s32)a.y;
    o->t = (s32)a.z;
    o->r = (s32)c.x;
    o->g = (s32)c.y;
    o->b = (s32)c.z;
}

void hds_gx_span_model_texel(u32 texParam, s32 s, s32 t, int *ss, int *tt)
{
    using namespace gxsk;
    *ss = (int)sk_texel((float)s, (float)((texParam >> 20) & 7), (float)((texParam >> 16) & 1), (float)((texParam >> 18) & 1));
    *tt = (int)sk_texel((float)t, (float)((texParam >> 23) & 7), (float)((texParam >> 17) & 1), (float)((texParam >> 19) & 1));
}

static int fog6(u32 c) { return c ? (int)c * 2 + 1 : 0; }

u32 hds_gx_fog_model(const HdsGxRenderRegs *rg, u32 color, s32 depth)
{
    using namespace gxsk;
    int shift = (rg->disp3dcnt >> 8) & 15, alphaOnly = (rg->disp3dcnt >> 6) & 1;
    float step = (float)(0x400 >> shift), istep = step > 0.5f ? 1.0f / step : 0.0f;
    float4 P = sk_fog_pos((float)depth, (float)(rg->fogOffset & 0x7FFF), step, istep);
    float d = sk_fog_density((float)(rg->fogTable[(int)P.x] & 127), (float)(rg->fogTable[(int)P.y] & 127), P.z, istep);
    float fa = P.w > 0.5f ? 31.0f : (float)((rg->fogColor >> 16) & 31);
    u32 r = color & 63, g = (color >> 6) & 63, b = (color >> 12) & 63;
    u32 a = (u32)sk_fog_mix(fa, (float)((color >> 18) & 31), d);
    if (!alphaOnly)
    {
        r = (u32)sk_fog_mix((float)fog6(rg->fogColor & 31), (float)r, d);
        g = (u32)sk_fog_mix((float)fog6((rg->fogColor >> 5) & 31), (float)g, d);
        b = (u32)sk_fog_mix((float)fog6((rg->fogColor >> 10) & 31), (float)b, d);
    }
    return r | (g << 6) | (b << 12) | (a << 18);
}

int hds_gx_aa_mix_model(int top, int cov, int below)
{
    return (int)gxsk::sk_aa_mix((float)top, (float)cov, (float)below);
}
