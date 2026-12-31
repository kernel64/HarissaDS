// HarissaDS - the DS 2D engines on the Xenos GPU (see xb_gpu2d.h).
//
// Techniques from the user's other Xbox 360 emulators: the on-disk shader
// microcode cache keyed by a hash of the source, appended with a seek to the
// end (Harissa64 h64_xenos.cpp: the console's compiler takes 20-500 ms a
// shader, FILE_APPEND_DATA writes at offset 0); exact texel fetches as
// floor(v * 255 + 0.5) with point sampling and pixel positions floored
// whatever the half-pixel convention (HarissaDC xb_pvr.cpp pack pass);
// CPU-cached resolve, __dcbf, XGUntileSurface for readbacks (Harissa64); one
// aligned 32-bit store per word into write-combined texture memory, never a
// read of it, no XMemCpy (HarissaCube, this player's screen upload).
#include "xb_gpu2d.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <xgraphics.h>

#include "../../core/common/hds_log.h"
#include "../../core/common/hds_prof.h"
#include "xb_gpu2d_kernel.h"
#include "xb_gpu3d.h"
#include "xb_shcache.h"

// ---------------------------------------------------------------------------
// Shaders

static const char s_prelude[] =
    "#define FLOOR(x) floor(x)\n"
    "#define BRANCH [branch]\n"
    "sampler sData : register(s0);\n"
    "sampler sLine : register(s1);\n"
    "sampler sObj : register(s2);\n"
    "#define TEXD(u, v) tex2Dlod(sData, float4(u, v, 0.0f, 0.0f))\n"
    "#define TEXL(u, v) tex2Dlod(sLine, float4(u, v, 0.0f, 0.0f))\n"
    "#define TEXO(u, v) tex2Dlod(sObj, float4(u, v, 0.0f, 0.0f))\n"
    "sampler sBg : register(s3);\n"
    "#define TEXB(u, v) tex2Dlod(sBg, float4(u, v, 0.0f, 0.0f))\n"
    "sampler s3d : register(s4);\n"
    "#define TEX3(u, v) tex2Dlod(s3d, float4(u, v, 0.0f, 0.0f))\n";

static const char s_entries[] =
    // full-screen pass: positions in pixels, the position again for the pixel shader
    "struct VOM { float4 p : POSITION; float4 tc : TEXCOORD0; };\n"
    "VOM vs_main(float4 p : POSITION)\n"
    "{ VOM o; o.p = float4(p.x * (1.0f / 128.0f) - 1.0f, 1.0f - p.y * (1.0f / 96.0f), 0.0f, 1.0f); o.tc = float4(p.x, p.y, 0.0f, 0.0f); return o; }\n"
    // c0: the engine's line table column, the BG number
    "float4 cEng : register(c0);\n"
    // pixel positions from VPOS (the pixel's own, whatever the half-pixel convention), not interpolated
    "float4 ps_bg(float2 vp : VPOS) : COLOR\n"
    "{ float4 r = g2d_bg(vp.x, vp.y, cEng.x, cEng.y);\n"
    "  return float4(r.x * (1.0f / 255.0f), r.y * (1.0f / 255.0f), r.z * (1.0f / 255.0f), r.w * (1.0f / 255.0f)); }\n"
    "float4 ps_compose(float2 vp : VPOS) : COLOR { return g2d_compose(vp.x, vp.y, cEng.x); }\n"
    // self-test: the data texture's texel 0 (left), the line table's texel 0 (right)
    "float4 ps_test(float2 vp : VPOS) : COLOR\n"
    "{ float4 t = FLOOR(vp.x + 0.25f) < 128.0f ? kd_texel(0.0f) : kl(0.0f, 0.0f);\n"
    "  return float4(t.x * (1.0f / 255.0f), t.y * (1.0f / 255.0f), t.z * (1.0f / 255.0f), t.w * (1.0f / 255.0f)); }\n"
    // OBJ quads (hds_g2d.h): quarter-pixel positions, depth = key / 1024
    "struct VIO { float4 p : POSITION; float4 a0 : TEXCOORD0; float4 a1 : TEXCOORD1; float4 a2 : TEXCOORD2; float4 a3 : TEXCOORD3; float4 a4 : TEXCOORD4; float4 a5 : TEXCOORD5; };\n"
    "struct VOO { float4 p : POSITION; float4 a0 : TEXCOORD0; float4 a1 : TEXCOORD1; float4 a2 : TEXCOORD2; float4 a3 : TEXCOORD3; float4 a4 : TEXCOORD4; float4 a5 : TEXCOORD5; };\n"
    "VOO vs_obj(VIO v)\n"
    "{ VOO o; float x = v.p.x * 0.25f, y = v.p.y * 0.25f;\n"
    "  o.p = float4(x * (1.0f / 128.0f) - 1.0f, 1.0f - y * (1.0f / 96.0f), v.p.z * (1.0f / 1024.0f), 1.0f);\n"
    "  o.a0 = v.a0; o.a1 = v.a1; o.a2 = v.a2; o.a3 = v.a3; o.a4 = v.a4; o.a5 = v.a5;\n"
    "  return o; }\n"
    "float4 ps_obj(VOO i, float2 vp : VPOS) : COLOR\n"
    "{ float4 r = g2d_obj(vp.x, vp.y, i.a0, i.a1, i.a2, i.a3, i.a4, i.a5); clip(r.w - 0.5f);\n"
    "  return float4(r.x * (1.0f / 255.0f), r.y * (1.0f / 255.0f), r.z * (1.0f / 255.0f), 1.0f); }\n";

static char *s_source;   // prelude + kernel + entries

// High-resolution compositing (xb_gpu2d_set_hires): engine A's compose pass at 512 x 384 (VPOS / 2 = the DS
// pixel), BG0's 3D pixels from the 2x layer at the sub-pixel (g_off3d: TEX3's coordinates are the DS pixel's
// centre in a 256-texel layer; (s - 0.5) / 512 moves them to the sub-pixel s of a 512-texel one).
static const char s_hiPrelude[] =
    "#define K_HIRES 1\n"
    "#define FLOOR(x) floor(x)\n"
    "#define BRANCH [branch]\n"
    "sampler sData : register(s0);\n"
    "sampler sLine : register(s1);\n"
    "sampler sObj : register(s2);\n"
    "#define TEXD(u, v) tex2Dlod(sData, float4(u, v, 0.0f, 0.0f))\n"
    "#define TEXL(u, v) tex2Dlod(sLine, float4(u, v, 0.0f, 0.0f))\n"
    "#define TEXO(u, v) tex2Dlod(sObj, float4(u, v, 0.0f, 0.0f))\n"
    "sampler sBg : register(s3);\n"
    "#define TEXB(u, v) tex2Dlod(sBg, float4(u, v, 0.0f, 0.0f))\n"
    "sampler s3d : register(s4);\n"
    "static float2 g_off3d = float2(0.0f, 0.0f);\n"
    "#define TEX3(u, v) tex2Dlod(s3d, float4((u) + g_off3d.x, (v) + g_off3d.y, 0.0f, 0.0f))\n";
static const char s_hiEntries[] =
    "float4 cEng : register(c0);\n"
    "float4 ps_compose_hi(float2 vp : VPOS) : COLOR\n"
    "{ float hx = floor(vp.x + 0.25f), hy = floor(vp.y + 0.25f), x = floor(hx * 0.5f), y = floor(hy * 0.5f);\n"
    "  g_off3d = float2((hx - x * 2.0f - 0.5f) * (1.0f / 512.0f), (hy - y * 2.0f - 0.5f) * (1.0f / 512.0f));\n"
    "  return g2d_compose(x, y, cEng.x); }\n";
static char *s_sourceHi;
static int s_hires = 1;        // xb_gpu2d_set_hires: 1 or 2

static void build_source_hi(void)
{
    size_t n = sizeof(s_hiPrelude) + sizeof(s_hiEntries);
    int i;
    for (i = 0; s_g2dKernel[i]; i++) n += strlen(s_g2dKernel[i]);
    s_sourceHi = (char *)malloc(n + 1);
    if (!s_sourceHi) return;
    strcpy(s_sourceHi, s_hiPrelude);
    for (i = 0; s_g2dKernel[i]; i++) strcat(s_sourceHi, s_g2dKernel[i]);
    strcat(s_sourceHi, s_hiEntries);
}

static void build_source(void)
{
    size_t n = sizeof(s_prelude) + sizeof(s_entries);
    int i;
    for (i = 0; s_g2dKernel[i]; i++) n += strlen(s_g2dKernel[i]);
    s_source = (char *)malloc(n + 1);
    if (!s_source) return;
    strcpy(s_source, s_prelude);
    for (i = 0; s_g2dKernel[i]; i++) strcat(s_source, s_g2dKernel[i]);
    strcat(s_source, s_entries);
}

// Microcode for an entry point (xb_shcache: cache, else compiled and cached); malloc'd.
static u8 *shader_code(const char *entry, const char *profile, u32 *size)
{
    return xb_shcache_get(s_source, entry, profile, size, "gpu2d");
}

// ---------------------------------------------------------------------------
// Resources

#define VTX_BYTES (HDS_G2D_VTX_WORDS * 4)

static IDirect3DDevice9 *s_dev;
static IDirect3DTexture9 *s_data[2], *s_line[2];     // texture sets, written by the CPU
static IDirect3DTexture9 *s_obj[2], *s_out[2];       // per engine, written by Resolve
static IDirect3DTexture9 *s_bg[2];                   // per engine: the 4 BG layers side by side (1024 x 256), by Resolve
static IDirect3DTexture9 *s_3d[2];                   // per texture set: engine A's 3D layer from the CPU (256 x 256)
static IDirect3DTexture9 *s_3dGpu;                   // the GPU 3D render's layer for this frame (xb_gpu3d), or NULL
static int s_use3dGpu;                               // the frame being drawn composites s_3dGpu
static IDirect3DTexture9 *s_3dDraw;                  // the layer s_use3dGpu chose, kept for the draw (xb_gpu3d may change s_3dGpu before it)
static IDirect3DTexture9 *s_rb[2];                   // per engine, CPU-cached readback (gpu2dcheck)
static IDirect3DTexture9 *s_rbl[2][5];               // gpu2dcheck: the BG layers and the OBJ layer, CPU-cached
static IDirect3DTexture9 *s_dummy;                   // bound to our units when we are done
static DWORD s_edramEnd, s_edramEndHi;               // first EDRAM tile after these surfaces; after the 2x ones too
static IDirect3DSurface9 *s_rt, *s_depth;            // EDRAM 256 x 256, after the back buffer
static IDirect3DSurface9 *s_rtHi, *s_depthHi;        // hi-res: EDRAM 512 x 384 after those (xb_gpu3d draws there too)
static IDirect3DTexture9 *s_outHi;                   // hi-res: engine A's picture (512 x 384)
static IDirect3DPixelShader9 *s_psComposeHi;
static IDirect3DVertexShader9 *s_vsMain, *s_vsObj;
static IDirect3DPixelShader9 *s_psBg, *s_psCompose, *s_psObj, *s_psTest;
static IDirect3DVertexDeclaration9 *s_declMain, *s_declObj;
static HdsG2dUploadCache s_cache[2];
static DWORD s_fence[2];
static int s_fenceSet[2];
static int s_set;                       // the set the next frame is written into
static int s_ready, s_check;
static int s_fullUpload;                // diagnostic: every chunk uploaded every frame (no upload cache)
static int s_dumpLeft;                  // gpu2dcheck: frames with differences whose layers are still to be written
static char s_dumpDir[64];
// the frame handed over, waiting for xb_gpu2d_draw
static int s_pending, s_drawSet, s_gpu[2], s_screen[2], s_nq[2], s_nw[2], s_bgMask[2];
static u32 *s_quads[2];                 // core quads (4 vertices each), cached memory
static u8 *s_vtx;                       // the same as triangle lists (6 vertices each)
static int s_checkable[2];              // the last draw resolved this engine into s_rb
static HdsG2dLine s_lines[2][192];      // the last frame's records (reports)
static u32 *s_untiled;
static u64 s_checkFrames[2], s_checkDiffFrames[2], s_checkDiffPixels[2];
static int s_checkDetails;

static const D3DVERTEXELEMENT9 s_elemMain[] = {
    { 0, 0, D3DDECLTYPE_FLOAT4, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_POSITION, 0 },
    D3DDECL_END()
};

static const D3DVERTEXELEMENT9 s_elemObj[] = {
    { 0, 0, D3DDECLTYPE_FLOAT4, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_POSITION, 0 },
    { 0, 16, D3DDECLTYPE_FLOAT4, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 0 },
    { 0, 32, D3DDECLTYPE_FLOAT4, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 1 },
    { 0, 48, D3DDECLTYPE_FLOAT4, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 2 },
    { 0, 64, D3DDECLTYPE_FLOAT4, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 3 },
    { 0, 80, D3DDECLTYPE_FLOAT4, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 4 },
    { 0, 96, D3DDECLTYPE_FLOAT4, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 5 },
    D3DDECL_END()
};

static IDirect3DTexture9 *make_texture(int w, int h, D3DFORMAT fmt, DWORD usage)
{
    IDirect3DTexture9 *t = NULL;
    if (FAILED(s_dev->CreateTexture(w, h, 1, usage, fmt, D3DPOOL_DEFAULT, &t, NULL))) return NULL;
    return t;
}

static void bind_samplers(void)
{
    DWORD u;
    for (u = 0; u < 5; u++)
    {
        s_dev->SetSamplerState(u, D3DSAMP_MINFILTER, D3DTEXF_POINT);
        s_dev->SetSamplerState(u, D3DSAMP_MAGFILTER, D3DTEXF_POINT);
        s_dev->SetSamplerState(u, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
        s_dev->SetSamplerState(u, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
        s_dev->SetSamplerState(u, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
    }
}

// Nothing of ours stays bound: the dummy on our units (never an empty unit).
static void unbind(void)
{
    DWORD u;
    for (u = 0; u < 5; u++) s_dev->SetTexture(u, s_dummy);
}

static void draw_fullscreen(void)
{
    // corners a quarter pixel before the pixel edges: every pixel, either centre convention
    static const float v[6][4] = {
        { -0.25f, -0.25f, 0, 1 }, { 255.75f, -0.25f, 0, 1 }, { 255.75f, 191.75f, 0, 1 },
        { -0.25f, -0.25f, 0, 1 }, { 255.75f, 191.75f, 0, 1 }, { -0.25f, 191.75f, 0, 1 }
    };
    s_dev->SetVertexDeclaration(s_declMain);
    s_dev->SetVertexShader(s_vsMain);
    s_dev->DrawPrimitiveUP(D3DPT_TRIANGLELIST, 2, v, sizeof(v[0]));
}

static void target_begin(IDirect3DSurface9 **bb, IDirect3DSurface9 **ds)
{
    D3DVIEWPORT9 vp;
    s_dev->GetRenderTarget(0, bb);
    s_dev->GetDepthStencilSurface(ds);
    s_dev->SetRenderTarget(0, s_rt);
    s_dev->SetDepthStencilSurface(s_depth);
    vp.X = 0; vp.Y = 0; vp.Width = 256; vp.Height = 192; vp.MinZ = 0.0f; vp.MaxZ = 1.0f;
    s_dev->SetViewport(&vp);
    s_dev->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
    s_dev->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
    s_dev->SetRenderState(D3DRS_SCISSORTESTENABLE, FALSE);
    s_dev->SetRenderState(D3DRS_STENCILENABLE, FALSE);
    s_dev->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
    bind_samplers();
}

static void target_end(IDirect3DSurface9 *bb, IDirect3DSurface9 *ds)
{
    s_dev->SetRenderState(D3DRS_ZENABLE, FALSE);
    s_dev->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
    s_dev->SetRenderState(D3DRS_COLORWRITEENABLE, 0xF);
    unbind();
    s_dev->SetRenderTarget(0, bb);
    s_dev->SetDepthStencilSurface(ds);
    if (bb) bb->Release();
    if (ds) ds->Release();
}

static void resolve_at(IDirect3DTexture9 *t, LONG x)
{
    D3DRECT r;
    D3DPOINT p;
    r.x1 = 0; r.y1 = 0; r.x2 = 256; r.y2 = 192;   // 32x8-aligned
    p.x = x; p.y = 0;
    s_dev->Resolve(D3DRESOLVE_RENDERTARGET0, &r, t, &p, 0, 0, NULL, 0.0f, 0, NULL);
}

static void resolve_to(IDirect3DTexture9 *t)
{
    resolve_at(t, 0);
}

// Reads back 256 x 192 pixels of a CPU-cached resolve target (ARGB words) into s_untiled.
static int read_back(IDirect3DTexture9 *t)
{
    D3DLOCKED_RECT lr;
    RECT ur;
    POINT up;
    u32 i;
    if (FAILED(t->LockRect(0, &lr, NULL, D3DLOCK_READONLY))) return 0;
    for (i = 0; i < 256 * 192 * 4; i += 128) __dcbf(i, lr.pBits);   // the GPU wrote behind the caches
    ur.left = 0; ur.top = 0; ur.right = 256; ur.bottom = 192;
    up.x = 0; up.y = 0;
    XGUntileSurface(s_untiled, 256 * 4, &up, lr.pBits, 256, 192, &ur, 4);
    t->UnlockRect(0);
    return 1;
}

// gpu2dcheck: one pixel of a CPU-cached 256 x 256 layer target (ARGB word), after BlockUntilIdle.
static u32 layer_pixel(IDirect3DTexture9 *t, int x, int y)
{
    D3DLOCKED_RECT lr;
    u32 off, v = 0xFFFFFFFFu;
    if (!t || FAILED(t->LockRect(0, &lr, NULL, D3DLOCK_READONLY))) return v;
    off = XGAddress2DTiledOffset((DWORD)x, (DWORD)y, 256, 4) * 4;
    __dcbf(off, lr.pBits);
    v = *(const u32 *)((const u8 *)lr.pBits + off);
    t->UnlockRect(0);
    return v;
}

// Known-answer test of the formats: data texel 0 = bytes 1, 2, 3, 4 (native
// word 0x04030201: B 1, G 2, R 3, A 4); line texel 0 = 10, 20, 30, 40 (biased).
static int self_test(void)
{
    D3DLOCKED_RECT lr;
    IDirect3DSurface9 *bb = NULL, *ds = NULL;
    u32 a, b;
    if (FAILED(s_data[0]->LockRect(0, &lr, NULL, 0))) return 0;
    ((u32 *)lr.pBits)[0] = 0x04030201u;
    s_data[0]->UnlockRect(0);
    if (FAILED(s_line[0]->LockRect(0, &lr, NULL, 0))) return 0;
    ((u32 *)lr.pBits)[0] = hds_g2d_i(10);
    ((u32 *)lr.pBits)[1] = hds_g2d_i(20);
    ((u32 *)lr.pBits)[2] = hds_g2d_i(30);
    ((u32 *)lr.pBits)[3] = hds_g2d_i(40);
    s_line[0]->UnlockRect(0);
    target_begin(&bb, &ds);
    unbind();
    s_dev->SetTexture(0, s_data[0]);
    s_dev->SetTexture(1, s_line[0]);
    s_dev->SetRenderState(D3DRS_ZENABLE, FALSE);
    s_dev->SetRenderState(D3DRS_COLORWRITEENABLE, 0xF);
    s_dev->SetPixelShader(s_psTest);
    draw_fullscreen();
    resolve_to(s_rb[0]);
    target_end(bb, ds);
    s_dev->BlockUntilIdle();
    if (!read_back(s_rb[0])) return 0;
    a = s_untiled[0];
    b = s_untiled[200];
    HDS_INFO("[gpu2d] self-test: data texel %08x (want 04030201), line texel %08x (want 280a141e)", a, b);
    // ARGB words: data: A = w 4, R = x 3, G = y 2, B = z 1; line: R = 10, G = 20, B = 30, A = 40
    return a == 0x04030201u && b == ((40u << 24) | (10u << 16) | (20u << 8) | 30u);
}

// 2x: the compose shader (its own source), the 512 x 384 targets after ours in EDRAM, engine A's picture. 0, or -1
// (nothing kept). Made at the first use and kept until the shutdown: the screens may still show s_outHi after the
// change back to native.
static int hires_make(void)
{
    D3DSURFACE_PARAMETERS sp;
    u8 *code;
    u32 n = 0;
    if (s_outHi) return 0;
    if (!s_sourceHi) build_source_hi();
    if (s_sourceHi && (code = xb_shcache_get(s_sourceHi, "ps_compose_hi", "ps_3_0", &n, "gpu2dhi")) != NULL)
    {
        s_dev->CreatePixelShader((const DWORD *)code, &s_psComposeHi);
        free(code);
    }
    memset(&sp, 0, sizeof(sp));
    sp.Base = s_edramEnd;
    sp.HierarchicalZBase = 0xFFFFFFFF;
    if (FAILED(s_dev->CreateRenderTarget(512, 384, D3DFMT_A8R8G8B8, D3DMULTISAMPLE_NONE, 0, FALSE, &s_rtHi, &sp))) s_rtHi = NULL;
    sp.Base = s_edramEnd + XGSurfaceSize(512, 384, D3DFMT_A8R8G8B8, D3DMULTISAMPLE_NONE);
    sp.HierarchicalZBase = 0;
    if (FAILED(s_dev->CreateDepthStencilSurface(512, 384, D3DFMT_D24S8, D3DMULTISAMPLE_NONE, 0, FALSE, &s_depthHi, &sp))) s_depthHi = NULL;
    s_outHi = make_texture(512, 384, D3DFMT_A8R8G8B8, 0);
    if (s_psComposeHi && s_rtHi && s_depthHi && s_outHi)
    {
        s_edramEndHi = sp.Base + XGSurfaceSize(512, 384, D3DFMT_D24S8, D3DMULTISAMPLE_NONE);
        return 0;
    }
    HDS_WARN("[gpu2d] 2x compositing not available (shader %p, targets %p %p, texture %p): native", (void *)s_psComposeHi,
             (void *)s_rtHi, (void *)s_depthHi, (void *)s_outHi);
    if (s_psComposeHi) s_psComposeHi->Release();
    if (s_rtHi) s_rtHi->Release();
    if (s_depthHi) s_depthHi->Release();
    if (s_outHi) s_outHi->Release();
    s_psComposeHi = NULL;
    s_rtHi = s_depthHi = NULL;
    s_outHi = NULL;
    return -1;
}

int xb_gpu2d_init(IDirect3DDevice9 *dev, const char *cachePath, int check)
{
    D3DSURFACE_PARAMETERS sp;
    DWORD colorBase;
    u32 n = 0;
    u8 *code;
    int i, k, ok = 1;
    if (s_ready) return s_ready > 0 ? 0 : -1;
    s_dev = dev;
    s_check = check;
    xb_shcache_set_path(cachePath);
    build_source();
    if (!s_source) { s_ready = -1; return -1; }
    // shaders
    if ((code = shader_code("vs_main", "vs_3_0", &n)) != NULL) { dev->CreateVertexShader((const DWORD *)code, &s_vsMain); free(code); }
    if ((code = shader_code("vs_obj", "vs_3_0", &n)) != NULL) { dev->CreateVertexShader((const DWORD *)code, &s_vsObj); free(code); }
    if ((code = shader_code("ps_bg", "ps_3_0", &n)) != NULL) { dev->CreatePixelShader((const DWORD *)code, &s_psBg); free(code); }
    if ((code = shader_code("ps_compose", "ps_3_0", &n)) != NULL) { dev->CreatePixelShader((const DWORD *)code, &s_psCompose); free(code); }
    if ((code = shader_code("ps_obj", "ps_3_0", &n)) != NULL) { dev->CreatePixelShader((const DWORD *)code, &s_psObj); free(code); }
    if ((code = shader_code("ps_test", "ps_3_0", &n)) != NULL) { dev->CreatePixelShader((const DWORD *)code, &s_psTest); free(code); }
    dev->CreateVertexDeclaration(s_elemMain, &s_declMain);
    dev->CreateVertexDeclaration(s_elemObj, &s_declObj);
    // textures
    for (i = 0; i < 2; i++)
    {
        s_data[i] = make_texture(HDS_G2D_DATA_W, HDS_G2D_DATA_H, D3DFMT_LIN_A8R8G8B8, 0);
        s_line[i] = make_texture(HDS_G2D_LINE_W, HDS_G2D_LINE_H, D3DFMT_LIN_A32B32G32R32F, 0);
        if (!(s_3d[i] = make_texture(256, 256, D3DFMT_LIN_A8R8G8B8, 0))) ok = 0;
        s_obj[i] = make_texture(256, 256, D3DFMT_A8R8G8B8, 0);        // tiled: Resolve writes tiles
        if (!(s_bg[i] = make_texture(1024, 256, D3DFMT_A8R8G8B8, 0))) ok = 0;
        if (check)
            for (k = 0; k < 5; k++)
                if (!(s_rbl[i][k] = make_texture(256, 256, D3DFMT_A8R8G8B8, D3DUSAGE_CPU_CACHED_MEMORY))) ok = 0;
        s_out[i] = make_texture(256, 192, D3DFMT_A8R8G8B8, 0);
        s_rb[i] = make_texture(256, 192, D3DFMT_A8R8G8B8, D3DUSAGE_CPU_CACHED_MEMORY);
        s_quads[i] = (u32 *)malloc((size_t)HDS_G2D_MAX_QUADS * 4 * VTX_BYTES);
        hds_g2d_upload_reset(&s_cache[i]);
        if (!s_data[i] || !s_line[i] || !s_obj[i] || !s_out[i] || !s_rb[i] || !s_quads[i]) ok = 0;
    }
    s_dummy = make_texture(4, 4, D3DFMT_LIN_A8R8G8B8, 0);
    s_vtx = (u8 *)malloc((size_t)HDS_G2D_MAX_QUADS * 6 * VTX_BYTES);
    s_untiled = (u32 *)malloc(256 * 192 * 4);
    // EDRAM: after the 1280 x 720 back buffer
    colorBase = XGSurfaceSize(1280, 720, D3DFMT_X8R8G8B8, D3DMULTISAMPLE_NONE);
    memset(&sp, 0, sizeof(sp));
    sp.Base = colorBase;
    sp.HierarchicalZBase = 0xFFFFFFFF;
    if (FAILED(dev->CreateRenderTarget(256, 256, D3DFMT_A8R8G8B8, D3DMULTISAMPLE_NONE, 0, FALSE, &s_rt, &sp))) s_rt = NULL;
    sp.Base = colorBase + XGSurfaceSize(256, 256, D3DFMT_A8R8G8B8, D3DMULTISAMPLE_NONE);
    sp.HierarchicalZBase = 0;
    if (FAILED(dev->CreateDepthStencilSurface(256, 256, D3DFMT_D24S8, D3DMULTISAMPLE_NONE, 0, FALSE, &s_depth, &sp))) s_depth = NULL;
    s_edramEnd = sp.Base + XGSurfaceSize(256, 256, D3DFMT_D24S8, D3DMULTISAMPLE_NONE);
    if (s_hires > 1 && hires_make()) s_hires = 1;   // any failure: native
    if (s_dummy)
    {
        D3DLOCKED_RECT lr;
        if (SUCCEEDED(s_dummy->LockRect(0, &lr, NULL, 0)))
        {
            int y, x;
            for (y = 0; y < 4; y++)
                for (x = 0; x < 4; x++) ((u32 *)((u8 *)lr.pBits + y * lr.Pitch))[x] = 0;
            s_dummy->UnlockRect(0);
        }
    }
    if (!ok || !s_dummy || !s_vtx || !s_untiled || !s_rt || !s_depth || !s_vsMain || !s_vsObj || !s_psBg || !s_psCompose ||
        !s_psObj || !s_psTest || !s_declMain || !s_declObj)
    {
        HDS_ERROR("[gpu2d] initialisation failed (textures %d, rt %p, depth %p, vs %p %p, ps %p %p %p %p): software 2D", ok,
                  (void *)s_rt, (void *)s_depth, (void *)s_vsMain, (void *)s_vsObj, (void *)s_psBg, (void *)s_psCompose,
                  (void *)s_psObj, (void *)s_psTest);
        s_ready = -1;
        return -1;
    }
    {
        D3DLOCKED_RECT lr;
        // the uploads assume rows of exactly 1024 words / 64 texels
        if (SUCCEEDED(s_data[0]->LockRect(0, &lr, NULL, 0)))
        {
            if (lr.Pitch != HDS_G2D_DATA_W * 4) ok = 0;
            s_data[0]->UnlockRect(0);
        }
        if (SUCCEEDED(s_line[0]->LockRect(0, &lr, NULL, 0)))
        {
            if (lr.Pitch != HDS_G2D_LINE_W * 16) ok = 0;
            s_line[0]->UnlockRect(0);
        }
        if (!ok)
        {
            HDS_ERROR("[gpu2d] unexpected texture pitch: software 2D");
            s_ready = -1;
            return -1;
        }
    }
    if (!self_test())
    {
        HDS_ERROR("[gpu2d] self-test failed (texture channel order): software 2D");
        s_ready = -1;
        return -1;
    }
    HDS_INFO("[gpu2d] ready (EDRAM target at tile %u)%s", (u32)colorBase, check ? ", gpu2dcheck on" : "");
    s_ready = 1;
    return 0;
}

void xb_gpu2d_set_full_upload(int on)
{
    s_fullUpload = on;
}

void xb_gpu2d_set_dump(int frames, const char *dir)
{
    s_dumpLeft = frames;
    _snprintf(s_dumpDir, sizeof(s_dumpDir) - 1, "%s", dir ? dir : "game:\\");
}

// gpu2dcheck, gpu2ddump=N: an engine's layers (BG 0-3, OBJ) and its output as
// 256 x 192 R, G, B, A bytes, gpu2d_fFRAME_eE_L.rgba (L 0-3 BG, 4 OBJ, 5 output),
// the format of hdstest's HDS_G2D_DUMP files.
static void dump_layers(int e, u64 frame)
{
    static u8 rgba[256 * 192 * 4];
    int l, i;
    for (l = 0; l < 6; l++)
    {
        char path[128];
        FILE *f;
        IDirect3DTexture9 *t = l < 5 ? s_rbl[e][l] : s_rb[e];
        if (l < 4 && !(s_bgMask[e] & (1 << l))) continue;
        if (l < 5)
        {
            D3DLOCKED_RECT lr;
            RECT ur;
            POINT up;
            u32 k;
            if (FAILED(t->LockRect(0, &lr, NULL, D3DLOCK_READONLY))) continue;
            for (k = 0; k < 256 * 256 * 4; k += 128) __dcbf(k, lr.pBits);
            ur.left = 0; ur.top = 0; ur.right = 256; ur.bottom = 192;
            up.x = 0; up.y = 0;
            XGUntileSurface(s_untiled, 256 * 4, &up, lr.pBits, 256, 256, &ur, 4);
            t->UnlockRect(0);
        }
        else if (!read_back(t))
            continue;
        for (i = 0; i < 256 * 192; i++)
        {
            u32 v = s_untiled[i];
            rgba[i * 4] = (u8)(v >> 16);
            rgba[i * 4 + 1] = (u8)(v >> 8);
            rgba[i * 4 + 2] = (u8)v;
            rgba[i * 4 + 3] = (u8)(v >> 24);
        }
        _snprintf(path, sizeof(path) - 1, "%sgpu2d_f%llu_e%d_%d.rgba", s_dumpDir, (unsigned long long)frame, e, l);
        path[sizeof(path) - 1] = 0;
        f = fopen(path, "wb");
        if (!f) continue;
        fwrite(rgba, 1, sizeof(rgba), f);
        fclose(f);
        HDS_INFO("[gpu2dcheck] wrote %s", path);
    }
}

void xb_gpu2d_shutdown(void)
{
    int i, k;
    if (!s_dev) return;
    s_dev->BlockUntilIdle();
    if (s_dummy) unbind();
    for (i = 0; i < 2; i++)
    {
        if (s_data[i]) s_data[i]->Release();
        if (s_line[i]) s_line[i]->Release();
        if (s_obj[i]) s_obj[i]->Release();
        if (s_out[i]) s_out[i]->Release();
        if (s_rb[i]) s_rb[i]->Release();
        if (s_bg[i]) s_bg[i]->Release();
        if (s_3d[i]) s_3d[i]->Release();
        s_bg[i] = NULL;
        for (k = 0; k < 5; k++)
        {
            if (s_rbl[i][k]) s_rbl[i][k]->Release();
            s_rbl[i][k] = NULL;
        }
        free(s_quads[i]);
        s_data[i] = s_line[i] = s_obj[i] = s_out[i] = s_rb[i] = NULL;
        s_quads[i] = NULL;
    }
    // (the dummy stays: it may be bound)
    if (s_rt) s_rt->Release();
    if (s_depth) s_depth->Release();
    if (s_rtHi) s_rtHi->Release();
    if (s_depthHi) s_depthHi->Release();
    if (s_outHi) s_outHi->Release();
    if (s_psComposeHi) s_psComposeHi->Release();
    s_rtHi = s_depthHi = NULL;
    s_outHi = NULL;
    s_psComposeHi = NULL;
    free(s_sourceHi);
    s_sourceHi = NULL;
    if (s_vsMain) s_vsMain->Release();
    if (s_vsObj) s_vsObj->Release();
    if (s_psBg) s_psBg->Release();
    if (s_psCompose) s_psCompose->Release();
    if (s_psObj) s_psObj->Release();
    if (s_psTest) s_psTest->Release();
    if (s_declMain) s_declMain->Release();
    if (s_declObj) s_declObj->Release();
    s_rt = s_depth = NULL;
    s_vsMain = s_vsObj = NULL;
    s_psBg = s_psCompose = s_psObj = s_psTest = NULL;
    s_declMain = s_declObj = NULL;
    free(s_vtx);
    free(s_untiled);
    free(s_source);
    s_vtx = NULL;
    s_untiled = NULL;
    s_source = NULL;
    s_ready = 0;
}

// ---------------------------------------------------------------------------
// Frames

void xb_gpu2d_set_gpu3d_layer(IDirect3DTexture9 *layer) { s_3dGpu = layer; }

u32 xb_gpu2d_edram_end(void)
{
    return (u32)(s_hires > 1 ? s_edramEndHi : s_edramEnd);
}

void xb_gpu2d_set_hires(int scale) { if (!s_ready) s_hires = scale == 2 ? 2 : 1; }

int xb_gpu2d_change_hires(int scale)
{
    if (s_ready <= 0) return -1;
    s_dev->BlockUntilIdle();
    // (xb_gpu3d is shut down: its layer is gone, a frame not drawn yet too)
    s_3dGpu = s_3dDraw = NULL;
    s_use3dGpu = 0;
    s_pending = 0;
    s_hires = 1;
    if (scale != 2) return 0;
    if (hires_make()) return -1;
    s_hires = 2;
    return 0;
}

void xb_gpu2d_unbind(void)
{
    DWORD u;
    if (!s_dummy) return;
    for (u = 0; u < 8; u++) s_dev->SetTexture(u, s_dummy);
}

int xb_gpu2d_hires(void) { return s_ready > 0 ? s_hires : 1; }

int xb_gpu2d_surfaces_hi(IDirect3DSurface9 **rt, IDirect3DSurface9 **depth)
{
    *rt = s_rtHi;
    *depth = s_depthHi;
    return s_ready > 0 && s_hires > 1 ? 0 : -1;
}

int xb_gpu2d_surfaces(IDirect3DSurface9 **rt, IDirect3DSurface9 **depth)
{
    *rt = s_rt;
    *depth = s_depth;
    return s_ready > 0 && s_rt && s_depth ? 0 : -1;
}

void xb_gpu2d_sink(void *user, const HdsG2dFrame *f)
{
    HDS_PROF_BEGIN(prof, HDS_PROF_HOST_GPU2D);
    D3DLOCKED_RECT lr;
    int set = s_set, e;
    (void)user;
    if (s_ready <= 0) { HDS_PROF_END(prof); return; }
    xb_gpu3d_join(NULL);   // a GPU 3D frame still being prepared: drawn now (its layer is read below)
    // the GPU is done with this set (the frame before last drew from it)
    if (s_fenceSet[set]) s_dev->BlockOnFence(s_fence[set]);
    if (s_fullUpload) hds_g2d_upload_reset(&s_cache[set]);
    if (SUCCEEDED(s_data[set]->LockRect(0, &lr, NULL, 0)))
    {
        hds_g2d_upload(&s_cache[set], f, (u32 *)lr.pBits);
        s_data[set]->UnlockRect(0);
    }
    if (SUCCEEDED(s_line[set]->LockRect(0, &lr, NULL, 0)))
    {
        for (e = 0; e < 2; e++)
            if (f->e[e].gpu) hds_g2d_build_lines(f, e, (u32 *)lr.pBits);
        s_line[set]->UnlockRect(0);
    }
    // engine A's 3D layer: the GPU render's (xb_gpu3d), or the software lines
    s_use3dGpu = f->gpu3d && s_3dGpu;
    s_3dDraw = s_use3dGpu ? s_3dGpu : NULL;
    if (!s_use3dGpu && f->e[0].gpu && SUCCEEDED(s_3d[set]->LockRect(0, &lr, NULL, 0)))
    {
        hds_g2d_upload_3d(f, (u32 *)lr.pBits, (u32)lr.Pitch / 4u);
        s_3d[set]->UnlockRect(0);
    }
    for (e = 0; e < 2; e++)
    {
        s_gpu[e] = f->e[e].gpu;
        s_screen[e] = f->e[e].screen;
        s_nq[e] = s_nw[e] = 0;
        if (!f->e[e].gpu) continue;
        s_nq[e] = hds_g2d_build_objs(f, e, s_quads[e], HDS_G2D_MAX_QUADS, &s_nw[e]);
        s_bgMask[e] = hds_g2d_bg_mask(f, e);
        if (s_nq[e] < 0) s_nq[e] = s_nw[e] = 0;   // (the core checked: not handed over then)
        if (s_check) memcpy(s_lines[e], f->e[e].lines, sizeof(s_lines[e]));
    }
    s_drawSet = set;
    s_set ^= 1;
    s_pending = 1;
    HDS_PROF_END(prof);
}

// The quads' vertices as triangle lists (0 1 2, 0 2 3).
static void draw_quads(const u32 *q, int first, int count)
{
    int i;
    u8 *d = s_vtx;
    if (count <= 0) return;
    for (i = 0; i < count; i++)
    {
        const u8 *v = (const u8 *)(q + (u32)(first + i) * 4u * HDS_G2D_VTX_WORDS);
        memcpy(d, v, VTX_BYTES);
        memcpy(d + VTX_BYTES, v + VTX_BYTES, VTX_BYTES);
        memcpy(d + 2 * VTX_BYTES, v + 2 * VTX_BYTES, VTX_BYTES);
        memcpy(d + 3 * VTX_BYTES, v, VTX_BYTES);
        memcpy(d + 4 * VTX_BYTES, v + 2 * VTX_BYTES, VTX_BYTES);
        memcpy(d + 5 * VTX_BYTES, v + 3 * VTX_BYTES, VTX_BYTES);
        d += 6 * VTX_BYTES;
    }
    s_dev->DrawPrimitiveUP(D3DPT_TRIANGLELIST, (UINT)count * 2, s_vtx, VTX_BYTES);
}

void xb_gpu2d_draw(IDirect3DTexture9 *out[2])
{
    IDirect3DSurface9 *bb = NULL, *ds = NULL;
    int e;
    out[0] = out[1] = NULL;
    s_checkable[0] = s_checkable[1] = 0;
    if (!s_pending || s_ready <= 0) return;
    {
        HDS_PROF_BEGIN(prof, HDS_PROF_HOST_GPU2D);
        s_pending = 0;
        target_begin(&bb, &ds);
        s_dev->SetTexture(0, s_data[s_drawSet]);
        s_dev->SetTexture(1, s_line[s_drawSet]);
        s_dev->SetTexture(4, s_use3dGpu && s_3dDraw ? s_3dDraw : s_3d[s_drawSet]);   // never an empty unit
        for (e = 0; e < 2; e++)
        {
            float c[4];
            int b;
            if (!s_gpu[e]) continue;
            // the OBJ layer: colour OBJs with the depth test (key = priority * 128 + number), window OBJs into A
            for (b = 2; b < 4; b++) s_dev->SetTexture(b, s_dummy);
            s_dev->Clear(0, NULL, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0, 1.0f, 0);
            s_dev->SetVertexDeclaration(s_declObj);
            s_dev->SetVertexShader(s_vsObj);
            s_dev->SetPixelShader(s_psObj);
            s_dev->SetRenderState(D3DRS_ZENABLE, TRUE);
            s_dev->SetRenderState(D3DRS_ZWRITEENABLE, TRUE);
            s_dev->SetRenderState(D3DRS_ZFUNC, D3DCMP_LESS);
            s_dev->SetRenderState(D3DRS_COLORWRITEENABLE, D3DCOLORWRITEENABLE_RED | D3DCOLORWRITEENABLE_GREEN | D3DCOLORWRITEENABLE_BLUE);
            draw_quads(s_quads[e], 0, s_nq[e] - s_nw[e]);
            s_dev->SetRenderState(D3DRS_ZENABLE, FALSE);
            s_dev->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
            s_dev->SetRenderState(D3DRS_COLORWRITEENABLE, D3DCOLORWRITEENABLE_ALPHA);
            draw_quads(s_quads[e], s_nq[e] - s_nw[e], s_nw[e]);
            resolve_to(s_obj[e]);
            if (s_check) resolve_to(s_rbl[e][4]);
            // the BG layers a line shows (the others: the zero dummy, transparent)
            s_dev->SetRenderState(D3DRS_COLORWRITEENABLE, 0xF);
            s_dev->SetPixelShader(s_psBg);
            c[0] = (float)(e * 32);
            c[2] = c[3] = 0.0f;
            for (b = 0; b < 4; b++)
            {
                if (!(s_bgMask[e] & (1 << b)))
                {
                    // a BG no line shows: transparent (zeros)
                    s_dev->Clear(0, NULL, D3DCLEAR_TARGET, 0, 1.0f, 0);
                    resolve_at(s_bg[e], b * 256);
                    continue;
                }
                c[1] = (float)b;
                s_dev->SetPixelShaderConstantF(0, c, 1);
                draw_fullscreen();
                resolve_at(s_bg[e], b * 256);
                if (s_check) resolve_to(s_rbl[e][b]);
            }
            // the engine's picture
            s_dev->SetTexture(2, s_obj[e]);
            s_dev->SetTexture(3, s_bg[e]);
            c[1] = 0.0f;
            s_dev->SetPixelShaderConstantF(0, c, 1);
            if (e == 0 && s_hires > 1 && s_use3dGpu)
            {
                // 2x: the GPU 3D layer is 512 x 512 (xb_gpu3d at 2x); the compose pass at 512 x 384
                D3DVIEWPORT9 vp;
                D3DRECT r;
                D3DPOINT pt;
                s_dev->SetRenderTarget(0, s_rtHi);
                s_dev->SetDepthStencilSurface(s_depthHi);
                vp.X = 0; vp.Y = 0; vp.Width = 512; vp.Height = 384; vp.MinZ = 0.0f; vp.MaxZ = 1.0f;
                s_dev->SetViewport(&vp);
                s_dev->SetPixelShader(s_psComposeHi);
                draw_fullscreen();
                r.x1 = 0; r.y1 = 0; r.x2 = 512; r.y2 = 384;
                pt.x = 0; pt.y = 0;
                s_dev->Resolve(D3DRESOLVE_RENDERTARGET0, &r, s_outHi, &pt, 0, 0, NULL, 0.0f, 0, NULL);
                s_dev->SetRenderTarget(0, s_rt);
                s_dev->SetDepthStencilSurface(s_depth);
                vp.Width = 256; vp.Height = 192;
                s_dev->SetViewport(&vp);
                out[s_screen[e]] = s_outHi;
                continue;   // (no gpu2dcheck of a 2x picture)
            }
            s_dev->SetPixelShader(s_psCompose);
            draw_fullscreen();
            resolve_to(s_out[e]);
            if (s_check)
            {
                resolve_to(s_rb[e]);
                s_checkable[e] = 1;
            }
            out[s_screen[e]] = s_out[e];
        }
        target_end(bb, ds);
        s_fence[s_drawSet] = s_dev->InsertFence();
        s_fenceSet[s_drawSet] = 1;
        HDS_PROF_END(prof);
    }
}

void xb_gpu2d_check(const u8 *const screen[2], u64 frame)
{
    int e;
    if (!s_checkable[0] && !s_checkable[1]) return;
    HDS_PROF_BEGIN(prof, HDS_PROF_HOST_GPU2D);
    s_dev->BlockUntilIdle();
    if (xb_gpu_hung()) { HDS_PROF_END(prof); return; }
    for (e = 0; e < 2; e++)
    {
        const u8 *s = screen[s_screen[e]];
        int i, n = 0;
        if (!s_checkable[e] || !read_back(s_rb[e])) continue;
        for (i = 0; i < 256 * 192; i++)
        {
            u32 v = s_untiled[i];
            u8 r = (u8)((v >> 18) & 63), g = (u8)((v >> 10) & 63), b = (u8)((v >> 2) & 63);   // c8 >> 2
            if (r == s[i * 3] && g == s[i * 3 + 1] && b == s[i * 3 + 2]) continue;
            if (n < 4 && s_checkDetails < 60)
            {
                const HdsG2dLine *l = &s_lines[e][i >> 8];
#define R16(off) ((l->regs[(off) >> 2] >> (((off) & 2) * 8)) & 0xFFFF)
                HDS_WARN("[gpu2dcheck] frame %llu engine %c (%d,%d): gpu %02x %02x %02x cpu %02x %02x %02x | DISPCNT %08x BGCNT %04x %04x %04x %04x "
                         "BLDCNT %04x BLDALPHA %04x BLDY %04x WININ %04x WINOUT %04x WIN0H %04x WIN1H %04x MOSAIC %04x MASTER %04x winV %d%d",
                         (unsigned long long)frame, e ? 'B' : 'A', i & 255, i >> 8, r, g, b, s[i * 3], s[i * 3 + 1], s[i * 3 + 2],
                         l->regs[0], R16(8), R16(10), R16(12), R16(14), R16(0x50), R16(0x52), R16(0x54), R16(0x48), R16(0x4A),
                         R16(0x40), R16(0x42), R16(0x4C), R16(0x6C), l->winV[0], l->winV[1]);
#undef R16
                if (n < 2)
                {
                    // the passes' results at that pixel: BG layers (R G B = colour, A = 0 transparent, 1 opaque,
                    // 2 + alpha 3D) and the OBJ layer (R.G colour | opaque << 15, B attributes, A window)
                    int x = i & 255, y = i >> 8, b;
                    u32 v[5];
                    for (b = 0; b < 5; b++) v[b] = (b == 4 || (s_bgMask[e] & (1 << b))) ? layer_pixel(s_rbl[e][b], x, y) : 0;
                    HDS_WARN("[gpu2dcheck]   layers (ARGB): bg0 %08x bg1 %08x bg2 %08x bg3 %08x obj %08x (BG mask %x, OBJ quads %d)",
                             v[0], v[1], v[2], v[3], v[4], s_bgMask[e], s_nq[e]);
                }
                s_checkDetails++;
            }
            n++;
        }
        s_checkFrames[e]++;
        if (n && s_dumpLeft > 0)
        {
            s_dumpLeft--;
            dump_layers(e, frame);
        }
        if (n)
        {
            s_checkDiffFrames[e]++;
            s_checkDiffPixels[e] += (u64)n;
            if (s_checkDetails < 60 || s_checkDiffFrames[e] % 60 == 1)
                HDS_WARN("[gpu2dcheck] frame %llu engine %c: %d pixels differ", (unsigned long long)frame, e ? 'B' : 'A', n);
        }
        if (s_checkFrames[e] % 60 == 0)
            HDS_INFO("[gpu2dcheck] engine %c: %llu frames checked, %llu differ (%llu pixels)", e ? 'B' : 'A',
                     (unsigned long long)s_checkFrames[e], (unsigned long long)s_checkDiffFrames[e],
                     (unsigned long long)s_checkDiffPixels[e]);
    }
    HDS_PROF_END(prof);
}
