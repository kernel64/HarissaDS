// HarissaDS - 2D engines: OBJs. GBATEK "LCD OBJ - OAM Attributes",
// "LCD OBJ - OAM Rotation/Scaling Parameters", "LCD OBJ - VRAM Character
// (Tile) Mapping", "DS Video OBJs", "DS Video Extended Palettes".
#include "hds_gpu2d.h"

#include <string.h>

#include "../common/hds_endian.h"
#include "../common/hds_prof.h"

static const u8 s_w[3][4] = { { 8, 16, 32, 64 }, { 16, 32, 32, 64 }, { 8, 8, 16, 32 } };
static const u8 s_h[3][4] = { { 8, 16, 32, 64 }, { 8, 8, 16, 32 }, { 16, 32, 32, 64 } };

void hds2d_obj_size(int shape, int size, int *w, int *h)
{
    if (shape < 0 || shape > 2 || size < 0 || size > 3)
    {
        *w = *h = 0;
        return;
    }
    *w = s_w[shape][size];
    *h = s_h[shape][size];
}

// One OBJ's parameters for the current line.
struct ObjLine
{
    int x, w, h, bw;          // screen x, OBJ size, box width (double for double-size)
    int iy;                   // line inside the box
    int affine, hflip, vflip;
    s32 pa, pb, pc, pd;
    int mode, c256, mosaic, prio, pal, alpha;
    int extPal;               // 256-colour OBJs use the extended palette (DISPCNT bit 31)
    u32 base;                 // VRAM address of the OBJ's data
    u32 rowStride;            // bytes between tile rows (tiles) or pixel rows (bitmaps)
    u32 vmask;                // address mask (mapping total size)
};

// The standard OBJ palette converted 16 colours at a time, as the line needs
// them (the palette cannot change during a line's render).
struct ObjPal
{
    u8 valid[16];       // colours 16n..16n+15 converted (bytes: no register-amount shift)
    u32 c[256];
};

static HDS_INLINE const u32 *obj_pal(const Gpu2dEngine *e, ObjPal *pc, u32 bank)
{
    if (!pc->valid[bank])
    {
        u32 i;
        for (i = bank * 16; i < bank * 16 + 16; i++) pc->c[i] = hds2d_expand(hds2d_le16(e->pal + 0x200 + i * 2)) | HDS2D_OPAQUE;
        pc->valid[bank] = 1;
    }
    return pc->c + bank * 16;
}

// The part of a texel's address that depends on its row ty (see obj_texel_at).
static HDS_INLINE u32 obj_row(const ObjLine *o, s32 ty)
{
    if (o->mode == 3) return o->base + (u32)(ty * (s32)o->rowStride);
    if (o->c256) return o->base + (u32)((ty >> 3) * (s32)o->rowStride + (ty & 7) * 8);
    return o->base + (u32)((ty >> 3) * (s32)o->rowStride + (ty & 7) * 4);
}

// Texel colour of an OBJ at column tx of the row whose address part is `row`
// (obj_row). Returns 0 when transparent.
static HDS_INLINE u32 obj_texel_at(const Gpu2dEngine *e, const ObjLine *o, u32 row, s32 tx, ObjPal *pc)
{
    if (o->mode == 3)
    {
        u32 c = hds2d_obj16(e, (row + (u32)(tx * 2)) & o->vmask);
        return (c & 0x8000) ? (hds2d_expand(c) | HDS2D_OPAQUE) : 0;
    }
    if (o->c256)
    {
        u32 a = row + (u32)((tx >> 3) * 64 + (tx & 7)), idx;
        idx = hds2d_obj8(e, a & o->vmask);
        if (!idx) return 0;
        if (o->extPal)
        {
            if (!e->objExt) return HDS2D_OPAQUE;
            return hds2d_expand(hds2d_le16(e->objExt + ((u32)o->pal * 256u + idx) * 2u)) | HDS2D_OPAQUE;
        }
        return obj_pal(e, pc, idx >> 4)[idx & 15];
    }
    {
        u32 a = row + (u32)((tx >> 3) * 32 + ((tx & 7) >> 1)), idx;
        idx = hds2d_obj8(e, a & o->vmask);
        idx = (tx & 1) ? idx >> 4 : idx & 15;   // (no register-amount shift)
        if (!idx) return 0;
        return obj_pal(e, pc, (u32)o->pal)[idx];
    }
}

// Sets up the VRAM addressing of an OBJ (tile or bitmap mapping). Returns 0
// when the OBJ cannot be displayed (reserved bitmap mapping).
static int obj_mapping(const Gpu2dEngine *e, ObjLine *o, u32 name)
{
    u32 dispcnt = hds2d_reg32(e, 0);
    if (o->mode == 3)
    {
        if (dispcnt & 0x40)
        {
            // 1D: tile number x boundary (128 or 256 bytes; 256 on engine A only)
            if ((dispcnt & 0x20)) return 0;   // bits 6,5 = 1,1: reserved
            {
                u32 boundary = (e->id == 0 && (dispcnt & 0x400000)) ? 256u : 128u;
                o->base = name * boundary;
                o->vmask = boundary * 1024u - 1;
            }
            o->rowStride = (u32)o->w * 2u;
        }
        else
        {
            // 2D: a 128- or 256-dot wide bitmap, tile number split in X (LSBs) and Y
            u32 maskX = (dispcnt & 0x20) ? 0x1Fu : 0x0Fu;
            o->base = (name & maskX) * 0x10u + (name & ~maskX) * 0x80u;
            o->rowStride = (dispcnt & 0x20) ? 512u : 256u;
            o->vmask = 0x1FFFF;
        }
        return 1;
    }
    if (dispcnt & 0x10)
    {
        // 1D: tile number x boundary (32 << DISPCNT bits 20-21), tiles in a row
        u32 boundary = 32u << ((dispcnt >> 20) & 3);
        o->base = name * boundary;
        o->rowStride = (u32)(o->w >> 3) * (o->c256 ? 64u : 32u);
        o->vmask = boundary * 1024u - 1;
    }
    else
    {
        // 2D: a 32x32 tile matrix (32 KB); 256-colour tiles take two slots, the
        // tile number's LSB is ignored then (GBATEK "LCD OBJ - OAM Attributes")
        o->base = (o->c256 ? (name & ~1u) : name) * 32u;
        o->rowStride = 32u * 32u;
        o->vmask = 0x7FFF;
    }
    return 1;
}

static void render_obj_line(Gpu2dEngine *e, int line);

// One texel of a normal OBJ into the line buffers (c: its colour, 0 = transparent).
static HDS_INLINE void obj_plot(Gpu2dEngine *e, int sx, u32 c, int mode, int mosaic, u8 prio, u8 flags, u8 alpha)
{
    if (!c)
    {
        // a transparent texel of a mosaic OBJ still takes part in the horizontal mosaic
        if (mosaic && mode != 2 && !(e->objColor[sx] & HDS2D_OPAQUE)) e->objFlags[sx] |= HDS2D_OBJ_MOSAIC;
        return;
    }
    if (mode == 2)
    {
        e->objWin[sx] = 1;
        return;
    }
    if (e->objPrio[sx] <= prio) return;   // an earlier OBJ with the same or a higher priority
    e->objColor[sx] = c;
    e->objPrio[sx] = prio;
    e->objFlags[sx] = flags;
    e->objAlpha[sx] = alpha;
}

// A normal (not affine, not bitmap) OBJ's columns px..pxEnd-1 of its row
// `row` (obj_row): a tile row at a time, read as one word (16 colours) or two
// (256), its texels taken with constant shifts (pixels in screen order:
// flipped OBJs walk the row backwards). The same texels as obj_texel_at: a
// tile row is aligned (4 or 8 bytes) and the mapping masks are powers of two
// of 32 KB or more, so the row's bytes are consecutive in one VRAM page.
static void obj_row_tiles(Gpu2dEngine *e, const ObjLine *o, u32 row, int px, int pxEnd, ObjPal *pc)
{
    u8 prio = (u8)o->prio, alpha = (u8)o->alpha;
    u8 flags = (u8)((o->mode == 1 ? HDS2D_OBJ_SEMI : 0) | (o->mosaic ? HDS2D_OBJ_MOSAIC : 0));
    int mode = o->mode, mosaic = o->mosaic, flip = o->hflip, i;
    while (px < pxEnd)
    {
        s32 tx = flip ? o->w - 1 - px : px;
        int k = tx & 7, n = flip ? k + 1 : 8 - k;
        if (n > pxEnd - px) n = pxEnd - px;
        if (!o->c256)
        {
            u32 b = (row + (u32)((tx >> 3) * 32)) & o->vmask;
            u32 w = hds_load_le32(e->objPage[(b >> 14) & e->objPageMask] + (b & 0x3FFF));
            const u32 *pal = obj_pal(e, pc, (u32)o->pal);
            if (!flip)
                for (w >>= 4 * k, i = 0; i < n; i++, w >>= 4)
                {
                    u32 idx = w & 15;
                    obj_plot(e, o->x + px + i, idx ? pal[idx] : 0, mode, mosaic, prio, flags, alpha);
                }
            else
                for (w <<= 4 * (7 - k), i = 0; i < n; i++, w <<= 4)
                {
                    u32 idx = w >> 28;
                    obj_plot(e, o->x + px + i, idx ? pal[idx] : 0, mode, mosaic, prio, flags, alpha);
                }
        }
        else
        {
            u32 b = (row + (u32)((tx >> 3) * 64)) & o->vmask;
            const u8 *p = e->objPage[(b >> 14) & e->objPageMask] + (b & 0x3FFF);
            u64 v = (u64)hds_load_le32(p) | ((u64)hds_load_le32(p + 4) << 32);
            if (flip) v <<= 8 * (7 - k);
            else v >>= 8 * k;
            for (i = 0; i < n; i++)
            {
                u32 idx, c;
                if (flip)
                {
                    idx = (u32)(v >> 56);
                    v <<= 8;
                }
                else
                {
                    idx = (u32)v & 0xFF;
                    v >>= 8;
                }
                if (!idx) c = 0;
                else if (o->extPal)
                    c = e->objExt ? hds2d_expand(hds2d_le16(e->objExt + ((u32)o->pal * 256u + idx) * 2u)) | HDS2D_OPAQUE
                                  : HDS2D_OPAQUE;
                else
                    c = obj_pal(e, pc, idx >> 4)[idx & 15];
                obj_plot(e, o->x + px + i, c, mode, mosaic, prio, flags, alpha);
            }
        }
        px += n;
    }
}

void hds2d_render_obj(HdsDs *ds, Gpu2dEngine *e, int line)
{
    // (the profiler belongs to the emulation thread: not from engine B's worker)
    HDS2D_PROF(prof, e, 2, HDS_PROF_2D_OBJ);
    (void)ds;
    render_obj_line(e, line);
    HDS_PROF_END(prof);
}

static void render_obj_line(Gpu2dEngine *e, int line)
{
    u32 mosaic = hds2d_reg16(e, 0x4C);
    int mosH = (int)((mosaic >> 8) & 15) + 1;
    int i, x;
    ObjPal pal;
    memset(pal.valid, 0, sizeof(pal.valid));
    memset(e->objColor, 0, sizeof(e->objColor));
    memset(e->objPrio, 4, sizeof(e->objPrio));
    memset(e->objFlags, 0, sizeof(e->objFlags));
    memset(e->objAlpha, 0, sizeof(e->objAlpha));
    memset(e->objWin, 0, sizeof(e->objWin));
    e->objLine = line;
    if (!(hds2d_reg32(e, 0) & 0x1000)) return;   // OBJ layer off: nothing rendered
    for (i = 0; i < 128; i++)
    {
        const u8 *a = e->oam + i * 8;
        u32 a0 = hds2d_le16(a), a1 = hds2d_le16(a + 2), a2 = hds2d_le16(a + 4);
        ObjLine o;
        int shape = (int)(a0 >> 14), bh, px, pxEnd, affine = (a0 & 0x100) != 0, iy;
        u32 row;
        if (!affine && (a0 & 0x200)) continue;   // OBJ disabled
        if (shape == 3) continue;                // prohibited shape
        // vertical position: the 8-bit Y wraps, so an OBJ crossing the bottom
        // shows at the top too. The OBJ covers the line by its own position; with
        // vertical mosaic its row comes from the block's first line, an 8-bit
        // distance too (a block starting above the OBJ gives rows far outside it).
        // (Tested in registers before anything goes to `o`, which lives in
        // memory: most OBJs stop here.)
        bh = s_h[shape][a1 >> 14];
        if (affine && (a0 & 0x200)) bh *= 2;
        iy = (line - (int)(a0 & 0xFF)) & 0xFF;
        if (iy >= bh) continue;
        o.affine = affine;
        o.w = s_w[shape][a1 >> 14];
        o.h = s_h[shape][a1 >> 14];
        o.mode = (int)((a0 >> 10) & 3);
        o.bw = affine && (a0 & 0x200) ? 2 * o.w : o.w;
        o.mosaic = (a0 & 0x1000) != 0;
        o.iy = iy;
        if (o.mosaic) o.iy = (line - e->objMosV - (int)(a0 & 0xFF)) & 0xFF;
        o.x = (int)(a1 & 0x1FF);
        if (o.x >= 256) o.x -= 512;
        o.c256 = (a0 & 0x2000) != 0;
        o.prio = (int)((a2 >> 10) & 3);
        o.pal = (int)(a2 >> 12);
        o.alpha = o.pal;
        if (o.mode == 3)
        {
            o.c256 = 0;
            if (o.alpha == 0) continue;   // bitmap OBJ with alpha 0: not displayed
        }
        if (!obj_mapping(e, &o, a2 & 0x3FF)) continue;
        o.extPal = (hds2d_reg32(e, 0) & 0x80000000u) != 0;
        if (o.affine)
        {
            const u8 *p = e->oam + ((a1 >> 9) & 31) * 32;
            o.pa = (s16)hds2d_le16(p + 6);
            o.pb = (s16)hds2d_le16(p + 14);
            o.pc = (s16)hds2d_le16(p + 22);
            o.pd = (s16)hds2d_le16(p + 30);
            o.hflip = o.vflip = 0;
        }
        else
        {
            o.hflip = (a1 & 0x1000) != 0;
            o.vflip = (a1 & 0x2000) != 0;
            o.pa = o.pb = o.pc = o.pd = 0;
        }
        // A normal OBJ whose mosaic row lies outside it is not clipped: its row
        // address continues past (or, flipped, before) its data, as the reference shows.
        // Only the box's columns on the screen are drawn; a normal OBJ's row is
        // the same for all of them.
        pxEnd = o.x + o.bw > 256 ? 256 - o.x : o.bw;
        row = o.affine ? 0 : obj_row(&o, o.vflip ? o.h - 1 - o.iy : o.iy);
        if (!o.affine && o.mode != 3)
        {
            obj_row_tiles(e, &o, row, o.x < 0 ? -o.x : 0, pxEnd, &pal);
            continue;
        }
        for (px = o.x < 0 ? -o.x : 0; px < pxEnd; px++)
        {
            int sx = o.x + px;
            u32 c;
            if (o.affine)
            {
                s32 dx = px - o.bw / 2, dy = o.iy - bh / 2;
                s32 ux = ((o.pa * dx + o.pb * dy) >> 8) + o.w / 2;
                s32 uy = ((o.pc * dx + o.pd * dy) >> 8) + o.h / 2;
                if (ux < 0 || uy < 0 || ux >= o.w || uy >= o.h) continue;
                c = obj_texel_at(e, &o, obj_row(&o, uy), ux, &pal);
            }
            else
                c = obj_texel_at(e, &o, row, o.hflip ? o.w - 1 - px : px, &pal);
            if (!c)
            {
                // a transparent texel of a mosaic OBJ still takes part in the horizontal mosaic
                if (o.mosaic && o.mode != 2 && !(e->objColor[sx] & HDS2D_OPAQUE)) e->objFlags[sx] |= HDS2D_OBJ_MOSAIC;
                continue;
            }
            if (o.mode == 2)
            {
                e->objWin[sx] = 1;
                continue;
            }
            if (e->objPrio[sx] <= o.prio) continue;   // an earlier OBJ with the same or a higher priority
            e->objColor[sx] = c;
            e->objPrio[sx] = (u8)o.prio;
            e->objFlags[sx] = (u8)((o.mode == 1 ? HDS2D_OBJ_SEMI : 0) | (o.mode == 3 ? HDS2D_OBJ_BITMAP : 0) |
                                   (o.mosaic ? HDS2D_OBJ_MOSAIC : 0));
            e->objAlpha[sx] = (u8)o.alpha;
        }
    }
    // Horizontal mosaic, applied to the OBJ line: within a block, a pixel drawn
    // by a mosaic OBJ repeats the held pixel when that one was drawn by a mosaic
    // OBJ too; blocks start every mosH screen pixels.
    if (mosH > 1)
    {
        int hold = 0, phase = 1;   // phase = x % mosH
        for (x = 1; x < 256; x++, phase = phase + 1 == mosH ? 0 : phase + 1)
        {
            if (phase == 0 || !(e->objFlags[hold] & HDS2D_OBJ_MOSAIC) || !(e->objFlags[x] & HDS2D_OBJ_MOSAIC))
                hold = x;
            else
            {
                e->objColor[x] = e->objColor[hold];
                e->objPrio[x] = e->objPrio[hold];
                e->objFlags[x] = e->objFlags[hold];
                e->objAlpha[x] = e->objAlpha[hold];
            }
        }
    }
}
