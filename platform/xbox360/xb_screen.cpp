// HarissaDS - screen filters, DS colours and ghosting (xb_screen.h).
#include <xtl.h>
#include <stdlib.h>
#include <string.h>

#include "../../core/common/hds_log.h"
#include "xb_gpu2d.h"
#include "xb_screen.h"
#include "xb_shcache.h"
#include "xb_ui.h"

static const char s_source[] =
    "sampler2D s_tex : register(s0);\n"     // the screen picture
    "sampler2D s_prev : register(s1);\n"    // ghosting passes: the previous frame's picture
    "sampler2D s_aux : register(s2);\n"     // flicker pass: the frame before it; xBR: its edge decisions
    "float4 c_vp : register(c4);\n"         // vertex shader: 2 / width, -2 / height, -1, 1
    "float4 c_size : register(c0);\n"       // pixel shaders: texels w, h, 1 / w, 1 / h
    "float4 c_opt : register(c1);\n"        // x: DS colours
    "struct VI { float4 p : POSITION; float2 uv : TEXCOORD0; };\n"
    "struct VO { float4 p : POSITION; float2 uv : TEXCOORD0; };\n"
    // TV pixel centres are at whole coordinates on Xenos: half a pixel back puts a picture
    // drawn at (x, y) with its texel centres on the TV pixels' centres at scale 1
    "VO vs_main(VI v)\n"
    "{ VO o; o.p = float4((v.p.x - 0.5f) * c_vp.x + c_vp.z, (v.p.y - 0.5f) * c_vp.y + c_vp.w, 0.0f, 1.0f); o.uv = v.uv; return o; }\n"
    "float3 grab(float2 uv) { return tex2D(s_tex, uv).rgb; }\n"
    // DS Lite screen: a narrower gamut (each primary leaks into the others) and lighter mid-tones
    "float3 colours(float3 c)\n"
    "{ if (c_opt.x > 0.0f)\n"
    "  { c = pow(max(c, 0.0f), 2.2f);\n"
    "    c = float3(dot(c, float3(0.82f, 0.14f, 0.04f)), dot(c, float3(0.07f, 0.83f, 0.10f)), dot(c, float3(0.04f, 0.13f, 0.83f)));\n"
    "    c = pow(saturate(c), 1.0f / 2.0f); }\n"
    "  return c; }\n"
    "float4 ps_plain(VO i) : COLOR { return float4(colours(grab(i.uv)), 1.0f); }\n"
    "float4 ps_copy(VO i) : COLOR { return float4(tex2D(s_tex, i.uv).rgb, 1.0f); }\n"
    // ghosting passes at 256 x 192 (point sampler, one DS pixel each): every pixel half and half
    // with the frame before, or only the pixels flickering at 30 Hz (like the frame two before,
    // unlike the last one: a game showing an object every other frame for transparency)
    "float4 ps_blend(VO i) : COLOR { return float4(lerp(tex2D(s_tex, i.uv).rgb, tex2D(s_prev, i.uv).rgb, 0.5f), 1.0f); }\n"
    "float4 ps_flicker(VO i) : COLOR\n"
    "{ float3 c = tex2D(s_tex, i.uv).rgb, a = tex2D(s_prev, i.uv).rgb, b = tex2D(s_aux, i.uv).rgb;\n"
    "  float3 da = abs(c - a), db = abs(c - b);\n"
    "  float w = smoothstep(0.08f, 0.2f, max(da.x, max(da.y, da.z))) * (1.0f - smoothstep(0.04f, 0.12f, max(db.x, max(db.y, db.z))));\n"
    "  return float4(lerp(c, a, 0.5f * w), 1.0f); }\n"
    // The entry points of 0.1.1 (ps_plain, ps_sharpsmooth, ps_lcd, ps_scan, ps_xbr, ps_xbr_fast) keep their
    // text: the same math through the helpers further down compiles to other microcode (fxc orders it
    // differently), and tools/screen_shaders.py --base checks that they stay byte-identical.
    // sharp smooth: inside a DS pixel its colour, across its edge a blend one TV pixel wide (bilinear sampler)
    "float4 ps_sharpsmooth(VO i) : COLOR\n"
    "{ float2 t = i.uv * c_size.xy, sc = 1.0f / max(fwidth(t), 1e-5f), c = floor(t), f = t - c;\n"
    "  f = saturate((f - 0.5f) * sc + 0.5f);\n"
    "  return float4(colours(grab((c + f) * c_size.zw)), 1.0f); }\n"
    // LCD grid / scanlines (point sampler): g = 0 on a DS pixel's edge, 1 a TV pixel inside it
    "float4 ps_lcd(VO i) : COLOR\n"
    "{ float2 t = i.uv * c_size.xy, fw = max(fwidth(t), 1e-5f), f = frac(t);\n"
    "  float3 col = colours(grab((floor(t) + 0.5f) * c_size.zw));\n"
    "  float k = saturate((1.0f / max(fw.x, fw.y) - 1.5f) * 0.5f) * 0.35f;\n"
    "  float2 g = saturate(min(f, 1.0f - f) / fw);\n"
    "  return float4(col * (1.0f - k * (1.0f - g.x * g.y)), 1.0f); }\n"
    "float4 ps_scan(VO i) : COLOR\n"
    "{ float2 t = i.uv * c_size.xy, fw = max(fwidth(t), 1e-5f), f = frac(t);\n"
    "  float3 col = colours(grab((floor(t) + 0.5f) * c_size.zw));\n"
    "  float k = saturate((1.0f / fw.y - 1.2f) * 0.55f) * 0.45f;\n"
    "  float g = saturate(min(f.y, 1.0f - f.y) / fw.y);\n"
    "  return float4(col * (1.0f - k * (1.0f - g)), 1.0f); }\n"
    // xBR level 1 (Hyllian's rule, MIT licence; own code). Neighbourhood of E:
    //      A1 B1 C1
    //   A0 A  B  C  C4
    //   D0 D  E  F  F4
    //   G0 G  H  I  I4
    //      G5 H5 I5
    // four corners at once: x bottom-right (F, H), y top-right (B, F), z top-left (D, B), w bottom-left (H, D)
    // xbr_edges: per corner edr (an edge cuts it) and px (cut towards F / B / D / H rather than H / F / B / D)
    "void xbr_edges(float2 uv, out float4 edr, out float4 px)\n"
    "{ float2 dx = float2(c_size.z, 0.0f), dy = float2(0.0f, c_size.w);\n"
    "  float3 A = grab(uv - dx - dy), B = grab(uv - dy), C = grab(uv + dx - dy);\n"
    "  float3 D = grab(uv - dx), E = grab(uv), F = grab(uv + dx);\n"
    "  float3 G = grab(uv - dx + dy), H = grab(uv + dy), I = grab(uv + dx + dy);\n"
    "  float3 A1 = grab(uv - dx - 2.0f * dy), B1 = grab(uv - 2.0f * dy), C1 = grab(uv + dx - 2.0f * dy);\n"
    "  float3 A0 = grab(uv - 2.0f * dx - dy), D0 = grab(uv - 2.0f * dx), G0 = grab(uv - 2.0f * dx + dy);\n"
    "  float3 C4 = grab(uv + 2.0f * dx - dy), F4 = grab(uv + 2.0f * dx), I4 = grab(uv + 2.0f * dx + dy);\n"
    "  float3 G5 = grab(uv - dx + 2.0f * dy), H5 = grab(uv + 2.0f * dy), I5 = grab(uv + dx + 2.0f * dy);\n"
    "  const float3 Y = float3(14.352f, 28.176f, 5.472f);\n"
    "  float4 b = float4(dot(B, Y), dot(D, Y), dot(H, Y), dot(F, Y));\n"
    "  float4 c = float4(dot(C, Y), dot(A, Y), dot(G, Y), dot(I, Y));\n"
    "  float4 e = dot(E, Y).xxxx;\n"
    "  float4 d = b.yzwx, f = b.wxyz, g = c.zwxy, h = b.zwxy, ii = c.wxyz;\n"
    "  float4 i4 = float4(dot(I4, Y), dot(C1, Y), dot(A0, Y), dot(G5, Y));\n"
    "  float4 i5 = float4(dot(I5, Y), dot(C4, Y), dot(A1, Y), dot(G0, Y));\n"
    "  float4 h5 = float4(dot(H5, Y), dot(F4, Y), dot(B1, Y), dot(D0, Y));\n"
    "  float4 f4 = h5.yzwx;\n"
    "  float4 wd1 = abs(e - c) + abs(e - g) + abs(ii - h5) + abs(ii - f4) + 4.0f * abs(h - f);\n"
    "  float4 wd2 = abs(h - d) + abs(h - i5) + abs(f - i4) + abs(f - b) + 4.0f * abs(e - ii);\n"
    "  edr = step(wd1 + 0.001f, wd2) * step(0.001f, abs(e - f)) * step(0.001f, abs(e - h));\n"
    "  px = step(abs(e - f), abs(e - h)); }\n"
    // the TV pixel: the corner facing its quadrant cut along the edge (E and its four neighbours)
    "float3 xbr_mix(float2 t, float2 fp, float2 uv, float4 edr, float4 px)\n"
    "{ float2 dx = float2(c_size.z, 0.0f), dy = float2(0.0f, c_size.w);\n"
    "  float3 B = grab(uv - dy), D = grab(uv - dx), E = grab(uv), F = grab(uv + dx), H = grab(uv + dy);\n"
    "  float4 fx = float4(1.0f, -1.0f, -1.0f, 1.0f) * fp.y + float4(1.0f, 1.0f, -1.0f, -1.0f) * fp.x;\n"
    "  float4 co = float4(1.5f, 0.5f, -0.5f, 0.5f);\n"
    "  float2 fw = fwidth(t);\n"
    "  float delta = clamp(max(fw.x, fw.y), 0.05f, 0.5f);\n"
    "  float4 w = edr * smoothstep(co - delta, co + delta, fx);\n"
    "  float3 tgt = E; float m = 0.0f;\n"
    "  if (w.x > m) { m = w.x; tgt = px.x > 0.5f ? F : H; }\n"
    "  if (w.y > m) { m = w.y; tgt = px.y > 0.5f ? B : F; }\n"
    "  if (w.z > m) { m = w.z; tgt = px.z > 0.5f ? D : B; }\n"
    "  if (w.w > m) { m = w.w; tgt = px.w > 0.5f ? H : D; }\n"
    "  return lerp(E, tgt, m); }\n"
    // xBR in one pass (21 texels a TV pixel): when the decisions pass did not run for this picture
    "float4 ps_xbr(VO i) : COLOR\n"
    "{ float2 t = i.uv * c_size.xy, fl = floor(t), fp = t - fl, uv = (fl + 0.5f) * c_size.zw;\n"
    "  float4 edr, px; xbr_edges(uv, edr, px);\n"
    "  return float4(colours(xbr_mix(t, fp, uv, edr, px)), 1.0f); }\n"
    // the decisions once per DS pixel (256 x 192 pass): per corner 0 no edge, 0.5 an edge, 1 an edge with px
    "float4 ps_xbr_edges(VO i) : COLOR\n"
    "{ float2 uv = (floor(i.uv * c_size.xy) + 0.5f) * c_size.zw;\n"
    "  float4 edr, px; xbr_edges(uv, edr, px);\n"
    "  return edr * (0.5f + 0.5f * px); }\n"
    // the TV pass with them (6 texels a TV pixel; decisions point-sampled from s_aux)
    "float4 ps_xbr_fast(VO i) : COLOR\n"
    "{ float2 t = i.uv * c_size.xy, fl = floor(t), fp = t - fl, uv = (fl + 0.5f) * c_size.zw;\n"
    "  float4 k = tex2D(s_aux, uv);\n"
    "  return float4(colours(xbr_mix(t, fp, uv, step(0.25f, k), step(0.75f, k))), 1.0f); }\n"
    // Screen effects over any filter (hds_screenfx.h), the math of ps_lcd / ps_scan: col the filtered
    // colour, t the picture's texel coordinates
    "float3 fx_lcd(float3 col, float2 t)\n"
    "{ float2 fw = max(fwidth(t), 1e-5f), f = frac(t);\n"
    "  float k = saturate((1.0f / max(fw.x, fw.y) - 1.5f) * 0.5f) * 0.35f;\n"
    "  float2 g = saturate(min(f, 1.0f - f) / fw);\n"
    "  return col * (1.0f - k * (1.0f - g.x * g.y)); }\n"
    "float3 fx_scan(float3 col, float2 t)\n"
    "{ float2 fw = max(fwidth(t), 1e-5f), f = frac(t);\n"
    "  float k = saturate((1.0f / fw.y - 1.2f) * 0.55f) * 0.45f;\n"
    "  float g = saturate(min(f.y, 1.0f - f.y) / fw.y);\n"
    "  return col * (1.0f - k * (1.0f - g)); }\n"
    // the filters as colours (ps_sharpsmooth, ps_xbr, ps_xbr_fast without the output)
    "float3 f_sharpsmooth(float2 t)\n"
    "{ float2 sc = 1.0f / max(fwidth(t), 1e-5f), c = floor(t), f = t - c;\n"
    "  f = saturate((f - 0.5f) * sc + 0.5f);\n"
    "  return colours(grab((c + f) * c_size.zw)); }\n"
    "float3 f_xbr(float2 t)\n"
    "{ float2 fl = floor(t), fp = t - fl, uv = (fl + 0.5f) * c_size.zw;\n"
    "  float4 edr, px; xbr_edges(uv, edr, px);\n"
    "  return colours(xbr_mix(t, fp, uv, edr, px)); }\n"
    "float3 f_xbr_fast(float2 t)\n"
    "{ float2 fl = floor(t), fp = t - fl, uv = (fl + 0.5f) * c_size.zw;\n"
    "  float4 k = tex2D(s_aux, uv);\n"
    "  return colours(xbr_mix(t, fp, uv, step(0.25f, k), step(0.75f, k))); }\n"
    // smooth and sharp smooth (bilinear sampler), xBR in one pass or with its decisions (point sampler)
    "float4 ps_smooth_lcd(VO i) : COLOR { return float4(fx_lcd(colours(grab(i.uv)), i.uv * c_size.xy), 1.0f); }\n"
    "float4 ps_smooth_scan(VO i) : COLOR { return float4(fx_scan(colours(grab(i.uv)), i.uv * c_size.xy), 1.0f); }\n"
    "float4 ps_sharpsmooth_lcd(VO i) : COLOR { float2 t = i.uv * c_size.xy; return float4(fx_lcd(f_sharpsmooth(t), t), 1.0f); }\n"
    "float4 ps_sharpsmooth_scan(VO i) : COLOR { float2 t = i.uv * c_size.xy; return float4(fx_scan(f_sharpsmooth(t), t), 1.0f); }\n"
    "float4 ps_xbr_lcd(VO i) : COLOR { float2 t = i.uv * c_size.xy; return float4(fx_lcd(f_xbr(t), t), 1.0f); }\n"
    "float4 ps_xbr_scan(VO i) : COLOR { float2 t = i.uv * c_size.xy; return float4(fx_scan(f_xbr(t), t), 1.0f); }\n"
    "float4 ps_xbr_fast_lcd(VO i) : COLOR { float2 t = i.uv * c_size.xy; return float4(fx_lcd(f_xbr_fast(t), t), 1.0f); }\n"
    "float4 ps_xbr_fast_scan(VO i) : COLOR { float2 t = i.uv * c_size.xy; return float4(fx_scan(f_xbr_fast(t), t), 1.0f); }\n";

static const D3DVERTEXELEMENT9 s_elem[] = {
    { 0, 0, D3DDECLTYPE_FLOAT4, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_POSITION, 0 },
    { 0, 16, D3DDECLTYPE_FLOAT2, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 0 },
    D3DDECL_END()
};

struct Vtx
{
    float x, y, z, w, u, v;
};

// PS_BASE shaders compiled by xb_screen_init (all needed); the filter + effect pairs after them the
// first time they are drawn (hds_screenfx_pass names them).
enum { PS_PLAIN, PS_COPY, PS_SHARPSMOOTH, PS_LCD, PS_SCAN, PS_XBR, PS_BLEND, PS_FLICKER, PS_XBR_EDGES, PS_XBR_FAST, PS_BASE,
       PS_COUNT = PS_BASE + 8 };
static const char *const s_entry[PS_COUNT] = { "ps_plain", "ps_copy", "ps_sharpsmooth", "ps_lcd", "ps_scan", "ps_xbr",
                                               "ps_blend", "ps_flicker", "ps_xbr_edges", "ps_xbr_fast",
                                               "ps_smooth_lcd", "ps_smooth_scan", "ps_sharpsmooth_lcd", "ps_sharpsmooth_scan",
                                               "ps_xbr_lcd", "ps_xbr_scan", "ps_xbr_fast_lcd", "ps_xbr_fast_scan" };

static IDirect3DDevice9 *s_dev;
static IDirect3DVertexShader9 *s_vs;
static IDirect3DPixelShader9 *s_ps[PS_COUNT];
static u8 s_psFailed[PS_COUNT];        // a pair's shader did not compile (logged once; drawn without the effect)
static IDirect3DVertexDeclaration9 *s_decl;
// Per screen, all 256 x 192: the last two pictures shown (ghosting's history, s_hist[s][s_head[s]]
// the newest), the ghosted picture made from this frame's, xBR's decisions for it. s_outSrc /
// s_edgeSrc: the screen texture they were made from (drawn only for that one).
static IDirect3DTexture9 *s_hist[2][2], *s_out[2], *s_edge[2];
static IDirect3DTexture9 *s_dummy;     // bound to the units when the passes are done (never a resolve target)
static int s_histN[2], s_head[2];
static IDirect3DTexture9 *s_outSrc[2], *s_edgeSrc[2];
static int s_ready;                    // 1 ready, -1 failed
static int s_filter = HDS_SCREEN_SHARPSMOOTH, s_effect, s_colours, s_ghost;

void xb_screen_set(int filter, int effect, int colours, int ghost)
{
    s_filter = filter >= 0 && filter < HDS_SCREEN_FILTERS ? filter : HDS_SCREEN_SHARPSMOOTH;
    s_effect = effect >= 0 && effect < HDS_SCREEN_EFFECTS ? effect : HDS_SCREEN_FX_OFF;
    s_colours = colours != 0;
    ghost = ghost >= 0 && ghost <= XB_GHOST_FLICKER ? ghost : XB_GHOST_OFF;
    if (ghost != s_ghost) s_outSrc[0] = s_outSrc[1] = NULL;   // the ghosted pictures were made another way
    if (s_filter != HDS_SCREEN_XBR) s_edgeSrc[0] = s_edgeSrc[1] = NULL;
    s_ghost = ghost;
}

int xb_screen_init(IDirect3DDevice9 *dev)
{
    u32 n = 0;
    u8 *code;
    int i, s;
    if (s_ready) return s_ready > 0 ? 0 : -1;
    s_dev = dev;
    s_ready = -1;
    if ((code = xb_shcache_get(s_source, "vs_main", "vs_3_0", &n, "screen")) != NULL)
    {
        dev->CreateVertexShader((const DWORD *)code, &s_vs);
        free(code);
    }
    for (i = 0; i < PS_BASE; i++)
        if ((code = xb_shcache_get(s_source, s_entry[i], "ps_3_0", &n, "screen")) != NULL)
        {
            dev->CreatePixelShader((const DWORD *)code, &s_ps[i]);
            free(code);
        }
    dev->CreateVertexDeclaration(s_elem, &s_decl);
    for (s = 0; s < 2; s++)
    {
        IDirect3DTexture9 **t[4] = { &s_hist[s][0], &s_hist[s][1], &s_out[s], &s_edge[s] };
        for (i = 0; i < 4; i++)
            if (FAILED(dev->CreateTexture(256, 192, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, t[i], NULL))) *t[i] = NULL;
    }
    if (FAILED(dev->CreateTexture(8, 8, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &s_dummy, NULL))) s_dummy = NULL;
    if (!s_vs || !s_decl) return -1;
    for (i = 0; i < PS_BASE; i++)
        if (!s_ps[i])
        {
            HDS_WARN("[screen] filter shader %d did not compile", i);
            return -1;
        }
    s_ready = 1;
    return 0;
}

void xb_screen_size(IDirect3DTexture9 *tex, int *w, int *h)
{
    D3DSURFACE_DESC d;
    *w = 256;
    *h = 192;
    if (tex && SUCCEEDED(tex->GetLevelDesc(0, &d)))
    {
        *w = (int)d.Width;
        *h = (int)d.Height;
    }
}

// corners TL, TR, BL, BR of the TV rectangle -> picture coordinates (UiImageRot's table)
static const float s_uv[4][4][2] = {
    { { 0, 0 }, { 1, 0 }, { 0, 1 }, { 1, 1 } },
    { { 0, 1 }, { 0, 0 }, { 1, 1 }, { 1, 0 } },
    { { 1, 1 }, { 0, 1 }, { 1, 0 }, { 0, 0 } },
    { { 1, 0 }, { 1, 1 }, { 0, 0 }, { 0, 1 } },
};

static void quad(float x, float y, float w, float h, int rot, float vw, float vh)
{
    Vtx v[4];
    float c[4];
    const float (*uv)[2] = s_uv[rot & 3];
    int k;
    for (k = 0; k < 4; k++)
    {
        v[k].x = (k & 1) ? x + w : x;
        v[k].y = (k & 2) ? y + h : y;
        v[k].z = 0.0f;
        v[k].w = 1.0f;
        v[k].u = uv[k][0];
        v[k].v = uv[k][1];
    }
    c[0] = 2.0f / vw;
    c[1] = -2.0f / vh;
    c[2] = -1.0f;
    c[3] = 1.0f;
    s_dev->SetVertexShaderConstantF(4, c, 1);
    s_dev->SetVertexDeclaration(s_decl);
    s_dev->SetVertexShader(s_vs);
    s_dev->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, v, sizeof(v[0]));
}

static void sampler(DWORD unit, int linear)
{
    DWORD f = linear ? D3DTEXF_LINEAR : D3DTEXF_POINT;
    s_dev->SetSamplerState(unit, D3DSAMP_MINFILTER, f);
    s_dev->SetSamplerState(unit, D3DSAMP_MAGFILTER, f);
    s_dev->SetSamplerState(unit, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
    s_dev->SetSamplerState(unit, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
    s_dev->SetSamplerState(unit, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
}

static void size_consts(int tw, int th)
{
    float c[8];
    c[0] = (float)tw;
    c[1] = (float)th;
    c[2] = 1.0f / tw;
    c[3] = 1.0f / th;
    c[4] = s_colours ? 1.0f : 0.0f;
    c[5] = c[6] = c[7] = 0.0f;
    s_dev->SetPixelShaderConstantF(0, c, 2);
}

// The shader of an entry point (hds_screenfx_pass); a filter + effect pair's is compiled (or read
// from the cache) on its first use. -1: none (unknown, or it did not compile).
static int shader_of(const char *entry)
{
    int i;
    u32 n = 0;
    u8 *code;
    for (i = 0; i < PS_COUNT && strcmp(s_entry[i], entry); i++) {}
    if (i == PS_COUNT) return -1;
    if (!s_ps[i] && !s_psFailed[i])
    {
        if ((code = xb_shcache_get(s_source, entry, "ps_3_0", &n, "screen")) != NULL)
        {
            s_dev->CreatePixelShader((const DWORD *)code, &s_ps[i]);
            free(code);
        }
        if (!s_ps[i])
        {
            s_psFailed[i] = 1;
            HDS_WARN("[screen] shader %s did not compile: drawn without the screen effect", entry);
        }
    }
    return s_ps[i] ? i : -1;
}

static void draw(IDirect3DTexture9 *tex, int s, float x, float y, float w, float h, int rot, int filter, int effect, int colours)
{
    int tw, th, ps;
    HdsScreenPass p;
    IDirect3DTexture9 *src = tex, *edge = NULL;
    xb_screen_size(tex, &tw, &th);
    if (s >= 0 && s < 2)
    {
        if (s_ghost && s_outSrc[s] == tex) src = s_out[s];   // this picture ghosted (xb_screen_prepare)
        if (s_edgeSrc[s] == tex) edge = s_edge[s];            // and xBR's decisions for it
    }
    hds_screenfx_pass(filter, effect, edge != NULL, &p);
    if ((ps = shader_of(p.entry)) < 0)
    {
        hds_screenfx_pass(filter, HDS_SCREEN_FX_OFF, edge != NULL, &p);   // the filter alone (always compiled)
        if ((ps = shader_of(p.entry)) < 0) ps = PS_PLAIN;
    }
    if (!p.edges) edge = NULL;
    UiFlush();
    s_dev->SetTexture(0, src);
    s_dev->SetTexture(1, src);
    s_dev->SetTexture(2, edge ? edge : src);
    sampler(0, p.linear);
    sampler(1, p.linear);
    sampler(2, 0);
    {
        int keep = s_colours;
        s_colours = colours;
        size_consts(tw, th);
        s_colours = keep;
    }
    s_dev->SetPixelShader(s_ps[ps]);
    quad(x, y, w, h, rot, (float)UI_WIDTH, (float)UI_HEIGHT);
    if (s_dummy)
    {
        // units 1 and 2 never left on a texture the next passes resolve into
        s_dev->SetTexture(1, s_dummy);
        s_dev->SetTexture(2, s_dummy);
    }
    UiBegin(s_dev);   // the UI's shaders, samplers and textures again (never an empty unit)
}

void xb_screen_draw(IDirect3DTexture9 *tex, int s, float x, float y, float w, float h, int rot)
{
    if (!tex) return;
    if (s_ready <= 0)
    {
        UiImageFilter(s_filter != HDS_SCREEN_SMOOTH);
        UiImageRot(tex, x, y, w, h, rot, 0xFFFFFFFF);
        UiImageFilter(0);
        return;
    }
    draw(tex, s, x, y, w, h, rot, s_filter, s_effect, s_colours);
}

void xb_screen_draw_native(IDirect3DTexture9 *tex, float x, float y)
{
    int tw, th;
    if (!tex) return;
    xb_screen_size(tex, &tw, &th);
    if (s_ready <= 0)
    {
        UiImageFilter(1);
        UiImage(tex, x, y, (float)tw, (float)th, 0.0f, 0xFFFFFFFF);
        UiImageFilter(0);
        return;
    }
    draw(tex, -1, x, y, (float)tw, (float)th, 0, HDS_SCREEN_SHARP, HDS_SCREEN_FX_OFF, 0);
}

// One 256 x 192 pass into the 2D path's EDRAM surface, resolved into dst.
static void pass(int ps, IDirect3DTexture9 *t0, IDirect3DTexture9 *t1, IDirect3DTexture9 *t2, IDirect3DTexture9 *dst)
{
    D3DRECT r;
    D3DPOINT p;
    s_dev->SetTexture(0, t0);
    s_dev->SetTexture(1, t1);
    s_dev->SetTexture(2, t2);
    s_dev->SetPixelShader(s_ps[ps]);
    quad(0.0f, 0.0f, 256.0f, 192.0f, 0, 256.0f, 192.0f);
    r.x1 = 0; r.y1 = 0; r.x2 = 256; r.y2 = 192;
    p.x = 0; p.y = 0;
    s_dev->Resolve(D3DRESOLVE_RENDERTARGET0, &r, dst, &p, 0, 0, NULL, 0.0f, 0, NULL);
}

void xb_screen_prepare(IDirect3DTexture9 *shown[2])
{
    IDirect3DSurface9 *rt, *depth, *bb = NULL, *bds = NULL;
    D3DVIEWPORT9 vp, old;
    int s, xbr = s_filter == HDS_SCREEN_XBR;
    s_outSrc[0] = s_outSrc[1] = s_edgeSrc[0] = s_edgeSrc[1] = NULL;
    if (!s_ghost) s_histN[0] = s_histN[1] = 0;
    if ((!s_ghost && !xbr) || s_ready <= 0 || !s_dummy || xb_gpu2d_surfaces(&rt, &depth) != 0) return;
    s_dev->GetRenderTarget(0, &bb);
    s_dev->GetDepthStencilSurface(&bds);
    s_dev->GetViewport(&old);
    s_dev->SetRenderTarget(0, rt);
    s_dev->SetDepthStencilSurface(NULL);
    vp.X = 0; vp.Y = 0; vp.Width = 256; vp.Height = 192; vp.MinZ = 0.0f; vp.MaxZ = 1.0f;
    s_dev->SetViewport(&vp);
    s_dev->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
    s_dev->SetRenderState(D3DRS_ZENABLE, FALSE);
    s_dev->SetRenderState(D3DRS_STENCILENABLE, FALSE);
    s_dev->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
    sampler(0, 0);
    sampler(1, 0);
    sampler(2, 0);
    size_consts(256, 192);
    for (s = 0; s < 2; s++)
    {
        IDirect3DTexture9 *tex = shown[s], *src = tex;
        int tw, th;
        if (!tex || !s_hist[s][0] || !s_hist[s][1] || !s_out[s] || !s_edge[s])
        {
            s_histN[s] = 0;
            continue;
        }
        xb_screen_size(tex, &tw, &th);
        if (tw != 256 || th != 192)
        {
            s_histN[s] = 0;   // (high-resolution 3D picture: no ghosting, the one-pass xBR)
            continue;
        }
        if (s_ghost)
        {
            IDirect3DTexture9 *p1 = s_hist[s][s_head[s]], *p2 = s_hist[s][s_head[s] ^ 1];
            if (s_ghost == XB_GHOST_ALL && s_histN[s] >= 1)
            {
                pass(PS_BLEND, tex, p1, s_dummy, s_out[s]);
                s_outSrc[s] = tex;
                src = s_out[s];
            }
            else if (s_ghost == XB_GHOST_FLICKER && s_histN[s] >= 2)
            {
                pass(PS_FLICKER, tex, p1, p2, s_out[s]);
                s_outSrc[s] = tex;
                src = s_out[s];
            }
            // this frame's picture as it is into the older slot, which becomes the newest
            pass(PS_COPY, tex, s_dummy, s_dummy, p2);
            s_head[s] ^= 1;
            if (s_histN[s] < 2) s_histN[s]++;
        }
        if (xbr)
        {
            pass(PS_XBR_EDGES, src, s_dummy, s_dummy, s_edge[s]);
            s_edgeSrc[s] = tex;
        }
    }
    s_dev->SetTexture(0, s_dummy);   // never an empty unit, never a texture just resolved into
    s_dev->SetTexture(1, s_dummy);
    s_dev->SetTexture(2, s_dummy);
    s_dev->SetRenderTarget(0, bb);
    s_dev->SetDepthStencilSurface(bds);
    s_dev->SetViewport(&old);
    if (bb) bb->Release();
    if (bds) bds->Release();
}
