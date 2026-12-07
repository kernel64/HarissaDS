// HarissaDS - 2D engines: backgrounds. GBATEK "DS Video BG Modes / Control",
// "LCD I/O BG Control / Scrolling / Rotation/Scaling", "LCD VRAM BG Screen
// Data Format", "DS Video Extended Palettes", "DS 3D Final 2D Output".
#include "hds_gpu2d.h"

#include <string.h>

#include "../common/hds_endian.h"

// Which kind of BG each layer is in each BG mode (DISPCNT bits 0-2).
// Extended BGs are sub-selected by BGxCNT bits 7 and 2 at render time.
static const u8 s_kind[8][4] = {
    { HDS2D_BG_TEXT, HDS2D_BG_TEXT, HDS2D_BG_TEXT, HDS2D_BG_TEXT },
    { HDS2D_BG_TEXT, HDS2D_BG_TEXT, HDS2D_BG_TEXT, HDS2D_BG_AFFINE },
    { HDS2D_BG_TEXT, HDS2D_BG_TEXT, HDS2D_BG_AFFINE, HDS2D_BG_AFFINE },
    { HDS2D_BG_TEXT, HDS2D_BG_TEXT, HDS2D_BG_TEXT, HDS2D_BG_EXT },
    { HDS2D_BG_TEXT, HDS2D_BG_TEXT, HDS2D_BG_AFFINE, HDS2D_BG_EXT },
    { HDS2D_BG_TEXT, HDS2D_BG_TEXT, HDS2D_BG_EXT, HDS2D_BG_EXT },
    { HDS2D_BG_TEXT, HDS2D_BG_NONE, HDS2D_BG_LARGE, HDS2D_BG_NONE },
    { HDS2D_BG_TEXT, HDS2D_BG_TEXT, HDS2D_BG_NONE, HDS2D_BG_NONE },   // reserved
};

int hds2d_bg_kind(const Gpu2dEngine *e, int bg)
{
    u32 mode = hds2d_reg32(e, 0) & 7;
    if (e->id == 1 && mode == 6) return HDS2D_BG_NONE;   // engine B: mode 6 reserved
    return s_kind[mode][bg];
}

static HDS_INLINE u32 std_color(const Gpu2dEngine *e, u32 index)
{
    return hds2d_expand(hds2d_le16(e->pal + index * 2)) | HDS2D_OPAQUE;
}

static HDS_INLINE u32 ext_color(const Gpu2dEngine *e, int slot, u32 index)
{
    const u8 *p = e->bgExt[slot];
    if (!p) return HDS2D_OPAQUE;   // slot not allocated: reads as zero
    return hds2d_expand(hds2d_le16(p + index * 2)) | HDS2D_OPAQUE;
}

static int ext_slot(int bg, u32 cnt)
{
    if (bg < 2 && (cnt & 0x2000)) return bg + 2;
    return bg;
}

// The standard BG palette converted 16 colours at a time, as the line needs
// them (std_color values; the palette cannot change during a line's render).
// (Flags in bytes, not bits: a shift by a register amount is microcoded on
// Xenon; the per-pixel loops below use constant shifts only.)
struct PalCache
{
    u8 valid[16];       // colours 16n..16n+15 converted
    u32 c[256];
};

static HDS_INLINE void pal_init(PalCache *pc) { memset(pc->valid, 0, sizeof(pc->valid)); }

static HDS_INLINE void pal_bank(const Gpu2dEngine *e, PalCache *pc, u32 bank)
{
    if (!pc->valid[bank])
    {
        u32 i;
        for (i = bank * 16; i < bank * 16 + 16; i++) pc->c[i] = std_color(e, i);
        pc->valid[bank] = 1;
    }
}

// 16-colour banks: colour 0 of a bank (index 0: transparent) cached as 0, so
// a texel is one load with no test
static HDS_INLINE void pal_bank16(const Gpu2dEngine *e, PalCache *pc, u32 bank)
{
    if (!pc->valid[bank])
    {
        u32 i;
        pc->c[bank * 16] = 0;
        for (i = bank * 16 + 1; i < bank * 16 + 16; i++) pc->c[i] = std_color(e, i);
        pc->valid[bank] = 1;
    }
}

static void render_text(Gpu2dEngine *e, int bg, int line, u32 *out)
{
    PalCache pc;
    u32 dispcnt = hds2d_reg32(e, 0);
    u32 cnt = hds2d_reg16(e, 8 + 2 * bg);
    u32 hofs = hds2d_reg16(e, 0x10 + 4 * bg) & 0x1FF, vofs = hds2d_reg16(e, 0x12 + 4 * bg) & 0x1FF;
    u32 wmask = (cnt & 0x4000) ? 511 : 255, hmask = (cnt & 0x8000) ? 511 : 255;
    u32 mapBase = ((cnt >> 8) & 31) * 0x800u, charBase = ((cnt >> 2) & 15) * 0x4000u;
    int c256 = (cnt & 0x80) != 0, extPal = c256 && (dispcnt & 0x40000000u);
    int slot = ext_slot(bg, cnt);
    u32 y, rowBase;
    int x;
    if (e->id == 0)
    {
        mapBase += ((dispcnt >> 27) & 7) * 0x10000u;
        charBase += ((dispcnt >> 24) & 7) * 0x10000u;
    }
    pal_init(&pc);
    if (cnt & 0x40) line -= e->bgMosV;
    y = ((u32)line + vofs) & hmask;
    // screen blocks: 32x32 entries each; a 512-wide map has two per row
    rowBase = mapBase + ((y >> 8) * ((wmask + 1) >> 8)) * 0x800u + ((y >> 3) & 31) * 64u;
    // a tile at a time: the map wraps at a multiple of 256 pixels, so the line
    // crosses tiles every 8 pixels (the first and last ones partly), and a
    // tile's row (4 or 8 bytes, aligned) lies in one 16 KB VRAM page
    x = 0;
    while (x < 256)
    {
        u32 sx = ((u32)x + hofs) & wmask, tx = sx >> 3, py, entry, tileAddr, k, kEnd;
        const u8 *row;
        entry = hds2d_bg16(e, rowBase + (sx >> 8) * 0x800u + (tx & 31) * 2u);
        py = (entry & 0x800) ? 7 - (y & 7) : (y & 7);
        tileAddr = charBase + (entry & 0x3FF) * (c256 ? 64u : 32u) + py * (c256 ? 8u : 4u);
        row = e->bgPage[(tileAddr >> 14) & e->bgPageMask] + (tileAddr & 0x3FFF);
        k = sx & 7;
        kEnd = 8 - k > (u32)(256 - x) ? k + (u32)(256 - x) : 8;
        if (!c256)
        {
            // 16 colours: the tile's palette bank
            // the row as one word (pixel p in bits 4p-4p+3), shifted a nibble a pixel
            const u32 *pal = pc.c + ((entry >> 12) << 4);
            u32 w = hds_load_le32(row);
            pal_bank16(e, &pc, entry >> 12);   // (this BG is 16-colour: its cache holds 0 at index 0)
            if (!(entry & 0x400))
                for (w >>= 4 * k; k < kEnd; k++, x++, w >>= 4) out[x] = pal[w & 15];
            else
                for (w <<= 4 * k; k < kEnd; k++, x++, w <<= 4) out[x] = pal[w >> 28];   // flipped: pixel 7 first
            continue;
        }
        {
            // 256 colours: the row as a 64-bit word (pixel p in bits 8p-8p+7)
            u64 v = (u64)hds_load_le32(row) | ((u64)hds_load_le32(row + 4) << 32);
            int flip = (entry & 0x400) != 0;
            if (flip) v <<= 8 * k;
            else v >>= 8 * k;
            for (; k < kEnd; k++, x++)
            {
                u32 idx;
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
                if (!idx) { out[x] = 0; continue; }
                if (extPal) out[x] = ext_color(e, slot, ((entry >> 12) << 8) | idx);
                else
                {
                    pal_bank(e, &pc, idx >> 4);
                    out[x] = pc.c[idx];
                }
            }
        }
    }
}

// The affine walk: texture coordinates of pixel x are (refX + PA*x, refY + PC*x) >> 8.
struct AffineWalk
{
    s32 x, y, pa, pc;
};

static void affine_setup(Gpu2dEngine *e, int bg, AffineWalk *w)
{
    int i = bg - 2;
    u32 base = 0x20 + 0x10 * (u32)i;
    s32 pb = (s16)hds2d_reg16(e, base + 2), pd = (s16)hds2d_reg16(e, base + 6);
    u32 cnt = hds2d_reg16(e, 8 + 2 * bg);
    w->pa = (s16)hds2d_reg16(e, base);
    w->pc = (s16)hds2d_reg16(e, base + 4);
    w->x = e->refX[i];
    w->y = e->refY[i];
    if (cnt & 0x40)
    {
        // vertical mosaic: the reference point of the block's first line
        w->x -= pb * e->bgMosV;
        w->y -= pd * e->bgMosV;
    }
}

static void render_affine(Gpu2dEngine *e, int bg, u32 *out)
{
    u32 dispcnt = hds2d_reg32(e, 0), cnt = hds2d_reg16(e, 8 + 2 * bg);
    u32 size = 128u << ((cnt >> 14) & 3), mask = size - 1;
    u32 mapBase = ((cnt >> 8) & 31) * 0x800u, charBase = ((cnt >> 2) & 15) * 0x4000u;
    int wrap = (cnt & 0x2000) != 0, x;
    AffineWalk w;
    affine_setup(e, bg, &w);
    if (e->id == 0)
    {
        mapBase += ((dispcnt >> 27) & 7) * 0x10000u;
        charBase += ((dispcnt >> 24) & 7) * 0x10000u;
    }
    {
        // the walk in locals; the tile row looked up again only when the
        // texel's tile or row changes (VRAM cannot change during the line)
        s32 wx = w.x, wy = w.y, pa = w.pa, pc = w.pc;
        u32 lastKey = 0xFFFFFFFFu;
        const u8 *row = 0;
        PalCache cache;
        pal_init(&cache);
        for (x = 0; x < 256; x++, wx += pa, wy += pc)
        {
            u32 px = (u32)(wx >> 8), py = (u32)(wy >> 8), key, idx;
            if (!wrap && (px >= size || py >= size)) { out[x] = 0; continue; }
            px &= mask;
            py &= mask;
            key = (py << 8) | (px >> 3);
            if (key != lastKey)
            {
                u32 tile = hds2d_bg8(e, mapBase + (py >> 3) * (size >> 3) + (px >> 3));
                u32 a = charBase + tile * 64u + (py & 7) * 8u;   // 8 aligned bytes: one page
                row = e->bgPage[(a >> 14) & e->bgPageMask] + (a & 0x3FFF);
                lastKey = key;
            }
            idx = row[px & 7];
            if (!idx) { out[x] = 0; continue; }
            pal_bank(e, &cache, idx >> 4);
            out[x] = cache.c[idx];
        }
    }
}

// Extended affine BG: 16-bit map entries, 256-colour bitmap or direct-colour bitmap.
static void render_ext(Gpu2dEngine *e, int bg, u32 *out)
{
    u32 dispcnt = hds2d_reg32(e, 0), cnt = hds2d_reg16(e, 8 + 2 * bg);
    int wrap = (cnt & 0x2000) != 0, x;
    AffineWalk w;
    affine_setup(e, bg, &w);
    if (!(cnt & 0x80))
    {
        // tiles with 16-bit map entries (text-style entries on an affine map)
        u32 size = 128u << ((cnt >> 14) & 3), mask = size - 1;
        u32 mapBase = ((cnt >> 8) & 31) * 0x800u, charBase = ((cnt >> 2) & 15) * 0x4000u;
        int extPal = (dispcnt & 0x40000000u) != 0;
        if (e->id == 0)
        {
            mapBase += ((dispcnt >> 27) & 7) * 0x10000u;
            charBase += ((dispcnt >> 24) & 7) * 0x10000u;
        }
        // the walk in locals; the map entry and tile row looked up again only
        // when the texel's tile or row changes (VRAM cannot change during the line)
        s32 wx = w.x, wy = w.y, pa = w.pa, pc = w.pc;
        u32 lastKey = 0xFFFFFFFFu, entry = 0;
        const u8 *row = 0;
        PalCache cache;
        pal_init(&cache);
        for (x = 0; x < 256; x++, wx += pa, wy += pc)
        {
            u32 px = (u32)(wx >> 8), py = (u32)(wy >> 8), key, idx;
            if (!wrap && (px >= size || py >= size)) { out[x] = 0; continue; }
            px &= mask;
            py &= mask;
            key = (py << 8) | (px >> 3);
            if (key != lastKey)
            {
                u32 a;
                entry = hds2d_bg16(e, mapBase + ((py >> 3) * (size >> 3) + (px >> 3)) * 2u);
                a = charBase + (entry & 0x3FF) * 64u + (((entry & 0x800) ? py ^ 7 : py) & 7) * 8u;
                row = e->bgPage[(a >> 14) & e->bgPageMask] + (a & 0x3FFF);
                lastKey = key;
            }
            idx = row[((entry & 0x400) ? px ^ 7 : px) & 7];
            if (!idx) { out[x] = 0; continue; }
            if (extPal) out[x] = ext_color(e, bg, ((entry >> 12) << 8) | idx);
            else
            {
                pal_bank(e, &cache, idx >> 4);
                out[x] = cache.c[idx];
            }
        }
        return;
    }
    {
        // bitmaps: base in 16 KB steps (no DISPCNT screen base), sizes 128x128 .. 512x512
        static const u16 bw[4] = { 128, 256, 512, 512 }, bh[4] = { 128, 256, 256, 512 };
        u32 sz = (cnt >> 14) & 3, width = bw[sz], height = bh[sz];
        u32 base = ((cnt >> 8) & 31) * 0x4000u;
        int direct = (cnt & 4) != 0;
        for (x = 0; x < 256; x++, w.x += w.pa, w.y += w.pc)
        {
            u32 px = (u32)(w.x >> 8), py = (u32)(w.y >> 8);
            if (!wrap && (px >= width || py >= height)) { out[x] = 0; continue; }
            px &= width - 1;
            py &= height - 1;
            if (direct)
            {
                u32 c = hds2d_bg16(e, base + (py * width + px) * 2u);
                out[x] = (c & 0x8000) ? (hds2d_expand(c) | HDS2D_OPAQUE) : 0;
            }
            else
            {
                u32 idx = hds2d_bg8(e, base + py * width + px);
                out[x] = idx ? std_color(e, idx) : 0;
            }
        }
    }
}

// Large screen bitmap (engine A, mode 6, BG2): 512x1024 or 1024x512, 256 colours, base 0.
static void render_large(Gpu2dEngine *e, u32 *out)
{
    u32 cnt = hds2d_reg16(e, 0xC);
    u32 width = (cnt & 0x4000) ? 1024u : 512u, height = (cnt & 0x4000) ? 512u : 1024u;
    int wrap = (cnt & 0x2000) != 0, x;
    AffineWalk w;
    affine_setup(e, 2, &w);
    for (x = 0; x < 256; x++, w.x += w.pa, w.y += w.pc)
    {
        u32 px = (u32)(w.x >> 8), py = (u32)(w.y >> 8), idx;
        if (!wrap && (px >= width || py >= height)) { out[x] = 0; continue; }
        px &= width - 1;
        py &= height - 1;
        idx = hds2d_bg8(e, py * width + px);
        out[x] = idx ? std_color(e, idx) : 0;
    }
}

static void render_3d(HdsDs *ds, Gpu2dEngine *e, int line, u32 *out)
{
    // (a recorded line rendered later: the 3D line its H-Blank read)
    const u32 *p = e->replaying ? e->replay3d : e->onWorker ? e->given3d : hds_gpu3d_line(ds, line);
    if (e->replaying && p) hds_gpu3d_need(ds, line);   // a GPU frame's pixels: the software render now
    u32 hofs = hds2d_reg16(e, 0x10) & 0x1FF;
    int x;
    if (!p)
    {
        for (x = 0; x < 256; x++) out[x] = 0;
        return;
    }
    // 512-pixel scroll region: the 3D picture, then 256 transparent pixels
    for (x = 0; x < 256; x++)
    {
        u32 sx = ((u32)x + hofs) & 511, c;
        if (sx >= 256) { out[x] = 0; continue; }
        c = p[sx];
        out[x] = HDS_3D_A(c) ? ((c & 0x7FFFFFu) | HDS2D_OPAQUE | HDS2D_3D) : 0;
    }
}

void hds2d_render_bg(HdsDs *ds, Gpu2dEngine *e, int bg, int line)
{
    u32 *out = e->bg[bg];
    u32 cnt = hds2d_reg16(e, 8 + 2 * bg);
    int kind;
    if (bg == 0 && e->id == 0 && (hds2d_reg32(e, 0) & 8))
    {
        HDS2D_PROF(prof, e, 3, HDS_PROF_2D_3DBG);
        render_3d(ds, e, line, out);   // no mosaic on the 3D layer
        HDS_PROF_END(prof);
        return;
    }
    kind = hds2d_bg_kind(e, bg);
    switch (kind)
    {
    case HDS2D_BG_TEXT:
        {
            HDS2D_PROF(prof, e, 3, HDS_PROF_2D_TEXT);
            render_text(e, bg, line, out);
            HDS_PROF_END(prof);
        }
        break;
    case HDS2D_BG_AFFINE:
        {
            HDS2D_PROF(prof, e, 3, HDS_PROF_2D_AFFINE);
            render_affine(e, bg, out);
            HDS_PROF_END(prof);
        }
        break;
    case HDS2D_BG_EXT:
        {
            HDS2D_PROF(prof, e, 3, (cnt & 0x80) ? HDS_PROF_2D_BITMAP : HDS_PROF_2D_EXT);
            render_ext(e, bg, out);
            HDS_PROF_END(prof);
        }
        break;
    case HDS2D_BG_LARGE:
        {
            HDS2D_PROF(prof, e, 3, HDS_PROF_2D_BITMAP);
            render_large(e, out);
            HDS_PROF_END(prof);
        }
        break;
    default:
        {
            int x;
            for (x = 0; x < 256; x++) out[x] = 0;
        }
        return;
    }
    // horizontal mosaic: each block shows the colour of its left-most pixel
    if (cnt & 0x40)
    {
        int hs = (int)(hds2d_reg16(e, 0x4C) & 15) + 1, x, n = 0;
        u32 held = 0;
        if (hs > 1)
            for (x = 0; x < 256; x++)
            {
                if (n == 0) held = out[x];
                else out[x] = held;
                if (++n == hs) n = 0;
            }
    }
}
