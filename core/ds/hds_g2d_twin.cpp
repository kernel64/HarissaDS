// HarissaDS - the GPU 2D path's twin on the CPU (hds_g2d_twin.h).
#include "hds_g2d_twin.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

// ---- the kernel's C++ prelude: what the HLSL side gets from the language and the samplers ----
namespace g2dk
{
struct float4
{
    float x, y, z, w;
    float4() : x(0), y(0), z(0), w(0) {}
    float4(float a, float b, float c, float d) : x(a), y(b), z(c), w(d) {}
};

// the textures the fetches read (set by the twin before each pass)
static const u32 *s_data;   // data texture, HDS_G2D_DATA_W x HDS_G2D_DATA_H words
static const u32 *s_line;   // line table, HDS_G2D_LINE_W x HDS_G2D_LINE_H texels of 4 words
static const u8 *s_obj;     // OBJ layer, 256 x 256 texels of 4 bytes (R, G, B, A)
static const u8 *s_bgl[4];  // BG layers, the same (side by side in one 1024 x 256 texture on the GPU)
static const u32 *s_3d;     // engine A's 3D layer, 256 x 256 texels of 4 bytes (as data texels)

static int texel_index(float c, int size)
{
    int i = (int)floorf(c * (float)size);
    return i < 0 ? 0 : i >= size ? size - 1 : i;   // clamp addressing
}

static float4 fetch_data(float u, float v)
{
    u32 w = s_data[texel_index(v, HDS_G2D_DATA_H) * HDS_G2D_DATA_W + texel_index(u, HDS_G2D_DATA_W)];
    // the texel as the GPU reads a native ARGB word
    return float4((float)((w >> 16) & 255) / 255.0f, (float)((w >> 8) & 255) / 255.0f, (float)(w & 255) / 255.0f,
                  (float)(w >> 24) / 255.0f);
}

static float4 fetch_line(float u, float v)
{
    const u32 *p = s_line + (texel_index(v, HDS_G2D_LINE_H) * HDS_G2D_LINE_W + texel_index(u, HDS_G2D_LINE_W)) * 4;
    float f[4];
    memcpy(f, p, sizeof(f));
    return float4(f[0], f[1], f[2], f[3]);
}

static float4 fetch_rt(const u8 *t, float u, float v)
{
    const u8 *p = t + (texel_index(v, 256) * 256 + texel_index(u, 256)) * 4;
    return float4((float)p[0] / 255.0f, (float)p[1] / 255.0f, (float)p[2] / 255.0f, (float)p[3] / 255.0f);
}

#define FLOOR(x) floorf(x)
#define BRANCH
#define TEXD(u, v) fetch_data(u, v)
#define TEXL(u, v) fetch_line(u, v)
#define TEXO(u, v) fetch_rt(s_obj, u, v)
static float4 fetch_bgl(float u, float v)
{
    int t = texel_index(u, 1024);
    return fetch_rt(s_bgl[t >> 8], ((float)(t & 255) + 0.5f) / 256.0f, v);
}
#define TEXB(u, v) fetch_bgl(u, v)
static float4 fetch_3d(float u, float v)
{
    u32 w = s_3d[texel_index(v, 256) * 256 + texel_index(u, 256)];
    return float4((float)((w >> 16) & 255) / 255.0f, (float)((w >> 8) & 255) / 255.0f, (float)(w & 255) / 255.0f,
                  (float)(w >> 24) / 255.0f);
}
#define TEX3(u, v) fetch_3d(u, v)
#include "hds_g2d_kernel.hlsl"
#undef FLOOR
#undef BRANCH
#undef TEXD
#undef TEXL
#undef TEXO
#undef TEXB
#undef TEX3
}

struct HdsG2dTwin
{
    u32 *data[2];                       // two texture sets, used in turn
    HdsG2dUploadCache cache[2];
    int set;
    u32 *line;
    u32 *quads;
    u32 *tex3d;                         // engine A's 3D layer (256 x 256 texels)
    u8 obj[2][256 * 256 * 4];           // per engine: the OBJ layer and the BG layers (8-bit targets)
    u8 bg[2][4][256 * 256 * 4];
    u32 depth[256 * 192];
    u8 out[2][256 * 192 * 3];
    int valid[2], screen[2], nquads[2];
};

HdsG2dTwin *hds_g2d_twin_create(void)
{
    HdsG2dTwin *t = (HdsG2dTwin *)calloc(1, sizeof(HdsG2dTwin));
    if (!t) return 0;
    t->data[0] = (u32 *)calloc(HDS_G2D_DATA_W * HDS_G2D_DATA_H, 4);
    t->data[1] = (u32 *)calloc(HDS_G2D_DATA_W * HDS_G2D_DATA_H, 4);
    t->line = (u32 *)calloc(HDS_G2D_LINE_W * HDS_G2D_LINE_H * 4, 4);
    t->quads = (u32 *)malloc((size_t)HDS_G2D_MAX_QUADS * 4 * HDS_G2D_VTX_WORDS * 4);
    t->tex3d = (u32 *)calloc(256 * 256, 4);
    if (!t->data[0] || !t->data[1] || !t->line || !t->quads || !t->tex3d)
    {
        hds_g2d_twin_destroy(t);
        return 0;
    }
    hds_g2d_upload_reset(&t->cache[0]);
    hds_g2d_upload_reset(&t->cache[1]);
    return t;
}

void hds_g2d_twin_destroy(HdsG2dTwin *t)
{
    if (!t) return;
    free(t->data[0]);
    free(t->data[1]);
    free(t->line);
    free(t->quads);
    free(t->tex3d);
    free(t);
}

static g2dk::float4 vtx_attr(const u32 *v, int i)
{
    float f[4];
    memcpy(f, v + 4 + i * 4, sizeof(f));
    return g2dk::float4(f[0], f[1], f[2], f[3]);
}

static s32 vtx_int(const u32 *v, int k)
{
    float f;
    memcpy(&f, v + k, 4);
    return (s32)f;
}

// The OBJ pass: colour quads with a depth test (smaller key in front), then
// window quads into A; each pixel whose centre is inside a quad.
static void obj_pass(HdsG2dTwin *t, int e, int n, int nWin)
{
    int q;
    memset(t->obj[e], 0, sizeof(t->obj[e]));
    for (q = 0; q < 256 * 192; q++) t->depth[q] = 0xFFFFFFFFu;
    for (q = 0; q < n; q++)
    {
        const u32 *v = t->quads + (u32)q * 4u * HDS_G2D_VTX_WORDS;
        const u32 *v2 = v + 2 * HDS_G2D_VTX_WORDS;
        s32 qx0 = vtx_int(v, 0), qy0 = vtx_int(v, 1), qx1 = vtx_int(v2, 0), qy1 = vtx_int(v2, 1);
        u32 key = (u32)vtx_int(v, 2);
        int window = q >= n - nWin, x, y;
        g2dk::float4 a0 = vtx_attr(v, 0), a1 = vtx_attr(v, 1), a2 = vtx_attr(v, 2);
        g2dk::float4 a3 = vtx_attr(v, 3), a4 = vtx_attr(v, 4), a5 = vtx_attr(v, 5);
        for (y = 0; y < 192; y++)
        {
            if (!(4 * y + 2 > qy0 && 4 * y + 2 < qy1)) continue;
            for (x = 0; x < 256; x++)
            {
                g2dk::float4 r;
                u8 *o;
                if (!(4 * x + 2 > qx0 && 4 * x + 2 < qx1)) continue;
                r = g2dk::g2d_obj((float)x + 0.5f, (float)y + 0.5f, a0, a1, a2, a3, a4, a5);
                if (r.w < 0.5f) continue;   // clip()
                o = t->obj[e] + (y * 256 + x) * 4;
                if (window)
                {
                    o[3] = 255;
                    continue;
                }
                if (key >= t->depth[y * 256 + x]) continue;
                t->depth[y * 256 + x] = key;
                // the shader returns bytes / 255 into an 8-bit target: round(v / 255 * 255)
                o[0] = (u8)r.x;
                o[1] = (u8)r.y;
                o[2] = (u8)r.z;
            }
        }
    }
}

void hds_g2d_twin_render(HdsG2dTwin *t, const HdsG2dFrame *f)
{
    int e;
    u32 *data = t->data[t->set];
    hds_g2d_upload(&t->cache[t->set], f, data);
    t->set ^= 1;
    hds_g2d_upload_3d(f, t->tex3d, 256);
    g2dk::s_data = data;
    g2dk::s_line = t->line;
    g2dk::s_3d = t->tex3d;
    for (e = 0; e < 2; e++)
    {
        int nWin = 0, n, x, y;
        t->valid[e] = f->e[e].gpu;
        t->screen[e] = f->e[e].screen;
        if (!f->e[e].gpu) continue;
        hds_g2d_build_lines(f, e, t->line);
        n = hds_g2d_build_objs(f, e, t->quads, HDS_G2D_MAX_QUADS, &nWin);
        t->nquads[e] = n;
        if (n < 0) n = nWin = 0;   // (not handed to the GPU: the core checked)
        g2dk::s_obj = t->obj[e];
        for (x = 0; x < 4; x++) g2dk::s_bgl[x] = t->bg[e][x];
        obj_pass(t, e, n, nWin);
        {
            // the BG passes (a BG no line uses: the zero texture, as the console binds)
            int b, mask = hds_g2d_bg_mask(f, e);
            for (b = 0; b < 4; b++)
            {
                memset(t->bg[e][b], 0, sizeof(t->bg[e][b]));
                if (!(mask & (1 << b))) continue;
                for (y = 0; y < 192; y++)
                    for (x = 0; x < 256; x++)
                    {
                        g2dk::float4 c = g2dk::g2d_bg((float)x + 0.5f, (float)y + 0.5f, (float)(e * 32), (float)b);
                        u8 *o = t->bg[e][b] + (y * 256 + x) * 4;
                        o[0] = (u8)c.x;   // r, g, b <= 63, w <= 33: bytes as the 8-bit target stores them
                        o[1] = (u8)c.y;
                        o[2] = (u8)c.z;
                        o[3] = (u8)c.w;
                    }
            }
        }
        for (y = 0; y < 192; y++)
            for (x = 0; x < 256; x++)
            {
                g2dk::float4 c = g2dk::g2d_compose((float)x + 0.5f, (float)y + 0.5f, (float)(e * 32));
                u8 *o = t->out[e] + (y * 256 + x) * 3;
                // 8-bit render target, then 8 -> 6 bits as the readback does (c8 >> 2)
                o[0] = (u8)((int)floorf(c.x * 255.0f + 0.5f) >> 2);
                o[1] = (u8)((int)floorf(c.y * 255.0f + 0.5f) >> 2);
                o[2] = (u8)((int)floorf(c.z * 255.0f + 0.5f) >> 2);
            }
    }
}

const u8 *hds_g2d_twin_layer(const HdsG2dTwin *t, int engine, int layer)
{
    return layer < 4 ? t->bg[engine & 1][layer & 3] : t->obj[engine & 1];
}

const u8 *hds_g2d_twin_screen(const HdsG2dTwin *t, int engine)
{
    return t->valid[engine & 1] ? t->out[engine & 1] : 0;
}

int hds_g2d_twin_screen_index(const HdsG2dTwin *t, int engine)
{
    return t->screen[engine & 1];
}

int hds_g2d_twin_quads(const HdsG2dTwin *t, int engine)
{
    return t->nquads[engine & 1];
}
