// HarissaDS - 2D engines on a GPU: the per-pixel kernel, one source for the
// Xbox 360 pixel shaders (platform/xbox360/xb_gpu2d.cpp, through the generated
// xb_gpu2d_kernel.h) and the host's C++ twin (core/ds/hds_g2d_twin.cpp), so
// the shader math checked on the PC is the console's, line for line.
//
// Written in the subset both languages share: float scalars, float4 with
// .x .y .z .w, functions with value parameters, if / ?:, no arrays, no
// vector arithmetic, f-suffixed literals. The including side defines:
//   FLOOR(x)          floor
//   BRANCH            [branch] (HLSL) or nothing
//   TEXD(u, v)        data texture fetch (point, no filtering), float4 of channels / 255
//   TEXL(u, v)        line table fetch (float4, exact)
//   TEXO(u, v)        OBJ layer fetch (float4 of channels / 255)
//   TEXB(u, v)        BG layers fetch: the four BG passes' results side by side
//                     in a 1024 x 256 texture (BG b at x = 256 b), channels / 255
//   TEX3(u, v)        engine A's 3D layer: 256 x 256 texels of 4 bytes (lines 0-191),
//                     each a raw 3D pixel as a data texture texel, channels / 255
//
// Passes per engine: OBJ quads (g2d_obj) and the four BG layers (g2d_bg) into
// 8-bit targets, then g2d_compose (one big shader is "too complex" for the
// Xenos microcode compiler).
//
// Exactness: every value is an integer below 2^24 (or a texel coordinate of
// the form (i + 0.5) / 2^k), so fp32 adds, multiplies and floors are exact;
// divisions are multiplications by powers of two or by reciprocals that only
// floor values well away from integers. 8-bit channels come back as round(c * 255).
// The DS's integer formulas are those of hds_gpu2d.cpp (blend, brightness,
// 3D blend, master brightness), the texel addressing that of
// hds_gpu2d_bg.cpp / hds_gpu2d_obj.cpp; the per-line set-up is on the CPU
// (hds_g2d_build.cpp).
//
// Line table (one engine: 28 texels a line from its column base lc; integers
// as floats, "raw": other floats):
//   0  mode (0 display off: white, 1 forced blank: white + master, 2 graphics), master mode (0/1 up/2 down), master factor, plain (no effect can apply)
//   1  effect, EVA, EVB, EVY (clamped to 16)
//   2  first target bits, second target bits, BG view texel, BG view bytes
//   3  window 0: mode (0 never, 1 [x1, x2), 2 x >= x1 or x < x2), x1, x2, its layer/effect mask
//   4  window 1: the same
//   5  OBJ window on, its mask, outside mask, palette texel
//   6  3D lines texel, 0, 0, 0
//   7  raw: 1 / BG view bytes
//   8 + 5 b  BG b: kind, priority, mosaic width, ext. palette slot allocated
//            kinds: 0 off, 1 text, 2 affine, 3 extended tiles, 4 256-colour bitmap, 5 direct bitmap, 6 large bitmap, 7 3D
//   9 + 5 b  text: row base, map width, x scroll, char base | affine kinds: ref. x >> 8, x & 255, y >> 8, y & 255 | 3D: x scroll, line present
//   10 + 5 b text: tile row, 256 colours, ext. palette, slot texel | affine kinds: PA, PC, size (width), wrap
//   11 + 5 b tiles: map base, char base, ext. palette, slot texel | bitmaps: base, height
//   12 + 5 b raw: 1 / mosaic width, 1 / map width (or size, width), 1 / height

// ---- data texture (1024 x 512 texels of 4 bytes) ----

float4 kd_texel(float t)
{
    float row = FLOOR(t * (1.0f / 1024.0f));
    float col = t - row * 1024.0f;
    float4 v = TEXD((col + 0.5f) * (1.0f / 1024.0f), (row + 0.5f) * (1.0f / 512.0f));
    return float4(FLOOR(v.x * 255.0f + 0.5f), FLOOR(v.y * 255.0f + 0.5f), FLOOR(v.z * 255.0f + 0.5f), FLOOR(v.w * 255.0f + 0.5f));
}

// byte k (0-3) of a texel: byte 0 in B (.z), 1 in G (.y), 2 in R (.x), 3 in A (.w)
float kd_pick(float4 t, float k)
{
    return k < 0.5f ? t.z : (k < 1.5f ? t.y : (k < 2.5f ? t.x : t.w));
}

float kd_byte(float baseT, float a)
{
    float t = FLOOR(a * 0.25f);
    return kd_pick(kd_texel(baseT + t), a - t * 4.0f);
}

// 16-bit value at an even address
float kd_half(float baseT, float a)
{
    float t = FLOOR(a * 0.25f);
    float4 v = kd_texel(baseT + t);
    return (a - t * 4.0f) < 1.0f ? v.z + v.y * 256.0f : v.x + v.w * 256.0f;
}

// a mod m for an integer a (any sign) and a power of two m (rm = 1 / m):
// floor((a + 0.5) / m) = floor(a / m), with half a unit of margin (rm may come
// interpolated, a little off)
float k_mod(float a, float m, float rm)
{
    return a - FLOOR((a + 0.5f) * rm) * m;
}

// bit k of v, k a constant power-of-two reciprocal (0.5 = bit 1 ...): floor(v * rk) mod 2
float k_bit(float v, float rk)
{
    float q = FLOOR(v * rk);
    return q - FLOOR(q * 0.5f) * 2.0f;
}

// bit l of v for a layer number l = 0-5
float k_bitl(float v, float l)
{
    float rk = l < 0.5f ? 1.0f : (l < 1.5f ? 0.5f : (l < 2.5f ? 0.25f : (l < 3.5f ? 0.125f : (l < 4.5f ? 0.0625f : 0.03125f))));
    return k_bit(v, rk);
}

// BGR555 -> 6-bit channels (c6 = c5 * 2), w = 1 (opaque)
float4 k_c555(float c)
{
    float r = k_mod(c, 32.0f, 1.0f / 32.0f);
    float g = k_mod(FLOOR(c * (1.0f / 32.0f)), 32.0f, 1.0f / 32.0f);
    float b = k_mod(FLOOR(c * (1.0f / 1024.0f)), 32.0f, 1.0f / 32.0f);
    return float4(r * 2.0f, g * 2.0f, b * 2.0f, 1.0f);
}

float4 k_pal(float palT, float i)
{
    return k_c555(kd_half(palT, i * 2.0f));
}

// ---- line table (64 x 256 float texels) ----

float4 kl(float col, float y)
{
    return TEXL((col + 0.5f) * (1.0f / 64.0f), (y + 0.5f) * (1.0f / 256.0f));
}

float4 kl_raw(float col, float y)
{
    return TEXL((col + 0.5f) * (1.0f / 64.0f), (y + 0.5f) * (1.0f / 256.0f));
}

// ---- BG layers: float4(r, g, b, w), w 0 transparent, 1 opaque, 2 + alpha for 3D ----

float4 k_transparent()
{
    return float4(0.0f, 0.0f, 0.0f, 0.0f);
}

// a 256-colour index from a tile BG: transparent, ext. palette or standard palette
float4 k_idx256(float idx, float pb, float extPal, float avail, float slotT, float palT)
{
    float4 c = k_transparent();
    if (idx > 0.5f)
    {
        if (extPal > 0.5f)
            c = avail > 0.5f ? k_c555(kd_half(slotT, (pb * 256.0f + idx) * 2.0f)) : float4(0.0f, 0.0f, 0.0f, 1.0f);
        else
            c = k_pal(palT, idx);
    }
    return c;
}

float4 k_bg_text(float4 H, float4 K1, float4 K2, float4 R, float xm, float bgT, float bgSize, float rbg, float palT)
{
    float sx = k_mod(xm + K1.z, K1.y, R.y);
    float map = K1.x + FLOOR(sx * (1.0f / 256.0f)) * 2048.0f + k_mod(FLOOR(sx * 0.125f), 32.0f, 1.0f / 32.0f) * 2.0f;
    float entry = kd_half(bgT, k_mod(map, bgSize, rbg));
    float tile = k_mod(entry, 1024.0f, 1.0f / 1024.0f);
    float hf = k_bit(entry, 1.0f / 1024.0f);
    float vf = k_bit(entry, 1.0f / 2048.0f);
    float pb = FLOOR(entry * (1.0f / 4096.0f));
    float py = vf > 0.5f ? 7.0f - K2.x : K2.x;
    float col = k_mod(sx, 8.0f, 0.125f);
    float4 c = k_transparent();
    if (hf > 0.5f) col = 7.0f - col;
    BRANCH if (K2.y > 0.5f)
    {
        float idx = kd_byte(bgT, k_mod(K1.w + tile * 64.0f + py * 8.0f + col, bgSize, rbg));
        c = k_idx256(idx, pb, K2.z, H.w, K2.w, palT);
    }
    else
    {
        float v = kd_byte(bgT, k_mod(K1.w + tile * 32.0f + py * 4.0f + FLOOR(col * 0.5f), bgSize, rbg));
        float hi = FLOOR(v * 0.0625f);
        float nib = k_mod(col, 2.0f, 0.5f) > 0.5f ? hi : v - hi * 16.0f;
        if (nib > 0.5f) c = k_pal(palT, pb * 16.0f + nib);
    }
    return c;
}

float4 k_bg_affine(float4 H, float4 K1, float4 K2, float4 K3, float4 R, float xm, float bgT, float bgSize, float rbg, float palT)
{
    float px = K1.x + FLOOR((K1.y + K2.x * xm) * (1.0f / 256.0f));
    float py = K1.z + FLOOR((K1.w + K2.y * xm) * (1.0f / 256.0f));
    float size = K2.z;
    float4 c = k_transparent();
    float outside = (px < 0.0f || py < 0.0f || px >= size || py >= size) ? 1.0f : 0.0f;
    BRANCH if (K2.w > 0.5f || outside < 0.5f)
    {
        float tx, ty, cx, cy;
        px = k_mod(px, size, R.y);
        py = k_mod(py, size, R.y);
        tx = FLOOR(px * 0.125f);
        ty = FLOOR(py * 0.125f);
        cx = px - tx * 8.0f;
        cy = py - ty * 8.0f;
        BRANCH if (H.x < 2.5f)
        {
            // 8-bit map entries, 256-colour tiles, standard palette
            float tile = kd_byte(bgT, k_mod(K3.x + ty * (size * 0.125f) + tx, bgSize, rbg));
            float idx = kd_byte(bgT, k_mod(K3.y + tile * 64.0f + cy * 8.0f + cx, bgSize, rbg));
            if (idx > 0.5f) c = k_pal(palT, idx);
        }
        else
        {
            // extended: 16-bit map entries (flips, palette number)
            float entry = kd_half(bgT, k_mod(K3.x + (ty * (size * 0.125f) + tx) * 2.0f, bgSize, rbg));
            float tile = k_mod(entry, 1024.0f, 1.0f / 1024.0f);
            float pb = FLOOR(entry * (1.0f / 4096.0f));
            float idx;
            if (k_bit(entry, 1.0f / 2048.0f) > 0.5f) cy = 7.0f - cy;
            if (k_bit(entry, 1.0f / 1024.0f) > 0.5f) cx = 7.0f - cx;
            idx = kd_byte(bgT, k_mod(K3.y + tile * 64.0f + cy * 8.0f + cx, bgSize, rbg));
            c = k_idx256(idx, pb, K3.z, H.w, K3.w, palT);
        }
    }
    return c;
}

float4 k_bg_bitmap(float4 H, float4 K1, float4 K2, float4 K3, float4 R, float xm, float bgT, float bgSize, float rbg, float palT)
{
    float px = K1.x + FLOOR((K1.y + K2.x * xm) * (1.0f / 256.0f));
    float py = K1.z + FLOOR((K1.w + K2.y * xm) * (1.0f / 256.0f));
    float width = K2.z, height = K3.y;
    float4 c = k_transparent();
    float outside = (px < 0.0f || py < 0.0f || px >= width || py >= height) ? 1.0f : 0.0f;
    BRANCH if (K2.w > 0.5f || outside < 0.5f)
    {
        px = k_mod(px, width, R.y);
        py = k_mod(py, height, R.z);
        BRANCH if (H.x > 4.5f && H.x < 5.5f)
        {
            float v = kd_half(bgT, k_mod(K3.x + (py * width + px) * 2.0f, bgSize, rbg));
            if (v >= 32768.0f) c = k_c555(v);
        }
        else
        {
            float idx = kd_byte(bgT, k_mod(K3.x + py * width + px, bgSize, rbg));
            if (idx > 0.5f) c = k_pal(palT, idx);
        }
    }
    return c;
}

float4 k_bg_3d(float4 K1, float x, float y, float d3dT)
{
    float sx = k_mod(x + K1.x, 512.0f, 1.0f / 512.0f);
    float4 c = k_transparent();
    BRANCH if (sx < 256.0f && K1.y > 0.5f)
    {
        // a raw 3D pixel: bits 0-5 R, 6-11 G, 12-17 B, 18-22 alpha
        float4 v = TEX3((sx + 0.5f) * (1.0f / 256.0f), (y + 0.5f) * (1.0f / 256.0f));
        float4 t = float4(FLOOR(v.x * 255.0f + 0.5f), FLOOR(v.y * 255.0f + 0.5f), FLOOR(v.z * 255.0f + 0.5f), FLOOR(v.w * 255.0f + 0.5f));
        float r = k_mod(t.z, 64.0f, 1.0f / 64.0f);
        float g = FLOOR(t.z * (1.0f / 64.0f)) + k_mod(t.y, 16.0f, 1.0f / 16.0f) * 4.0f;
        float b = FLOOR(t.y * (1.0f / 16.0f)) + k_mod(t.x, 4.0f, 0.25f) * 16.0f;
        float a = k_mod(FLOOR(t.x * 0.25f), 32.0f, 1.0f / 32.0f);
        if (a > 0.5f) c = float4(r, g, b, 2.0f + a);
    }
    return c;
}

// BG bi's pixel at x of line y (lc: the engine's line table column)
float4 k_bg(float lc, float y, float bi, float x, float bgT, float bgSize, float rbg, float palT, float d3dT)
{
    float base = lc + 8.0f + bi * 5.0f;
    float4 H = kl(base, y);
    float4 c = k_transparent();
    BRANCH if (H.x > 0.5f)
    {
        float4 K1 = kl(base + 1.0f, y);
        float4 R = kl_raw(base + 4.0f, y);
        // horizontal mosaic: each block shows its left-most pixel
        float xm = FLOOR((x + 0.5f) * R.x) * H.z;
        BRANCH if (H.x > 6.5f)
            c = k_bg_3d(K1, x, y, d3dT);
        else
        {
            float4 K2 = kl(base + 2.0f, y);
            BRANCH if (H.x < 1.5f)
                c = k_bg_text(H, K1, K2, R, xm, bgT, bgSize, rbg, palT);
            else
            {
                float4 K3 = kl(base + 3.0f, y);
                BRANCH if (H.x < 3.5f)
                    c = k_bg_affine(H, K1, K2, K3, R, xm, bgT, bgSize, rbg, palT);
                else
                    c = k_bg_bitmap(H, K1, K2, K3, R, xm, bgT, bgSize, rbg, palT);
            }
        }
    }
    return c;
}

// ---- colour effects (hds2d_blend, _brighten, _darken, _blend3d, _master) ----

float k_blend1(float a, float b, float eva, float evb)
{
    float v = FLOOR((a * eva + b * evb + 8.0f) * 0.0625f);
    return v > 63.0f ? 63.0f : v;
}

float4 k_blend(float4 a, float4 b, float eva, float evb)
{
    return float4(k_blend1(a.x, b.x, eva, evb), k_blend1(a.y, b.y, eva, evb), k_blend1(a.z, b.z, eva, evb), 1.0f);
}

float4 k_bright(float4 a, float evy)
{
    return float4(a.x + FLOOR(((63.0f - a.x) * evy + 8.0f) * 0.0625f), a.y + FLOOR(((63.0f - a.y) * evy + 8.0f) * 0.0625f),
                  a.z + FLOOR(((63.0f - a.z) * evy + 8.0f) * 0.0625f), 1.0f);
}

float4 k_dark(float4 a, float evy)
{
    return float4(a.x - FLOOR((a.x * evy + 7.0f) * 0.0625f), a.y - FLOOR((a.y * evy + 7.0f) * 0.0625f),
                  a.z - FLOOR((a.z * evy + 7.0f) * 0.0625f), 1.0f);
}

float4 k_blend3d(float4 a, float alpha, float4 b)
{
    float wa = alpha + 1.0f, wb = 31.0f - alpha;
    return float4(FLOOR((a.x * wa + b.x * wb) * 0.03125f), FLOOR((a.y * wa + b.y * wb) * 0.03125f),
                  FLOOR((a.z * wa + b.z * wb) * 0.03125f), 1.0f);
}

float k_master1(float v, float mode, float f)
{
    return mode < 1.5f ? v + FLOOR((63.0f - v) * f * 0.0625f) : v - FLOOR(v * f * 0.0625f);
}

float k_inside(float4 W, float x)
{
    float r = 0.0f;
    if (W.x > 0.5f && W.x < 1.5f) r = (x >= W.y && x < W.z) ? 1.0f : 0.0f;
    if (W.x > 1.5f) r = (x >= W.y || x < W.z) ? 1.0f : 0.0f;
    return r;
}

// 6-bit channel -> its 8-bit display value / 255 (c << 2 | c >> 4, as the software output's)
float k_out8(float c)
{
    return (c * 4.0f + FLOOR(c * 0.0625f)) * (1.0f / 255.0f);
}

// ---- the BG passes: BG bi's layer of one engine (px, py: the interpolated
// pixel position, k + 0.5 or k whichever the convention; lc: the engine's
// line table column). Returns r, g, b, and w + 64 * the BG's priority (w as
// k_bg; 0 when transparent), bytes for an 8-bit target.

float4 g2d_bg(float px, float py, float lc, float bi)
{
    float x = FLOOR(px + 0.25f), y = FLOOR(py + 0.25f);
    float4 P2 = kl(lc + 2.0f, y);
    float4 P5 = kl(lc + 5.0f, y);
    float4 P6 = kl(lc + 6.0f, y);
    float4 P7 = kl_raw(lc + 7.0f, y);
    float4 c = k_bg(lc, y, bi, x, P2.z, P2.w, P7.x, P5.w, P6.x);
    if (c.w > 0.5f) c.w = c.w + kl(lc + 8.0f + bi * 5.0f, y).y * 64.0f;
    return c;
}

// a pass's pixel (bytes back from the 8-bit target)
float4 k_layer(float4 t)
{
    return float4(FLOOR(t.x * 255.0f + 0.5f), FLOOR(t.y * 255.0f + 0.5f), FLOOR(t.z * 255.0f + 0.5f), FLOOR(t.w * 255.0f + 0.5f));
}

// a BG layer's pass pixel: its priority, and r, g, b, w without it
float k_prio(float4 t)
{
    return FLOOR(t.w * (1.0f / 64.0f));
}

float4 k_bglayer(float4 t)
{
    return float4(t.x, t.y, t.z, t.w - FLOOR(t.w * (1.0f / 64.0f)) * 64.0f);
}

// BG0's layer in g2d_compose. High-resolution compositing (K_HIRES: the Xbox player's 2x 3D, compose pass at
// 512 x 384, the 3D layer 512 x 512 with TEX3 moved to the sub-pixel by the including side): when BG0 shows the
// 3D layer, its pixel comes from that layer itself instead of the BG pass (which is at the DS's resolution).
#ifdef K_HIRES
float4 k_bg0_layer(float ub, float v, float lc, float x, float y)
{
    float4 c = k_layer(TEXB(ub, v));
    BRANCH if (kl(lc + 8.0f, y).x > 6.5f) c = g2d_bg(x, y, lc, 0.0f);
    return c;
}
#define K_BG0_LAYER(ub, v, lc, x, y) k_bg0_layer(ub, v, lc, x, y)
#else
#define K_BG0_LAYER(ub, v, lc, x, y) k_layer(TEXB(ub, v))
#endif

// ---- the compose pass: windows, layer order, colour effects, master
// brightness (compose_pixels, put_line). Reads the BG layers (TEXB), the
// OBJ layer (TEXO). Returns the 8-bit display colour / 255.

float4 g2d_compose(float px, float py, float lc)
{
    float x = FLOOR(px + 0.25f), y = FLOOR(py + 0.25f);
    float u = (x + 0.5f) * (1.0f / 256.0f), v = (y + 0.5f) * (1.0f / 256.0f), ub = (x + 0.5f) * (1.0f / 1024.0f);
    float4 P0 = kl(lc, y);
    float4 c = float4(63.0f, 63.0f, 63.0f, 1.0f);
    BRANCH if (P0.x > 1.5f)
    {
        float4 P1 = kl(lc + 1.0f, y);
        float4 P2 = kl(lc + 2.0f, y);
        float4 P5 = kl(lc + 5.0f, y);
        // the OBJ layer: 16-bit colour (bit 15 = opaque) in R.G, priority | semi << 2 | bitmap << 3 | alpha << 4 in B, window in A
        float4 o = k_layer(TEXO(u, v));
        float ov = o.x * 256.0f + o.y, oa = o.z;
        float m = P5.z;
        float k1 = 100.0f, k2 = 100.0f, l1 = 5.0f, l2 = 5.0f, key;
        float4 c1, c2, bc;
        float4 W0 = kl(lc + 3.0f, y), W1 = kl(lc + 4.0f, y);
        // windows: OBJ window, then window 1, then window 0 (each over the previous)
        if (P5.x > 0.5f && o.w > 127.5f) m = P5.y;
        if (k_inside(W1, x) > 0.5f) m = W1.w;
        if (k_inside(W0, x) > 0.5f) m = W0.w;
        // the two front-most opaque layers: key priority * 4 + BG number; the OBJ in front of its priority's BGs; backdrop last
        c1 = k_pal(P5.w, 0.0f);
        c2 = c1;
        bc = K_BG0_LAYER(ub, v, lc, x, y);
        key = k_prio(bc) * 4.0f;
        bc = k_bglayer(bc);
        if (bc.w > 0.5f && k_bit(m, 1.0f) > 0.5f)
        {
            if (key < k1) { k2 = k1; c2 = c1; l2 = l1; k1 = key; c1 = bc; l1 = 0.0f; }
            else if (key < k2) { k2 = key; c2 = bc; l2 = 0.0f; }
        }
        bc = k_layer(TEXB(ub + 0.25f, v));
        key = k_prio(bc) * 4.0f + 1.0f;
        bc = k_bglayer(bc);
        if (bc.w > 0.5f && k_bit(m, 0.5f) > 0.5f)
        {
            if (key < k1) { k2 = k1; c2 = c1; l2 = l1; k1 = key; c1 = bc; l1 = 1.0f; }
            else if (key < k2) { k2 = key; c2 = bc; l2 = 1.0f; }
        }
        bc = k_layer(TEXB(ub + 0.5f, v));
        key = k_prio(bc) * 4.0f + 2.0f;
        bc = k_bglayer(bc);
        if (bc.w > 0.5f && k_bit(m, 0.25f) > 0.5f)
        {
            if (key < k1) { k2 = k1; c2 = c1; l2 = l1; k1 = key; c1 = bc; l1 = 2.0f; }
            else if (key < k2) { k2 = key; c2 = bc; l2 = 2.0f; }
        }
        bc = k_layer(TEXB(ub + 0.75f, v));
        key = k_prio(bc) * 4.0f + 3.0f;
        bc = k_bglayer(bc);
        if (bc.w > 0.5f && k_bit(m, 0.125f) > 0.5f)
        {
            if (key < k1) { k2 = k1; c2 = c1; l2 = l1; k1 = key; c1 = bc; l1 = 3.0f; }
            else if (key < k2) { k2 = key; c2 = bc; l2 = 3.0f; }
        }
        if (ov >= 32768.0f && k_bit(m, 0.0625f) > 0.5f)
        {
            bc = k_c555(ov);
            key = k_mod(oa, 4.0f, 0.25f) * 4.0f - 0.5f;
            if (key < k1) { k2 = k1; c2 = c1; l2 = l1; k1 = key; c1 = bc; l1 = 4.0f; }
            else if (key < k2) { k2 = key; c2 = bc; l2 = 4.0f; }
        }
        c = float4(c1.x, c1.y, c1.z, 1.0f);
        BRANCH if (P0.w < 0.5f)
        {
            // colour special effects (compose_pixels)
            float st = k_bitl(P2.y, l2);
            float semi = k_bit(oa, 0.25f), bmp = k_bit(oa, 0.125f);
            if (l1 > 3.5f && l1 < 4.5f && (semi > 0.5f || bmp > 0.5f) && st > 0.5f)
            {
                if (bmp > 0.5f)
                {
                    float a = FLOOR(oa * 0.0625f) + 1.0f;
                    c = k_blend(c1, c2, a, 16.0f - a);
                }
                else
                    c = k_blend(c1, c2, P1.y, P1.z);
            }
            else if (l1 < 0.5f && c1.w > 1.5f && st > 0.5f)
                c = k_blend3d(c1, c1.w - 2.0f, c2);
            else if (k_bit(m, 0.03125f) > 0.5f && k_bitl(P2.x, l1) > 0.5f)
            {
                if (P1.x > 0.5f && P1.x < 1.5f)
                {
                    if (st > 0.5f) c = k_blend(c1, c2, P1.y, P1.z);
                }
                else if (P1.x > 1.5f && P1.x < 2.5f)
                    c = k_bright(c1, P1.w);
                else if (P1.x > 2.5f)
                    c = k_dark(c1, P1.w);
            }
        }
    }
    // master brightness: graphics and forced blank, not display off
    if (P0.x > 0.5f && P0.y > 0.5f)
        c = float4(k_master1(c.x, P0.y, P0.z), k_master1(c.y, P0.y, P0.z), k_master1(c.z, P0.y, P0.z), 1.0f);
    return float4(k_out8(c.x), k_out8(c.y), k_out8(c.z), 1.0f);
}

// ---- the OBJ pass: one OBJ's pixel (attributes as hds_g2d.h's quads,
// interpolated: rounded here). Returns the OBJ layer bytes
// (colour high, colour low, attribute byte) and w = 1, or w = 0 when the
// texel is transparent (discarded).

float k_round(float v)
{
    return FLOOR(v + 0.5f);
}

float4 g2d_obj(float px, float py, float4 a0, float4 a1, float4 a2, float4 a3, float4 a4, float4 a5)
{
    float x = FLOOR(px + 0.25f), y = FLOOR(py + 0.25f);
    float ox = k_round(a0.x), oy = k_round(a0.y), w = k_round(a0.z), h = k_round(a0.w);
    float bw = k_round(a1.x), bh = k_round(a1.y), mode = k_round(a1.z), flags = k_round(a1.w);
    float base = k_round(a3.x), stride = k_round(a3.y), vmod = k_round(a3.z), pal = k_round(a3.w);
    float objT = k_round(a4.x), palT = k_round(a4.y), extT = k_round(a4.z), attr = k_round(a4.w);
    float rv = a5.x;
    float ix = x - ox, iy = k_mod(y - oy, 256.0f, 1.0f / 256.0f);
    float tx = ix, ty = iy, alive = 1.0f, v = 0.0f;
    float4 r = float4(0.0f, 0.0f, 0.0f, 0.0f);
    BRANCH if (k_bit(flags, 1.0f) > 0.5f)
    {
        float pa = k_round(a2.x), pb = k_round(a2.y), pc = k_round(a2.z), pd = k_round(a2.w);
        float dx = ix - bw * 0.5f, dy = iy - bh * 0.5f;
        tx = FLOOR((pa * dx + pb * dy) * (1.0f / 256.0f)) + w * 0.5f;
        ty = FLOOR((pc * dx + pd * dy) * (1.0f / 256.0f)) + h * 0.5f;
        if (tx < 0.0f || ty < 0.0f || tx >= w || ty >= h) alive = 0.0f;
    }
    else
    {
        if (k_bit(flags, 0.5f) > 0.5f) tx = w - 1.0f - ix;
        if (k_bit(flags, 0.25f) > 0.5f) ty = h - 1.0f - iy;
    }
    BRANCH if (alive > 0.5f)
    {
        float row = base + FLOOR(ty * 0.125f) * stride;
        float cy = ty - FLOOR(ty * 0.125f) * 8.0f;
        BRANCH if (mode > 2.5f)
        {
            // bitmap OBJ: direct colours, bit 15 opaque
            v = kd_half(objT, k_mod(base + ty * stride + tx * 2.0f, vmod, rv));
            alive = v >= 32768.0f ? 1.0f : 0.0f;
        }
        else
        {
            BRANCH if (k_bit(flags, 0.125f) > 0.5f)
            {
                float idx = kd_byte(objT, k_mod(row + cy * 8.0f + FLOOR(tx * 0.125f) * 64.0f + k_mod(tx, 8.0f, 0.125f), vmod, rv));
                alive = idx > 0.5f ? 1.0f : 0.0f;
                if (k_bit(flags, 0.0625f) > 0.5f)
                    v = k_bit(flags, 0.03125f) > 0.5f ? kd_half(extT, (pal * 256.0f + idx) * 2.0f) : 0.0f;
                else
                    v = kd_half(palT, (256.0f + idx) * 2.0f);
            }
            else
            {
                float b = kd_byte(objT, k_mod(row + cy * 4.0f + FLOOR(tx * 0.125f) * 32.0f + FLOOR(k_mod(tx, 8.0f, 0.125f) * 0.5f), vmod, rv));
                float hi = FLOOR(b * 0.0625f);
                float nib = k_mod(tx, 2.0f, 0.5f) > 0.5f ? hi : b - hi * 16.0f;
                alive = nib > 0.5f ? 1.0f : 0.0f;
                v = kd_half(palT, (256.0f + pal * 16.0f + nib) * 2.0f);
            }
            v = k_mod(v, 32768.0f, 1.0f / 32768.0f) + 32768.0f;
        }
        r = float4(FLOOR(v * (1.0f / 256.0f)), k_mod(v, 256.0f, 1.0f / 256.0f), attr, alive);
    }
    return r;
}
