// HarissaDS - 3D texture fetch: the seven formats of GBATEK "DS 3D Texture
// Formats" from the texture image slots (4 x 128 KB) and texture palette
// slots (6 x 16 KB) that VRAM banks are mapped to.
#include "hds_gx.h"

#include "../common/hds_endian.h"

u8 hds_gx_tex_image8(const HdsGxRenderIn *in, u32 addr)
{
    const u8 *p;
    addr &= 0x7FFFF;
    p = in->texImage[addr >> 17];
    return p ? p[addr & 0x1FFFF] : 0;
}

u16 hds_gx_tex_image16(const HdsGxRenderIn *in, u32 addr)
{
    const u8 *p;
    addr &= 0x7FFFE;
    p = in->texImage[addr >> 17];
    return p ? hds_load_le16(p + (addr & 0x1FFFF)) : 0;
}

u16 hds_gx_tex_pal16(const HdsGxRenderIn *in, u32 addr)
{
    const u8 *p;
    addr &= 0x1FFFE;
    if (addr >= 0x18000) return 0;
    p = in->texPal[addr >> 14];
    return p ? hds_load_le16(p + (addr & 0x3FFF)) : 0;
}

static int c5to6(int c) { return c ? c * 2 + 1 : 0; }

static void set_rgb(HdsGxTexel *o, u32 c)
{
    o->r = c5to6((int)(c & 31));
    o->g = c5to6((int)((c >> 5) & 31));
    o->b = c5to6((int)((c >> 10) & 31));
}

// Colour blend of two palette colours per 5-bit component: (c0 * k0 + c1 * k1) / 8
static u32 mix(u32 c0, u32 c1, int k0, int k1)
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

void hds_gx_tex_fetch(const HdsGxRenderIn *in, u32 tp, u32 pltt, int s, int t, HdsGxTexel *o)
{
    int fmt = (int)((tp >> 26) & 7);
    u32 w = 8u << ((tp >> 20) & 7);
    u32 base = (tp & 0xFFFF) << 3, idx, b;
    u32 texel = (u32)t * w + (u32)s;
    int c0t = (int)((tp >> 29) & 1);
    o->a = 31;
    switch (fmt)
    {
    case 1:   // A3I5
        b = hds_gx_tex_image8(in, base + texel);
        set_rgb(o, hds_gx_tex_pal16(in, pltt * 16 + (b & 31) * 2));
        o->a = (int)((b >> 5) * 4 + (b >> 6));
        return;
    case 2:   // 4 colours
        b = hds_gx_tex_image8(in, base + (texel >> 2));
        idx = (b >> ((texel & 3) * 2)) & 3;
        set_rgb(o, hds_gx_tex_pal16(in, pltt * 8 + idx * 2));
        if (idx == 0 && c0t) o->a = 0;
        return;
    case 3:   // 16 colours
        b = hds_gx_tex_image8(in, base + (texel >> 1));
        idx = (texel & 1) ? b >> 4 : b & 15;
        set_rgb(o, hds_gx_tex_pal16(in, pltt * 16 + idx * 2));
        if (idx == 0 && c0t) o->a = 0;
        return;
    case 4:   // 256 colours
        idx = hds_gx_tex_image8(in, base + texel);
        set_rgb(o, hds_gx_tex_pal16(in, pltt * 16 + idx * 2));
        if (idx == 0 && c0t) o->a = 0;
        return;
    case 5:   // 4x4 compressed: blocks in slot 0 or 2, palette indices in slot 1
    {
        u32 addr = base + (((u32)t >> 2) * (w >> 2) + ((u32)s >> 2)) * 4;
        u32 word = hds_gx_tex_image16(in, addr) | ((u32)hds_gx_tex_image16(in, addr + 2) << 16);
        u32 tx = (word >> (((u32)t & 3) * 8 + ((u32)s & 3) * 2)) & 3;
        u32 slot = (addr >> 17) & 3;
        u32 pi = hds_gx_tex_image16(in, 0x20000 + ((addr & 0x1FFFF) >> 1) + (slot == 2 ? 0x10000 : 0));
        u32 pbase = pltt * 16 + (pi & 0x3FFF) * 4, mode = pi >> 14, c;
        if (tx < 2) c = hds_gx_tex_pal16(in, pbase + tx * 2);
        else if (tx == 2)
        {
            if (mode == 1) c = mix(hds_gx_tex_pal16(in, pbase), hds_gx_tex_pal16(in, pbase + 2), 4, 4);
            else if (mode == 3) c = mix(hds_gx_tex_pal16(in, pbase), hds_gx_tex_pal16(in, pbase + 2), 5, 3);
            else c = hds_gx_tex_pal16(in, pbase + 4);
        }
        else
        {
            if (mode == 2) c = hds_gx_tex_pal16(in, pbase + 6);
            else if (mode == 3) c = mix(hds_gx_tex_pal16(in, pbase), hds_gx_tex_pal16(in, pbase + 2), 3, 5);
            else { c = 0; o->a = 0; }
        }
        set_rgb(o, c);
        return;
    }
    case 6:   // A5I3
        b = hds_gx_tex_image8(in, base + texel);
        set_rgb(o, hds_gx_tex_pal16(in, pltt * 16 + (b & 7) * 2));
        o->a = (int)(b >> 3);
        return;
    case 7:   // direct colour
        b = hds_gx_tex_image16(in, base + texel * 2);
        set_rgb(o, b);
        o->a = (b & 0x8000) ? 31 : 0;
        return;
    default:
        o->r = o->g = o->b = 63;
        return;
    }
}
