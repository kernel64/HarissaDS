// HarissaDS - 3D rendering engine on a GPU, exact mode: the per-pixel span
// math, one source for the Xbox 360 pixel shader (platform/xbox360/xb_gpu3d.cpp,
// through the generated xb_gpu3d_kernel.h) and the host's C++ twin
// (core/ds/hds_gx_span_twin.cpp), so the arithmetic proven on the PC against
// the software rasterizer is the console's, line for line.
//
// Input: a span record (hds_gx.h, HDS_GX_SPAN_WORDS words: R0 = words 0-3,
// R1 = 4-7, R2 = 8-11, R3 = 12-15, each word the float 2^23 + v) and the
// pixel's x. Output: what hds_gx_raster.cpp span_pixels computes for that
// pixel: covered or not, depth, colour (9 bits), texture coordinates.
//
// Same language subset as hds_g2d_kernel.hlsl: float scalars, float4 with
// .x .y .z .w, functions with value parameters, if / ?:, f-suffixed literals.
// The including side defines FLOOR(x) (floor) and RCP(x) (an approximate
// reciprocal: the twin can make it one ulp off either way, or 2^-16).
//
// Exactness (fp32: integers are exact below 2^24, a product or sum of exact
// integers is exact when the result is below 2^24, whatever the rounding
// mode; multiplying by 2^k is exact):
// - every intermediate value is an integer whose magnitude stays below 2^24,
//   or a multiple of a power of two of at most 24 significant bits (hi * 4096);
// - a division by a non-power of two is FLOOR(a * RCP(b)), with a / b below
//   2^13 (relative error of a * RCP(b) well under 2^-14: the estimate is the
//   quotient or one off), then corrected by an exact remainder test;
// - remainders of values up to 2^35 are kept in two limbs (hi * 4096 + lo,
//   both exact) and their sign is a comparison of two exact floats.
// Limits (the CPU leaves out records outside them, hds_gx_span_records):
// |x0| and xmax below 1024, W 16 bits, depth 24 bits, colours 9 bits,
// texture coordinates 16 bits. The perspective factor is exact while it is
// below 512 (always, for 0 <= xr <= xmax: it is 0..256; sk_interp's .w
// flag says when it is not, for the proof).

float sk_dec(float v) { return v - 8388608.0f; }

float sk_bit(float v, float ik)   // bit k of a field, ik = 1 / 2^k (1, 0.5, 0.25)
{
    float a = FLOOR(v * ik);
    return a - FLOOR(a * 0.5f) * 2.0f;
}

// floor(a / b) for integers a >= 0, b >= 1, a / b < 2^13 (rb ~ 1 / b): (quotient, remainder)
float4 sk_div(float a, float b, float rb)
{
    float q = FLOOR(a * rb);
    float r = a - q * b;
    if (r < 0.0f) { q = q - 1.0f; r = r + b; }
    else if (r >= b) { q = q + 1.0f; r = r - b; }
    return float4(q, r, 0.0f, 0.0f);
}

// a0 + trunc((a1 - a0) * xr / xmax) (xmax >= 1): attr_v's linear form, and
// lin_setup / lin_next's depth (the same values for xr >= -1)
float sk_lin(float a0, float a1, float xr, float xmax, float rx)
{
    float d = a1 - a0;
    float ad = d < 0.0f ? -d : d;
    float axr = xr < 0.0f ? -xr : xr;
    // |d| / xmax = dq + dr / xmax in two steps of 12 bits (each quotient below 4096)
    float adH = FLOOR(ad * (1.0f / 4096.0f));
    float adL = ad - adH * 4096.0f;
    float4 h = sk_div(adH, xmax, rx);
    float4 l = sk_div(h.y * 4096.0f + adL, xmax, rx);
    // |d| * |xr| / xmax = dq * |xr| + (dr * |xr|) / xmax
    float4 m = sk_div(l.y * axr, xmax, rx);
    float q = (h.x * 4096.0f + l.x) * axr + m.x;
    float neg = (d < 0.0f ? 1.0f : 0.0f) != (xr < 0.0f ? 1.0f : 0.0f) ? 1.0f : 0.0f;
    return neg > 0.5f ? a0 - q : a0 + q;
}

// span_f: trunc((xr * w0 << 8) / (xr * w0 + (xmax - xr) * w1)), 0 when the
// denominator is 0: (f, 1 when |f| may be past the exact range)
float4 sk_persp_f(float xr, float xmax, float w0, float w1)
{
    float w0h = FLOOR(w0 * (1.0f / 256.0f));
    float w0l = w0 - w0h * 256.0f;
    float w1h = FLOOR(w1 * (1.0f / 256.0f));
    float w1l = w1 - w1h * 256.0f;
    float bx = xmax - xr;
    // denominator = dh * 256 + dl (|dh|, |dl| < 2^19)
    float dh = xr * w0h + bx * w1h;
    float dl = xr * w0l + bx * w1l;
    float dneg = dh * 256.0f < -dl ? 1.0f : 0.0f;
    float dzero = dh * 256.0f == -dl ? 1.0f : 0.0f;
    if (dneg > 0.5f) { dh = -dh; dl = -dl; }
    // |denominator| = DH * 4096 + DL, 0 <= DL < 4096
    float dhH = FLOOR(dh * (1.0f / 16.0f));
    float lo = (dh - dhH * 16.0f) * 256.0f + dl;
    float c = FLOOR(lo * (1.0f / 4096.0f));
    float DL = lo - c * 4096.0f;
    float DH = dhH + c;
    // 256 * |xr| * w0 = NH * 4096 + NL
    float axr = xr < 0.0f ? -xr : xr;
    float nh = axr * w0h;
    float nl = axr * w0l;
    float nlH = FLOOR(nl * (1.0f / 16.0f));
    float NH = nh * 16.0f + nlH;
    float NL = (nl - nlH * 16.0f) * 256.0f;
    float q = FLOOR((NH * 4096.0f + NL) * RCP(DH * 4096.0f + DL));
    // remainder N - q * D = rh * 4096 + rl (exact limbs while q * DH < 2^24)
    float rh = NH - q * DH;
    float rl = NL - q * DL;
    if (rh * 4096.0f < -rl) q = q - 1.0f;
    else if ((rh - DH) * 4096.0f >= DL - rl) q = q + 1.0f;
    float sneg = (xr < 0.0f ? 1.0f : 0.0f) != dneg ? 1.0f : 0.0f;
    float f = sneg > 0.5f ? -q : q;
    return float4(dzero > 0.5f ? 0.0f : f, (dzero < 0.5f && q > 511.0f) ? 1.0f : 0.0f, 0.0f, 0.0f);
}

// attr_v's perspective form: a0 + ((a1 - a0) * f >> 8), or a1 + ((a0 - a1) * (256 - f) >> 8) when a0 > a1
float sk_persp(float a0, float a1, float f)
{
    float d = a1 - a0;
    float base = d < 0.0f ? a1 : a0;
    float m = d < 0.0f ? 256.0f - f : f;
    float ad = d < 0.0f ? -d : d;
    float adH = FLOOR(ad * (1.0f / 256.0f));
    float adL = ad - adH * 256.0f;
    return base + adH * m + FLOOR(adL * m * (1.0f / 256.0f));
}

// I = sk_interp(...): (xr, xmax, linear (W equal or xmax 0), f)
float sk_attr(float a0, float a1, float4 I, float lin)
{
    float r = a0;
    if (I.y > 0.5f)
    {
        if (lin > 0.5f) r = sk_lin(a0, a1, I.x, I.y, RCP(I.y));
        else r = sk_persp(a0, a1, I.w);
    }
    return r;
}

// The span's interpolation at pixel x: (xr, xmax, linear, f)
float4 sk_interp(float4 R0, float x)
{
    float v = sk_dec(R0.x);
    float xmax = FLOOR(v * (1.0f / 1024.0f));
    float x0 = v - xmax * 1024.0f - 16.0f;
    float w0 = sk_dec(R0.y), w1 = sk_dec(R0.z);
    float xr = x - x0;
    float lin = (w0 == w1 || xmax < 0.5f) ? 1.0f : 0.0f;
    float f = 0.0f;
    if (lin < 0.5f) f = sk_persp_f(xr, xmax, w0, w1).x;
    return float4(xr, xmax, lin, f);
}

// 1 when the perspective factor at x may be outside the exact range (diagnostics)
float sk_big(float4 R0, float x)
{
    float v = sk_dec(R0.x);
    float xmax = FLOOR(v * (1.0f / 1024.0f));
    float x0 = v - xmax * 1024.0f - 16.0f;
    float w0 = sk_dec(R0.y), w1 = sk_dec(R0.z);
    float b = 0.0f;
    if (w0 != w1 && xmax > 0.5f) b = sk_persp_f(x - x0, xmax, w0, w1).y;
    return b;
}

// Whether span_pixels draws pixel x: visited, and in a drawn part (left edge, right edge, inside)
float sk_covered(float4 R0, float4 R1, float x)
{
    float v = sk_dec(R0.w);
    float fl = FLOOR(v * (1.0f / 131072.0f));
    float rest = v - fl * 131072.0f;
    float xend = FLOOR(rest * (1.0f / 256.0f));
    float xstart = rest - xend * 256.0f;
    float e = sk_dec(R1.x);
    float xrs1 = FLOOR(e * (1.0f / 512.0f));
    float xle = e - xrs1 * 512.0f - 1.0f;
    float xrs = xrs1 - 1.0f;
    float part = x <= xle ? sk_bit(fl, 1.0f) : (x >= xrs ? sk_bit(fl, 0.5f) : sk_bit(fl, 0.25f));
    return (x >= xstart && x < xend && part > 0.5f) ? 1.0f : 0.0f;
}

// (depth, s, t, 0) at the pixel; wbuf: W-buffering (the depth interpolated as the attributes)
float4 sk_zst(float4 I, float4 R1, float4 R2, float4 R3, float wbuf)
{
    float a = sk_dec(R1.y), b = sk_dec(R1.z), c = sk_dec(R1.w), d = sk_dec(R2.x);
    float zL = (b - FLOOR(b * (1.0f / 4096.0f)) * 4096.0f) * 4096.0f + (a - FLOOR(a * (1.0f / 4096.0f)) * 4096.0f);
    float zR = (d - FLOOR(d * (1.0f / 4096.0f)) * 4096.0f) * 4096.0f + (c - FLOOR(c * (1.0f / 4096.0f)) * 4096.0f);
    float sL = sk_dec(R2.y) - 32768.0f, sR = sk_dec(R2.z) - 32768.0f;
    float tL = sk_dec(R2.w) - 32768.0f, tR = sk_dec(R3.x) - 32768.0f;
    float zlin = (I.z > 0.5f || wbuf < 0.5f) ? 1.0f : 0.0f;
    return float4(sk_attr(zL, zR, I, zlin),sk_attr(sL, sR, I, I.z), sk_attr(tL, tR, I, I.z), 0.0f);
}

// (r, g, b, 0) at the pixel, 9 bits each
float4 sk_rgb(float4 I, float4 R1, float4 R2, float4 R3)
{
    float a = sk_dec(R1.y), b = sk_dec(R1.z), c = sk_dec(R1.w), d = sk_dec(R2.x), e = sk_dec(R3.y);
    float rL = FLOOR(a * (1.0f / 4096.0f)), rR = FLOOR(b * (1.0f / 4096.0f));
    float gL = FLOOR(c * (1.0f / 4096.0f)), gR = FLOOR(d * (1.0f / 4096.0f));
    float bR = FLOOR(e * (1.0f / 512.0f)), bL = e - bR * 512.0f;
    return float4(sk_attr(rL, rR, I, I.z), sk_attr(gL, gR, I, I.z), sk_attr(bL, bR, I, I.z), 0.0f);
}

// 2^l for l = 0..7, and its inverse, exactly (no exp2)
float sk_pow2(float l)
{
    return l < 0.5f ? 1.0f : l < 1.5f ? 2.0f : l < 2.5f ? 4.0f : l < 3.5f ? 8.0f : l < 4.5f ? 16.0f : l < 5.5f ? 32.0f : l < 6.5f ? 64.0f : 128.0f;
}

float sk_ipow2(float l)
{
    return l < 0.5f ? 1.0f : l < 1.5f ? 0.5f : l < 2.5f ? 0.25f : l < 3.5f ? 0.125f : l < 4.5f ? 0.0625f : l < 5.5f ? 0.03125f : l < 6.5f ? 0.015625f : 0.0078125f;
}

// wrap_coord of the texel coordinate st >> 4 for a size 8 << l: repeat, flip (0 / 1)
float sk_texel(float st, float l, float rep, float flip)
{
    float c = FLOOR(st * (1.0f / 16.0f));
    float size = 8.0f * sk_pow2(l);
    float k = FLOOR(c * (0.125f * sk_ipow2(l)));
    float m = c - k * size;
    float odd = k - FLOOR(k * 0.5f) * 2.0f;
    float r = c < 0.0f ? 0.0f : (c >= size ? size - 1.0f : c);
    if (rep > 0.5f) r = (flip > 0.5f && odd > 0.5f) ? size - 1.0f - m : m;
    return r;
}

// ---- Fog (the packing pass; hds_gx_raster.cpp fog_pixel) ----
// Where depth z (24 bits) falls in the fog table: (first entry, second entry, remainder, 1 before the
// first boundary: the fog alpha acts as 31). off: FOG_OFFSET; step: 400h >> shift (a power of two, or 0),
// istep: 1 / step (0 when step is 0).
float4 sk_fog_pos(float z, float off, float step, float istep)
{
    float k = FLOOR(z * (1.0f / 512.0f)) - off - step;
    float q = FLOOR(k * istep);
    float4 r = float4(0.0f, 0.0f, 0.0f, 1.0f);
    if (k >= 0.0f)
    {
        if (step < 0.5f || q > 30.5f) r = float4(31.0f, 31.0f, 0.0f, 0.0f);
        else r = float4(q, q + 1.0f, k - q * step, 0.0f);
    }
    return r;
}

// The density between table entries d0 and d1 (7 bits each): d0 + trunc((d1 - d0) * rem / step), 127 taken as 128
float sk_fog_density(float d0, float d1, float rem, float istep)
{
    float dd = d1 - d0;
    float ad = dd < 0.0f ? -dd : dd;
    float t = FLOOR(ad * rem * istep);
    float d = dd < 0.0f ? d0 - t : d0 + t;
    return d > 126.5f ? 128.0f : d;
}

// (fog * d + c * (128 - d)) >> 7
float sk_fog_mix(float f, float c, float d)
{
    return FLOOR((f * d + c * (128.0f - d)) * (1.0f / 128.0f));
}

// ---- Anti-aliasing ----
// The coverage (0-31) of an edge span's pixel x from its record word (hds_gx.h words 14 / 15); left: 1 for
// the left edge span (the ramp rises to the right), 0 for the right one
float sk_cov_side(float wv, float x, float left)
{
    float v = sk_dec(wv);
    float ramp = FLOOR(v * (1.0f / 2097152.0f));
    float rest = v - ramp * 2097152.0f;
    float n = FLOOR(rest * (1.0f / 1024.0f));
    float a = rest - n * 1024.0f;
    float r = a;
    if (ramp > 0.5f)
    {
        float num = (2.0f * (x - (a - 16.0f)) + 1.0f) * 16.0f;
        r = 31.0f;
        if (num < 32.0f * n) r = sk_div(num, n, RCP(n)).x;
        if (left < 0.5f) r = 31.0f - r;
    }
    return r;
}

// The coverage of pixel x of the line: the left edge span's, the right one's, or 31 inside
float sk_cov(float4 R1, float4 R3, float x)
{
    float e = sk_dec(R1.x);
    float xrs1 = FLOOR(e * (1.0f / 512.0f));
    float xle = e - xrs1 * 512.0f - 1.0f;
    float xrs = xrs1 - 1.0f;
    float r = 31.0f;
    if (x <= xle) r = sk_cov_side(R3.z, x, 1.0f);
    else if (x >= xrs) r = sk_cov_side(R3.w, x, 0.0f);
    return r;
}

// (top * k + below * (31 - k)) / 31 for 6-bit colours and a coverage k
float sk_aa_mix(float t, float k, float b)
{
    return FLOOR((t * k + b * (31.0f - k) + 0.5f) * (1.0f / 31.0f));
}

// ---- Edge marking ----
// Whether pixel x of the line is an edge pixel (span_pixels: in a left or right edge span, or on the
// polygon's first or last line, or anywhere on a single-line polygon)
float sk_edge(float4 R0, float4 R1, float x)
{
    float v = sk_dec(R0.w);
    float fl = FLOOR(v * (1.0f / 131072.0f));
    float e = sk_dec(R1.x);
    float xrs1 = FLOOR(e * (1.0f / 512.0f));
    float xle = e - xrs1 * 512.0f - 1.0f;
    float xrs = xrs1 - 1.0f;
    return (sk_bit(fl, 0.125f) > 0.5f || x <= xle || x >= xrs) ? 1.0f : 0.0f;
}
