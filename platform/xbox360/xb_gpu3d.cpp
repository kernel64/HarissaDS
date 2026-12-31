// HarissaDS - the DS 3D rendering engine on the Xenos GPU (see xb_gpu3d.h).
#include "xb_gpu3d.h"

#include <xgraphics.h>
#include <stdlib.h>
#include <string.h>

#include "../../core/common/hds_log.h"
#include "../../core/common/hds_prof.h"
#include "../../core/ds/hds_ds.h"
#include "../../core/ds/hds_gx.h"
#include "../../core/ds/hds_gx_levels.h"
#include "xb_gpu2d.h"
#include "xb_shcache.h"
#include "xb_gpu3d_kernel.h"
#include "../../core/common/hds_thread.h"
#include "../host/png_write.h"

#include <stdio.h>
#include <algorithm>

// ---------------------------------------------------------------------------
// Shaders

static const char s_source[] =
    // polygons: positions in clip space (w = the vertex's W: perspective-correct
    // attributes), colour on the 6-bit scale / 63 and alpha / 31 in TEXCOORD1,
    // texture coordinates, shading mode and textured flag in TEXCOORD0
    // stream: p = (screen x, y, depth (24 bits), W) as floats; c = (r, g, b) 9-bit,
    // polygon alpha 0-31 (SHORT4); t = (s, t) 1.11.4, mode + 4 * textured,
    // log2(width / 8) + 8 * log2(height / 8) (SHORT4)
    "struct VI { float4 p : POSITION; float4 c : TEXCOORD1; float4 t : TEXCOORD0; };\n"
    // d.x: the vertex's depth value / 2^24, interpolated perspective-correctly: with W-buffering (the value is W)
    // that is the DS's per-pixel W (ps_poly_w writes it as the depth; with Z-buffering the depth stays p.z, linear)
    "struct VO { float4 p : POSITION; float4 c : TEXCOORD1; float4 t : TEXCOORD0; float4 d : TEXCOORD2; };\n"
    // cVp: x the half pixel (0.5 native, 0.25 at 2x: Xenos samples at integer positions of the target), y 1 / 128, z 1 / 96
    "float4 cVp : register(c0);\n"
    "VO vs_poly(VI i)\n"
    "{\n"
    "    VO o;\n"
    "    float w = max(i.p.w, 1.0f);\n"
    // the pixel (x, y) covers [x, x + 1): its sample point is x + 0.5
    "    o.p = float4(((i.p.x - cVp.x) * cVp.y - 1.0f) * w, (1.0f - (i.p.y - cVp.x) * cVp.z) * w, i.p.z * (1.0f / 16777216.0f) * w, w);\n"
    "    o.c = i.c;\n"
    // (d.y / d.z: the depth linear on the screen, as the depth buffer gets it with Z-buffering)
    "    o.d = float4(i.p.z * (1.0f / 16777216.0f), i.p.z * (1.0f / 16777216.0f) * w, w, 0.0f);\n"
    "    float wl = i.t.w - floor(i.t.w / 8.0f) * 8.0f, hl = floor(i.t.w / 8.0f);\n"
    "    float textured = floor(i.t.z / 4.0f);\n"
    "    o.t = float4(i.t.x / (exp2(wl) * 128.0f), i.t.y / (exp2(hl) * 128.0f), i.t.z - textured * 4.0f, textured);\n"
    "    return o;\n"
    "}\n"
    "sampler sTex : register(s0);\n"
    "sampler sToon : register(s1);\n"
    "float4 cFrame : register(c0);\n"   // x: highlight shading (DISP3DCNT bit 1)
    // the software rasterizer's shade() on the 6-bit scale
    "float4 shade(VO i)\n"
    "{\n"
    "    float vr = floor(i.c.x / 8.0f), vg = floor(i.c.y / 8.0f), vb = floor(i.c.z / 8.0f);\n"
    "    float va = floor(i.c.w + 0.5f);\n"
    "    float tr = 63.0f, tg = 63.0f, tb = 63.0f, ta = 31.0f;\n"
    "    float r = vr, g = vg, b = vb, a = va;\n"
    "    float mode = i.t.z, textured = i.t.w;\n"
    "    [branch] if (textured > 0.5f)\n"
    "    {\n"
    "        float4 t = tex2D(sTex, i.t.xy);\n"
    "        tr = floor(t.r * 63.0f + 0.5f); tg = floor(t.g * 63.0f + 0.5f); tb = floor(t.b * 63.0f + 0.5f);\n"
    "        ta = floor(t.a * 31.0f + 0.5f);\n"
    "    }\n"
    "    if (mode > 0.5f && mode < 1.5f)\n"   // decal
    "    {\n"
    "        if (textured > 0.5f)\n"
    "        {\n"
    "            if (ta > 30.5f) { r = tr; g = tg; b = tb; }\n"
    "            else if (ta > 0.5f)\n"
    "            {\n"
    "                r = floor((tr * ta + vr * (31.0f - ta)) / 32.0f);\n"
    "                g = floor((tg * ta + vg * (31.0f - ta)) / 32.0f);\n"
    "                b = floor((tb * ta + vb * (31.0f - ta)) / 32.0f);\n"
    "            }\n"
    "        }\n"
    "    }\n"
    "    else if (mode > 1.5f && mode < 2.5f)\n"   // toon / highlight
    "    {\n"
    "        float4 tc = tex2D(sToon, float2((floor(vr * 0.5f) + 0.5f) / 32.0f, 0.5f));\n"
    "        float sr = floor(tc.r * 63.0f + 0.5f), sg = floor(tc.g * 63.0f + 0.5f), sb = floor(tc.b * 63.0f + 0.5f);\n"
    "        if (cFrame.x > 0.5f)\n"
    "        {\n"
    "            r = vr; g = vr; b = vr;\n"
    "            if (textured > 0.5f)\n"
    "            {\n"
    "                r = floor(((tr + 1.0f) * (vr + 1.0f) - 1.0f) / 64.0f);\n"
    "                g = floor(((tg + 1.0f) * (vr + 1.0f) - 1.0f) / 64.0f);\n"
    "                b = floor(((tb + 1.0f) * (vr + 1.0f) - 1.0f) / 64.0f);\n"
    "                a = floor(((ta + 1.0f) * (va + 1.0f) - 1.0f) / 32.0f);\n"
    "            }\n"
    "            r = min(r + sr, 63.0f); g = min(g + sg, 63.0f); b = min(b + sb, 63.0f);\n"
    "        }\n"
    "        else if (textured > 0.5f)\n"
    "        {\n"
    "            r = floor(((tr + 1.0f) * (sr + 1.0f) - 1.0f) / 64.0f);\n"
    "            g = floor(((tg + 1.0f) * (sg + 1.0f) - 1.0f) / 64.0f);\n"
    "            b = floor(((tb + 1.0f) * (sb + 1.0f) - 1.0f) / 64.0f);\n"
    "            a = floor(((ta + 1.0f) * (va + 1.0f) - 1.0f) / 32.0f);\n"
    "        }\n"
    "        else { r = sr; g = sg; b = sb; }\n"
    "    }\n"
    "    else if (textured > 0.5f)\n"   // modulation
    "    {\n"
    "        r = floor(((tr + 1.0f) * (vr + 1.0f) - 1.0f) / 64.0f);\n"
    "        g = floor(((tg + 1.0f) * (vg + 1.0f) - 1.0f) / 64.0f);\n"
    "        b = floor(((tb + 1.0f) * (vb + 1.0f) - 1.0f) / 64.0f);\n"
    "        a = floor(((ta + 1.0f) * (va + 1.0f) - 1.0f) / 32.0f);\n"
    "    }\n"
    "    return float4(r / 63.0f, g / 63.0f, b / 63.0f, a / 31.0f);\n"
    "}\n"
    "float4 ps_poly(VO i) : COLOR0 { return shade(i); }\n"
    // W-buffering (SWAP_BUFFERS bit 1): the depth is W, hyperbolic on the screen, so the per-pixel value
    // comes from the perspective-correct attribute instead of the linearly interpolated position z
    "struct PSW { float4 c : COLOR0; float z : DEPTH; };\n"
    "PSW ps_poly_w(VO i) { PSW o; o.c = shade(i); o.z = i.d.x; return o; }\n"
    // depth test "equal" (polygon attribute bit 14): the DS draws where the depth is within 200h of the one there,
    // on both sides. No D3D test does that: the shader compares with a copy of the depth buffer (depth test off).
    // cEq.y: 1 / the copy's size
    "sampler sEq : register(s6);\n"
    "float4 cEq : register(c8);\n"
    "void eq_test(float z, float2 vp)\n"
    "{\n"
    "    float2 px = floor(vp + 0.25f);\n"
    "    clip(512.5f / 16777216.0f - abs(z - tex2Dlod(sEq, float4((px + 0.5f) * cEq.y, 0.0f, 0.0f)).x));\n"
    "}\n"
    "float4 ps_poly_eq(VO i, float2 vp : VPOS) : COLOR0 { eq_test(i.d.y / i.d.z, vp); return shade(i); }\n"
    "PSW ps_poly_w_eq(VO i, float2 vp : VPOS) { PSW o; eq_test(i.d.x, vp); o.c = shade(i); o.z = i.d.x; return o; }\n"
    // the packing pass: full-screen, positions in pixels
    "struct VOM { float4 p : POSITION; float4 tc : TEXCOORD0; };\n"
    "VOM vs_main(float4 p : POSITION)\n"
    "{ VOM o; o.p = float4(p.x * (1.0f / 128.0f) - 1.0f, 1.0f - p.y * (1.0f / 96.0f), 0.0f, 1.0f); o.tc = float4(p.x, p.y, 0.0f, 0.0f); return o; }\n"
    "sampler sCol : register(s0);\n"
    "float4 ps_pack(VOM i) : COLOR0\n"
    "{\n"
    // (pixel centres are at integer positions: tc is n +/- a rounding error there, floor(tc) gave n - 1 on one
    // of the two triangles: the layer was shifted by a pixel, left or up)
    "    float2 px = floor(i.tc.xy + 0.5f);\n"
    "    float4 c = tex2D(sCol, (px + 0.5f) / 256.0f);\n"
    "    float r = floor(c.r * 63.0f + 0.5f), g = floor(c.g * 63.0f + 0.5f), b = floor(c.b * 63.0f + 0.5f);\n"
    "    float a = floor(c.a * 31.0f + 0.5f);\n"
    "    float gl = g - floor(g / 4.0f) * 4.0f, bl = b - floor(b / 16.0f) * 16.0f;\n"
    "    float b0 = r + gl * 64.0f, b1 = floor(g / 4.0f) + bl * 16.0f, b2 = floor(b / 16.0f) + a * 4.0f;\n"
    // a texel of the layer: byte 0 in B, 1 in G, 2 in R (as the data texture's)
    "    return float4(b2 / 255.0f, b1 / 255.0f, b0 / 255.0f, 0.0f);\n"
    "}\n"
    // 2x (xb_gpu3d_set_hires): the same packing of a 512 x 384 target, the pixel from VPOS
    "float4 ps_pack_hi(float2 vp : VPOS) : COLOR0\n"
    "{\n"
    "    float2 px = floor(vp + 0.25f);\n"
    "    float4 c = tex2D(sCol, (px + 0.5f) / 512.0f);\n"
    "    float r = floor(c.r * 63.0f + 0.5f), g = floor(c.g * 63.0f + 0.5f), b = floor(c.b * 63.0f + 0.5f);\n"
    "    float a = floor(c.a * 31.0f + 0.5f);\n"
    "    float gl = g - floor(g / 4.0f) * 4.0f, bl = b - floor(b / 16.0f) * 16.0f;\n"
    "    float b0 = r + gl * 64.0f, b1 = floor(g / 4.0f) + bl * 16.0f, b2 = floor(b / 16.0f) + a * 4.0f;\n"
    "    return float4(b2 / 255.0f, b1 / 255.0f, b0 / 255.0f, 0.0f);\n"
    "}\n";

// Exact mode (xb_gpu3d.h): prelude + the span kernel (xb_gpu3d_kernel.h) + these entries
static const char s_exactPrelude[] = "#define FLOOR(x) floor(x)\n#define RCP(x) (1.0f / (x))\n";
static const char s_exactEntries[] =
    // exact mode: one screen rectangle per polygon; each pixel fetches its line's span record
    // (hds_gx.h) and redoes the rasterizer's pixel loop (hds_gx_span_kernel.hlsl)
    // stream: p = (screen x, y, first record index, first line + 256 * lines) as floats;
    // c = (polygon alpha, mode + 4 * textured + 8 * W-buffer, log2(width / 8) + 8 * log2(height / 8) + 64 * TEXIMAGE_PARAM
    // bits 16-19, the texture's row in its atlas page) (SHORT4); t = (the polygon's number, the texture's column in its
    // atlas page, polygon ID, shadow flag)
    "struct VIX { float4 p : POSITION; float4 c : TEXCOORD1; float4 t : TEXCOORD0; };\n"
    "struct VOX { float4 p : POSITION; float4 k : TEXCOORD0; float4 c : TEXCOORD1; float4 t : TEXCOORD2; };\n"
    "VOX vs_exact(VIX i)\n"
    "{\n"
    "    VOX o;\n"
    "    o.p = float4(i.p.x * (1.0f / 128.0f) - 1.0f, 1.0f - i.p.y * (1.0f / 96.0f), 0.5f, 1.0f);\n"
    "    o.k = float4(i.p.z, i.p.w, 0.0f, 0.0f);\n"
    "    o.c = i.c;\n"
    "    o.t = i.t;\n"   // t.x: the polygon's number in the frame (0: the rear plane)
    "    return o;\n"
    "}\n"
    "sampler sTex : register(s0);\n"
    "sampler sToon : register(s1);\n"
    "sampler sRec : register(s2);\n"
    "sampler sAux2 : register(s3);\n"
    "sampler sBelow : register(s4);\n"
    // the anti-aliasing pass: copies of the top's depth (second target), 8 x 5 slots of 256 x 192 in 2048 x 1024
    "sampler sSnap : register(s5);\n"
    // x: 1 in the anti-aliasing pass (the layer under the edge pixels: see xb_gpu3d_sink)
    "float4 cPass : register(c1);\n"
    // the anti-aliasing pass, translucent polygons: x 1 = only the pixels that pass the top's depth test (blended into
    // the layer under the edge without its depth test), 2 = only those that fail it (tested against that layer's
    // depth); y: depth test "equal" (<=); z, w: the top depth copy's slot (texels)
    "float4 cSnap : register(c3);\n"
    // variant for the polygons with the depth test "equal" (attribute bit 14: within 200h of the depth there, on both
    // sides): sampler 6 a copy of the depth buffer (D24S8), cEq.x 1 = test against it (the depth test is off then)
    "#ifdef HDS_EQ\n"
    "sampler sEq : register(s6);\n"
    "float4 cEq : register(c8);\n"
    "#endif\n"
    "float sk_z3(float4 v) { return floor(v.r * 255.0f + 0.5f) * 65536.0f + floor(v.g * 255.0f + 0.5f) * 256.0f + floor(v.b * 255.0f + 0.5f); }\n"
    // x: 1 when the texture is an atlas page (sampled at the texture's place there), else the texture's own
    "float4 cTex : register(c2);\n"
    // x: highlight shading (DISP3DCNT bit 1); y: depth encoding (0: D3D's d * (2^24 - 1) rounding, 1: plain d / 2^24);
    // z: 1 / record texture rows
    "float4 cFrame : register(c0);\n"
    "float4 rec(float idx, float k)\n"
    "{\n"
    "    float row = floor(idx * (1.0f / 256.0f));\n"
    "    float col = idx - row * 256.0f;\n"
    "    return tex2Dlod(sRec, float4((col * 4.0f + k + 0.5f) * (1.0f / 1024.0f), (row + 0.5f) * cFrame.z, 0.0f, 0.0f));\n"
    "}\n"
    // the rasterizer's shade() on the 6-bit scale (as ps_poly's), from the vertex colour, the polygon alpha and the texel
    "float4 shade_x(float vr, float vg, float vb, float va, float4 t, float mode, float textured)\n"
    "{\n"
    "    float tr = 63.0f, tg = 63.0f, tb = 63.0f, ta = 31.0f;\n"
    "    float r = vr, g = vg, b = vb, a = va;\n"
    "    if (textured > 0.5f)\n"
    "    {\n"
    "        tr = floor(t.r * 63.0f + 0.5f); tg = floor(t.g * 63.0f + 0.5f); tb = floor(t.b * 63.0f + 0.5f);\n"
    "        ta = floor(t.a * 31.0f + 0.5f);\n"
    "    }\n"
    "    if (mode > 0.5f && mode < 1.5f)\n"
    "    {\n"
    "        if (textured > 0.5f)\n"
    "        {\n"
    "            if (ta > 30.5f) { r = tr; g = tg; b = tb; }\n"
    "            else if (ta > 0.5f)\n"
    "            {\n"
    "                r = floor((tr * ta + vr * (31.0f - ta)) / 32.0f);\n"
    "                g = floor((tg * ta + vg * (31.0f - ta)) / 32.0f);\n"
    "                b = floor((tb * ta + vb * (31.0f - ta)) / 32.0f);\n"
    "            }\n"
    "        }\n"
    "    }\n"
    "    else if (mode > 1.5f && mode < 2.5f)\n"
    "    {\n"
    "        float4 tc = tex2Dlod(sToon, float4((floor(vr * 0.5f) + 0.5f) / 32.0f, 0.5f, 0.0f, 0.0f));\n"
    "        float sr = floor(tc.r * 63.0f + 0.5f), sg = floor(tc.g * 63.0f + 0.5f), sb = floor(tc.b * 63.0f + 0.5f);\n"
    "        if (cFrame.x > 0.5f)\n"
    "        {\n"
    "            r = vr; g = vr; b = vr;\n"
    "            if (textured > 0.5f)\n"
    "            {\n"
    "                r = floor(((tr + 1.0f) * (vr + 1.0f) - 1.0f) / 64.0f);\n"
    "                g = floor(((tg + 1.0f) * (vr + 1.0f) - 1.0f) / 64.0f);\n"
    "                b = floor(((tb + 1.0f) * (vr + 1.0f) - 1.0f) / 64.0f);\n"
    "                a = floor(((ta + 1.0f) * (va + 1.0f) - 1.0f) / 32.0f);\n"
    "            }\n"
    "            r = min(r + sr, 63.0f); g = min(g + sg, 63.0f); b = min(b + sb, 63.0f);\n"
    "        }\n"
    "        else if (textured > 0.5f)\n"
    "        {\n"
    "            r = floor(((tr + 1.0f) * (sr + 1.0f) - 1.0f) / 64.0f);\n"
    "            g = floor(((tg + 1.0f) * (sg + 1.0f) - 1.0f) / 64.0f);\n"
    "            b = floor(((tb + 1.0f) * (sb + 1.0f) - 1.0f) / 64.0f);\n"
    "            a = floor(((ta + 1.0f) * (va + 1.0f) - 1.0f) / 32.0f);\n"
    "        }\n"
    "        else { r = sr; g = sg; b = sb; }\n"
    "    }\n"
    "    else if (textured > 0.5f)\n"
    "    {\n"
    "        r = floor(((tr + 1.0f) * (vr + 1.0f) - 1.0f) / 64.0f);\n"
    "        g = floor(((tg + 1.0f) * (vg + 1.0f) - 1.0f) / 64.0f);\n"
    "        b = floor(((tb + 1.0f) * (vb + 1.0f) - 1.0f) / 64.0f);\n"
    "        a = floor(((ta + 1.0f) * (va + 1.0f) - 1.0f) / 32.0f);\n"
    "    }\n"
    "    return float4(r / 63.0f, g / 63.0f, b / 63.0f, a / 31.0f);\n"
    "}\n"
    // x (second target, bound when fog is on): the DS depth in r, g, b (8 bits each), a: 1 for an opaque pixel
    // (with the batch's blend state: the fog flag set by an opaque pixel of a fogged polygon, kept by its
    // translucent pixels, cleared by any pixel of a polygon without fog, as pixel_write does)
    // w (third target): r the pixel's anti-aliasing coverage / 31, g, b the polygon's number (opaque pixels only:
    // translucent and shadow batches do not write it, a translucent pixel keeps the edge's coverage)
    "struct PSX { float4 c : COLOR0; float4 x : COLOR1; float4 w : COLOR2; float z : DEPTH; };\n"
    "PSX ps_exact(VOX i, float2 vp : VPOS)\n"
    "{\n"
    "    PSX o;\n"
    // the pixel's own position (whatever the half-pixel convention), the polygon's constants (rounded: interpolated)
    "    float x = floor(vp.x + 0.25f), y = floor(vp.y + 0.25f);\n"
    "    float base = floor(i.k.x + 0.5f), yl = floor(i.k.y + 0.5f);\n"
    "    float lines = floor(yl * (1.0f / 256.0f));\n"
    "    float li = y - (yl - lines * 256.0f);\n"
    "    clip(li);\n"
    "    clip(lines - 1.0f - li);\n"
    "    float pnum = floor(i.t.x + 0.5f), pidh = floor(pnum * (1.0f / 256.0f)), pidl = pnum - pidh * 256.0f;\n"
    // the anti-aliasing pass: only the edge pixels (coverage below 31), and not the polygon that is on top there.
    // First of all: most pixels of that pass end here, before the records are read
    "    float out0 = 0.0f;\n"
    "    [branch] if (cPass.x > 0.5f)\n"
    "    {\n"
    "        float4 w0 = tex2Dlod(sAux2, float4((x + 0.5f) / 256.0f, (y + 0.5f) / 256.0f, 0.0f, 0.0f));\n"
    "        out0 = (w0.r > 0.98f || abs(floor(w0.g * 255.0f + 0.5f) - pidl) + abs(floor(w0.b * 255.0f + 0.5f) - pidh) < 0.5f) ? 1.0f : 0.0f;\n"
    "    }\n"
    "    [branch] if (out0 > 0.5f)\n"
    "    {\n"
    "        clip(-1.0f);\n"
    "        o.c = float4(0.0f, 0.0f, 0.0f, 0.0f); o.x = o.c; o.w = o.c; o.z = 0.0f;\n"
    "        return o;\n"
    "    }\n"
    "    float idx = base + li;\n"
    "    float4 R0 = rec(idx, 0.0f), R1 = rec(idx, 1.0f);\n"
    "    float keep = sk_covered(R0, R1, x);\n"
    "    float polyId = floor(i.t.z + 0.5f);\n"
    // a shadow polygon (not the mask) leaves out the pixels whose opaque polygon has its ID (pixel_test);
    // sampler 3: the third target resolved after the opaque polygons
    "    [branch] if (i.t.w > 0.5f)\n"
    "    {\n"
    "        float se = floor(tex2Dlod(sAux2, float4((x + 0.5f) / 256.0f, (y + 0.5f) / 256.0f, 0.0f, 0.0f)).a * 255.0f + 0.5f);\n"
    "        keep = abs(se - floor(se * (1.0f / 64.0f)) * 64.0f - polyId) < 0.5f ? 0.0f : keep;\n"
    "    }\n"
    // pixels left out end here: a real branch, so that the rest of the pipeline is skipped for whole groups of pixels
    // (clip alone does not stop the work; most of a polygon's rectangle is outside it)
    "    [branch] if (keep < 0.5f)\n"
    "    {\n"
    "        clip(-1.0f);\n"
    "        o.c = float4(0.0f, 0.0f, 0.0f, 0.0f); o.x = o.c; o.w = o.c; o.z = 0.0f;\n"
    "        return o;\n"
    "    }\n"
    "    float4 R2 = rec(idx, 2.0f), R3 = rec(idx, 3.0f);\n"
    "    float alpha = floor(i.c.x + 0.5f), fl = floor(i.c.y + 0.5f), tszw = floor(i.c.z + 0.5f);\n"
    "    float wrap = floor(tszw * (1.0f / 64.0f)), tsz = tszw - wrap * 64.0f;\n"
    "    float aox = floor(i.t.y + 0.5f), aoy = floor(i.c.w + 0.5f);\n"
    "    float wbuf = sk_bit(fl, 0.125f);\n"
    "    float textured = sk_bit(fl, 0.25f);\n"
    "    float mode = fl - floor(fl * 0.25f) * 4.0f;\n"
    "    float4 I = sk_interp(R0, x);\n"
    "    float4 a = sk_zst(I, R1, R2, R3, wbuf);\n"
    "    float4 c = sk_rgb(I, R1, R2, R3);\n"
    "    float4 t = float4(1.0f, 1.0f, 1.0f, 1.0f);\n"
    "    [branch] if (textured > 0.5f)\n"
    "    {\n"
    "        float hl = floor(tsz * 0.125f), wl = tsz - hl * 8.0f;\n"
    "        float ss = sk_texel(a.y, wl, sk_bit(wrap, 1.0f), sk_bit(wrap, 0.25f));\n"
    "        float tt = sk_texel(a.z, hl, sk_bit(wrap, 0.5f), sk_bit(wrap, 0.125f));\n"
    // the texel's centre (point sampling, clamp addressing: the coordinates are already wrapped)
    "        float2 tsc = cTex.x > 0.5f ? float2(1.0f / 1024.0f, 1.0f / 1024.0f) : float2(0.125f * sk_ipow2(wl), 0.125f * sk_ipow2(hl));\n"
    "        t = tex2Dlod(sTex, float4((aox + ss + 0.5f) * tsc.x, (aoy + tt + 0.5f) * tsc.y, 0.0f, 0.0f));\n"
    "    }\n"
    "    o.c = shade_x(floor(c.x * 0.125f), floor(c.y * 0.125f), floor(c.z * 0.125f), alpha, t, mode, textured);\n"
    // debug (ini gpu3dexactdbg): 1 the texel coordinates (r = ss mod 64, g = tt mod 64, b = their bits 6-8),
    // 2 the vertex colour (6 bits), instead of the shaded colour (blending off); compiled in only then (~10 % of
    // the shader's instructions)
    "#ifdef HDS_EXACT_DBG\n"
    "    float ssd = 0.0f, ttd = 0.0f;\n"
    "    if (textured > 0.5f) { float hl2 = floor(tsz * 0.125f), wl2 = tsz - hl2 * 8.0f;\n"
    "        ssd = sk_texel(a.y, wl2, sk_bit(wrap, 1.0f), sk_bit(wrap, 0.25f)); ttd = sk_texel(a.z, hl2, sk_bit(wrap, 0.5f), sk_bit(wrap, 0.125f)); }\n"
    "    if (cFrame.w > 0.5f && cFrame.w < 1.5f)\n"
    "    {\n"
    "        float sh6 = floor(ssd * (1.0f / 64.0f)), th6 = floor(ttd * (1.0f / 64.0f));\n"
    "        o.c = float4((ssd - sh6 * 64.0f) / 63.0f, (ttd - th6 * 64.0f) / 63.0f, (sh6 - floor(sh6 * 0.125f) * 8.0f + 8.0f * (th6 - floor(th6 * 0.125f) * 8.0f)) / 63.0f, 1.0f);\n"
    "    }\n"
    "    else if (cFrame.w > 3.5f) o.c = float4(frac(vp.x), frac(vp.y), 0.0f, 1.0f);\n"
    "    else if (cFrame.w > 2.5f) { float xh = floor(x * (1.0f / 64.0f)), yh = floor(y * (1.0f / 64.0f)); o.c = float4((x - xh * 64.0f) / 63.0f, (y - yh * 64.0f) / 63.0f, (xh + 8.0f * yh) / 63.0f, 1.0f); }\n"
    "    else if (cFrame.w > 1.5f) o.c = float4(floor(c.x * 0.125f) / 63.0f, floor(c.y * 0.125f) / 63.0f, floor(c.z * 0.125f) / 63.0f, 1.0f);\n"
    "#endif\n"
    // The colour target holds c + 16 for each 6-bit channel (n / 255) and (a + 1) / 32 for the alpha. Blending is done
    // here, not by the GPU's blender (it quantizes the source and the factors to the target's 8 bits): blended
    // passes (cPass.y) read what is under the pixel from a copy of the target (sampler 4, resolved before each group
    // of translucent polygons that do not overlap) and apply pixel_write's formula; the alpha test (cPass.z: the
    // reference, -1 without) is on the polygon's own alpha
    "    float ownA = floor(o.c.a * 31.0f + 0.5f);\n"   // (the polygon's own alpha: opaque pixel or not)
    "    if (cPass.w > 0.5f) clip(cPass.w < 1.5f ? ownA - 30.5f : 30.5f - ownA);\n"
    "    {\n"
    "        float er = floor(o.c.r * 63.0f + 0.5f), eg = floor(o.c.g * 63.0f + 0.5f), eb = floor(o.c.b * 63.0f + 0.5f);\n"
    "        float ea = floor(o.c.a * 31.0f + 0.5f);\n"
    "        clip(ea - 0.5f);\n"
    "        clip(ea - cPass.z - 0.5f);\n"
    "        [branch] if (cPass.y > 0.5f)\n"
    "        {\n"
    "            float4 dv = tex2Dlod(sBelow, float4((x + 0.5f) / 256.0f, (y + 0.5f) / 256.0f, 0.0f, 0.0f));\n"
    "            float da = max(floor(dv.a * 32.0f + 0.5f) - 1.0f, 0.0f);\n"
    "            if (da > 0.5f)\n"
    "            {\n"
    "                float ka = ea + 1.0f, kd = 31.0f - ea;\n"
    "                er = floor((er * ka + max(floor(dv.r * 255.0f + 0.5f) - 16.0f, 0.0f) * kd) * (1.0f / 32.0f));\n"
    "                eg = floor((eg * ka + max(floor(dv.g * 255.0f + 0.5f) - 16.0f, 0.0f) * kd) * (1.0f / 32.0f));\n"
    "                eb = floor((eb * ka + max(floor(dv.b * 255.0f + 0.5f) - 16.0f, 0.0f) * kd) * (1.0f / 32.0f));\n"
    "                ea = max(ea, da);\n"
    "            }\n"
    "        }\n"
    "        o.c = float4((er + 16.0f) / 255.0f, (eg + 16.0f) / 255.0f, (eb + 16.0f) / 255.0f, (ea + 1.0f) / 32.0f);\n"
    "    }\n"
    // the depth buffer (D24S8) holds round(d * (2^24 - 1)): d = z / 2^24 below 2^23, (z + 1) / 2^24 from there gives z back
    "    float z = min(max(a.x, 0.0f), 16777215.0f);\n"
    // (the anti-aliasing pass: a translucent pixel that passes the top's depth test is blended into the layer under
    // the edge as well, one that fails it is tested against that layer: pixel_test / pixel_write)
    "#ifdef HDS_EQ\n"
    "    [branch] if (cEq.x > 0.5f)\n"
    "    {\n"
    "        float zq = floor(tex2Dlod(sEq, float4((x + 0.5f) / 256.0f, (y + 0.5f) / 256.0f, 0.0f, 0.0f)).x * 16777215.0f + 0.5f);\n"
    "        clip(512.5f - abs(z - zq));\n"
    "    }\n"
    "#endif\n"
    "    [branch] if (cSnap.x > 0.5f)\n"
    "    {\n"
    "        float zt = sk_z3(tex2Dlod(sSnap, float4((x + 0.5f + cSnap.z) * (1.0f / 2048.0f), (y + 0.5f + cSnap.w) * (1.0f / 1024.0f), 0.0f, 0.0f)));\n"
    "#ifdef HDS_EQ\n"
    "        float pt = abs(z - zt) < 512.5f ? 1.0f : 0.0f;\n"
    "#else\n"
    "        float pt = (cSnap.y > 0.5f ? z <= zt : z < zt) ? 1.0f : 0.0f;\n"
    "#endif\n"
    "        clip(cSnap.x < 1.5f ? pt - 0.5f : 0.5f - pt);\n"
    "    }\n"
    "    float ze = (cFrame.y < 0.5f && z >= 8388608.0f) ? z + 1.0f : z;\n"
    "    o.z = ze * (1.0f / 16777216.0f);\n"
    "    float zh = floor(z * (1.0f / 65536.0f)), zr = z - zh * 65536.0f, zm = floor(zr * (1.0f / 256.0f));\n"
    "    o.x = float4(zh / 255.0f, zm / 255.0f, (zr - zm * 256.0f) / 255.0f, ownA > 30.5f ? 1.0f : 0.0f);\n"
    "    o.w = float4((ownA > 30.5f ? sk_cov(R1, R3, x) : 31.0f) / 31.0f, pidl / 255.0f, pidh / 255.0f,\n"
    "                 (polyId + 64.0f * sk_edge(R0, R1, x)) / 255.0f);\n"
    "    return o;\n"
    "}\n"
    // exact mode's packing pass when fog is on (DISP3DCNT bit 7): the fog pass of the rasterizer (fog_pixel) on the
    // pixels whose flag is set, from the second target (depth in r, g, b; the flag in a) and the fog table
    // (sampler 2, 32 x 1), then the layer's packing (as ps_pack)
    "float4 cFog0 : register(c4);\n"   // FOG_OFFSET, step, 1 / step, alpha only
    "float4 cFog1 : register(c5);\n"   // fog colour (6 bits each), fog alpha
    "float4 cPack : register(c6);\n"   // x: fog on, y: anti-aliasing on, z: edge marking on
    "float4 cEdge : register(c7);\n"   // the rear plane's polygon ID and depth (24 bits)
    "float sk_zbytes(float4 v) { return floor(v.r * 255.0f + 0.5f) * 65536.0f + floor(v.g * 255.0f + 0.5f) * 256.0f + floor(v.b * 255.0f + 0.5f); }\n"
    // fog_pixel on a colour (6-bit r, g, b, 5-bit a) at depth z
    "float4 sk_fogc(float z, float4 c)\n"
    "{\n"
    "    float4 P = sk_fog_pos(z, cFog0.x, cFog0.y, cFog0.z);\n"
    "    float d0 = floor(tex2Dlod(sRec, float4((P.x + 0.5f) / 64.0f, 0.5f, 0.0f, 0.0f)).r * 255.0f + 0.5f);\n"
    "    float d1 = floor(tex2Dlod(sRec, float4((P.y + 0.5f) / 64.0f, 0.5f, 0.0f, 0.0f)).r * 255.0f + 0.5f);\n"
    "    float d = sk_fog_density(d0, d1, P.z, cFog0.z);\n"
    "    c.a = sk_fog_mix(P.w > 0.5f ? 31.0f : cFog1.w, c.a, d);\n"
    "    if (cFog0.w < 0.5f) { c.r = sk_fog_mix(cFog1.x, c.r, d); c.g = sk_fog_mix(cFog1.y, c.g, d); c.b = sk_fog_mix(cFog1.z, c.b, d); }\n"
    "    return c;\n"
    "}\n"
    "float4 ps_pack_x(float4 tc : TEXCOORD0) : COLOR0\n"
    "{\n"
    "    float2 px = floor(tc.xy + 0.5f);\n"
    "    float4 uv = float4((px + 0.5f) / 256.0f, 0.0f, 0.0f);\n"
    "    float4 c = tex2Dlod(sTex, uv);\n"
    "    float4 x = tex2Dlod(sToon, uv);\n"
    // (exact mode's encoding, ps_exact)
    "    float r = max(floor(c.r * 255.0f + 0.5f) - 16.0f, 0.0f), g = max(floor(c.g * 255.0f + 0.5f) - 16.0f, 0.0f);\n"
    "    float b = max(floor(c.b * 255.0f + 0.5f) - 16.0f, 0.0f), a = max(floor(c.a * 32.0f + 0.5f) - 1.0f, 0.0f);\n"
    // edge marking (edge_mark_line): an opaque edge pixel next to a pixel of another polygon ID that is
    // farther away takes its ID's edge colour (table texture, entries 32-39) and is not anti-aliased; the
    // screen borders compare with the rear plane's ID and depth (cEdge)
    "    float4 w = tex2Dlod(sAux2, uv);\n"
    "    float k = floor(w.r * 31.0f + 0.5f);\n"
    "    [branch] if (cPack.z > 0.5f)\n"
    "    {\n"
    "        float ie = floor(w.a * 255.0f + 0.5f);\n"
    "        if (ie > 63.5f)\n"
    "        {\n"
    "            float id = ie - 64.0f, z0 = sk_zbytes(x), mark = 0.0f, n;\n"
    "            for (n = 0.0f; n < 3.5f; n += 1.0f)\n"
    "            {\n"
    "                float2 q = px + (n < 0.5f ? float2(-1.0f, 0.0f) : n < 1.5f ? float2(1.0f, 0.0f) : n < 2.5f ? float2(0.0f, -1.0f) : float2(0.0f, 1.0f));\n"
    "                float nid = cEdge.x, nz = cEdge.y;\n"
    "                if (q.x >= 0.0f && q.x < 255.5f && q.y >= 0.0f && q.y < 191.5f)\n"
    "                {\n"
    "                    float4 qv = float4((q + 0.5f) / 256.0f, 0.0f, 0.0f);\n"
    "                    float qe = floor(tex2Dlod(sAux2, qv).a * 255.0f + 0.5f);\n"
    "                    nid = qe - floor(qe * (1.0f / 64.0f)) * 64.0f;\n"
    "                    nz = sk_zbytes(tex2Dlod(sToon, qv));\n"
    "                }\n"
    "                if (abs(nid - id) > 0.5f && z0 < nz) mark = 1.0f;\n"
    "            }\n"
    "            if (mark > 0.5f)\n"
    "            {\n"
    "                float4 ec = tex2Dlod(sRec, float4((32.0f + floor(id * 0.125f) + 0.5f) / 64.0f, 0.5f, 0.0f, 0.0f));\n"
    "                r = floor(ec.r * 255.0f + 0.5f); g = floor(ec.g * 255.0f + 0.5f); b = floor(ec.b * 255.0f + 0.5f);\n"
    "                k = 31.0f;\n"
    "            }\n"
    "        }\n"
    "    }\n"
    "    [branch] if (cPack.x > 0.5f && x.a > 0.5f)\n"
    "    {\n"
    "        float4 f = sk_fogc(sk_zbytes(x), float4(r, g, b, a));\n"
    "        r = f.r; g = f.g; b = f.b; a = f.a;\n"
    "    }\n"
    // anti-aliasing (antialias_line): an edge pixel mixed with the layer under it by its coverage, or made
    // translucent over nothing; that layer fogged first (fog_line; sampler 5: its depth and fog flag)
    "    [branch] if (cPack.y > 0.5f && k < 30.5f)\n"
    "    {\n"
    "        float4 bl = tex2Dlod(sBelow, uv);\n"
    "        float4 B = float4(max(floor(bl.r * 255.0f + 0.5f) - 16.0f, 0.0f), max(floor(bl.g * 255.0f + 0.5f) - 16.0f, 0.0f),\n"
    "                          max(floor(bl.b * 255.0f + 0.5f) - 16.0f, 0.0f), max(floor(bl.a * 32.0f + 0.5f) - 1.0f, 0.0f));\n"
    "        float4 bx = tex2Dlod(sSnap, uv);\n"
    "        if (cPack.x > 0.5f && bx.a > 0.5f) B = sk_fogc(sk_zbytes(bx), B);\n"
    "        if (B.a < 0.5f) a = k;\n"
    "        else\n"
    "        {\n"
    "            r = sk_aa_mix(r, k, B.r);\n"
    "            g = sk_aa_mix(g, k, B.g);\n"
    "            b = sk_aa_mix(b, k, B.b);\n"
    "            a = 31.0f;\n"
    "        }\n"
    "    }\n"
    "    float gl = g - floor(g / 4.0f) * 4.0f, bl = b - floor(b / 16.0f) * 16.0f;\n"
    "    float b0 = r + gl * 64.0f, b1 = floor(g / 4.0f) + bl * 16.0f, b2 = floor(b / 16.0f) + a * 4.0f;\n"
    "    return float4(b2 / 255.0f, b1 / 255.0f, b0 / 255.0f, 0.0f);\n"
    "}\n";

static IDirect3DDevice9 *s_dev;
static HdsDs *s_ds;
static IDirect3DVertexShader9 *s_vsPoly, *s_vsMain;
static IDirect3DPixelShader9 *s_psPoly, *s_psPolyW, *s_psPack, *s_psPackHi;
// depth test "equal": the shaders' variants, and the copy of the depth buffer they compare with (made before such a
// batch when the depth buffer was written since the last copy)
static IDirect3DPixelShader9 *s_psPolyEq, *s_psPolyWEq, *s_psExactEq;
static IDirect3DTexture9 *s_eqTex;
static u64 s_eqCopies, s_eqBatches;
static int s_eqOn = 1;   // ini gpu3deq=0: the plain "<=" test of 0.2.0 (shadows cut on the ground)
static int s_hires = 1;   // xb_gpu3d_set_hires: 2 = the approximate mode draws at 512 x 384
static IDirect3DVertexDeclaration9 *s_declPoly, *s_declMain;
static IDirect3DTexture9 *s_color;          // the polygons' colours (tiled, Resolve)
static IDirect3DTexture9 *s_layer[2];       // packed layers, used in turn (tiled, Resolve)
static IDirect3DTexture9 *s_toon[2];        // toon tables (32 x 1, CPU-written), in turn
static IDirect3DTexture9 *s_white;          // bound when a unit is unused
static DWORD s_fence[2];
static int s_fenceSet[2], s_set, s_ready;
static u64 s_frames, s_taken, s_declined, s_polys, s_draws, s_texNew;
static u64 s_now;          // frames seen, never reset (s_frames is the log's count): the texture cache's clock
static u64 s_texMiss;      // frames in software because a texture found no place in the cache
static u64 s_texStale, s_texNoGen, s_texSame;   // + known textures whose pages changed but not their bytes   // decodes of a known texture whose VRAM changed; of merged-slot textures
static u64 s_tLevels, s_tTex;   // inside s_tVerts: reorder_translucent, tex_memo
static u64 s_tPrep, s_tOrder, s_tVerts, s_tDraw;   // time base ticks per phase of the sink
// exact mode: records (this thread's share, then the wait for the helpers; the helpers' own time), the AA layer pass
static u64 s_tRec0, s_tRecWait, s_tRecHelp[2], s_tAa;
// the timebase, read out of line (inline __mftb reads were merged / moved by the optimizer: wrong phase times)
static __declspec(noinline) u64 tb_now(void) { return __mftb(); }
// gpu3dcheck
static IDirect3DTexture9 *s_rb[2];          // CPU-cached resolves of the packed layer
// gpu3dpixels: the taken frame's layer also resolved to CPU-cached memory, for the core's pixel requests
static int s_pixOn, s_pixSet = -1;
static IDirect3DTexture9 *s_rbPix[2];
static u64 s_pixGiven, s_pixRefused, s_tPix, s_tPixQueue, s_tPixJoin;
static int s_check, s_checkPending, s_checkSet, s_dumpLeft;
static u32 s_dumpAt[16];
static int s_nDumpAt;
static char s_dumpDir[64];
static u32 *s_untiled;
static u64 s_ckFrames, s_ckExact, s_ckClose, s_ckDiff, s_ckWorst, s_ckWorstFrame;
static u64 s_ckTrans, s_ckTransFrames;   // transparent in both, RGB differs (display capture writes it)
// exact mode: span records in a float texture (1024 x REC_ROWS texels, a record = 4 texels: 256 a row)
#define REC_ROWS 128
#define REC_MAX (REC_ROWS * 256)
static void rec_start(void);   // (the record threads, below the draw order code)
static void rec_stop(void);
static int s_exact, s_zenc, s_exactDbg;
static int s_exactSt;   // exact mode (stencil: only "not equal" tests): every polygon ID its own value (st_trans)
static IDirect3DVertexShader9 *s_vsExact;
static IDirect3DPixelShader9 *s_psExact;
static IDirect3DTexture9 *s_rec[2];         // per set (written by the CPU, fenced)
static IDirect3DTexture9 *s_dstTex;         // exact mode: the colour target before a group of translucent polygons
#define GROUP_W 8                            // overlap masks: 8 x 32 pixels a line
static u32 s_grpMask[192 * GROUP_W];
static u64 s_exGroups, s_exGroupPx;
// fog (DISP3DCNT bit 7): a second target (EDRAM, after xb_gpu2d's) with each pixel's depth and fog flag,
// its resolved copy, the fog tables (32 x 1, per set) and the packing pass that applies the fog
// anti-aliasing (bit 4): a third target with each pixel's coverage and the number of the polygon on top,
// then a pass that draws the opaque polygons again on the edge pixels, each pixel's top polygon left out:
// the layer under the edges (s_belowTex), mixed in by the packing pass
static IDirect3DSurface9 *s_auxRt, *s_aux2Rt;
static IDirect3DTexture9 *s_auxTex, *s_aux2Tex, *s_belowTex, *s_fogTab[2];
// the layer under the edges' depth and fog flag (its fog in the packing pass), and the copies of the top's depth that
// the anti-aliasing pass tests translucent pixels against (slots of 256 x 192, 8 x 5 in a 2048 x 1024 texture; the
// textures after the first are made when a frame needs them: Sonic Rush's Water Palace takes 86 slots)
static IDirect3DTexture9 *s_belowAuxTex, *s_snapTex[3];
#define SNAP_PER_TEX 40
#define SNAP_MAX (SNAP_PER_TEX * 3)
static u64 s_exSnapOver;
static u32 s_exSnapMax;
static IDirect3DPixelShader9 *s_psPackX;
static int s_auxOk;
static u64 s_exFog, s_exAa;
static u64 s_exRecs, s_exOverflow, s_exBad;
// exact mode: polygons drawn as bands of lines as wide as their spans (1, ini gpu3dexactbands) or as rectangles (0)
// (default bands: the shader's work is per pixel drawn, SM64DS state 1900 18.5 -> 11.8 ms of emulation a frame).
// Bands exactly as wide as the spans gave a pixel of an anti-aliased edge wrong now and then (Sonic Rush frame 1330,
// 1-3 pixels, 5 runs of 6; not Hi-Z, not the check's readback, not the texture cache after resolves; cause not
// found). Widened by one pixel each side they are exact in every run (Sonic Rush 5 of 5, and gpu3dcheck on SM64DS,
// ACWW, NSMB, Zelda ST, CoD BO). Widening is safe by construction: the shader still tests the span, a band only
// adds pixels it discards, and a line still belongs to one band (a translucent pixel blends once)
static int s_exBands = 1;
static int s_exBandPad = 1;   // bands widened by this many pixels each side (ini gpu3dexactbandpad)
static int s_exReorder = 1;
static int s_exShadowRun = 1;   // consecutive shadow polygons in one group (ini gpu3dshadowrun=0: a copy for each)
static int s_exAaLevel = 1;   // A/B: anti-aliasing pass copies per level (1) or per strict level (0)
static u64 s_exReordered;
static int s_exNoAa;   // debug (ini gpu3dexactnoaa=1): no anti-aliasing layer pass (not exact; to measure its cost)
static int s_exHiz = 1;   // exact mode: hierarchical Z updated as D3D likes (1) or left alone (0, ini gpu3dhiz=)
static int s_exHis = 1;   // anti-aliasing pass: hi-stencil culls the tiles without an edge pixel (ini gpu3dexacthis=)
static IDirect3DPixelShader9 *s_psAaMask;   // marks the pixels the anti-aliasing pass leaves out (stencil 0xFF)
// The GPU hung for good, now and then, in the first group copy (a Resolve) of the anti-aliasing pass, right after the redraw of
// every opaque polygon (NSMB's menu, 2026-12-17; more often with the hi-stencil pass, without it too). Waits in the command
// stream before the copy did not help (nor the whole picture copied, depth / stencil off, no depth surface); a wait of the
// CPU for an idle GPU did, and a small draw that writes nothing in between, which costs nothing: aa_quiet_draw.
// Test (ini gpu3daafence=1): GPU fences in that pass for the last 4 frames, printed after a hang; the first one the GPU did not
// reach says which work hangs. [0] before the opaque redraw, [1] after it, [2] after the first group copy, [3] end. With
// them the hang came more often too (8 in 643 replays of the scene); with the draw none in 2400 (1000 of them without fences).
static int s_exAaFence;
static int s_exAaQuiet = 1;   // ini gpu3daaquiet=0: without that draw (to see the hang again)
static DWORD s_aaFence[4][4];
static u32 s_aaFrame;
#define AA_FENCE(k) do { if (s_exAaFence) s_aaFence[s_aaFrame & 3][k] = s_dev->InsertFence(); } while (0)
void xb_gpu3d_log_aa_fences(void)
{
    int f;
    for (f = 3; s_exAaFence && f >= 0; f--)
    {
        const DWORD *p = s_aaFence[(s_aaFrame - (u32)f) & 3];
        HDS_ERROR("[gpuhang] AA pass of frame -%d: before the redraw 0x%x, after it 0x%x, after the first copy 0x%x, end 0x%x",
                  f, (unsigned)p[0], (unsigned)p[1], (unsigned)p[2], (unsigned)p[3]);
    }
}
static u64 s_exBandQuads;

// 32 bytes: no float conversion on the CPU (an int-to-float conversion is a
// load-hit-store on Xenon): floats built from their bits, the rest raw integers
struct PolyVtx
{
    u32 p[4];               // screen x, y, depth, W (float bits)
    s16 c[4];               // r, g, b (9-bit), polygon alpha
    s16 t[4];               // s, t, mode + 4 * textured, size logs
};

static const D3DVERTEXELEMENT9 s_elemPoly[] = {
    { 0, 0, D3DDECLTYPE_FLOAT4, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_POSITION, 0 },
    { 0, 16, D3DDECLTYPE_SHORT4, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 1 },
    { 0, 24, D3DDECLTYPE_SHORT4, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 0 },
    D3DDECL_END()
};

// The float bits of an integer, with integer operations only (rounded towards zero past 24 bits).
static u32 fbits(s32 v)
{
    u32 s = 0, a = (u32)v, e = 150;
    if (!v) return 0;
    if (v < 0)
    {
        s = 0x80000000u;
        a = 0u - a;
    }
    while (a & 0xFF000000u) { a >>= 1; e++; }
    if (!(a & 0xFFF000u)) { a <<= 12; e -= 12; }
    if (!(a & 0xFC0000u)) { a <<= 6; e -= 6; }
    if (!(a & 0xE00000u)) { a <<= 3; e -= 3; }
    if (!(a & 0xC00000u)) { a <<= 2; e -= 2; }
    if (!(a & 0x800000u)) { a <<= 1; e -= 1; }
    return s | (e << 23) | (a & 0x7FFFFFu);
}

// fbits of 0..1024 (screen coordinates: most calls), filled by xb_gpu3d_init
static u32 s_fsmall[1025];
static HDS_INLINE u32 fbits_small(s32 v) { return (u32)v <= 1024u ? s_fsmall[v] : fbits(v); }

static s16 clamp16(s32 v) { return (s16)(v < -32768 ? -32768 : v > 32767 ? 32767 : v); }

static const D3DVERTEXELEMENT9 s_elemMain[] = {
    { 0, 0, D3DDECLTYPE_FLOAT4, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_POSITION, 0 },
    D3DDECL_END()
};

static u8 *compile_src(const char *src, const char *entry, const char *profile)
{
    u32 n;
    return xb_shcache_get(src, entry, profile, &n, "gpu3d");
}

void xb_gpu3d_set_exact_bands(int on)
{
    s_exBands = on ? 1 : 0;
}

void xb_gpu3d_set_exact_band_pad(int px)
{
    s_exBandPad = px < 0 ? 0 : (px > 8 ? 8 : px);
}

void xb_gpu3d_set_exact_reorder(int on)
{
    s_exReorder = on ? 1 : 0;
    s_exAaLevel = on >= 2 ? 0 : 1;   // 2: reordered, anti-aliasing pass copies per strict level
}

void xb_gpu3d_set_exact_noaa(int on)
{
    s_exNoAa = on ? 1 : 0;
}

void xb_gpu3d_set_hiz(int on)
{
    s_exHiz = on ? 1 : 0;
}

void xb_gpu3d_set_aa_test(int fences, int quiet)
{
    s_exAaFence = fences;
    s_exAaQuiet = quiet;
}

void xb_gpu3d_set_exact_his(int on)
{
    s_exHis = on ? 1 : 0;
}

void xb_gpu3d_set_shadow_run(int on)
{
    s_exShadowRun = on ? 1 : 0;
}

void xb_gpu3d_set_equal(int on)
{
    s_eqOn = on ? 1 : 0;
}

void xb_gpu3d_set_exact_debug(int mode)
{
    s_exactDbg = mode;
}

void xb_gpu3d_set_exact(int on, int zenc)
{
    s_exact = on;
    s_exactSt = on;
    s_zenc = zenc ? 1 : 0;
}

static IDirect3DTexture9 *make_texture(int w, int h, D3DFORMAT fmt);

// The exact mode's shaders and record textures; 0, or -1 (exact mode off).
static int exact_init(void)
{
    static const char dbgDef[] = "#define HDS_EXACT_DBG 1\n";
    size_t n = sizeof(dbgDef) + sizeof(s_exactPrelude) + sizeof(s_exactEntries);
    char *src;
    u8 *code;
    D3DLOCKED_RECT lr;
    int i, ok = 1;
    for (i = 0; s_gxSpanKernel[i]; i++) n += strlen(s_gxSpanKernel[i]);
    src = (char *)malloc(n + 1);
    if (!src) return -1;
    strcpy(src, s_exactDbg ? dbgDef : "");
    strcat(src, s_exactPrelude);
    for (i = 0; s_gxSpanKernel[i]; i++) strcat(src, s_gxSpanKernel[i]);
    strcat(src, s_exactEntries);
    if ((code = compile_src(src, "vs_exact", "vs_3_0")) != NULL)
    {
        s_dev->CreateVertexShader((const DWORD *)code, &s_vsExact);
        free(code);
    }
    if ((code = compile_src(src, "ps_exact", "ps_3_0")) != NULL)
    {
        s_dev->CreatePixelShader((const DWORD *)code, &s_psExact);
        free(code);
    }
    {
        char *eq = (char *)malloc(n + 32);
        if (eq)
        {
            strcpy(eq, "#define HDS_EQ 1\n");
            strcat(eq, src);
            if ((code = compile_src(eq, "ps_exact", "ps_3_0")) != NULL)
            {
                s_dev->CreatePixelShader((const DWORD *)code, &s_psExactEq);
                free(code);
            }
            free(eq);
        }
    }
    if ((code = compile_src(src, "ps_pack_x", "ps_3_0")) != NULL)
    {
        s_dev->CreatePixelShader((const DWORD *)code, &s_psPackX);
        free(code);
    }
    free(src);
    {
        // the anti-aliasing pass's mask: the pixels it leaves out (third target's coverage 31: no edge, or a
        // translucent pixel on top), the same test as ps_exact's cPass.x branch; positions as vs_main's
        static const char aaMask[] =
            "sampler sAux2 : register(s3);\n"
            "float4 ps_aa_mask(float4 tc : TEXCOORD0) : COLOR0\n"
            "{\n"
            "    float2 px = floor(tc.xy + 0.5f);\n"
            "    float4 w0 = tex2Dlod(sAux2, float4((px + 0.5f) / 256.0f, 0.0f, 0.0f));\n"
            "    clip(w0.r - 0.98f);\n"
            "    return float4(0.0f, 0.0f, 0.0f, 0.0f);\n"
            "}\n";
        if ((code = compile_src(aaMask, "ps_aa_mask", "ps_3_0")) != NULL)
        {
            s_dev->CreatePixelShader((const DWORD *)code, &s_psAaMask);
            free(code);
        }
    }
    for (i = 0; i < 2; i++)
    {
        s_rec[i] = make_texture(1024, REC_ROWS, D3DFMT_LIN_A32B32G32R32F);
        if (!s_rec[i]) ok = 0;
        if (!i)
        {
            s_dstTex = make_texture(256, 256, D3DFMT_A8R8G8B8);
            if (!s_dstTex) ok = 0;
        }
        s_fogTab[i] = make_texture(64, 1, D3DFMT_LIN_A8R8G8B8);   // fog table, then edge colours
    }
    {
        D3DSURFACE_PARAMETERS sp;
        memset(&sp, 0, sizeof(sp));
        sp.Base = xb_gpu2d_edram_end();
        sp.HierarchicalZBase = 0xFFFFFFFF;
        if (FAILED(s_dev->CreateRenderTarget(256, 256, D3DFMT_A8R8G8B8, D3DMULTISAMPLE_NONE, 0, FALSE, &s_auxRt, &sp))) s_auxRt = NULL;
        sp.Base += XGSurfaceSize(256, 256, D3DFMT_A8R8G8B8, D3DMULTISAMPLE_NONE);
        if (FAILED(s_dev->CreateRenderTarget(256, 256, D3DFMT_A8R8G8B8, D3DMULTISAMPLE_NONE, 0, FALSE, &s_aux2Rt, &sp))) s_aux2Rt = NULL;
        s_auxTex = make_texture(256, 256, D3DFMT_A8R8G8B8);
        s_aux2Tex = make_texture(256, 256, D3DFMT_A8R8G8B8);
        s_belowTex = make_texture(256, 256, D3DFMT_A8R8G8B8);
        s_belowAuxTex = make_texture(256, 256, D3DFMT_A8R8G8B8);
        s_snapTex[0] = make_texture(2048, 1024, D3DFMT_A8R8G8B8);
        s_auxOk = s_auxRt && s_aux2Rt && s_auxTex && s_aux2Tex && s_belowTex && s_belowAuxTex && s_snapTex[0] && s_fogTab[0] &&
                  s_fogTab[1] && s_psPackX;
        if (!s_auxOk) HDS_WARN("[gpu3d] exact mode: no extra targets (fog and anti-aliasing not applied)");
    }
    // the records are written as one array: rows of exactly 1024 texels
    if (ok && SUCCEEDED(s_rec[0]->LockRect(0, &lr, NULL, 0)))
    {
        if (lr.Pitch != 1024 * 16) ok = 0;
        s_rec[0]->UnlockRect(0);
    }
    if (!s_vsExact || !s_psExact || !ok)
    {
        HDS_ERROR("[gpu3d] exact mode resources not created: default mode");
        if (s_vsExact) s_vsExact->Release();
        if (s_psExact) s_psExact->Release();
        for (i = 0; i < 2; i++)
        {
            if (s_rec[i]) s_rec[i]->Release();
            s_rec[i] = NULL;
        }
        s_vsExact = NULL;
        s_psExact = NULL;
        return -1;
    }
    rec_start();
    HDS_INFO("[gpu3d] exact mode: span records (%d a frame at most), depth encoding %d, fog %s", REC_MAX, s_zenc,
             s_auxOk ? "and anti-aliasing on the GPU" : "and anti-aliasing missing");
    return 0;
}

static u8 *compile(const char *entry, const char *profile)
{
    u32 n;
    return xb_shcache_get(s_source, entry, profile, &n, "gpu3d");
}

static IDirect3DTexture9 *make_texture(int w, int h, D3DFORMAT fmt)
{
    IDirect3DTexture9 *t = NULL;
    if (FAILED(s_dev->CreateTexture(w, h, 1, 0, fmt, D3DPOOL_DEFAULT, &t, NULL))) return NULL;
    return t;
}

// ---------------------------------------------------------------------------
// Texture cache: decoded textures (A8R8G8B8, linear), keyed by TEXIMAGE_PARAM
// (its wrap bits aside), PLTT_BASE and the generations of the VRAM pages the
// image and the palettes are in (bumped by every write: a page written since
// the decode makes the entry stale). Textures in a merged slot (several banks
// on one slot) have no generation: decoded every frame. An entry can be
// replaced 4 frames after its last use (the GPU is done with it then); tex_sweep
// releases those unused for TEX_IDLE frames. Lookups probe TEX_PROBE entries:
// 2048 entries for the ~460 textures a frame of Aliens Infestation's menus (512
// filled whole probe windows with textures in use: those polygons came out white).

#define TEX_SLOTS 2048
#define TEX_PROBE 16
#define TEX_IDLE 300
#define TEX_MAX_DIM 1024

struct TexEntry
{
    u32 key, pltt, gen;
    u64 hash;               // the bytes it was decoded from (tex_hash; 0 when not computed)
    IDirect3DTexture9 *t;   // its own texture, or its atlas page's
    u64 lastFrame;
    int used;
    int page;               // exact mode: the atlas page it is in (-1: its own texture)
    u32 ox, oy;             // its place in the page
};

static TexEntry s_tex[TEX_SLOTS];

// Exact mode's texture atlas: textures up to ATLAS_MAX_TEX a side in pages of ATLAS_DIM x ATLAS_DIM, so that
// polygons with different textures share a draw (the shader adds the texture's place to the texel it computes;
// the rasterizer's order otherwise makes a draw of nearly every polygon). Rows ("shelves") of one height, filled
// left to right; space comes back only when a whole page is wiped, which waits until no texture on it was used for 4
// frames (as the cache's own releases: the GPU is done with them). Textures of merged slots (decoded again every
// frame) and larger ones keep their own texture.
#define ATLAS_DIM 1024
#define ATLAS_PAGES 4
#define ATLAS_MAX_TEX 256
#define ATLAS_SHELVES 160
struct AtlasShelf
{
    u32 y, h, x;
};
struct AtlasPage
{
    IDirect3DTexture9 *t;
    u64 lastUse;
    u32 top;                // first free row below the shelves
    int nshelf;
    AtlasShelf shelf[ATLAS_SHELVES];
};
static AtlasPage s_atlas[ATLAS_PAGES];
static u64 s_atlasWipes, s_atlasTex;

static int atlas_fit(AtlasPage *pg, u32 w, u32 h, u32 *ox, u32 *oy)
{
    int i;
    for (i = 0; i < pg->nshelf; i++)
    {
        AtlasShelf *s = &pg->shelf[i];
        if (s->h == h && s->x + w <= ATLAS_DIM)
        {
            *ox = s->x;
            *oy = s->y;
            s->x += w;
            return 1;
        }
    }
    if (pg->nshelf >= ATLAS_SHELVES || pg->top + h > ATLAS_DIM) return 0;
    pg->shelf[pg->nshelf].y = pg->top;
    pg->shelf[pg->nshelf].h = h;
    pg->shelf[pg->nshelf].x = w;
    pg->nshelf++;
    *ox = 0;
    *oy = pg->top;
    pg->top += h;
    return 1;
}

// A place for a w x h texture: its page, or -1 (no room: its own texture)
static int atlas_alloc(u32 w, u32 h, u32 *ox, u32 *oy)
{
    int p, i;
    for (p = 0; p < ATLAS_PAGES; p++)
        if (s_atlas[p].t && atlas_fit(&s_atlas[p], w, h, ox, oy)) return p;
    for (p = 0; p < ATLAS_PAGES; p++)
        if (!s_atlas[p].t)
        {
            s_atlas[p].t = make_texture(ATLAS_DIM, ATLAS_DIM, D3DFMT_LIN_A8R8G8B8);
            if (!s_atlas[p].t) return -1;
            s_atlas[p].top = 0;
            s_atlas[p].nshelf = 0;
            return atlas_fit(&s_atlas[p], w, h, ox, oy) ? p : -1;
        }
    // all pages made: wipe the one used longest ago, when the GPU is done with it
    {
        int best = -1;
        for (p = 0; p < ATLAS_PAGES; p++)
            if (s_now - s_atlas[p].lastUse >= 4 && (best < 0 || s_atlas[p].lastUse < s_atlas[best].lastUse)) best = p;
        if (best < 0) return -1;
        for (i = 0; i < TEX_SLOTS; i++)
            if (s_tex[i].used && s_tex[i].page == best) s_tex[i].used = 0;
        s_atlas[best].top = 0;
        s_atlas[best].nshelf = 0;
        s_atlasWipes++;
        return atlas_fit(&s_atlas[best], w, h, ox, oy) ? best : -1;
    }
}

// Generation of a texture slot range [addr, addr + bytes) in the image or palette space.
static int gen_range(const u8 *const *slots, int nslots, u32 slotBytes, u32 addr, u32 bytes, u32 *h)
{
    u32 a = addr, end = addr + bytes;
    while (a < end)
    {
        int s = (int)(a / slotBytes);
        const u8 *p;
        u32 off, n;
        if (s >= nslots) return 0;
        p = slots[s];
        if (!p) { a = (a / 0x4000u + 1u) * 0x4000u; continue; }   // unmapped: reads 0, no generation
        if (p < s_ds->vram || p >= s_ds->vram + HDS_VRAM_SIZE) return -1;   // a merged slot: no generation
        off = (u32)(p - s_ds->vram) + (a % slotBytes);
        // up to the end of this 16 KB page, KB by KB (small textures share their page with ones that change)
        n = (a / 0x4000u + 1u) * 0x4000u;
        if (n > end) n = end;
        n = off + (n - a);
        if (n > HDS_VRAM_SIZE) return -1;
        for (off >>= 10; off < (n + 1023u) >> 10; off++) *h = ((*h ^ s_ds->vramSubGen[off]) * 0x01000193u ^ off) * 0x01000193u;
        a = (a / 0x4000u + 1u) * 0x4000u;
    }
    return 0;
}

// 4x4 compressed (format 5): the palette bytes its blocks can read (from its palette base): up to the largest
// block palette offset + 4 colours (hds_gx_tex_fetch), not the 0x10008 the format could reach
static u32 fmt5_pal_bytes(const HdsGxRenderIn *in, u32 tp, u32 w, u32 h)
{
    u32 base = (tp & 0xFFFF) << 3, n = w * h / 16u, i, mx = 0;
    u32 slot = ((base & 0x7FFFF) >> 17) & 3;
    u32 ib = 0x20000 + ((base & 0x1FFFF) >> 1) + (slot == 2 ? 0x10000 : 0);
    for (i = 0; i < n; i++)
    {
        u32 off = hds_gx_tex_image16(in, ib + i * 2u) & 0x3FFFu;
        if (off > mx) mx = off;
    }
    return mx * 4u + 8u;
}

static int tex_gen(const HdsGxRenderIn *in, u32 tp, u32 pltt, u32 w, u32 h, u32 *gen)
{
    static const u32 bpp[8] = { 0, 8, 2, 4, 8, 2, 8, 16 };
    u32 fmt = (tp >> 26) & 7, base = (tp & 0xFFFF) << 3, bytes = w * h * bpp[fmt] / 8u, g = 17;
    if (gen_range(in->texImage, 4, 0x20000, base & 0x7FFFF, bytes, &g)) return -1;
    if (fmt == 5)
    {
        // 4x4 blocks: their palette indices in slot 1
        u32 slot = ((base & 0x7FFFF) >> 17) & 3;
        u32 ib = 0x20000 + ((base & 0x1FFFF) >> 1) + (slot == 2 ? 0x10000 : 0);
        if (gen_range(in->texImage, 4, 0x20000, ib, bytes / 2u, &g)) return -1;
    }
    if (fmt != 7)
    {
        // the palette bytes this format can read (hds_gx_tex_fetch): only their pages
        // (a palette animated elsewhere in palette VRAM leaves this texture valid)
        static const u32 palBytes[8] = { 0, 64, 8, 32, 512, 0x10008, 16, 0 };
        u32 pb = (fmt == 2 ? pltt * 8u : pltt * 16u) & 0x1FFFF, pe = pb + (fmt == 5 ? fmt5_pal_bytes(in, tp, w, h) : palBytes[fmt]);
        if (pe > 0x18000) pe = 0x18000;
        if (pb < pe && gen_range(in->texPal, 6, 0x4000, pb, pe - pb, &g)) return -1;
    }
    *gen = g;
    return 0;
}

// The bytes of a slot range [addr, addr + bytes) into h (two lanes of FNV-1a 64 over words; unmapped: a marker).
// Ranges are word multiples at word addresses (texture and palette bases are 8-byte units).
static int hash_range(const u8 *const *slots, int nslots, u32 slotBytes, u32 addr, u32 bytes, u64 *h)
{
    u32 a = addr, end = addr + bytes;
    u64 h0 = h[0], h1 = h[1];
    while (a < end)
    {
        int s = (int)(a / slotBytes);
        u32 stop = ((u32)s + 1u) * slotBytes, n, i;
        const u8 *p;
        if (s >= nslots) return -1;
        if (stop > end) stop = end;
        p = slots[s];
        if (!p)
        {
            h0 = (h0 ^ 0xA5A5A5A5u ^ a) * 0x100000001B3ull;
            a = stop;
            continue;
        }
        if (p < s_ds->vram || p >= s_ds->vram + HDS_VRAM_SIZE) return -1;
        {
            const u32 *w = (const u32 *)(p + (a % slotBytes));
            n = (stop - a) >> 2;
            for (i = 0; i + 1 < n; i += 2)
            {
                h0 = (h0 ^ w[i]) * 0x100000001B3ull;
                h1 = (h1 ^ w[i + 1]) * 0x100000001B3ull;
            }
            if (i < n) h0 = (h0 ^ w[i]) * 0x100000001B3ull;
        }
        a = stop;
    }
    h[0] = h0;
    h[1] = h1;
    return 0;
}

// A texture's source bytes: the same ranges tex_gen covers. 0 when there is no generation either.
static u64 tex_hash(const HdsGxRenderIn *in, u32 tp, u32 pltt, u32 w, u32 h)
{
    static const u32 bpp[8] = { 0, 8, 2, 4, 8, 2, 8, 16 };
    static const u32 palBytes[8] = { 0, 64, 8, 32, 512, 0x10008, 16, 0 };
    u32 fmt = (tp >> 26) & 7, base = (tp & 0xFFFF) << 3, bytes = w * h * bpp[fmt] / 8u;
    u64 hv[2] = { 0xCBF29CE484222325ull, 0x84222325CBF29CE4ull };
    if (hash_range(in->texImage, 4, 0x20000, base & 0x7FFFF, bytes, hv)) return 0;
    if (fmt == 5)
    {
        u32 slot = ((base & 0x7FFFF) >> 17) & 3;
        u32 ib = 0x20000 + ((base & 0x1FFFF) >> 1) + (slot == 2 ? 0x10000 : 0);
        if (hash_range(in->texImage, 4, 0x20000, ib, bytes / 2u, hv)) return 0;
    }
    if (fmt != 7)
    {
        u32 pb = (fmt == 2 ? pltt * 8u : pltt * 16u) & 0x1FFFF, pe = pb + (fmt == 5 ? fmt5_pal_bytes(in, tp, w, h) : palBytes[fmt]);
        if (pe > 0x18000) pe = 0x18000;
        if (pb < pe && hash_range(in->texPal, 6, 0x4000, pb, pe - pb, hv)) return 0;
    }
    return (hv[0] ^ (hv[1] * 0x9E3779B97F4A7C15ull)) | 1u;
}

static void tex_fill(const HdsGxRenderIn *in, u32 tp, u32 pltt, u32 w, u32 h, u8 *base, u32 pitch)
{
    u32 x, y;
    for (y = 0; y < h; y++)
    {
        u32 *row = (u32 *)(base + y * pitch);
        for (x = 0; x < w; x++)
        {
            HdsGxTexel c;
            hds_gx_tex_fetch(in, tp, pltt, (int)x, (int)y, &c);
            row[x] = ((u32)(c.a * 255 + 15) / 31u << 24) | ((u32)(c.r * 255 + 31) / 63u << 16) |
                     ((u32)(c.g * 255 + 31) / 63u << 8) | (u32)(c.b * 255 + 31) / 63u;
        }
    }
    s_texNew++;
}

static IDirect3DTexture9 *tex_decode(const HdsGxRenderIn *in, u32 tp, u32 pltt, u32 w, u32 h)
{
    IDirect3DTexture9 *t = make_texture((int)w, (int)h, D3DFMT_LIN_A8R8G8B8);
    D3DLOCKED_RECT lr;
    if (!t) return NULL;
    if (FAILED(t->LockRect(0, &lr, NULL, 0)))
    {
        t->Release();
        return NULL;
    }
    tex_fill(in, tp, pltt, w, h, (u8 *)lr.pBits, (u32)lr.Pitch);
    t->UnlockRect(0);
    return t;
}

// Exact mode: the texture into an atlas page (e->page, ox, oy), or 0
static int tex_decode_atlas(const HdsGxRenderIn *in, u32 tp, u32 pltt, u32 w, u32 h, TexEntry *e)
{
    u32 ox, oy;
    int p = atlas_alloc(w, h, &ox, &oy);
    D3DLOCKED_RECT lr;
    if (p < 0) return 0;
    if (FAILED(s_atlas[p].t->LockRect(0, &lr, NULL, 0))) return 0;
    tex_fill(in, tp, pltt, w, h, (u8 *)lr.pBits + oy * (u32)lr.Pitch + ox * 4u, (u32)lr.Pitch);
    s_atlas[p].t->UnlockRect(0);
    e->t = s_atlas[p].t;
    e->page = p;
    e->ox = ox;
    e->oy = oy;
    s_atlas[p].lastUse = s_now;
    s_atlasTex++;
    return 1;
}

// Entries unused for TEX_IDLE frames: their own textures released (atlas space comes back at the page's wipe).
// A slice of the cache a frame: the whole of it every TEX_SLOTS / 32 frames.
static void tex_sweep(void)
{
    static u32 next;
    u32 i;
    for (i = 0; i < 32; i++)
    {
        TexEntry *e = &s_tex[next];
        next = (next + 1) & (TEX_SLOTS - 1);
        if (!e->used || s_now - e->lastFrame < TEX_IDLE) continue;
        if (e->t && e->page < 0) e->t->Release();
        e->used = 0;
        e->t = NULL;
    }
}

static TexEntry *tex_get(const HdsGxRenderIn *in, u32 tp, u32 pltt)
{
    u32 w = 8u << ((tp >> 20) & 7), h = 8u << ((tp >> 23) & 7);
    u32 key = tp & ~0x000F0000u, gen = 0, hidx, i;
    int noGen = tex_gen(in, tp, pltt, w, h, &gen) != 0;
    u64 hash = 0;   // computed when needed
    TexEntry *e, *victim = 0;
    if (w > TEX_MAX_DIM || h > TEX_MAX_DIM) return NULL;
    hidx = (key * 2654435761u ^ pltt * 40503u) & (TEX_SLOTS - 1);
    for (i = 0; i < TEX_PROBE; i++)
    {
        e = &s_tex[(hidx + i) & (TEX_SLOTS - 1)];
        if (e->used && e->key == key && e->pltt == pltt && !noGen && e->gen == gen)
        {
            e->lastFrame = s_now;
            if (e->page >= 0) s_atlas[e->page].lastUse = s_now;
            return e;
        }
        if (e->used && e->key == key && e->pltt == pltt && !noGen && e->hash)
        {
            // its pages were written since the decode (often elsewhere in them): its own bytes may be the same
            if (!hash) hash = tex_hash(in, tp, pltt, w, h);
            if (hash && hash == e->hash)
            {
                e->gen = gen;
                e->lastFrame = s_now;
                if (e->page >= 0) s_atlas[e->page].lastUse = s_now;
                s_texSame++;
                return e;
            }
        }
        if (e->used && e->key == key && e->pltt == pltt) { if (noGen) s_texNoGen++; else s_texStale++; }
        if (!e->used) { if (!victim || victim->used) victim = e; }
        else if (s_now - e->lastFrame >= 4 && (!victim || (victim->used && e->lastFrame < victim->lastFrame))) victim = e;
    }
    if (!victim) return NULL;   // (the set is full of textures in use: drawn untextured this time)
    if (victim->used && victim->t && victim->page < 0) victim->t->Release();   // (atlas space: back at the page's wipe)
    victim->used = 1;
    victim->key = key;
    victim->pltt = pltt;
    victim->gen = noGen ? 0xFFFFFFFFu : gen;
    victim->hash = noGen ? 0 : (hash ? hash : tex_hash(in, tp, pltt, w, h));
    victim->lastFrame = s_now;
    victim->page = -1;
    victim->ox = victim->oy = 0;
    if (!(s_exact && !noGen && w <= ATLAS_MAX_TEX && h <= ATLAS_MAX_TEX && tex_decode_atlas(in, tp, pltt, w, h, victim)))
        victim->t = tex_decode(in, tp, pltt, w, h);
    if (!victim->t) victim->used = 0;
    return victim->used ? victim : NULL;
}

// ---------------------------------------------------------------------------
// Frames

#define MAX_VTX (HDS_GX_MAX_POLYS * (HDS_GX_POLY_MAXV - 2) * 3)

// Stencil bits 1-7 of the 3D target (bit 0: shadow marks), see the draw loop. Every "drawn" state is below
// ST_NOTHING; translucent IDs 62 and 63 share a value with 61 (7 bits for 1 + 64 states and "nothing").
#define ST_NOTHING 0x80u
#define ST_COLOUR (1u << 1)
static u32 st_trans(int id)
{
    if (s_exactSt) return (u32)(id < 62 ? 2 + id : 66 + (id - 62)) << 1;   // (62, 63: 84h, 86h, apart from 80h)
    return (u32)(2 + (id > 61 ? 61 : id)) << 1;
}

struct Batch
{
    IDirect3DTexture9 *tex;
    u32 tp;                 // its wrap / flip bits (sampler state)
    int blend, zwrite, zequal;
    int shadow;             // 0 normal, 1 shadow mask (ID 0: marks where it fails the depth test), 2 shadow
    int clearStencil;       // a mask after shadow polygons: the marks cleared first
    int tid;                // translucent (not shadow): its polygon ID, else -1 (see the draw loop)
    int fog;                // exact mode with fog: the polygons' fog bit (the second target's blend state)
    int group;              // exact mode: group of translucent polygons without overlaps (0: none)
    int rebase;             // exact mode: its first polygon overlaps its group's (same ID: the stencil skips them on top,
                            // the layer under the edges has no such rule and needs a new copy before it)
    int atlas;              // exact mode: tex is an atlas page (the vertices hold the texture's place)
    int snap;               // exact mode, anti-aliasing: the slot of the top depth copy its pixels are tested against
    int bx0, by0, bx1, by1; // exact mode: the rectangle its polygons cover (pixels, end exclusive)
    int split;              // exact mode: translucent with an alpha texture at alpha 31 (texels of alpha 31 are opaque
                            // pixels): drawn twice, those texels with the opaque states first
    int first, count;       // vertices
};

static IDirect3DVertexBuffer9 *s_vb[2];   // per set (written by the CPU, fenced)

// tex_get once per distinct texture a frame
#define MEMO 256
struct TexMemo
{
    u32 tp, pltt;
    u64 frame;
    TexEntry *t;
};
static TexMemo s_memo[MEMO];

static TexEntry *tex_memo(const HdsGxRenderIn *in, u32 tp, u32 pltt)
{
    TexMemo *m = &s_memo[((tp >> 3) ^ (tp >> 20) ^ pltt * 7u) & (MEMO - 1)];
    u32 key = tp & ~0x000F0000u;
    if (m->frame == s_now && m->tp == key && m->pltt == pltt) return m->t;
    m->frame = s_now;
    m->tp = key;
    m->pltt = pltt;
    m->t = tex_get(in, tp, pltt);
    return m->t;
}
static Batch *s_batch;

// After a resolve into a texture the frame samples later, the GPU's texture cache lines for it are invalidated in the
// command stream (ini gpu3dinval, default on): without it a later pass could read texels cached before the resolve
// (NSMB 1 pixel in 1200 frames in 3 runs of 3, exact 2 of 2 with it; the unpadded bands' Sonic Rush pixels are another cause)
static int s_exInval = 1;
void xb_gpu3d_set_exact_inval(int on) { s_exInval = on; }
static void resolve_tex(DWORD flags, const D3DRECT *r, IDirect3DTexture9 *t, const D3DPOINT *pt, UINT level, UINT slice,
                        const D3DVECTOR4 *cc, float z, DWORD st, const D3DRESOLVE_PARAMETERS *prm)
{
    s_dev->Resolve(flags, r, t, pt, level, slice, cc, z, st, prm);
    if (s_exInval) s_dev->InvalidateResourceGpuCache(t, D3DINVALIDATEGPUCACHE_INLINE);
}

// Depth test "equal": before a batch that has it (not a shadow polygon: its stencil marks follow the depth test).
// Copies the depth buffer when it was written since the last copy. The polygons of one batch are tested against the
// same copy: what they write themselves is within the test's margin of it. 0: the plain "<=" test (no resources).
static int eq_prepare(const Batch *b, int *dirty)
{
    if (!b->zequal || b->shadow || !s_eqTex || !s_eqOn) return 0;
    if (*dirty)
    {
        D3DRECT r;
        D3DPOINT pt;
        r.x1 = 0; r.y1 = 0; r.x2 = 256 * s_hires; r.y2 = 192 * s_hires;
        pt.x = 0; pt.y = 0;
        resolve_tex(D3DRESOLVE_DEPTHSTENCIL, &r, s_eqTex, &pt, 0, 0, NULL, 1.0f, 0, NULL);
        *dirty = 0;
        s_eqCopies++;
    }
    s_eqBatches++;
    return 1;
}

static void eq_const(int on)
{
    float c[4] = { on ? 1.0f : 0.0f, 1.0f / (256.0f * (float)s_hires), 0.0f, 0.0f };
    s_dev->SetPixelShaderConstantF(8, c, 1);
}

static HDS_INLINE D3DCMPFUNC zfunc_of(const Batch *b, int eq)
{
    return eq ? D3DCMP_ALWAYS : b->zequal ? D3DCMP_LESSEQUAL : D3DCMP_LESS;
}

// The anti-aliasing pass, before its first copy: a small draw that writes nothing (see s_exAaFence).
static void aa_quiet_draw(int set, int his)
{
    static const float q[3][4] = { { -0.25f, -0.25f, 0, 1 }, { 31.75f, -0.25f, 0, 1 }, { -0.25f, 31.75f, 0, 1 } };
    if (!s_exAaQuiet || !s_psAaMask) return;
    s_dev->SetRenderState(D3DRS_ZENABLE, FALSE);
    s_dev->SetRenderState(D3DRS_STENCILENABLE, FALSE);
    s_dev->SetRenderState(D3DRS_HISTENCILENABLE, FALSE);
    s_dev->SetRenderState(D3DRS_COLORWRITEENABLE, 0);
    s_dev->SetRenderState(D3DRS_COLORWRITEENABLE1, 0);
    s_dev->SetVertexDeclaration(s_declMain);
    s_dev->SetVertexShader(s_vsMain);
    s_dev->SetPixelShader(s_psAaMask);
    s_dev->DrawPrimitiveUP(D3DPT_TRIANGLELIST, 1, q, sizeof(q[0]));
    s_dev->SetRenderState(D3DRS_ZENABLE, TRUE);
    s_dev->SetRenderState(D3DRS_STENCILENABLE, TRUE);
    if (his) s_dev->SetRenderState(D3DRS_HISTENCILENABLE, TRUE);
    s_dev->SetRenderState(D3DRS_COLORWRITEENABLE, 0xF);
    s_dev->SetRenderState(D3DRS_COLORWRITEENABLE1, 0xF);   // (set again for each batch)
    s_dev->SetVertexDeclaration(s_declPoly);
    s_dev->SetStreamSource(0, s_vb[set], 0, sizeof(PolyVtx));
    s_dev->SetVertexShader(s_vsExact);
    s_dev->SetPixelShader(s_psExact);
}

// exact mode: the rectangle a group of translucent batches covers, from batch i to the next copy of the
// target (another group; in the anti-aliasing pass also a same-ID overlap), 32 x 8 aligned for Resolve.
// The group's shader reads the copy under its own pixels only, so the rest of the copy may stay stale.
static int group_rect(int i, int nb, int aaPass, D3DRECT *r)
{
    int g = s_batch[i].group, j, x0 = 256, y0 = 192, x1 = 0, y1 = 0;
    for (j = i; j < nb && s_batch[j].group == g && (j == i || !aaPass || !s_batch[j].rebase); j++)
    {
        const Batch *b = &s_batch[j];
        if (!b->count) continue;
        if (b->bx0 < x0) x0 = b->bx0;
        if (b->by0 < y0) y0 = b->by0;
        if (b->bx1 > x1) x1 = b->bx1;
        if (b->by1 > y1) y1 = b->by1;
    }
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > 256) x1 = 256;
    if (y1 > 192) y1 = 192;
    if (x0 >= x1 || y0 >= y1) return 0;
    r->x1 = x0 & ~31;
    r->y1 = y0 & ~7;
    r->x2 = (x1 + 31) & ~31;
    r->y2 = (y1 + 7) & ~7;
    return 1;
}
static u16 s_order[HDS_GX_MAX_POLYS], s_tmp[HDS_GX_MAX_POLYS], s_order2[HDS_GX_MAX_POLYS];

// Opaque polygons' sort key: texture (32 bits), palette base (16), position in the
// rasterizer's order (16): one integer compare (std::sort inlines it; qsort's
// callback per compare cost ~1 ms a frame on Xenon for 1300 polygons).
static u64 s_sortKey[HDS_GX_MAX_POLYS];


// Exact mode: the span records are built by a helper thread (on the hardware thread of the software 3D worker, idle
// while the GPU renders; a second one on the geometry worker's core slowed the emulation more than it gained): polygon k
// (draw order) by helper k % REC_HELPERS, into its own
// range of the record texture (an upper bound from its lines, s_recOff); results per polygon. The sink starts them
// and returns: the rest of the frame (vertices, draws) runs at the join (xb_gpu3d_join: before the 2D compositor needs
// the layer, at V-Blank, ...), the emulation going on meanwhile. Without helpers: this thread, at once.
#define REC_HELPERS 1
static u32 s_recOff[HDS_GX_MAX_POLYS + 1];
static int s_recGot[HDS_GX_MAX_POLYS];
static HdsGxSpanInfo s_recInfo[HDS_GX_MAX_POLYS];
static u32 s_spanAll[REC_MAX];

// Exact mode with blending: the translucent polygons (the order's tail) drawn level by level. A polygon's level is
// one more than the highest level under its pixels, or the same as a pixel's of its own polygon ID (the stencil
// skips those pixels, as the rasterizer does); its strict level does not make that exception. Every pixel then sees
// its polygons in the rasterizer's order, so the picture is the same; the polygons of a level do not overlap (or
// only with their ID), so one copy of the target serves a whole level instead of each run of consecutive polygons
// (a SM64DS scene: 451 copies a frame -> 2). Within a level, by strict level: polygons of one strict level do not
// overlap at all (the anti-aliasing pass copies the layer under the edges once per strict level). Shadow polygons
// stay in place, as barriers (the stencil marks and their clears are not per pixel).
static u16 s_perm[HDS_GX_MAX_POLYS];        // the draw order: indexes of s_order2
static u32 s_lvM[HDS_GX_MAX_POLYS], s_lvS[HDS_GX_MAX_POLYS];
static HdsGxLevels s_levels;   // (runs of pixels: asking pixel by pixel took 2 to 3 ms with full-screen translucent layers)
static u64 s_lvKey[HDS_GX_MAX_POLYS];

static int reorder_translucent(const HdsGxRenderIn *in, const u16 *order, int n, u32 disp)
{
    int k, t = -1, maxM = 0, maxS = 0, baseM = 0, baseS = 0, run = 0;
    for (k = 0; k < n; k++) s_perm[k] = (u16)k;
    if (!s_exReorder || !(disp & 8)) return 0;
    for (k = 0; k < n; k++)
        if (hds_gx_poly_translucent(&in->polys[order[k]], disp)) { t = k; break; }
    if (t < 0) return 0;
    for (k = t; k < n; k++)
        if (!hds_gx_poly_translucent(&in->polys[order[k]], disp) || s_recGot[k] < 0) return 0;
    hds_gx_lv_reset(&s_levels);
    for (k = t; k < n; k++)
    {
        const HdsGxPoly *p = &in->polys[order[k]];
        const HdsGxSpanInfo *si = &s_recInfo[k];
        int m, sl;
        if (((p->attr >> 4) & 3) == 3)
        {
            // a shadow polygon: a level of its own, everything after it above. Not masks (ID not 0) one after the other
            // share theirs: each clears the marks of the pixels it tests, so a pixel blends once at most in the run
            // (Spirit Tracks: 40 of them a frame, 40 copies of the picture)
            int shadow = ((p->attr >> 24) & 63) != 0;
            if (!shadow || !run || !s_exShadowRun)
            {
                maxM++;
                maxS++;
            }
            m = baseM = maxM;
            sl = baseS = maxS;
            run = shadow;
            s_lvM[k] = (u32)m;
            s_lvS[k] = (u32)sl;
            s_lvKey[k - t] = ((u64)m << 40) | ((u64)sl << 20) | (u64)k;
            continue;
        }
        run = 0;
        if (!s_recGot[k] || si->xmax < si->xmin)
        {
            m = baseM + 1;   // (no pixels: not drawn)
            sl = baseS + 1;
        }
        else
        {
            const u32 *spans = s_spanAll + s_recOff[k];
            int id = (int)((p->attr >> 24) & 63) + 1, hm = baseM, hs = baseS, fmt = (int)((p->tex >> 26) & 7);
            // alpha-31 texels of A3I5 / A5I3 are opaque pixels (drawn as such, see split): a later polygon of
            // its ID is not skipped there, it blends over them, so it needs a later copy
            int setId = (disp & 1) && (fmt == 1 || fmt == 6) && ((p->attr >> 16) & 31) == 31 ? 0 : id;
            hds_gx_lv_top(&s_levels, spans, si->y0, si->lines, id, &hm, &hs);
            m = hm + 1;
            sl = hs + 1;
            hds_gx_lv_draw(&s_levels, spans, si->y0, si->lines, setId, m, sl);
        }
        if (m > maxM) maxM = m;
        if (sl > maxS) maxS = sl;
        s_lvM[k] = (u32)m;
        s_lvS[k] = (u32)sl;
        s_lvKey[k - t] = ((u64)m << 40) | ((u64)sl << 20) | (u64)k;
    }
    std::sort(s_lvKey, s_lvKey + (n - t));
    for (k = t; k < n; k++) s_perm[k] = (u16)(s_lvKey[k - t] & 0xFFFFF);
    return 1;
}
static struct RecJob
{
    const HdsGxRenderIn *in;
    const u16 *order;
    int n;
    u32 *recs;
    volatile int quit;
} s_recJob;
static HdsThread *s_recThr[REC_HELPERS];
static HdsSignal *s_recGo[REC_HELPERS], *s_recDone[REC_HELPERS];
static int s_recIndex[REC_HELPERS];
static int s_recRunning;   // the helpers have a job not waited for yet

static void rec_build(int start, int stride)
{
    const RecJob *j = &s_recJob;
    int k;
    for (k = start; k < j->n; k += stride)
    {
        u32 o = s_recOff[k];
        s_recGot[k] = hds_gx_span_records(j->in, j->order[k], j->recs + o * HDS_GX_SPAN_WORDS, (int)(s_recOff[k + 1] - o),
                                          &s_recInfo[k], s_spanAll + o);
    }
}

static void rec_worker(void *arg)
{
    int t = *(int *)arg;
    for (;;)
    {
        hds_signal_wait(s_recGo[t]);
        if (s_recJob.quit) return;
        u64 t0 = tb_now();
        rec_build(t, REC_HELPERS);
        s_tRecHelp[t] += tb_now() - t0;
        hds_signal_post(s_recDone[t]);
    }
}

static void rec_start(void)
{
    int t;
    if (!hds_thread_available()) return;
    for (t = 0; t < REC_HELPERS; t++)
    {
        s_recGo[t] = hds_signal_create();
        s_recDone[t] = hds_signal_create();
        s_recIndex[t] = t;
        if (s_recGo[t] && s_recDone[t])
            s_recThr[t] = hds_thread_create(rec_worker, &s_recIndex[t], t == 0 ? HDS_THREAD_ROLE_GX3D : HDS_THREAD_ROLE_GX3D_B);
    }
}

static int rec_async(void)
{
    int t;
    for (t = 0; t < REC_HELPERS; t++)
        if (!s_recThr[t]) return 0;
    return 1;
}

// The helpers' job done
static void rec_wait(void)
{
    int t;
    u64 t0 = tb_now();
    if (!s_recRunning) return;
    for (t = 0; t < REC_HELPERS; t++) hds_signal_wait(s_recDone[t]);
    s_recRunning = 0;
    s_tRecWait += tb_now() - t0;
}

static void rec_stop(void)
{
    int t;
    rec_wait();
    s_recJob.quit = 1;
    for (t = 0; t < REC_HELPERS; t++)
    {
        if (s_recThr[t])
        {
            hds_signal_post(s_recGo[t]);
            hds_thread_join(s_recThr[t]);
        }
        if (s_recGo[t]) hds_signal_destroy(s_recGo[t]);
        if (s_recDone[t]) hds_signal_destroy(s_recDone[t]);
        s_recThr[t] = NULL;
        s_recGo[t] = s_recDone[t] = NULL;
    }
    s_recJob.quit = 0;
}

// The records of the n polygons of order: -1 when they may not fit (the frame goes to software), else 0, the job
// given to the helpers (async: rec_wait before the results are read) or done here
static int rec_all(const HdsGxRenderIn *in, const u16 *order, int n, u32 *recs, int async)
{
    int k, t;
    u32 off = 0;
    for (k = 0; k < n; k++)
    {
        const HdsGxPoly *p = &in->polys[order[k]];
        s32 y0 = p->ytop < 0 ? 0 : p->ytop, y1 = p->ybot > 191 ? 191 : p->ybot;
        s_recOff[k] = off;
        if (y1 >= y0) off += (u32)(y1 - y0 + 2);
    }
    s_recOff[n] = off;
    if (off > REC_MAX) return -1;
    s_recJob.in = in;
    s_recJob.order = order;
    s_recJob.n = n;
    s_recJob.recs = recs;
    if (async && rec_async())
    {
        s_recRunning = 1;
        for (t = 0; t < REC_HELPERS; t++) hds_signal_post(s_recGo[t]);   // (a full barrier: the job first)
        return 0;
    }
    {
        u64 t0 = tb_now();
        rec_build(0, 1);
        s_tRec0 += tb_now() - t0;
    }
    return 0;
}


static D3DTEXTUREADDRESS tex_addr(int repeat, int flip)
{
    return !repeat ? D3DTADDRESS_CLAMP : flip ? D3DTADDRESS_MIRROR : D3DTADDRESS_WRAP;
}

static float c6(u32 c5) { return c5 ? (float)(c5 * 2 + 1) / 63.0f : 0.0f; }
static u32 c6i(u32 c5) { return c5 ? c5 * 2 + 1 : 0; }

// Polygons the GPU path does not draw (yet): shadow polygons, wire-frames.
static int poly_drawn(const HdsGxPoly *p)
{
    if (p->nv < 3) return 0;
    if (((p->attr >> 16) & 31) == 0) return 0;         // wire-frame
    return 1;
}

// Exact mode with the second target bound: both targets' blend states (the render states would set all
// targets alike). Target 0: the polygons' blending or none. Target 1: depth replaced (its write mask
// says when); the fog flag = source alpha + flag * (1 - source alpha) for a fogged polygon, 0 otherwise.
static void aux_blend(int blend, int fog)
{
    D3DBLENDSTATE st;
    (void)blend;   // (exact mode: the shader blends, from a copy of the target)
    st.SrcBlend = D3DBLEND_ONE;
    st.BlendOp = D3DBLENDOP_ADD;
    st.DestBlend = D3DBLEND_ZERO;
    st.SrcBlendAlpha = D3DBLEND_ONE;
    st.BlendOpAlpha = D3DBLENDOP_ADD;
    st.DestBlendAlpha = D3DBLEND_ZERO;
    s_dev->SetBlendState(0, st);
    st.SrcBlend = D3DBLEND_ONE;
    st.BlendOp = D3DBLENDOP_ADD;
    st.DestBlend = D3DBLEND_ZERO;
    st.SrcBlendAlpha = fog ? D3DBLEND_ONE : D3DBLEND_ZERO;
    st.BlendOpAlpha = D3DBLENDOP_ADD;
    st.DestBlendAlpha = fog ? D3DBLEND_INVSRCALPHA : D3DBLEND_ZERO;
    s_dev->SetBlendState(1, st);
    st.SrcBlendAlpha = D3DBLEND_ONE;
    st.DestBlendAlpha = D3DBLEND_ZERO;
    s_dev->SetBlendState(2, st);   // the third target: replaced
}

// A frame started by xb_gpu3d_sink (exact mode, records on the helpers) whose draws wait for xb_gpu3d_join
static int s_pending, s_pendN;
static const HdsGxRenderIn *s_pendIn;
static void *s_pendUser;
static u32 *s_pendRecs;
static int s_recLocked;   // the set's record texture is locked (s_pendRecs)

// The sink's work on a frame; resumed: the frame started by xb_gpu3d_sink (order and records under way)
static int sink_run(void *user, const HdsGxRenderIn *in, int resumed)
{
    u16 disp = in->regs.disp3dcnt;
    int n, nopaque, i, k, kk, nb = 0, nv = 0, set, reordered = 0, grpLvM = 0, grpLvS = 0;
    PolyVtx *vb = NULL;
    int lastShadow = 0;
    u32 *recs = NULL;       // exact mode: the set's span records
    int nrec = 0, overflow = 0, texMiss = 0, exLast = 0, pendClear = 0, aux, fogOn, aaOn;
    D3DCOLOR rearCol = 0;
    int rearId = 0, idsResolved = 0, snapTaken = 0, group = 0, grpId = -1, grpMixed = 0, curGroup = 0;
    u32 rearD = 0;
    float rearZ = 1.0f;
    DWORD rearSt = 0;
    IDirect3DSurface9 *rt = NULL, *depth = NULL, *bb = NULL, *ds = NULL;
    D3DVIEWPORT9 vp;
    D3DLOCKED_RECT lr;
    float c0[4];
    s_ds = (HdsDs *)user;
    s_frames++;
    s_now++;
    tex_sweep();
    if (s_ready <= 0 || (s_hires > 1 ? xb_gpu2d_surfaces_hi(&rt, &depth) : xb_gpu2d_surfaces(&rt, &depth))) return 0;
    if (disp & 0x4000)
    {
        s_declined++;   // the rear-plane bitmap: software
        xb_gpu2d_set_gpu3d_layer(NULL);
        return 0;
    }
    {
        HDS_PROF_BEGIN(prof, HDS_PROF_HOST_GPU3D);
        u64 tp0 = tb_now(), tp1;
        set = s_set;
        if (s_fenceSet[set]) s_dev->BlockOnFence(s_fence[set]);
        // the toon table
        if (SUCCEEDED(s_toon[set]->LockRect(0, &lr, NULL, 0)))
        {
            u32 *d = (u32 *)lr.pBits;
            for (i = 0; i < 32; i++)
            {
                u32 c = in->regs.toon[i];
                d[i] = 0xFF000000u | ((u32)(c6(c & 31) * 255.0f + 0.5f) << 16) | ((u32)(c6((c >> 5) & 31) * 255.0f + 0.5f) << 8) |
                       (u32)(c6((c >> 10) & 31) * 255.0f + 0.5f);
            }
            s_toon[set]->UnlockRect(0);
        }
        // exact mode, fog on: the second target and the fog table
        aux = 0;
        if (s_exact && s_auxOk && !s_exactDbg)
        {
            aux = (disp & 0xB0) != 0;
            for (i = 0; !aux && i < in->npolys; i++) aux = ((in->polys[i].attr >> 4) & 3) == 3;   // shadows: the ID rule
        }
        fogOn = aux && (disp & 0x80);
        aaOn = aux && (disp & 0x10) && !s_exNoAa;
        if (aux && SUCCEEDED(s_fogTab[set]->LockRect(0, &lr, NULL, 0)))
        {
            u32 *d = (u32 *)lr.pBits;
            for (i = 0; i < 32; i++) d[i] = 0xFF000000u | ((u32)(in->regs.fogTable[i] & 127) * 0x010101u);
            for (i = 0; i < 8; i++)
            {
                u32 e = in->regs.edgeColor[i];
                d[32 + i] = 0xFF000000u | ((u32)c6i(e & 31) << 16) | ((u32)c6i((e >> 5) & 31) << 8) | (u32)c6i((e >> 10) & 31);
            }
            for (i = 40; i < 64; i++) d[i] = 0;
            s_fogTab[set]->UnlockRect(0);
        }
        // the order: the rasterizer's; opaque polygons grouped by texture (the
        // depth test makes their order matter little), translucent ones as they are
        tp1 = tb_now(); s_tPrep += tp1 - tp0; tp0 = tp1;
        n = resumed ? s_pendN : hds_gx_render_order(in, s_order, s_tmp, &nopaque);
        if (resumed)
            ;   // (s_order2 is the records' order)
        else if (s_exact)
        {
            // exact: the rasterizer's order (equal depths: the first polygon drawn keeps the pixel)
            for (i = 0; i < n; i++) s_order2[i] = s_order[i];
        }
        else
        {
            // opaque: sorted on (texture, palette, position in the order): stable groups
            for (i = 0; i < nopaque; i++)
            {
                const HdsGxPoly *p = &in->polys[s_order[i]];
                // shadow polygons last (in their order): the scene is complete when the masks test it
                u32 tex = ((p->attr >> 4) & 3) == 3 ? 0xFFFFFFFFu : p->tex & ~0x000F0000u;
                s_sortKey[i] = ((u64)tex << 32) | ((u64)(p->pltt & 0xFFFFu) << 16) | (u64)(u32)i;
            }
            std::sort(s_sortKey, s_sortKey + nopaque);
            for (i = 0; i < nopaque; i++) s_order2[i] = s_order[(u32)s_sortKey[i] & 0xFFFFu];
            for (i = nopaque; i < n; i++) s_order2[i] = s_order[i];
        }
        tp1 = tb_now(); s_tOrder += tp1 - tp0; tp0 = tp1;
        // vertices and batches (the set's vertex buffer: the GPU is done with it, see the fence above)
        if (FAILED(s_vb[set]->Lock(0, 0, (void **)&vb, 0)))
        {
            HDS_PROF_END(prof);
            xb_gpu2d_set_gpu3d_layer(NULL);
            return 0;
        }
        if (s_exact && resumed)
        {
            recs = s_pendRecs;
            rec_wait();
        }
        else if (s_exact)
        {
            if (FAILED(s_rec[set]->LockRect(0, &lr, NULL, 0)))
            {
                s_vb[set]->Unlock();
                HDS_PROF_END(prof);
                xb_gpu2d_set_gpu3d_layer(NULL);
                return 0;
            }
            recs = (u32 *)lr.pBits;
            if (rec_all(in, s_order2, n, recs, 0)) overflow = 1;
        }
        if (s_exact && !overflow)
        {
            u64 t0 = tb_now();
            reordered = reorder_translucent(in, s_order2, n, disp);
            s_tLevels += tb_now() - t0;
        }
        else
        {
            // (s_perm is only set by reorder_translucent: without it the approximate mode drew polygon 0 n times)
            reordered = 0;
            for (kk = 0; kk < n; kk++) s_perm[kk] = (u16)kk;
        }
        if (reordered) s_exReordered++;
        for (kk = 0; kk < n && !overflow && !texMiss; kk++)
        {
            const HdsGxPoly *p = &in->polys[s_order2[k = s_perm[kk]]];
            int textured = (disp & 1) && ((p->tex >> 26) & 7) != 0, translucent = hds_gx_poly_translucent(p, disp);
            int mode = (int)((p->attr >> 4) & 3), v;
            int alpha = (int)((p->attr >> 16) & 31), tflags, tsize = 0;
            IDirect3DTexture9 *tex = NULL;
            TexEntry *te = NULL;
            Batch *b;
            HdsGxSpanInfo si;
            const u32 *spans = 0;
            if (s_exact)
            {
                // as the rasterizer's sequence: a shadow mask after shadow polygons (or first) clears the marks
                // before it, whether or not either draws anything
                int sh = mode == 3 ? (((p->attr >> 24) & 63) == 0 ? 1 : 2) : 0, got;
                if (sh == 1 && exLast != 1) pendClear = 1;
                if (sh) exLast = sh;
                got = s_recGot[k];
                si = s_recInfo[k];
                spans = s_spanAll + s_recOff[k];
                if (got < 0)
                {
                    overflow = 1;
                    break;
                }
                s_exBad += si.bad;
                if (!got || si.xmax < si.xmin) continue;
                if (alpha == 0) alpha = 31;   // wire-frames: drawn opaque (the records draw their edges only)
            }
            else if (!poly_drawn(p)) continue;
            if (textured)
            {
                u64 t0 = tb_now();
                te = tex_memo(in, p->tex, p->pltt);
                s_tTex += tb_now() - t0;
                tex = te ? te->t : NULL;
                if (!tex)
                {
                    // no place for its texture (or no memory): drawn untextured it would be white, so the
                    // frame goes to the software render
                    texMiss = 1;
                    break;
                }
                tsize = (int)((p->tex >> 20) & 7) + 8 * (int)((p->tex >> 23) & 7);
            }
            tflags = mode + (textured ? 4 : 0);
            b = nb ? &s_batch[nb - 1] : 0;
            {
                int blend = translucent && (disp & 8), zwrite = !translucent || (p->attr & 0x800), zequal = (p->attr & 0x4000) != 0;
                int shadow = mode == 3 ? (((p->attr >> 24) & 63) == 0 ? 1 : 2) : 0, clear = 0;
                u32 tp = textured && !s_exact ? p->tex & 0x000F0000u : 0;   // (exact mode: the shader wraps)
                int tid = translucent && !shadow ? (int)((p->attr >> 24) & 63) : -1;
                if (shadow == 1) zwrite = 0;
                // (as the rasterizer: a mask polygon after non-mask shadow polygons clears the marks)
                if (shadow == 1 && lastShadow == 2) clear = 1;
                if (shadow) lastShadow = shadow;
                if (s_exact)
                {
                    clear = pendClear;   // (exact: the clear before the next polygon drawn)
                    pendClear = 0;
                }
                int fog = fogOn && (p->attr & 0x8000) ? 1 : 0;
                int fmt = (int)((p->tex >> 26) & 7);
                int split = s_exact && translucent && !shadow && textured && (fmt == 1 || fmt == 6) && ((p->attr >> 16) & 31) == 31;
                int rebase = 0;
                if (s_exact && blend && shadow != 1)
                {
                    // groups of translucent polygons in order: a polygon whose pixels overlap the group's starts a new
                    // one (its pixels must blend over the ones before), unless the group is all of its polygon ID (the
                    // stencil then skips those pixels, as the rasterizer does)
                    int id = (int)((p->attr >> 24) & 63), overlap = 0, l;
                    if (reordered)
                    {
                        // a group per level; a new copy in the anti-aliasing pass per strict level (see reorder_translucent)
                        if (!group || (int)s_lvM[k] != grpLvM) { group++; grpLvM = (int)s_lvM[k]; grpLvS = (int)s_lvS[k]; }
                        else if ((int)s_lvS[k] != grpLvS) { rebase = 1; grpLvS = (int)s_lvS[k]; }
                    }
                    else
                    {
                        if (group)
                            for (l = 0; l < si.lines && !overlap; l++)
                            {
                                u32 sp2 = spans[l], x0 = sp2 & 0xFFFF, x1 = sp2 >> 16, w;
                                const u32 *m = &s_grpMask[(si.y0 + l) * GROUP_W];
                                for (w = x0 >> 5; x0 < x1 && w <= ((x1 - 1) >> 5); w++)
                                {
                                    u32 lo = w == (x0 >> 5) ? x0 & 31 : 0, hi = w == ((x1 - 1) >> 5) ? (x1 - 1) & 31 : 31;
                                    u32 bits = (hi == 31 ? 0xFFFFFFFFu : ((1u << (hi + 1)) - 1)) & ~((1u << lo) - 1);
                                    if (m[w] & bits) { overlap = 1; break; }
                                }
                            }
                        if (!group || (overlap && (grpMixed || grpId != id || shadow)))
                        {
                            group++;
                            memset(s_grpMask, 0, sizeof(s_grpMask));
                            grpId = id;
                            grpMixed = 0;
                        }
                        else if (overlap)
                            rebase = 1;
                        if (id != grpId || shadow) grpMixed = 1;
                        for (l = 0; l < si.lines; l++)
                        {
                            u32 sp2 = spans[l], x0 = sp2 & 0xFFFF, x1 = sp2 >> 16, w;
                            u32 *m = &s_grpMask[(si.y0 + l) * GROUP_W];
                            for (w = x0 >> 5; x0 < x1 && w <= ((x1 - 1) >> 5); w++)
                            {
                                u32 lo = w == (x0 >> 5) ? x0 & 31 : 0, hi = w == ((x1 - 1) >> 5) ? (x1 - 1) & 31 : 31;
                                m[w] |= (hi == 31 ? 0xFFFFFFFFu : ((1u << (hi + 1)) - 1)) & ~((1u << lo) - 1);
                            }
                        }
                    }
                }
                if (!b || clear || b->tex != tex || b->tp != tp || b->blend != blend || b->zwrite != zwrite || b->zequal != zequal ||
                    b->shadow != shadow || b->tid != tid || b->fog != fog || b->group != (blend && shadow != 1 ? group : 0) ||
                    b->split != split || rebase)
                {
                    b = &s_batch[nb++];
                    b->tex = tex;
                    b->tp = tp;
                    b->blend = blend;
                    b->zwrite = zwrite;
                    b->zequal = zequal;
                    b->shadow = shadow;
                    b->clearStencil = clear;
                    b->tid = tid;
                    b->fog = fog;
                    b->group = s_exact && blend && shadow != 1 ? group : 0;
                    b->split = split;
                    b->rebase = rebase;
                    b->atlas = te && textured && te->page >= 0;
                    b->first = nv;
                    b->count = 0;
                    b->bx0 = b->by0 = 1 << 20;
                    b->bx1 = b->by1 = -(1 << 20);
                }
            }
            if (s_exact)
            {
                // a screen rectangle over the records' lines and pixels, one pixel wider all round (the
                // shader decides coverage: no dependence on the rasterization rules), two triangles
                s32 x0 = si.xmin - 1, x1 = si.xmax + 2, y0 = si.y0 - 1, y1 = si.y0 + si.lines + 1;
                if (x0 < b->bx0) b->bx0 = x0;
                if (y0 < b->by0) b->by0 = y0;
                if (x1 > b->bx1) b->bx1 = x1;
                if (y1 > b->by1) b->by1 = y1;
                PolyVtx q;
                static const int cx[6] = { 0, 1, 1, 0, 1, 0 }, cy[6] = { 0, 0, 1, 0, 1, 1 };
                if (x0 < 0) x0 = 0;
                if (y0 < 0) y0 = 0;
                if (x1 > 256) x1 = 256;
                if (y1 > 192) y1 = 192;
                q.p[2] = fbits(s_recOff[k]);
                q.p[3] = fbits(si.y0 + 256 * si.lines);
                q.c[0] = (s16)alpha;
                q.c[1] = (s16)(tflags + (p->wbuffer ? 8 : 0));   // (the fog bit is the batch's: its blend state)
                q.c[2] = (s16)(tsize + 64 * (int)((p->tex >> 16) & 15));
                q.c[3] = (s16)(te && textured ? te->oy : 0);   // (its place in the atlas page)
                q.t[0] = (s16)(k + 1);   // the polygon's number (anti-aliasing: the one on top of a pixel)
                q.t[1] = (s16)(te && textured ? te->ox : 0);
                q.t[2] = (s16)((p->attr >> 24) & 63);
                q.t[3] = (s16)(aux && mode == 3 && ((p->attr >> 24) & 63) != 0 ? 1 : 0);
                // (bands: at most one per line; room kept for the remaining polygons' rectangles)
                if (s_exBands && nv + 6 * si.lines + 6 * (n - kk) <= MAX_VTX)
                {
                    // bands of lines, each as wide as the pixels its lines visit (the records' spans): the shader's
                    // work is per pixel drawn, and a polygon covers about half of its rectangle. Edges a quarter
                    // pixel before the pixel boundaries: a band covers its own lines and columns exactly whatever
                    // the half-pixel convention (the shader takes floor(position + 0.25)), so bands never overlap
                    // (a translucent pixel blends once)
                    s32 l = 0, n = si.lines;
                    while (l < n)
                    {
                        s32 bs, be, ws, l0;
                        u32 sp0 = spans[l];
                        if ((sp0 & 0xFFFF) >= (sp0 >> 16)) { l++; continue; }
                        bs = (s32)(sp0 & 0xFFFF); be = (s32)(sp0 >> 16); ws = be - bs; l0 = l++;
                        // extend while the band stays within 8 pixels of its narrowest line, 16 lines at most
                        while (l < n && l - l0 < 16)
                        {
                            u32 sp1 = spans[l];
                            s32 xs = (s32)(sp1 & 0xFFFF), xe = (s32)(sp1 >> 16), ns, ne;
                            if (xs >= xe) break;
                            ns = xs < bs ? xs : bs; ne = xe > be ? xe : be;
                            if (ne - ns > (xe - xs < ws ? xe - xs : ws) + 8) break;
                            bs = ns; be = ne;
                            if (xe - xs < ws) ws = xe - xs;
                            l++;
                        }
                        {
                            float fx0 = (float)(bs - s_exBandPad) - 0.25f, fx1 = (float)(be + s_exBandPad) - 0.25f;
                            float fy0 = (float)(si.y0 + l0) - 0.25f, fy1 = (float)(si.y0 + l) - 0.25f;
                            u32 px0 = *(const u32 *)&fx0, px1 = *(const u32 *)&fx1, py0 = *(const u32 *)&fy0, py1 = *(const u32 *)&fy1;
                            for (v = 0; v < 6; v++)
                            {
                                q.p[0] = cx[v] ? px1 : px0;
                                q.p[1] = cy[v] ? py1 : py0;
                                vb[nv++] = q;
                            }
                            b->count += 6;
                            s_exBandQuads++;
                        }
                    }
                }
                else
                {
                    for (v = 0; v < 6; v++)
                    {
                        q.p[0] = fbits_small(cx[v] ? x1 : x0);
                        q.p[1] = fbits_small(cy[v] ? y1 : y0);
                        vb[nv++] = q;
                    }
                    b->count += 6;
                }
                nrec += si.lines;
                s_exRecs += (u64)si.lines;
            }
            else
            // each vertex converted once (a quad's fan uses two of them twice), then a fan of triangles
            {
                PolyVtx pv[HDS_GX_POLY_MAXV];
                for (v = 0; v < p->nv; v++)
                {
                    const HdsGxVertex *s = &in->verts[p->v[v]];
                    PolyVtx *o = &pv[v];
                    o->p[0] = fbits_small(s->sx);
                    o->p[1] = fbits_small(s->sy);
                    o->p[2] = fbits(s->depth & 0xFFFFFF);
                    o->p[3] = fbits(s->w);
                    o->c[0] = (s16)s->r; o->c[1] = (s16)s->g; o->c[2] = (s16)s->b; o->c[3] = (s16)alpha;
                    o->t[0] = clamp16(s->s); o->t[1] = clamp16(s->t); o->t[2] = (s16)tflags; o->t[3] = (s16)tsize;
                }
                for (v = 1; v + 1 < p->nv; v++)
                {
                    vb[nv] = pv[0];
                    vb[nv + 1] = pv[v];
                    vb[nv + 2] = pv[v + 1];
                    nv += 3;
                    b->count += 3;
                }
            }
            s_polys++;
        }
        s_vb[set]->Unlock();
        if (s_exact)
        {
            s_rec[set]->UnlockRect(0);
            s_recLocked = 0;
        }
        if (aaOn)
        {
            // the anti-aliasing pass tests each translucent pixel against the top's depth as it was when the polygon
            // was drawn: a copy of the second target before the first non-opaque batch, and a new one before a
            // non-opaque batch whose rectangle meets what batches that wrote depth (translucent with the depth-write
            // flag, a split's alpha-31 texels, a shadow with the flag) covered since the last copy. Batches of one
            // group do not overlap (or share an ID: skipped)
            int ns = 1, dirty = 0, dx0 = 0, dy0 = 0, dx1 = 0, dy1 = 0;
            for (i = 0; i < nb; i++)
            {
                Batch *bb2 = &s_batch[i];
                bb2->snap = 0;
                if (!bb2->count || (bb2->tid < 0 && !bb2->shadow)) continue;
                if (dirty && !(bb2->group && i > 0 && s_batch[i - 1].group == bb2->group && !bb2->rebase) &&
                    bb2->bx0 < dx1 && dx0 < bb2->bx1 && bb2->by0 < dy1 && dy0 < bb2->by1)
                {
                    ns++;
                    dirty = 0;
                }
                bb2->snap = ns - 1;
                if (bb2->split || (bb2->zwrite && bb2->shadow != 1))
                {
                    if (!dirty)
                    {
                        dx0 = bb2->bx0; dy0 = bb2->by0; dx1 = bb2->bx1; dy1 = bb2->by1;
                        dirty = 1;
                    }
                    else
                    {
                        if (bb2->bx0 < dx0) dx0 = bb2->bx0;
                        if (bb2->by0 < dy0) dy0 = bb2->by0;
                        if (bb2->bx1 > dx1) dx1 = bb2->bx1;
                        if (bb2->by1 > dy1) dy1 = bb2->by1;
                    }
                }
            }
            if ((u32)ns > s_exSnapMax) s_exSnapMax = (u32)ns;
            for (i = 1; i < 3 && ns > SNAP_PER_TEX * i; i++)
                if (!s_snapTex[i] && (s_snapTex[i] = make_texture(2048, 1024, D3DFMT_A8R8G8B8)) == NULL) break;
            if (ns > SNAP_PER_TEX * i)
            {
                s_exSnapOver++;
                overflow = 1;
            }
        }
        if (overflow || texMiss)
        {
            // more span records than the texture holds (or top depth copies: s_exSnapOver), or a texture without a
            // place in the cache: this frame in software
            if (texMiss) s_texMiss++;
            else s_exOverflow++;
            HDS_PROF_END(prof);
            xb_gpu2d_set_gpu3d_layer(NULL);
            return 0;
        }
        tp1 = tb_now(); s_tVerts += tp1 - tp0; tp0 = tp1;
        // draw: the rear plane, the batches, then the packing pass
        s_dev->GetRenderTarget(0, &bb);
        s_dev->GetDepthStencilSurface(&ds);
        s_dev->SetRenderTarget(0, rt);
        if (aux)
        {
            s_dev->SetRenderTarget(1, s_auxRt);
            s_dev->SetRenderTarget(2, s_aux2Rt);
        }
        s_dev->SetDepthStencilSurface(depth);
        vp.X = 0; vp.Y = 0; vp.Width = 256 * s_hires; vp.Height = 192 * s_hires; vp.MinZ = 0.0f; vp.MaxZ = 1.0f;
        s_dev->SetViewport(&vp);
        {
            u32 cc = in->regs.clearColor, d15 = in->regs.clearDepth & 0x7FFF;
            u32 d24 = d15 * 0x200u + ((d15 + 1u) / 0x8000u) * 0x1FFu;
            D3DCOLOR col = D3DCOLOR_ARGB((u32)(((cc >> 16) & 31) * 255 + 15) / 31u, (u32)(c6(cc & 31) * 255.0f + 0.5f),
                                         (u32)(c6((cc >> 5) & 31) * 255.0f + 0.5f), (u32)(c6((cc >> 10) & 31) * 255.0f + 0.5f));
            if (s_exact)   // (ps_exact's encoding)
                col = D3DCOLOR_ARGB((((cc >> 16) & 31) + 1) * 255 / 32, c6i(cc & 31) + 16, c6i((cc >> 5) & 31) + 16, c6i((cc >> 10) & 31) + 16);
            // stencil bits 1-7 (see the draw loop): "a colour" where the rear plane has one (alpha > 0),
            // else "nothing"
            // (exact mode: the shader's depth encoding, see ps_exact)
            u32 d24ds = d24;
            if (s_exact && !s_zenc && d24 >= 0x800000u) d24++;
            rearCol = col;
            rearZ = (float)d24 * (1.0f / 16777216.0f);
            rearSt = ((cc >> 16) & 31) ? ST_COLOUR : ST_NOTHING;
            if (s_exact && !s_exHiz)
            {
                // ps_exact writes its own depth: the test can never use the hierarchical Z, only its updates cost
                s_dev->SetRenderState(D3DRS_HIZENABLE, D3DHIZ_DISABLE);
                s_dev->SetRenderState(D3DRS_HIZWRITEENABLE, D3DHIZ_DISABLE);
            }
            s_dev->Clear(0, NULL, (aux ? D3DCLEAR_TARGET0 : D3DCLEAR_TARGET) | D3DCLEAR_ZBUFFER | D3DCLEAR_STENCIL, rearCol, rearZ, rearSt);
            // the third target: full coverage, no polygon
            if (aux) s_dev->Clear(0, NULL, D3DCLEAR_TARGET2, D3DCOLOR_ARGB((cc >> 24) & 63, 255, 0, 0), 1.0f, 0);
            rearId = (int)((cc >> 24) & 63);
            rearD = d24ds;
            // the second target: the rear plane's depth and fog flag
            if (aux) s_dev->Clear(0, NULL, D3DCLEAR_TARGET1, D3DCOLOR_ARGB((cc & 0x8000) ? 255 : 0, d24ds >> 16, (d24ds >> 8) & 255, d24ds & 255), 1.0f, 0);
        }
        s_dev->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
        s_dev->SetRenderState(D3DRS_SCISSORTESTENABLE, FALSE);
        s_dev->SetRenderState(D3DRS_STENCILENABLE, FALSE);
        s_dev->SetRenderState(D3DRS_ZENABLE, TRUE);
        s_dev->SetRenderState(D3DRS_COLORWRITEENABLE, 0xF);
        s_dev->SetRenderState(D3DRS_ALPHATESTENABLE, s_exact ? FALSE : TRUE);   // (exact mode: in the shader)
        s_dev->SetRenderState(D3DRS_ALPHAFUNC, D3DCMP_GREATER);
        if (s_exact)
        {
            // alpha (a + 1) / 32: drawn when a > the reference (0 without alpha test)
            u32 ra = (disp & 4) ? in->regs.alphaRef : 0u;
            s_dev->SetRenderState(D3DRS_ALPHAREF, (u32)((ra * 2u + 3u) * 255u / 64u));
        }
        else
            s_dev->SetRenderState(D3DRS_ALPHAREF, (disp & 4) ? ((u32)in->regs.alphaRef * 255u + 15u) / 31u : 0u);
        s_dev->SetRenderState(D3DRS_SRCBLEND, s_exact ? D3DBLEND_ONE : D3DBLEND_SRCALPHA);
        s_dev->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
        s_dev->SetRenderState(D3DRS_SEPARATEALPHABLENDENABLE, TRUE);
        s_dev->SetRenderState(D3DRS_BLENDOPALPHA, D3DBLENDOP_MAX);
        s_dev->SetRenderState(D3DRS_SRCBLENDALPHA, D3DBLEND_ONE);
        s_dev->SetRenderState(D3DRS_DESTBLENDALPHA, D3DBLEND_ONE);
        // (with the second target: SetBlendState per batch, aux_blend; the render states are left "not blended")
        if (aux) s_dev->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
        s_dev->SetVertexDeclaration(s_declPoly);
        s_dev->SetStreamSource(0, s_vb[set], 0, sizeof(PolyVtx));
        IDirect3DPixelShader9 *psNorm, *psEq;
        int eqDirty = 1, eqNow = 0;   // (eq_prepare)
        c0[0] = (disp & 2) ? 1.0f : 0.0f;
        c0[1] = c0[2] = c0[3] = 0.0f;
        if (s_exact)
        {
            s_dev->SetVertexShader(s_vsExact);
            s_dev->SetPixelShader(s_psExact);
            c0[1] = s_zenc ? 1.0f : 0.0f;
            c0[2] = 1.0f / (float)REC_ROWS;
            c0[3] = (float)s_exactDbg;
            s_dev->SetTexture(2, s_rec[set]);
            s_dev->SetTexture(3, s_white);   // (sampled in the anti-aliasing pass only)
            s_dev->SetTexture(5, s_white);   // (likewise)
            s_dev->SetSamplerState(2, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
            s_dev->SetSamplerState(2, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
        }
        else
        {
            float cv[4];
            cv[0] = s_hires > 1 ? 0.25f : 0.5f;
            cv[1] = 1.0f / 128.0f;
            cv[2] = 1.0f / 96.0f;
            cv[3] = 0.0f;
            s_dev->SetVertexShader(s_vsPoly);
            s_dev->SetVertexShaderConstantF(0, cv, 1);
            // W-buffering: every polygon of a frame shares the mode (SWAP_BUFFERS)
            s_dev->SetPixelShader(in->npolys > 0 && in->polys[0].wbuffer ? s_psPolyW : s_psPoly);
        }
        {
            int wb = in->npolys > 0 && in->polys[0].wbuffer;
            psNorm = s_exact ? s_psExact : wb ? s_psPolyW : s_psPoly;
            psEq = s_exact ? s_psExactEq : wb ? s_psPolyWEq : s_psPolyEq;
        }
        s_dev->SetTexture(6, s_eqTex ? s_eqTex : s_white);
        s_dev->SetSamplerState(6, D3DSAMP_MINFILTER, D3DTEXF_POINT);
        s_dev->SetSamplerState(6, D3DSAMP_MAGFILTER, D3DTEXF_POINT);
        s_dev->SetSamplerState(6, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
        s_dev->SetSamplerState(6, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
        s_dev->SetSamplerState(6, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
        eq_const(1);
        s_dev->SetPixelShaderConstantF(0, c0, 1);
        {
            static const float zero[4] = { 0, 0, 0, 0 };
            s_dev->SetPixelShaderConstantF(1, zero, 1);
            s_dev->SetPixelShaderConstantF(3, zero, 1);   // (cSnap: the anti-aliasing pass only)
        }
        s_dev->SetTexture(1, s_toon[set]);
        for (i = 0; i < 3; i++)
        {
            s_dev->SetSamplerState(i, D3DSAMP_MINFILTER, D3DTEXF_POINT);
            s_dev->SetSamplerState(i, D3DSAMP_MAGFILTER, D3DTEXF_POINT);
            s_dev->SetSamplerState(i, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
        }
        s_dev->SetSamplerState(1, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
        s_dev->SetSamplerState(1, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
        for (i = 0; i < nb; i++)
        {
            const Batch *b = &s_batch[i];
            if (!b->count) continue;
            if (aux && !idsResolved && (b->tid >= 0 || b->shadow))
            {
                // the opaque polygons are drawn (they come first): their IDs for the shadows' test
                D3DRECT r;
                D3DPOINT pt;
                r.x1 = 0; r.y1 = 0; r.x2 = 256; r.y2 = 192;
                pt.x = 0; pt.y = 0;
                resolve_tex(D3DRESOLVE_RENDERTARGET2, &r, s_aux2Tex, &pt, 0, 0, NULL, 0.0f, 0, NULL);
                s_dev->SetSamplerState(3, D3DSAMP_MINFILTER, D3DTEXF_POINT);
                s_dev->SetSamplerState(3, D3DSAMP_MAGFILTER, D3DTEXF_POINT);
                s_dev->SetSamplerState(3, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
                s_dev->SetSamplerState(3, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
                s_dev->SetSamplerState(3, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
                s_dev->SetTexture(3, s_aux2Tex);
                idsResolved = 1;
            }
            if (aaOn && (b->tid >= 0 || b->shadow) && b->snap >= snapTaken)
            {
                // the top's depth for the anti-aliasing pass (see the plan above): copy slot b->snap
                D3DRECT r;
                D3DPOINT pt;
                int slot = b->snap % SNAP_PER_TEX;
                r.x1 = 0; r.y1 = 0; r.x2 = 256; r.y2 = 192;
                pt.x = (slot & 7) * 256; pt.y = (slot >> 3) * 192;
                resolve_tex(D3DRESOLVE_RENDERTARGET1, &r, s_snapTex[b->snap / SNAP_PER_TEX], &pt, 0, 0, NULL, 0.0f, 0, NULL);
                snapTaken = b->snap + 1;
            }
            {
                int e = psEq ? eq_prepare(b, &eqDirty) : 0;
                if (e != eqNow) s_dev->SetPixelShader(e ? psEq : psNorm);
                eqNow = e;
                if ((b->zwrite || b->split) && b->shadow != 1) eqDirty = 1;
            }
            s_dev->SetTexture(0, b->tex ? b->tex : s_white);
            if (s_exact)
            {
                float ct[4] = { b->atlas ? 1.0f : 0.0f, 0.0f, 0.0f, 0.0f };
                s_dev->SetPixelShaderConstantF(2, ct, 1);
            }
            // (exact mode: the shader wraps the texel coordinates itself and samples texel centres)
            s_dev->SetSamplerState(0, D3DSAMP_ADDRESSU, s_exact ? D3DTADDRESS_CLAMP : tex_addr((b->tp >> 16) & 1, (b->tp >> 18) & 1));
            s_dev->SetSamplerState(0, D3DSAMP_ADDRESSV, s_exact ? D3DTADDRESS_CLAMP : tex_addr((b->tp >> 17) & 1, (b->tp >> 19) & 1));
            if (s_exact)
            {
                float pc[4] = { 0.0f, b->blend && !s_exactDbg ? 1.0f : 0.0f, (disp & 4) ? (float)in->regs.alphaRef : -1.0f, 0.0f };
                if (b->group && b->group != curGroup)
                {
                    // a new group: what is drawn so far under its pixels, for its blending
                    D3DRECT r;
                    D3DPOINT pt;
                    if (group_rect(i, nb, 0, &r))
                    {
                        pt.x = r.x1; pt.y = r.y1;
                        resolve_tex(D3DRESOLVE_RENDERTARGET0, &r, s_dstTex, &pt, 0, 0, NULL, 0.0f, 0, NULL);
                        s_exGroupPx += (u64)((r.x2 - r.x1) * (r.y2 - r.y1));
                    }
                    s_dev->SetSamplerState(4, D3DSAMP_MINFILTER, D3DTEXF_POINT);
                    s_dev->SetSamplerState(4, D3DSAMP_MAGFILTER, D3DTEXF_POINT);
                    s_dev->SetSamplerState(4, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
                    s_dev->SetSamplerState(4, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
                    s_dev->SetSamplerState(4, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
                    s_dev->SetTexture(4, s_dstTex);
                    curGroup = b->group;
                    s_exGroups++;
                }
                if (b->split)
                {
                    // the texels of alpha 31: opaque pixels (pixel_write's opaque path: depth, opaque ID, flags)
                    float po[4] = { 0.0f, 0.0f, pc[2], 1.0f };
                    s_dev->SetPixelShaderConstantF(1, po, 1);
                    if (aux)
                    {
                        aux_blend(0, b->fog);
                        s_dev->SetRenderState(D3DRS_COLORWRITEENABLE1, 0xF);
                        s_dev->SetRenderState(D3DRS_COLORWRITEENABLE2, 0xF);
                    }
                    else
                        s_dev->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
                    s_dev->SetRenderState(D3DRS_ZWRITEENABLE, TRUE);
                    s_dev->SetRenderState(D3DRS_ZFUNC, zfunc_of(b, eqNow));
                    s_dev->SetRenderState(D3DRS_COLORWRITEENABLE, 0xF);
                    s_dev->SetRenderState(D3DRS_STENCILENABLE, TRUE);
                    s_dev->SetRenderState(D3DRS_STENCILWRITEMASK, 0xFE);
                    s_dev->SetRenderState(D3DRS_STENCILFAIL, D3DSTENCILOP_KEEP);
                    s_dev->SetRenderState(D3DRS_STENCILZFAIL, D3DSTENCILOP_KEEP);
                    s_dev->SetRenderState(D3DRS_STENCILPASS, D3DSTENCILOP_REPLACE);
                    s_dev->SetRenderState(D3DRS_STENCILFUNC, D3DCMP_ALWAYS);
                    s_dev->SetRenderState(D3DRS_STENCILREF, ST_COLOUR);
                    s_dev->DrawPrimitive(D3DPT_TRIANGLELIST, (UINT)b->first, (UINT)b->count / 3);
                    s_draws++;
                    pc[3] = 2.0f;   // then the others
                }
                s_dev->SetPixelShaderConstantF(1, pc, 1);
            }
            if (aux)
            {
                aux_blend(b->blend, b->fog);
                // depth: where the depth buffer is written; no write at all for a shadow mask
                // (third target: opaque pixels only; a translucent pixel keeps the edge's coverage and top polygon)
                s_dev->SetRenderState(D3DRS_COLORWRITEENABLE2, (b->tid >= 0 || b->shadow) ? 0 : 0xF);
                s_dev->SetRenderState(D3DRS_COLORWRITEENABLE1, b->shadow == 1 ? 0 : D3DCOLORWRITEENABLE_ALPHA |
                                      (b->zwrite ? D3DCOLORWRITEENABLE_RED | D3DCOLORWRITEENABLE_GREEN | D3DCOLORWRITEENABLE_BLUE : 0));
            }
            else
                s_dev->SetRenderState(D3DRS_ALPHABLENDENABLE, b->blend && !s_exact ? TRUE : FALSE);
            s_dev->SetRenderState(D3DRS_ZWRITEENABLE, b->zwrite ? TRUE : FALSE);
            s_dev->SetRenderState(D3DRS_ZFUNC, zfunc_of(b, eqNow));
            if (b->clearStencil) s_dev->Clear(0, NULL, D3DCLEAR_STENCIL, 0, 1.0f, 0);
            if (b->shadow == 1)
            {
                // the mask: no colour, the stencil's bit 0 set where the depth test fails
                s_dev->SetRenderState(D3DRS_COLORWRITEENABLE, 0);
                s_dev->SetRenderState(D3DRS_STENCILENABLE, TRUE);
                s_dev->SetRenderState(D3DRS_STENCILFUNC, D3DCMP_ALWAYS);
                s_dev->SetRenderState(D3DRS_STENCILREF, 1);
                s_dev->SetRenderState(D3DRS_STENCILWRITEMASK, 1);
                s_dev->SetRenderState(D3DRS_STENCILFAIL, D3DSTENCILOP_KEEP);
                s_dev->SetRenderState(D3DRS_STENCILZFAIL, D3DSTENCILOP_REPLACE);
                s_dev->SetRenderState(D3DRS_STENCILPASS, D3DSTENCILOP_KEEP);
            }
            else if (b->shadow == 2)
            {
                // the shadow: only on marked pixels, each mark cleared (the depth test after)
                s_dev->SetRenderState(D3DRS_COLORWRITEENABLE, 0xF);
                s_dev->SetRenderState(D3DRS_STENCILENABLE, TRUE);
                s_dev->SetRenderState(D3DRS_STENCILFUNC, D3DCMP_EQUAL);
                s_dev->SetRenderState(D3DRS_STENCILREF, 1);
                s_dev->SetRenderState(D3DRS_STENCILMASK, 1);
                s_dev->SetRenderState(D3DRS_STENCILWRITEMASK, 1);
                s_dev->SetRenderState(D3DRS_STENCILFAIL, D3DSTENCILOP_KEEP);
                s_dev->SetRenderState(D3DRS_STENCILZFAIL, D3DSTENCILOP_ZERO);
                s_dev->SetRenderState(D3DRS_STENCILPASS, D3DSTENCILOP_ZERO);
            }
            else
            {
                // Stencil bits 1-7 hold what the rasterizer knows of a pixel (bit 0: the shadow marks):
                // ST_NOTHING (0x80, the only state with bit 7) nothing drawn and the rear plane transparent,
                // ST_COLOUR an opaque pixel or a rear plane with alpha > 0, st_trans(ID) a translucent pixel
                // of that polygon ID. As the rasterizer: a translucent pixel is not drawn over a translucent
                // pixel of the same ID (layers of one model do not blend over each other), and over alpha 0
                // it is not blended (its colour and alpha taken as they are). Opaque polygons come first.
                // REPLACE writes the compared reference, hence three passes for a blended translucent batch,
                // each one comparing in its own direction: (A) "nothing" (bit 7 only: ref & 80h < stencil &
                // 80h) without blending, then (B1) states below the ID's, (B2) above it (bit 7 masked out, so
                // "nothing" is neither), blended. Each writes the ID: a pixel drawn by one pass is skipped by
                // the others (equal), as a later polygon of the same ID would be.
                s_dev->SetRenderState(D3DRS_COLORWRITEENABLE, 0xF);
                s_dev->SetRenderState(D3DRS_STENCILENABLE, TRUE);
                s_dev->SetRenderState(D3DRS_STENCILWRITEMASK, 0xFE);
                s_dev->SetRenderState(D3DRS_STENCILFAIL, D3DSTENCILOP_KEEP);
                s_dev->SetRenderState(D3DRS_STENCILZFAIL, D3DSTENCILOP_KEEP);
                s_dev->SetRenderState(D3DRS_STENCILPASS, D3DSTENCILOP_REPLACE);
                if (b->tid >= 0)
                {
                    u32 ref = st_trans(b->tid);
                    s_dev->SetRenderState(D3DRS_STENCILREF, ref);
                    if (b->blend && !s_exact)
                    {
                        if (aux) aux_blend(0, b->fog);
                        else s_dev->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
                        if (s_exact)
                        {
                            static const float pa[4] = { 0, 0, 0, 0 };
                            s_dev->SetPixelShaderConstantF(1, pa, 1);
                        }
                        s_dev->SetRenderState(D3DRS_STENCILMASK, 0x80);
                        s_dev->SetRenderState(D3DRS_STENCILFUNC, D3DCMP_LESS);
                        s_dev->DrawPrimitive(D3DPT_TRIANGLELIST, (UINT)b->first, (UINT)b->count / 3);
                        if (aux) aux_blend(1, b->fog);
                        else s_dev->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
                        if (s_exact)
                        {
                            static const float pb[4] = { 0, 1, 0, 0 };
                            s_dev->SetPixelShaderConstantF(1, pb, 1);
                        }
                        s_dev->SetRenderState(D3DRS_STENCILMASK, 0xFE);
                        s_dev->SetRenderState(D3DRS_STENCILFUNC, D3DCMP_GREATER);
                        s_dev->DrawPrimitive(D3DPT_TRIANGLELIST, (UINT)b->first, (UINT)b->count / 3);
                        s_dev->SetRenderState(D3DRS_STENCILMASK, 0x7E);
                        s_dev->SetRenderState(D3DRS_STENCILFUNC, D3DCMP_LESS);
                        s_draws += 2;
                    }
                    else
                    {
                        // not blended (DISP3DCNT bit 3 clear): only the same-ID rule
                        s_dev->SetRenderState(D3DRS_STENCILMASK, 0xFE);
                        s_dev->SetRenderState(D3DRS_STENCILFUNC, D3DCMP_NOTEQUAL);
                    }
                }
                else
                {
                    s_dev->SetRenderState(D3DRS_STENCILFUNC, D3DCMP_ALWAYS);
                    s_dev->SetRenderState(D3DRS_STENCILREF, ST_COLOUR);
                }
            }
            s_dev->DrawPrimitive(D3DPT_TRIANGLELIST, (UINT)b->first, (UINT)b->count / 3);
            s_draws++;
        }
        {
            D3DRECT r;
            D3DPOINT pt;
            r.x1 = 0; r.y1 = 0; r.x2 = 256 * s_hires; r.y2 = 192 * s_hires;
            pt.x = 0; pt.y = 0;
            resolve_tex(D3DRESOLVE_RENDERTARGET0, &r, s_color, &pt, 0, 0, NULL, 0.0f, 0, NULL);
            if (aux)
            {
                u32 fc = in->regs.fogColor;
                int shift = (disp >> 8) & 15, step = 0x400 >> shift;
                float k[12];
                resolve_tex(D3DRESOLVE_RENDERTARGET1, &r, s_auxTex, &pt, 0, 0, NULL, 0.0f, 0, NULL);
                resolve_tex(D3DRESOLVE_RENDERTARGET2, &r, s_aux2Tex, &pt, 0, 0, NULL, 0.0f, 0, NULL);
                s_dev->SetRenderTarget(1, NULL);
                s_dev->SetRenderTarget(2, NULL);
                s_dev->SetRenderState(D3DRS_COLORWRITEENABLE1, 0xF);
                s_dev->SetRenderState(D3DRS_COLORWRITEENABLE2, 0xF);
                aux_blend(0, 0);
                for (i = 3; i < 5; i++)
                {
                    s_dev->SetSamplerState(i, D3DSAMP_MINFILTER, D3DTEXF_POINT);
                    s_dev->SetSamplerState(i, D3DSAMP_MAGFILTER, D3DTEXF_POINT);
                    s_dev->SetSamplerState(i, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
                    s_dev->SetSamplerState(i, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
                    s_dev->SetSamplerState(i, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
                }
                s_dev->SetTexture(3, s_aux2Tex);
                if (aaOn)
                {
                    // The layer under the anti-aliased edges (pixel_write's layer 2, melonDS 1.1's second layer):
                    // the opaque polygons again from the rear plane, on the pixels whose coverage is below 31, without
                    // the polygon on top of each (what an edge covered, or what was drawn behind it later). Then the
                    // translucent polygons in order, in two draws each: the pixels that passed the top's depth test
                    // when the polygon was drawn (the copy of the top's depth in slot b->snap) are blended into this
                    // layer without its depth test, the others are tested against this layer's depth. The same-ID
                    // rule against this layer's translucent ID (stencil: 0 opaque, st_trans(ID)), depth written with
                    // the polygon's depth-write flag; the second target (s_auxRt again) holds this layer's depth and
                    // fog flag for the packing pass's fog. Blending reads a copy of this layer, made before each group.
                    float pa[4] = { 1, 0, (disp & 4) ? (float)in->regs.alphaRef : -1.0f, 0 };
                    float cs[4] = { 0, 0, 0, 0 };
                    int snapBound = 0, bg = 0, quiet = 0, aaOneCopy = reordered && s_exAaLevel;
                    u64 ta = tb_now();
                    s_dev->SetRenderTarget(1, s_auxRt);
                    int his = s_exHis && s_psAaMask;
                    s_dev->Clear(0, NULL, D3DCLEAR_TARGET0 | D3DCLEAR_ZBUFFER | D3DCLEAR_STENCIL | (his ? D3DCLEAR_HISTENCIL_PASS : 0),
                                 rearCol, rearZ, 0);
                    s_dev->Clear(0, NULL, D3DCLEAR_TARGET1, D3DCOLOR_ARGB((in->regs.clearColor & 0x8000) ? 255 : 0, rearD >> 16,
                                 (rearD >> 8) & 255, rearD & 255), 1.0f, 0);
                    if (his)
                    {
                        // Most of the polygons' area has no edge pixel, which ps_exact leaves out one pixel at a time
                        // (still a whole shader start each). Stencil 0xFF on those pixels, and hi-stencil "cull" on the
                        // 4x4 tiles made only of them: the batches below then skip those tiles before the shader. A
                        // conservative test (a culled tile holds only pixels the shader would leave out), so no
                        // synchronisation; their stencil value is never read (no pixel there passes).
                        static const float q[6][4] = {
                            { -0.25f, -0.25f, 0, 1 }, { 255.75f, -0.25f, 0, 1 }, { 255.75f, 191.75f, 0, 1 },
                            { -0.25f, -0.25f, 0, 1 }, { 255.75f, 191.75f, 0, 1 }, { -0.25f, 191.75f, 0, 1 }
                        };
                        s_dev->SetRenderState(D3DRS_ZENABLE, FALSE);
                        s_dev->SetRenderState(D3DRS_COLORWRITEENABLE, 0);
                        s_dev->SetRenderState(D3DRS_COLORWRITEENABLE1, 0);
                        s_dev->SetRenderState(D3DRS_STENCILENABLE, TRUE);
                        s_dev->SetRenderState(D3DRS_STENCILMASK, 0xFF);
                        s_dev->SetRenderState(D3DRS_STENCILWRITEMASK, 0xFF);
                        s_dev->SetRenderState(D3DRS_STENCILFUNC, D3DCMP_ALWAYS);
                        s_dev->SetRenderState(D3DRS_STENCILFAIL, D3DSTENCILOP_KEEP);
                        s_dev->SetRenderState(D3DRS_STENCILZFAIL, D3DSTENCILOP_KEEP);
                        s_dev->SetRenderState(D3DRS_STENCILPASS, D3DSTENCILOP_REPLACE);
                        s_dev->SetRenderState(D3DRS_STENCILREF, 0xFF);
                        s_dev->SetRenderState(D3DRS_HISTENCILENABLE, FALSE);
                        s_dev->SetRenderState(D3DRS_HISTENCILWRITEENABLE, TRUE);
                        s_dev->SetRenderState(D3DRS_HISTENCILFUNC, D3DHSCMP_EQUAL);
                        s_dev->SetRenderState(D3DRS_HISTENCILREF, 0xFF);
                        s_dev->SetVertexDeclaration(s_declMain);
                        s_dev->SetVertexShader(s_vsMain);
                        s_dev->SetPixelShader(s_psAaMask);
                        s_dev->DrawPrimitiveUP(D3DPT_TRIANGLELIST, 2, q, sizeof(q[0]));
                        s_dev->FlushHiZStencil(D3DFHZS_ASYNCHRONOUS);
                        s_dev->SetRenderState(D3DRS_HISTENCILWRITEENABLE, FALSE);
                        s_dev->SetRenderState(D3DRS_HISTENCILENABLE, TRUE);
                        s_dev->SetRenderState(D3DRS_ZENABLE, TRUE);
                        s_dev->SetVertexDeclaration(s_declPoly);
                        s_dev->SetStreamSource(0, s_vb[set], 0, sizeof(PolyVtx));
                        s_dev->SetVertexShader(s_vsExact);
                        s_dev->SetPixelShader(s_psExact);
                    }
                    s_dev->SetRenderState(D3DRS_COLORWRITEENABLE, 0xF);
                    s_dev->SetRenderState(D3DRS_STENCILENABLE, TRUE);
                    s_dev->SetRenderState(D3DRS_STENCILMASK, 0xFE);
                    s_dev->SetRenderState(D3DRS_STENCILWRITEMASK, 0xFE);
                    s_dev->SetRenderState(D3DRS_STENCILFAIL, D3DSTENCILOP_KEEP);
                    s_dev->SetRenderState(D3DRS_STENCILZFAIL, D3DSTENCILOP_KEEP);
                    s_dev->SetRenderState(D3DRS_STENCILPASS, D3DSTENCILOP_REPLACE);
                    s_dev->SetSamplerState(5, D3DSAMP_MINFILTER, D3DTEXF_POINT);
                    s_dev->SetSamplerState(5, D3DSAMP_MAGFILTER, D3DTEXF_POINT);
                    s_dev->SetSamplerState(5, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
                    s_dev->SetSamplerState(5, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
                    s_dev->SetSamplerState(5, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
                    s_dev->SetTexture(5, s_snapTex[0]);
                    s_aaFrame++;
                    memset(s_aaFence[s_aaFrame & 3], 0, sizeof(s_aaFence[0]));
                    AA_FENCE(0);
                    eqDirty = 1;
                    for (i = 0; i < nb; i++)
                    {
                        const Batch *b = &s_batch[i];
                        if (!b->count || b->shadow) continue;
                        // (by overlap level: a polygon over one of its ID in this layer is skipped by the stencil as
                        // in the top layer, so a level needs one copy here too; alpha-31 texels start a new level)
                        if (b->group && (b->group != bg || (b->rebase && !aaOneCopy)))
                        {
                            D3DRECT gr;
                            D3DPOINT gp;
                            if (group_rect(i, nb, !aaOneCopy, &gr))
                            {
                                gp.x = gr.x1; gp.y = gr.y1;
                                if (!bg) AA_FENCE(1);
                                if (!quiet) aa_quiet_draw(set, his);
                                quiet = 1;
                                resolve_tex(D3DRESOLVE_RENDERTARGET0, &gr, s_dstTex, &gp, 0, 0, NULL, 0.0f, 0, NULL);
                                if (!bg) AA_FENCE(2);
                                s_exGroupPx += (u64)((gr.x2 - gr.x1) * (gr.y2 - gr.y1));
                            }
                            s_dev->SetTexture(4, s_dstTex);
                            bg = b->group;
                            s_exGroups++;
                        }
                        {
                            int e = 0;
                            if (psEq && b->zequal && s_eqTex && s_eqOn)
                            {
                                if (eqDirty && !quiet)
                                {
                                    aa_quiet_draw(set, his);
                                    quiet = 1;
                                }
                                e = eq_prepare(b, &eqDirty);
                            }
                            s_dev->SetPixelShader(e ? psEq : psNorm);
                            eqNow = e;
                            if (b->zwrite || b->split) eqDirty = 1;
                        }
                        s_dev->SetTexture(0, b->tex ? b->tex : s_white);
                        {
                            float ct[4] = { b->atlas ? 1.0f : 0.0f, 0.0f, 0.0f, 0.0f };
                            s_dev->SetPixelShaderConstantF(2, ct, 1);
                        }
                        cs[0] = 0.0f;
                        s_dev->SetPixelShaderConstantF(3, cs, 1);
                        s_dev->SetRenderState(D3DRS_ZFUNC, zfunc_of(b, eqNow));
                        pa[1] = 0.0f;
                        if (b->tid < 0 || b->split)
                        {
                            // opaque pixels (an opaque polygon, a split's alpha-31 texels): no translucent ID
                            pa[3] = b->split ? 1.0f : 0.0f;
                            s_dev->SetPixelShaderConstantF(1, pa, 1);
                            aux_blend(0, b->fog);
                            s_dev->SetRenderState(D3DRS_COLORWRITEENABLE1, 0xF);
                            s_dev->SetRenderState(D3DRS_ZWRITEENABLE, TRUE);
                            s_dev->SetRenderState(D3DRS_STENCILFUNC, D3DCMP_ALWAYS);
                            s_dev->SetRenderState(D3DRS_STENCILREF, 0);
                            s_dev->DrawPrimitive(D3DPT_TRIANGLELIST, (UINT)b->first, (UINT)b->count / 3);
                            s_draws++;
                            if (b->tid < 0) continue;
                        }
                        pa[1] = b->blend ? 1.0f : 0.0f;
                        pa[3] = b->split ? 2.0f : 0.0f;
                        s_dev->SetPixelShaderConstantF(1, pa, 1);
                        aux_blend(b->blend, b->fog);
                        s_dev->SetRenderState(D3DRS_COLORWRITEENABLE1, D3DCOLORWRITEENABLE_ALPHA |
                                              (b->zwrite ? D3DCOLORWRITEENABLE_RED | D3DCOLORWRITEENABLE_GREEN | D3DCOLORWRITEENABLE_BLUE : 0));
                        s_dev->SetRenderState(D3DRS_ZWRITEENABLE, b->zwrite ? TRUE : FALSE);
                        s_dev->SetRenderState(D3DRS_STENCILFUNC, D3DCMP_NOTEQUAL);
                        s_dev->SetRenderState(D3DRS_STENCILREF, st_trans(b->tid));
                        cs[0] = 1.0f;   // passed the top: blended into this layer, no depth test
                        cs[1] = b->zequal ? 1.0f : 0.0f;
                        cs[2] = (float)((b->snap % SNAP_PER_TEX & 7) * 256);
                        cs[3] = (float)((b->snap % SNAP_PER_TEX >> 3) * 192);
                        if (b->snap / SNAP_PER_TEX != snapBound)
                        {
                            snapBound = b->snap / SNAP_PER_TEX;
                            s_dev->SetTexture(5, s_snapTex[snapBound]);
                        }
                        s_dev->SetPixelShaderConstantF(3, cs, 1);
                        if (eqNow) eq_const(0);
                        s_dev->SetRenderState(D3DRS_ZFUNC, D3DCMP_ALWAYS);
                        s_dev->DrawPrimitive(D3DPT_TRIANGLELIST, (UINT)b->first, (UINT)b->count / 3);
                        cs[0] = 2.0f;   // failed it: tested against this layer
                        if (eqNow) eq_const(1);
                        s_dev->SetPixelShaderConstantF(3, cs, 1);
                        s_dev->SetRenderState(D3DRS_ZFUNC, zfunc_of(b, eqNow));
                        s_dev->DrawPrimitive(D3DPT_TRIANGLELIST, (UINT)b->first, (UINT)b->count / 3);
                        s_draws += 2;
                    }
                    AA_FENCE(3);
                    resolve_tex(D3DRESOLVE_RENDERTARGET0, &r, s_belowTex, &pt, 0, 0, NULL, 0.0f, 0, NULL);
                    resolve_tex(D3DRESOLVE_RENDERTARGET1, &r, s_belowAuxTex, &pt, 0, 0, NULL, 0.0f, 0, NULL);
                    s_dev->SetRenderTarget(1, NULL);
                    s_dev->SetRenderState(D3DRS_STENCILENABLE, FALSE);
                    s_dev->SetRenderState(D3DRS_HISTENCILENABLE, FALSE);
                    s_dev->SetRenderState(D3DRS_COLORWRITEENABLE1, 0xF);
                    cs[0] = 0.0f;
                    s_dev->SetPixelShaderConstantF(3, cs, 1);
                    s_dev->SetTexture(5, s_white);
                    s_exAa++;
                    s_tAa += tb_now() - ta;
                }
                k[0] = (float)(in->regs.fogOffset & 0x7FFF);
                k[1] = (float)step;
                k[2] = step ? 1.0f / (float)step : 0.0f;
                k[3] = (disp & 0x40) ? 1.0f : 0.0f;
                k[4] = (fc & 31) ? (float)((fc & 31) * 2 + 1) : 0.0f;
                k[5] = ((fc >> 5) & 31) ? (float)(((fc >> 5) & 31) * 2 + 1) : 0.0f;
                k[6] = ((fc >> 10) & 31) ? (float)(((fc >> 10) & 31) * 2 + 1) : 0.0f;
                k[7] = (float)((fc >> 16) & 31);
                k[8] = fogOn ? 1.0f : 0.0f;
                k[9] = aaOn ? 1.0f : 0.0f;
                k[10] = (disp & 0x20) ? 1.0f : 0.0f;
                k[11] = 0.0f;
                s_dev->SetPixelShaderConstantF(4, k, 3);
                k[0] = (float)rearId;
                k[1] = (float)rearD;
                k[2] = k[3] = 0.0f;
                s_dev->SetPixelShaderConstantF(7, k, 1);
                s_dev->SetTexture(1, s_auxTex);
                s_dev->SetTexture(2, s_fogTab[set]);
                s_dev->SetTexture(4, aaOn ? s_belowTex : s_white);
                s_dev->SetTexture(5, aaOn ? s_belowAuxTex : s_white);
                s_dev->SetSamplerState(5, D3DSAMP_MINFILTER, D3DTEXF_POINT);
                s_dev->SetSamplerState(5, D3DSAMP_MAGFILTER, D3DTEXF_POINT);
                s_dev->SetSamplerState(5, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
                s_dev->SetSamplerState(5, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
                if (fogOn) s_exFog++;
            }
            else if (s_exact)
            {
                static const float off[16] = { 0 };
                s_dev->SetPixelShaderConstantF(4, off, 4);
                for (i = 1; i < 6; i++) s_dev->SetTexture(i, s_white);
            }
            // packing pass
            {
                static const float q[6][4] = {
                    { -0.25f, -0.25f, 0, 1 }, { 255.75f, -0.25f, 0, 1 }, { 255.75f, 191.75f, 0, 1 },
                    { -0.25f, -0.25f, 0, 1 }, { 255.75f, 191.75f, 0, 1 }, { -0.25f, 191.75f, 0, 1 }
                };
                s_dev->SetRenderState(D3DRS_ZENABLE, FALSE);
                s_dev->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
                s_dev->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
                s_dev->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
                s_dev->SetRenderState(D3DRS_SEPARATEALPHABLENDENABLE, FALSE);
                s_dev->SetRenderState(D3DRS_STENCILENABLE, FALSE);
                s_dev->SetRenderState(D3DRS_COLORWRITEENABLE, 0xF);
                s_dev->SetTexture(0, s_color);
                s_dev->SetSamplerState(0, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
                s_dev->SetSamplerState(0, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
                s_dev->SetVertexDeclaration(s_declMain);
                s_dev->SetVertexShader(s_vsMain);
                s_dev->SetPixelShader(s_exact && s_psPackX ? s_psPackX : s_hires > 1 ? s_psPackHi : s_psPack);
                s_dev->DrawPrimitiveUP(D3DPT_TRIANGLELIST, 2, q, sizeof(q[0]));
            }
            s_dev->Resolve(D3DRESOLVE_RENDERTARGET0, &r, s_layer[set], &pt, 0, 0, NULL, 0.0f, 0, NULL);
            if (s_pixOn && s_exact && s_rbPix[set] && s_hires == 1)
            {
                s_dev->Resolve(D3DRESOLVE_RENDERTARGET0, &r, s_rbPix[set], &pt, 0, 0, NULL, 0.0f, 0, NULL);
                s_pixSet = set;   // (the fence inserted below covers it)
            }
            if (s_check && s_rb[set])
            {
                s_dev->Resolve(D3DRESOLVE_RENDERTARGET0, &r, s_rb[set], &pt, 0, 0, NULL, 0.0f, 0, NULL);
                s_checkPending = 1;
                s_checkSet = set;
            }
        }
        s_dev->SetTexture(0, s_white);
        s_dev->SetTexture(1, s_white);
        if (s_exact)
        {
            s_dev->SetTexture(2, s_white);
            s_dev->SetTexture(4, s_white);
        }
        if (aux)
        {
            s_dev->SetTexture(3, s_white);
            s_dev->SetTexture(4, s_white);
        }
        if (s_exact && !s_exHiz)
        {
            s_dev->SetRenderState(D3DRS_HIZENABLE, D3DHIZ_AUTOMATIC);
            s_dev->SetRenderState(D3DRS_HIZWRITEENABLE, D3DHIZ_AUTOMATIC);
        }
        s_dev->SetStreamSource(0, NULL, 0, 0);
        s_dev->SetRenderTarget(0, bb);
        s_dev->SetDepthStencilSurface(ds);
        if (bb) bb->Release();
        if (ds) ds->Release();
        tp1 = tb_now(); s_tDraw += tp1 - tp0; tp0 = tp1;
        s_fence[set] = s_dev->InsertFence();
        s_fenceSet[set] = 1;
        xb_gpu2d_set_gpu3d_layer(s_layer[set]);
        s_set ^= 1;
        s_taken++;
        HDS_PROF_END(prof);
    }
    return 1;
}

int xb_gpu3d_sink(void *user, const HdsGxRenderIn *in)
{
    IDirect3DSurface9 *rt = NULL, *depth = NULL;
    D3DLOCKED_RECT lr;
    int n, nopaque, i, set;
    if (s_pending) xb_gpu3d_join(NULL);
    s_pixSet = -1;   // a new frame: no layer read back for it yet
    if (!s_exact || !rec_async() || s_ready <= 0 || xb_gpu2d_surfaces(&rt, &depth) || (in->regs.disp3dcnt & 0x4000))
        return sink_run(user, in, 0);
    {
        // exact mode: the order and the records' start (the helpers build them while the emulation goes on)
        HDS_PROF_BEGIN(prof, HDS_PROF_HOST_GPU3D);
        u64 tp0 = tb_now();
        set = s_set;
        if (s_fenceSet[set]) s_dev->BlockOnFence(s_fence[set]);   // (the GPU is done with the set's records)
        n = hds_gx_render_order(in, s_order, s_tmp, &nopaque);
        for (i = 0; i < n; i++) s_order2[i] = s_order[i];
        if (FAILED(s_rec[set]->LockRect(0, &lr, NULL, 0)))
        {
            HDS_PROF_END(prof);
            return sink_run(user, in, 0);
        }
        if (rec_all(in, s_order2, n, (u32 *)lr.pBits, 1))
        {
            // more span records than the texture holds: this frame in software
            s_rec[set]->UnlockRect(0);
            s_frames++;
            s_now++;
            s_exOverflow++;
            xb_gpu2d_set_gpu3d_layer(NULL);
            HDS_PROF_END(prof);
            return 0;
        }
        s_pending = 1;
        s_pendN = n;
        s_pendIn = in;
        s_pendUser = user;
        s_pendRecs = (u32 *)lr.pBits;
        s_recLocked = 1;
        xb_gpu2d_set_gpu3d_layer(NULL);   // (until the join)
        s_tOrder += tb_now() - tp0;
        HDS_PROF_END(prof);
    }
    return 1;
}

int xb_gpu3d_join(void *user)
{
    (void)user;
    if (!s_pending) return 0;
    s_pending = 0;
    if (!sink_run(s_pendUser, s_pendIn, 1))
    {
        rec_wait();
        if (s_recLocked) s_rec[s_set]->UnlockRect(0);
        s_recLocked = 0;
        xb_gpu2d_set_gpu3d_layer(NULL);
        return 1;   // (records past their range, too many depth copies, no texture: in software)
    }
    return 0;
}

int xb_gpu3d_pixels(void *user, u32 *frame)
{
    D3DLOCKED_RECT lr;
    RECT ur;
    POINT up;
    u64 t0;
    int i, set;
    (void)user;
    if (!s_pixOn || !s_exact) return -1;
    t0 = tb_now();
    s_dev->BlockOnFence(s_dev->InsertFence());   // (timing: the GPU work queued before this frame's draws)
    s_tPixQueue += tb_now() - t0;
    t0 = tb_now();
    xb_gpu3d_join(NULL);   // a frame the exact mode started is drawn now
    s_tPixJoin += tb_now() - t0;
    set = s_pixSet;
    if (set < 0 || !s_rbPix[set])
    {
        s_pixRefused++;
        return -1;
    }
    t0 = tb_now();
    s_dev->BlockOnFence(s_fence[set]);
    if (FAILED(s_rbPix[set]->LockRect(0, &lr, NULL, D3DLOCK_READONLY)))
    {
        s_pixRefused++;
        return -1;
    }
    for (i = 0; i < 256 * 192 * 4; i += 128) __dcbf(i, lr.pBits);   // the GPU wrote behind the caches
    ur.left = 0; ur.top = 0; ur.right = 256; ur.bottom = 192;
    up.x = 0; up.y = 0;
    XGUntileSurface(frame, 256 * 4, &up, lr.pBits, 256, 192, &ur, 4);
    s_rbPix[set]->UnlockRect(0);
    // the layer's texels hold A5 R6 G6 B6 as hds_gpu3d_line's bits 0-22
    for (i = 0; i < 256 * 192; i++) frame[i] &= 0x7FFFFFu;
    s_pixGiven++;
    s_tPix += tb_now() - t0;
    return 0;
}

void xb_gpu3d_set_pixels(int on)
{
    s_pixOn = on ? 1 : 0;
}

void xb_gpu3d_set_hires(int scale) { if (!s_ready) s_hires = scale == 2 ? 2 : 1; }

static int init_failed(void)
{
    HDS_ERROR("[gpu3d] a shader could not be made: software rendering");
    xb_gpu3d_shutdown();
    return -1;
}

int xb_gpu3d_mode(void)
{
    if (s_ready <= 0) return XB_GPU3D_OFF;
    if (s_exact) return s_auxOk ? XB_GPU3D_EXACT : XB_GPU3D_REDUCED;
    return s_hires > 1 ? XB_GPU3D_2X : XB_GPU3D_REDUCED;
}

int xb_gpu3d_init(IDirect3DDevice9 *dev)
{
    u8 *code;
    int i, ok = 1;
    D3DLOCKED_RECT lr;
    s_dev = dev;
    for (i = 0; i <= 1024; i++) s_fsmall[i] = fbits(i);
    if ((code = compile("vs_poly", "vs_3_0")) == NULL) return init_failed();
    dev->CreateVertexShader((const DWORD *)code, &s_vsPoly);
    free(code);
    if ((code = compile("ps_poly", "ps_3_0")) == NULL) return init_failed();
    dev->CreatePixelShader((const DWORD *)code, &s_psPoly);
    free(code);
    if ((code = compile("ps_poly_w", "ps_3_0")) == NULL) return init_failed();
    dev->CreatePixelShader((const DWORD *)code, &s_psPolyW);
    free(code);
    if ((code = compile("ps_poly_eq", "ps_3_0")) != NULL)
    {
        dev->CreatePixelShader((const DWORD *)code, &s_psPolyEq);
        free(code);
    }
    if ((code = compile("ps_poly_w_eq", "ps_3_0")) != NULL)
    {
        dev->CreatePixelShader((const DWORD *)code, &s_psPolyWEq);
        free(code);
    }
    if ((code = compile("vs_main", "vs_3_0")) == NULL) return init_failed();
    dev->CreateVertexShader((const DWORD *)code, &s_vsMain);
    free(code);
    if ((code = compile("ps_pack", "ps_3_0")) == NULL) return init_failed();
    dev->CreatePixelShader((const DWORD *)code, &s_psPack);
    free(code);
    if (s_exact || xb_gpu2d_hires() < 2) s_hires = 1;   // 2x: approximate mode with the 2D path's 512 x 384 targets
    if (s_hires > 1)
    {
        if ((code = compile("ps_pack_hi", "ps_3_0")) != NULL)
        {
            dev->CreatePixelShader((const DWORD *)code, &s_psPackHi);
            free(code);
        }
        if (!s_psPackHi) s_hires = 1;
    }
    dev->CreateVertexDeclaration(s_elemPoly, &s_declPoly);
    dev->CreateVertexDeclaration(s_elemMain, &s_declMain);
    s_eqTex = make_texture(256 * s_hires, 256 * s_hires, D3DFMT_D24S8);
    s_color = make_texture(256 * s_hires, 256 * s_hires, D3DFMT_A8R8G8B8);
    for (i = 0; i < 2; i++)
    {
        s_layer[i] = make_texture(256 * s_hires, 256 * s_hires, D3DFMT_A8R8G8B8);
        s_toon[i] = make_texture(32, 1, D3DFMT_LIN_A8R8G8B8);
        if (!s_layer[i] || !s_toon[i]) ok = 0;
    }
    s_white = make_texture(4, 4, D3DFMT_LIN_A8R8G8B8);
    if (s_pixOn)
        for (i = 0; i < 2; i++)
            if (FAILED(dev->CreateTexture(256, 192, 1, D3DUSAGE_CPU_CACHED_MEMORY, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &s_rbPix[i], NULL)))
                s_rbPix[i] = NULL;
    if (s_check)
    {
        for (i = 0; i < 2; i++)
            if (FAILED(dev->CreateTexture(256 * s_hires, 192 * s_hires, 1, D3DUSAGE_CPU_CACHED_MEMORY, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT,
                                          &s_rb[i], NULL)))
                s_rb[i] = NULL;
        s_untiled = (u32 *)malloc(256 * 192 * 4 * s_hires * s_hires);
    }
    if (s_white && SUCCEEDED(s_white->LockRect(0, &lr, NULL, 0)))
    {
        for (i = 0; i < 4; i++) memset((u8 *)lr.pBits + i * lr.Pitch, 0xFF, 16);
        s_white->UnlockRect(0);
    }
    for (i = 0; i < 2; i++)
        if (FAILED(dev->CreateVertexBuffer(MAX_VTX * sizeof(PolyVtx), D3DUSAGE_WRITEONLY, 0, D3DPOOL_DEFAULT, &s_vb[i], NULL)))
            s_vb[i] = NULL;
    s_batch = (Batch *)malloc(HDS_GX_MAX_POLYS * sizeof(Batch));
    if (!s_vsPoly || !s_psPoly || !s_psPolyW || !s_vsMain || !s_psPack || !s_declPoly || !s_declMain || !s_color || !s_white || !s_vb[0] || !s_vb[1] || !s_batch) ok = 0;
    if (!ok)
    {
        HDS_ERROR("[gpu3d] resources not created: software rendering");
        xb_gpu3d_shutdown();
        return -1;
    }
    if (s_exact && exact_init()) s_exact = s_exactSt = 0;
    s_ready = 1;
    HDS_INFO("[gpu3d] 3D rendering on the GPU (not bit-exact; frames that need pixels are also rendered in software)%s",
             s_hires > 1 ? ", 2x resolution" : "");
    return 0;
}

void xb_gpu3d_shutdown(void)
{
    int i;
    // a started frame is dropped
    rec_wait();
    if (s_recLocked) s_rec[s_set]->UnlockRect(0);
    s_recLocked = s_pending = 0;
    xb_gpu2d_set_gpu3d_layer(NULL);
    if (s_dev)
    {
        // nothing of ours stays bound (the menus go on after a change of resolution)
        s_dev->SetRenderTarget(1, NULL);
        s_dev->SetRenderTarget(2, NULL);
        s_dev->SetStreamSource(0, NULL, 0, 0);
        s_dev->SetVertexShader(NULL);
        s_dev->SetPixelShader(NULL);
        xb_gpu2d_unbind();
        s_dev->BlockUntilIdle();
    }
    memset(s_memo, 0, sizeof(s_memo));   // (it points into the texture cache)
    s_pixSet = -1;
    s_checkPending = 0;
    s_set = 0;
    for (i = 0; i < TEX_SLOTS; i++)
        if (s_tex[i].used && s_tex[i].t && s_tex[i].page < 0) s_tex[i].t->Release();
    memset(s_tex, 0, sizeof(s_tex));
    for (i = 0; i < ATLAS_PAGES; i++)
        if (s_atlas[i].t) s_atlas[i].t->Release();
    memset(s_atlas, 0, sizeof(s_atlas));
    for (i = 0; i < 2; i++)
    {
        if (s_layer[i]) s_layer[i]->Release();
        if (s_toon[i]) s_toon[i]->Release();
        s_layer[i] = s_toon[i] = NULL;
        s_fenceSet[i] = 0;
    }
    if (s_color) s_color->Release();
    if (s_white) s_white->Release();
    for (i = 0; i < 2; i++)
    {
        if (s_rb[i]) s_rb[i]->Release();
        s_rb[i] = NULL;
        if (s_rbPix[i]) s_rbPix[i]->Release();
        s_rbPix[i] = NULL;
    }
    free(s_untiled);
    s_untiled = NULL;
    if (s_vsPoly) s_vsPoly->Release();
    if (s_psPoly) s_psPoly->Release();
    if (s_psPolyW) s_psPolyW->Release();
    if (s_vsMain) s_vsMain->Release();
    if (s_psPack) s_psPack->Release();
    if (s_psPackHi) s_psPackHi->Release();
    s_psPackHi = NULL;
    if (s_declPoly) s_declPoly->Release();
    if (s_declMain) s_declMain->Release();
    s_color = s_white = NULL;
    s_vsPoly = s_vsMain = NULL;
    s_psPoly = s_psPolyW = s_psPack = NULL;
    s_declPoly = s_declMain = NULL;
    for (i = 0; i < 2; i++)
    {
        if (s_vb[i]) s_vb[i]->Release();
        s_vb[i] = NULL;
    }
    free(s_batch);
    s_batch = NULL;
    for (i = 0; i < 2; i++)
    {
        if (s_rec[i]) s_rec[i]->Release();
        s_rec[i] = NULL;
    }
    rec_stop();
    if (s_vsExact) s_vsExact->Release();
    if (s_psExact) s_psExact->Release();
    if (s_psPackX) s_psPackX->Release();
    if (s_psAaMask) s_psAaMask->Release();
    if (s_psExactEq) s_psExactEq->Release();
    if (s_psPolyEq) s_psPolyEq->Release();
    if (s_psPolyWEq) s_psPolyWEq->Release();
    if (s_eqTex) s_eqTex->Release();
    s_psExactEq = s_psPolyEq = s_psPolyWEq = NULL;
    s_eqTex = NULL;
    s_psAaMask = NULL;
    if (s_auxRt) s_auxRt->Release();
    if (s_aux2Rt) s_aux2Rt->Release();
    if (s_auxTex) s_auxTex->Release();
    if (s_aux2Tex) s_aux2Tex->Release();
    if (s_belowTex) s_belowTex->Release();
    if (s_belowAuxTex) s_belowAuxTex->Release();
    for (i = 0; i < 3; i++)
    {
        if (s_snapTex[i]) s_snapTex[i]->Release();
        s_snapTex[i] = NULL;
    }
    s_belowAuxTex = NULL;
    if (s_dstTex) s_dstTex->Release();
    s_dstTex = NULL;
    s_aux2Rt = NULL;
    s_aux2Tex = s_belowTex = NULL;
    for (i = 0; i < 2; i++)
    {
        if (s_fogTab[i]) s_fogTab[i]->Release();
        s_fogTab[i] = NULL;
    }
    s_vsExact = NULL;
    s_psExact = NULL;
    s_psPackX = NULL;
    s_auxRt = NULL;
    s_auxTex = NULL;
    s_auxOk = 0;
    s_ready = 0;
}

void xb_gpu3d_log(void)
{
    if (!s_frames) return;
    HDS_INFO("[gpu3d] %llu frames: %llu on the GPU, %llu in software (rear-plane bitmap), %llu (texture cache full); %.0f polygons, %.1f draw calls, %.1f new textures a frame",
             s_frames, s_taken, s_declined, s_texMiss, s_taken ? (double)s_polys / (double)s_taken : 0.0,
             s_taken ? (double)s_draws / (double)s_taken : 0.0, s_taken ? (double)s_texNew / (double)s_taken : 0.0);
    if (s_taken)
    {
        double k = 1000.0 / 49875000.0 / (double)s_taken;
        HDS_INFO("[gpu3d] CPU ms a frame: fence wait + toon %.3f, order %.3f, vertices / textures %.3f (levels %.3f, textures %.3f), draws + packing %.3f",
                 s_tPrep * k, s_tOrder * k, s_tVerts * k, s_tLevels * k, s_tTex * k, s_tDraw * k);
        if (s_exact)
            HDS_INFO("[gpu3d] exact mode CPU ms a frame: records %.3f (this thread) + wait %.3f, helpers %.3f / %.3f, AA layer pass %.3f",
                     s_tRec0 * k, s_tRecWait * k, s_tRecHelp[0] * k, s_tRecHelp[1] * k, s_tAa * k);
    }
    if (s_pixOn)
        HDS_INFO("[gpu3d] pixels for the emulation: %llu frames given (ms each: earlier GPU work %.3f, join %.3f, this frame's GPU wait + untile %.3f), %llu refused (software)",
                 s_pixGiven, s_pixGiven ? (double)s_tPixQueue * 1000.0 / 49875000.0 / (double)s_pixGiven : 0.0,
                 s_pixGiven ? (double)s_tPixJoin * 1000.0 / 49875000.0 / (double)s_pixGiven : 0.0,
                 s_pixGiven ? (double)s_tPix * 1000.0 / 49875000.0 / (double)s_pixGiven : 0.0, s_pixRefused);
    s_pixGiven = s_pixRefused = s_tPix = s_tPixQueue = s_tPixJoin = 0;
    s_tLevels = s_tTex = 0;
    s_tPrep = s_tOrder = s_tVerts = s_tDraw = 0;
    s_tRec0 = s_tRecWait = s_tRecHelp[0] = s_tRecHelp[1] = s_tAa = 0;
    if (s_exact)
        HDS_INFO("[gpu3d] exact mode: %.0f span records a frame (%.0f KB uploaded), %llu frames over the %d records (software), %llu lines left out",
                 s_taken ? (double)s_exRecs / (double)s_taken : 0.0, s_taken ? (double)s_exRecs * 64.0 / 1024.0 / (double)s_taken : 0.0,
                 s_exOverflow, REC_MAX, s_exBad);
    if (s_exact)
        HDS_INFO("[gpu3d] exact mode: polygons drawn as %s (%.0f band quads a frame), translucent polygons by overlap level in %llu frames",
                 s_exBands ? "bands of lines" : "rectangles", s_taken ? (double)s_exBandQuads / (double)s_taken : 0.0, s_exReordered);
    if (s_exact)
        HDS_INFO("[gpu3d] exact mode: fog on the GPU in %llu frames, anti-aliasing in %llu, %.1f translucent groups a frame (%.0f pixels copied each)", s_exFog,
                 s_exAa, s_taken ? (double)s_exGroups / (double)s_taken : 0.0, s_exGroups ? (double)s_exGroupPx / (double)s_exGroups : 0.0);
    if (s_exact)
        HDS_INFO("[gpu3d] exact mode: top depth copies for the anti-aliasing pass: at most %u needed a frame, %llu frames over %d (software)",
                 s_exSnapMax, s_exSnapOver, SNAP_MAX);
    HDS_INFO("[gpu3d] depth test equal: %.1f batches a frame, %.1f copies of the depth buffer", (double)s_eqBatches / (double)s_frames,
             (double)s_eqCopies / (double)s_frames);
    s_eqBatches = s_eqCopies = 0;
    s_exSnapMax = 0;
    s_exSnapOver = 0;
    if (s_exact)
    {
        int pages = 0;
        for (int pi = 0; pi < ATLAS_PAGES; pi++) pages += s_atlas[pi].t != NULL;
        HDS_INFO("[gpu3d] exact mode atlas: %d pages, %llu textures placed, %llu page wipes", pages, s_atlasTex, s_atlasWipes);
    }
    s_atlasTex = s_atlasWipes = 0;
    s_exBandQuads = 0;
    s_exRecs = s_exOverflow = s_exBad = s_exFog = s_exAa = s_exGroups = s_exGroupPx = s_exReordered = 0;
    HDS_INFO("[gpu3d] decodes of known textures: %.1f a frame with VRAM changed, %.1f in merged slots (no generation); "
             "%.1f a frame kept (pages written, bytes the same)",
             s_taken ? (double)s_texStale / (double)s_taken : 0.0, s_taken ? (double)s_texNoGen / (double)s_taken : 0.0,
             s_taken ? (double)s_texSame / (double)s_taken : 0.0);
    s_texMiss = 0;
    s_frames = s_taken = s_declined = s_polys = s_draws = s_texNew = s_texStale = s_texNoGen = s_texSame = 0;
}

// ---------------------------------------------------------------------------
// gpu3dcheck

void xb_gpu3d_set_check_frames(const char *list)
{
    s_nDumpAt = 0;
    while (list && *list && s_nDumpAt < 16)
    {
        char *end;
        unsigned long v = strtoul(list, &end, 10);
        if (end == list) break;
        s_dumpAt[s_nDumpAt++] = (u32)v;
        list = *end ? end + 1 : end;
    }
}

void xb_gpu3d_set_check(int on, int dumps, const char *dir)
{
    s_check = on;
    s_dumpLeft = dumps;
    _snprintf(s_dumpDir, sizeof(s_dumpDir) - 1, "%s", dir ? dir : "");
}

// A raw 3D pixel as 8-bit RGB (alpha 0: black)
static void raw_rgb(u32 v, u8 *o)
{
    if (!((v >> 18) & 31)) { o[0] = o[1] = o[2] = 0; return; }
    o[0] = (u8)((v & 63) << 2);
    o[1] = (u8)(((v >> 6) & 63) << 2);
    o[2] = (u8)(((v >> 12) & 63) << 2);
}

static void dump_pair(const u32 *gpu, const u32 *soft, u64 frame)
{
    u8 *rgb = (u8 *)malloc(256 * 192 * 3);
    char path[128];
    int i;
    if (!rgb) return;
    for (i = 0; i < 256 * 192; i++) raw_rgb(gpu[i], rgb + i * 3);
    _snprintf(path, sizeof(path) - 1, "%sgpu3d_%06u_gpu.png", s_dumpDir, (u32)frame);
    path[sizeof(path) - 1] = 0;
    hds_png_write_rgb(path, rgb, 256, 192);
    for (i = 0; i < 256 * 192; i++) raw_rgb(soft[i], rgb + i * 3);
    _snprintf(path, sizeof(path) - 1, "%sgpu3d_%06u_soft.png", s_dumpDir, (u32)frame);
    path[sizeof(path) - 1] = 0;
    hds_png_write_rgb(path, rgb, 256, 192);
    free(rgb);
    HDS_INFO("[gpu3dcheck] frame %u written (%sgpu3d_%06u_gpu.png / _soft.png)", (u32)frame, s_dumpDir, (u32)frame);
}

void xb_gpu3d_check(HdsDs *ds, u64 frame)
{
    D3DLOCKED_RECT lr;
    RECT ur;
    POINT up;
    const u32 *soft;
    int gpu = 0, i, w = 256 * s_hires, h = 192 * s_hires;
    u32 exact = 0, close = 0, diff = 0, trans = 0;
    xb_gpu3d_join(NULL);
    if (!s_checkPending || !s_untiled) return;
    s_checkPending = 0;
    soft = hds_ds_gpu3d_frame(ds, &gpu);
    if (!soft || !gpu) return;
    s_dev->BlockUntilIdle();
    if (xb_gpu_hung()) return;   // (the wait gave up: the texture is an older frame's)
    if (FAILED(s_rb[s_checkSet]->LockRect(0, &lr, NULL, D3DLOCK_READONLY))) return;
    for (i = 0; i < w * h * 4; i += 128) __dcbf(i, lr.pBits);   // the GPU wrote behind the caches
    ur.left = 0; ur.top = 0; ur.right = w; ur.bottom = h;
    up.x = 0; up.y = 0;
    XGUntileSurface(s_untiled, w * 4, &up, lr.pBits, w, h, &ur, 4);
    s_rb[s_checkSet]->UnlockRect(0);
    if (s_hires > 1)   // 2x: every other pixel of every other line against the software render (in place)
        for (i = 0; i < 256 * 192; i++) s_untiled[i] = s_untiled[(i >> 8) * 2 * w + (i & 255) * 2];
    for (i = 0; i < 256 * 192; i++)
    {
        u32 a = s_untiled[i] & 0xFFFFFF, b = soft[i] & 0x7FFFFF;
        int k, worst = 0;
        if (!((a >> 18) & 31) && !((b >> 18) & 31) && (a & 0x3FFFF) != (b & 0x3FFFF))
        {
            // both transparent, colours differ: only display capture sees it (strict count)
            static int tlogged;
            if (tlogged < 20)
            {
                HDS_INFO("[gpu3dcheck] frame %u pixel (%d,%d) transparent: gpu rgb %05x soft rgb %05x", (u32)frame, i & 255, i >> 8,
                         a & 0x3FFFF, b & 0x3FFFF);
                tlogged++;
            }
            trans++;
        }
        if (!((a >> 18) & 31)) a = 0;   // transparent: the colour does not matter
        if (!((b >> 18) & 31)) b = 0;
        if (a == b) { exact++; continue; }
        for (k = 0; k < 4; k++)
        {
            int sh = k * 6, m = k == 3 ? 31 : 63, d = (int)((a >> sh) & m) - (int)((b >> sh) & m);
            if (d < 0) d = -d;
            if (d > worst) worst = d;
        }
        if (worst <= 2 && ((a >> 18) & 31) && ((b >> 18) & 31)) close++;
        else diff++;
    }
    s_ckFrames++;
    s_ckExact += exact;
    s_ckClose += close;
    s_ckDiff += diff;
    s_ckTrans += trans;
    if (trans) s_ckTransFrames++;
    if (diff > s_ckWorst) { s_ckWorst = diff; s_ckWorstFrame = frame; }
    if (diff > 256 * 192 / 4)
    {
        // most of the layer wrong (a garbage layer, not rounding): every such frame
        static int bigLogged;
        if (bigLogged < 300)
        {
            HDS_INFO("[gpu3dcheck] frame %u: %u of %u pixels differ (layer set %d)", (u32)frame, diff, 256 * 192, s_checkSet);
            bigLogged++;
        }
    }
    {
        // a few differing pixels (rare races): where, and both values (A5 R6 G6 B6 as the layers hold them)
        static int logged;
        int n = 0;
        if (diff && diff <= 16 && logged < 60)
            for (i = 0; i < 256 * 192 && n < 4; i++)
            {
                u32 a = s_untiled[i] & 0xFFFFFF, b = soft[i] & 0x7FFFFF;
                if (!((a >> 18) & 31)) a = 0;
                if (!((b >> 18) & 31)) b = 0;
                if (a == b) continue;
                HDS_INFO("[gpu3dcheck] frame %u pixel (%d,%d): gpu %06x soft %06x (%u differ)", (u32)frame, i & 255, i >> 8, a, b, diff);
                n++;
                logged++;
            }
    }
    if (s_dumpLeft > 0 && diff > 256 * 192 / 100)
    {
        s_dumpLeft--;
        dump_pair(s_untiled, soft, frame);
    }
    else
        for (i = 0; i < s_nDumpAt; i++)
            if (s_dumpAt[i] == (u32)frame)
            {
                HDS_INFO("[gpu3dcheck] frame %u: %u exact, %u close, %u differ", (u32)frame, exact, close, diff);
                dump_pair(s_untiled, soft, frame);
            }
    if (s_ckFrames % 60 == 0)
    {
        double px = (double)s_ckFrames * 256.0 * 192.0;
        HDS_INFO("[gpu3dcheck] %u frames: %.2f %% of pixels exact, %.2f %% close (2 steps), %.2f %% differ; worst frame %u (%u pixels)",
                 (u32)s_ckFrames, s_ckExact * 100.0 / px, s_ckClose * 100.0 / px, s_ckDiff * 100.0 / px,
                 (u32)s_ckWorstFrame, (u32)s_ckWorst);
        HDS_INFO("[gpu3dcheck] %u frames: transparent pixels with another colour %llu (in %u frames)", (u32)s_ckFrames,
                 (unsigned long long)s_ckTrans, (u32)s_ckTransFrames);
    }
}
