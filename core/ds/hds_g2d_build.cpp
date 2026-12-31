// HarissaDS - 2D engines on a GPU: the data a deferred frame (hds_g2d.h) is
// rendered from. The per-line parameters repeat the software renderer's
// per-line set-up (hds_gpu2d.cpp compose_pixels, hds_gpu2d_bg.cpp, the
// windows), the OBJ quads its OBJ evaluation (hds_gpu2d_obj.cpp
// render_obj_line); the per-pixel work is the kernel's (hds_g2d_kernel.hlsl).
// Everything is written as 32-bit words, write-only (the destination may be
// write-combined texture memory), and integers go out with the bias of
// hds_g2d_i: no int-to-float conversion (a load-hit-store on Xenon).
#include "hds_gpu2d.h"

#include <string.h>

#include "../common/hds_endian.h"

// ---------------------------------------------------------------------------
// Raw float words: 1 / 2^k exactly, and 1 / n for n = 1..16 (correctly
// rounded; the kernel only floors values far from integers with them).

static u32 rcp_pow2(u32 v)
{
    u32 k = 0;
    while ((1u << k) < v && k < 30) k++;
    return (127u - k) << 23;
}

static u32 s_rcpSmall[17];

static u32 rcp_small(int n)
{
    if (!s_rcpSmall[1])
    {
        int i;
        for (i = 1; i <= 16; i++)
        {
            float f = 1.0f / (float)i;
            u32 b;
            memcpy(&b, &f, 4);
            s_rcpSmall[i] = b;
        }
    }
    return s_rcpSmall[n < 1 ? 1 : n > 16 ? 16 : n];
}

// ---------------------------------------------------------------------------
// Upload

static void chunk_info(const HdsG2dFrame *f, int k, int *eng, const u8 **src, u32 *dst, u32 *bytes)
{
    if (k < 32) { *eng = 0; *src = f->e[0].bgPage[k]; *dst = HDS_G2D_T_BG_A + (u32)k * 4096u; *bytes = 0x4000; }
    else if (k < 48) { *eng = 0; *src = f->e[0].objPage[k - 32]; *dst = HDS_G2D_T_OBJ_A + (u32)(k - 32) * 4096u; *bytes = 0x4000; }
    else if (k < 56) { *eng = 1; *src = f->e[1].bgPage[k - 48]; *dst = HDS_G2D_T_BG_B + (u32)(k - 48) * 4096u; *bytes = 0x4000; }
    else if (k < 64) { *eng = 1; *src = f->e[1].objPage[k - 56]; *dst = HDS_G2D_T_OBJ_B + (u32)(k - 56) * 4096u; *bytes = 0x4000; }
    else
    {
        int i = k - 64, e = i / 5, s = i % 5;
        *eng = e;
        *src = s < 4 ? f->e[e].bgExt[s] : f->e[e].objExt;
        *dst = (e ? HDS_G2D_T_EXT_B : HDS_G2D_T_EXT_A) + (u32)s * 2048u;
        *bytes = 0x2000;
    }
}

void hds_g2d_upload_reset(HdsG2dUploadCache *c)
{
    memset(c, 0, sizeof(*c));
}

u32 hds_g2d_upload(HdsG2dUploadCache *c, const HdsG2dFrame *f, u32 *tex)
{
    u32 total = 0, i;
    int k, e;
    for (k = 0; k < HDS_G2D_CHUNKS; k++)
    {
        const u8 *src;
        u32 dst, bytes, gen = 0;
        int eng;
        chunk_info(f, k, &eng, &src, &dst, &bytes);
        if (!f->e[eng].gpu) continue;
        if (src && src >= f->vram && src < f->vram + HDS_VRAM_SIZE) gen = f->pageGen[(u32)(src - f->vram) >> 14];
        if (c->valid && c->src[k] == src && c->gen[k] == gen) continue;
        {
            u32 *d = tex + dst;
            if (src)
                for (i = 0; i < bytes / 4; i++) d[i] = hds_load_le32(src + i * 4);
            else
                for (i = 0; i < bytes / 4; i++) d[i] = 0;
        }
        c->src[k] = src;
        c->gen[k] = gen;
        total += bytes;
    }
    c->valid = 1;
    for (e = 0; e < 2; e++)
    {
        const HdsG2dEngine *ge = &f->e[e];
        u32 *d = tex + HDS_G2D_T_PAL + (u32)e * 256u;
        if (!ge->gpu) continue;
        for (i = 0; i < 256; i++) d[i] = hds_load_le32(ge->pal + i * 4);
        total += 1024;
        // the frame's earlier BG palettes (lines' palSlot)
        for (k = 0; k < ge->palSnaps; k++)
        {
            const u8 *s = ge->palSnap + (u32)k * 0x400u;
            d = tex + HDS_G2D_T_PALSNAP + (u32)e * (HDS_G2D_PAL_SNAPS * 128u) + (u32)k * 128u;
            for (i = 0; i < 128; i++) d[i] = hds_load_le32(s + i * 4);
            total += 512;
        }
        // its earlier OBJ palettes (lines' objPalSlot)
        d = tex + HDS_G2D_T_OBJPALSNAP + (u32)e * (HDS_G2D_OBJPAL_SNAPS * 128u);
        for (i = 0; i < (u32)ge->objPalSnaps * 128u; i++) d[i] = hds_load_le32(ge->objPalSnap + i * 4);
        total += (u32)ge->objPalSnaps * 512u;
        // and its earlier BG extended palettes (lines' extSlot)
        for (k = 0; k < ge->extSnaps * 4; k++)
        {
            const u8 *s = ge->extSnap + (u32)k * 0x2000u;
            if (!((ge->extAvail[k >> 2] >> (k & 3)) & 1)) continue;
            d = tex + HDS_G2D_T_EXTSNAP + (u32)e * (HDS_G2D_EXT_SNAPS * 8192u) + (u32)k * 2048u;
            for (i = 0; i < 2048; i++) d[i] = hds_load_le32(s + i * 4);
            total += 0x2000;
        }
    }
    return total;
}

// ---------------------------------------------------------------------------
// Line table (texel layout: hds_g2d_kernel.hlsl "Line table")

static HDS_INLINE u32 lr16(const HdsG2dLine *r, u32 off) { return (r->regs[off >> 2] >> ((off & 2) * 8)) & 0xFFFF; }

// hds_g2d_i through a table for the common small values (most fields; the
// conversion's branches are the line table's main cost)
#define FTAB_LO 512
#define FTAB_N 2048
static u32 s_ftab[FTAB_N];
static int s_ftabReady;

static void ftab_init(void)
{
    int i;
    for (i = 0; i < FTAB_N; i++) s_ftab[i] = hds_g2d_i(i - FTAB_LO);
    s_ftabReady = 1;
}

static HDS_INLINE u32 fbits(s32 v)
{
    u32 k = (u32)(v + FTAB_LO);
    return k < FTAB_N ? s_ftab[k] : hds_g2d_i(v);
}

static HDS_INLINE void put4(u32 *t, s32 a, s32 b, s32 c, s32 d)
{
    t[0] = fbits(a);
    t[1] = fbits(b);
    t[2] = fbits(c);
    t[3] = fbits(d);
}

static HDS_INLINE void putraw(u32 *t, u32 a, u32 b, u32 c, u32 d)
{
    t[0] = a;
    t[1] = b;
    t[2] = c;
    t[3] = d;
}

static int min16(int v) { return v > 16 ? 16 : v; }

// Window mode for the kernel: 0 never inside, 1 inside [x1, x2), 2 inside x >= x1 or x < x2 (hds2d_win_x)
static void win_params(u32 winh, int on, s32 *mode, s32 *x1, s32 *x2)
{
    *x1 = (s32)((winh >> 8) & 0xFF);
    *x2 = (s32)(winh & 0xFF);
    if (*x2 == 0) *x2 = 256;
    if (!on || (winh & 0xFFFF) == 0) *mode = 0;
    else *mode = *x1 <= *x2 ? 1 : 2;
}

static const u8 s_kind[8][4] = {
    { HDS2D_BG_TEXT, HDS2D_BG_TEXT, HDS2D_BG_TEXT, HDS2D_BG_TEXT },
    { HDS2D_BG_TEXT, HDS2D_BG_TEXT, HDS2D_BG_TEXT, HDS2D_BG_AFFINE },
    { HDS2D_BG_TEXT, HDS2D_BG_TEXT, HDS2D_BG_AFFINE, HDS2D_BG_AFFINE },
    { HDS2D_BG_TEXT, HDS2D_BG_TEXT, HDS2D_BG_TEXT, HDS2D_BG_EXT },
    { HDS2D_BG_TEXT, HDS2D_BG_TEXT, HDS2D_BG_AFFINE, HDS2D_BG_EXT },
    { HDS2D_BG_TEXT, HDS2D_BG_TEXT, HDS2D_BG_EXT, HDS2D_BG_EXT },
    { HDS2D_BG_TEXT, HDS2D_BG_NONE, HDS2D_BG_LARGE, HDS2D_BG_NONE },
    { HDS2D_BG_TEXT, HDS2D_BG_TEXT, HDS2D_BG_NONE, HDS2D_BG_NONE },
};

// kernel BG kinds
enum { K_OFF = 0, K_TEXT, K_AFFINE, K_EXTTILE, K_BMP256, K_BMPDIRECT, K_LARGE, K_3D };

// BG extended palette slot `slot` as line r read it: allocated or not
static HDS_INLINE int ext_avail(const HdsG2dEngine *ge, const HdsG2dLine *r, int slot)
{
    return r->extSlot ? (ge->extAvail[r->extSlot - 1] >> slot) & 1 : ge->bgExt[slot] != 0;
}

static void bg_params(const HdsG2dEngine *ge, int eng, const HdsG2dLine *r, int line, int bg, u32 *t)
{
    u32 dispcnt = r->regs[0], cnt = lr16(r, 8 + 2 * (u32)bg), mos = lr16(r, 0x4C);
    int is3d = bg == 0 && eng == 0 && (dispcnt & 8);
    int kind = (eng == 1 && (dispcnt & 7) == 6) ? (int)HDS2D_BG_NONE : (int)s_kind[dispcnt & 7][bg];
    int hs = 1;
    u32 extT = r->extSlot ? HDS_G2D_T_EXTSNAP + (u32)eng * (HDS_G2D_EXT_SNAPS * 8192u) + (u32)(r->extSlot - 1) * 8192u
                          : eng ? HDS_G2D_T_EXT_B : HDS_G2D_T_EXT_A;
    u32 *h = t, *k1 = t + 4, *k2 = t + 8, *k3 = t + 12, *rw = t + 16;
    u32 mapBase = ((cnt >> 8) & 31) * 0x800u, charBase = ((cnt >> 2) & 15) * 0x4000u;
    put4(h, K_OFF, 0, 1, 0);
    put4(k1, 0, 0, 0, 0);
    put4(k2, 0, 0, 0, 0);
    put4(k3, 0, 0, 0, 0);
    putraw(rw, rcp_small(1), 0, 0, 0);
    if (!(dispcnt & (0x100u << bg))) return;
    if (!is3d && kind == HDS2D_BG_NONE) return;
    if (is3d)
    {
        put4(h, K_3D, (s32)(cnt & 3), 1, 0);
        put4(k1, (s32)(lr16(r, 0x10) & 0x1FF), r->line3d ? 1 : 0, 0, 0);
        return;
    }
    if (cnt & 0x40) hs = (int)(mos & 15) + 1;
    putraw(rw, rcp_small(hs), 0, 0, 0);
    if (eng == 0)
    {
        mapBase += ((dispcnt >> 27) & 7) * 0x10000u;
        charBase += ((dispcnt >> 24) & 7) * 0x10000u;
    }
    if (kind == HDS2D_BG_TEXT)
    {
        u32 hofs = lr16(r, 0x10 + 4 * (u32)bg) & 0x1FF, vofs = lr16(r, 0x12 + 4 * (u32)bg) & 0x1FF;
        u32 wmask = (cnt & 0x4000) ? 511 : 255, hmask = (cnt & 0x8000) ? 511 : 255, y, rowBase;
        int c256 = (cnt & 0x80) != 0, extPal = c256 && (dispcnt & 0x40000000u);
        int slot = (bg < 2 && (cnt & 0x2000)) ? bg + 2 : bg, l = line;
        if (cnt & 0x40) l -= r->bgMosV;
        y = ((u32)l + vofs) & hmask;
        rowBase = mapBase + ((y >> 8) * ((wmask + 1) >> 8)) * 0x800u + ((y >> 3) & 31) * 64u;
        put4(h, K_TEXT, (s32)(cnt & 3), hs, ext_avail(ge, r, slot));
        put4(k1, (s32)rowBase, (s32)(wmask + 1), (s32)hofs, (s32)charBase);
        put4(k2, (s32)(y & 7), c256, extPal, (s32)(extT + (u32)slot * 2048u));
        rw[1] = rcp_pow2(wmask + 1);
        return;
    }
    {
        // affine walks (affine_setup)
        int i = bg - 2;
        u32 base = 0x20 + 0x10 * (u32)i;
        s32 pa = (s16)lr16(r, base), pb = (s16)lr16(r, base + 2), pc = (s16)lr16(r, base + 4), pd = (s16)lr16(r, base + 6);
        s32 x = r->refX[i], yv = r->refY[i];
        int wrap = (cnt & 0x2000) != 0;
        if (cnt & 0x40)
        {
            x -= pb * r->bgMosV;
            yv -= pd * r->bgMosV;
        }
        put4(k1, x >> 8, x & 255, yv >> 8, yv & 255);
        if (kind == HDS2D_BG_AFFINE || (kind == HDS2D_BG_EXT && !(cnt & 0x80)))
        {
            u32 size = 128u << ((cnt >> 14) & 3);
            int ext = kind == HDS2D_BG_EXT;
            put4(h, ext ? K_EXTTILE : K_AFFINE, (s32)(cnt & 3), hs, ext && ext_avail(ge, r, bg));
            put4(k2, pa, pc, (s32)size, wrap);
            put4(k3, (s32)mapBase, (s32)charBase, ext && (dispcnt & 0x40000000u) ? 1 : 0, (s32)(extT + (u32)bg * 2048u));
            rw[1] = rcp_pow2(size);
            return;
        }
        if (kind == HDS2D_BG_EXT)
        {
            static const u16 bw[4] = { 128, 256, 512, 512 }, bh[4] = { 128, 256, 256, 512 };
            u32 sz = (cnt >> 14) & 3;
            put4(h, (cnt & 4) ? K_BMPDIRECT : K_BMP256, (s32)(cnt & 3), hs, 0);
            put4(k2, pa, pc, bw[sz], wrap);
            put4(k3, (s32)(((cnt >> 8) & 31) * 0x4000u), bh[sz], 0, 0);
            rw[1] = rcp_pow2(bw[sz]);
            rw[2] = rcp_pow2(bh[sz]);
            return;
        }
        {
            // large bitmap (engine A, mode 6, BG2)
            u32 width = (cnt & 0x4000) ? 1024u : 512u, height = (cnt & 0x4000) ? 512u : 1024u;
            put4(h, K_LARGE, (s32)(cnt & 3), hs, 0);
            put4(k2, pa, pc, (s32)width, wrap);
            put4(k3, 0, (s32)height, 0, 0);
            rw[1] = rcp_pow2(width);
            rw[2] = rcp_pow2(height);
        }
    }
}

// Engine A's 3D lines (the software render's) into the 3D layer texture.
u32 hds_g2d_upload_3d(const HdsG2dFrame *f, u32 *tex, u32 pitchWords)
{
    const HdsG2dEngine *ge = &f->e[0];
    u32 total = 0;
    int y, i;
    if (!ge->gpu || f->gpu3d) return 0;
    for (y = 0; y < 192; y++)
    {
        const u32 *p = ge->lines[y].line3d;
        u32 *d = tex + (u32)y * pitchWords;
        if (!p) continue;   // (the line table says the line has none)
        for (i = 0; i < 256; i++) d[i] = p[i];
        total += 1024;
    }
    return total;
}

void hds_g2d_build_lines(const HdsG2dFrame *f, int eng, u32 *tex)
{
    const HdsG2dEngine *ge = &f->e[eng];
    u32 bgSize = (u32)ge->nbg * 0x4000u;
    int y, b;
    if (!s_ftabReady) ftab_init();
    for (y = 0; y < 192; y++)
    {
        const HdsG2dLine *r = &ge->lines[y];
        u32 *t = tex + ((u32)y * HDS_G2D_LINE_W + (u32)eng * 32u) * 4u;
        u32 dispcnt = r->regs[0];
        u32 bld = lr16(r, 0x50), bldAlpha = lr16(r, 0x52), bldy = lr16(r, 0x54), master = lr16(r, 0x6C);
        int effect = (int)((bld >> 6) & 3), dmode = (int)((dispcnt >> 16) & 3), mode, mm = (int)((master >> 14) & 3);
        int mf = min16((int)(master & 31)), plain = (bld & 0x3F00) == 0 && (effect < 2 || (bld & 0x3F) == 0);
        u32 winEn = (dispcnt >> 13) & 7, winin = lr16(r, 0x48), winout = lr16(r, 0x4A);
        u32 layersOn = ((dispcnt >> 8) & 0x1F) | 0x20;
        s32 w0m, w0a, w0b, w1m, w1a, w1b;
        u32 palT;
        if (eng) dmode &= 1;
        if (!(r->powcnt1 & (eng ? 0x200 : 0x2))) dmode = 0;
        mode = dmode == 0 ? 0 : (dispcnt & 0x80) ? 1 : 2;
        if ((mm != 1 && mm != 2) || mf == 0) mm = 0;
        put4(t, mode, mm, mf, plain);
        put4(t + 4, effect, min16((int)(bldAlpha & 31)), min16((int)((bldAlpha >> 8) & 31)), min16((int)(bldy & 31)));
        put4(t + 8, (s32)(bld & 0x3F), (s32)((bld >> 8) & 0x3F), (s32)(eng ? HDS_G2D_T_BG_B : HDS_G2D_T_BG_A), (s32)bgSize);
        win_params(lr16(r, 0x40), winEn && (winEn & 1) && r->winV[0], &w0m, &w0a, &w0b);
        win_params(lr16(r, 0x42), winEn && (winEn & 2) && r->winV[1], &w1m, &w1a, &w1b);
        put4(t + 12, w0m, w0a, w0b, (s32)(winin & 0x3F & layersOn));
        put4(t + 16, w1m, w1a, w1b, (s32)((winin >> 8) & 0x3F & layersOn));
        palT = r->palSlot ? HDS_G2D_T_PALSNAP + (u32)eng * (HDS_G2D_PAL_SNAPS * 128u) + (u32)(r->palSlot - 1) * 128u
                          : HDS_G2D_T_PAL + (u32)eng * 256u;
        if (!winEn)
            put4(t + 20, 0, 0, (s32)layersOn, (s32)palT);
        else
            put4(t + 20, (winEn & 4) ? 1 : 0, (s32)((winout >> 8) & 0x3F & layersOn), (s32)(winout & 0x3F & layersOn), (s32)palT);
        put4(t + 24, 0, 0, 0, 0);   // (was the 3D lines texel: they have their own texture now)
        putraw(t + 28, rcp_pow2(bgSize), 0, 0, 0);
        for (b = 0; b < 4; b++) bg_params(ge, eng, r, y, b, t + 32 + (u32)b * 20u);
    }
}

// ---------------------------------------------------------------------------
// OBJ quads (render_obj_line's evaluation, one quad per OBJ and run of lines)

// Line l's OBJs are evaluated during line l - 1 with that line's registers
// (line 0: at line 0); their state, as far as it matters to the quads.
struct ObjSeg
{
    u32 dispcnt;        // DISPCNT bits OBJs use
    int palSlot;        // their palette (HdsG2dLine.objPalSlot)
    int oamSlot;        // their attributes (.oamSlot)
    int mosaicOn;       // OBJ mosaic: horizontal size > 1, or the vertical counter not 0
};

static void obj_seg(const HdsG2dEngine *ge, int line, ObjSeg *s)
{
    const HdsG2dLine *r = &ge->lines[line ? line - 1 : 0];
    u32 mos = lr16(r, 0x4C);
    s->dispcnt = r->regs[0] & 0x80701070u;
    s->palSlot = r->objPalSlot;
    s->oamSlot = r->oamSlot;
    s->mosaicOn = ((mos >> 8) & 15) != 0 || (line ? r->objMosPost : 0) != 0;
}

// obj_mapping (hds_gpu2d_obj.cpp)
static int obj_map(int eng, u32 dispcnt, int mode, int c256, int w, u32 name, u32 *base, u32 *stride, u32 *vmask)
{
    if (mode == 3)
    {
        if (dispcnt & 0x40)
        {
            u32 boundary;
            if (dispcnt & 0x20) return 0;
            boundary = (eng == 0 && (dispcnt & 0x400000)) ? 256u : 128u;
            *base = name * boundary;
            *vmask = boundary * 1024u - 1;
            *stride = (u32)w * 2u;
        }
        else
        {
            u32 maskX = (dispcnt & 0x20) ? 0x1Fu : 0x0Fu;
            *base = (name & maskX) * 0x10u + (name & ~maskX) * 0x80u;
            *stride = (dispcnt & 0x20) ? 512u : 256u;
            *vmask = 0x1FFFF;
        }
        return 1;
    }
    if (dispcnt & 0x10)
    {
        u32 boundary = 32u << ((dispcnt >> 20) & 3);
        *base = name * boundary;
        *stride = (u32)(w >> 3) * (c256 ? 64u : 32u);
        *vmask = boundary * 1024u - 1;
    }
    else
    {
        *base = (c256 ? (name & ~1u) : name) * 32u;
        *stride = 32u * 32u;
        *vmask = 0x7FFF;
    }
    return 1;
}

static u32 *emit_quad(u32 *o, const u32 *attr, int x0, int x1, int y0, int y1, int key)
{
    // corners a quarter pixel before the pixel edges: inside for either pixel-centre convention
    s32 qx[4], qy[4];
    int v;
    qx[0] = qx[3] = x0 * 4 - 1;
    qx[1] = qx[2] = x1 * 4 - 1;
    qy[0] = qy[1] = y0 * 4 - 1;
    qy[2] = qy[3] = y1 * 4 - 1;
    for (v = 0; v < 4; v++, o += HDS_G2D_VTX_WORDS)
    {
        put4(o, qx[v], qy[v], key, 0);
        memcpy(o + 4, attr, 24 * 4);
    }
    return o;
}

// The quads of the OBJs drawn in `window` mode (mode 2) or not, over lines
// [l0, l1). Returns the new count, -1 / -2 as hds_g2d_build_objs.
static int seg_quads(const HdsG2dEngine *ge, int eng, const ObjSeg *s, int l0, int l1, int window, u32 *out, int n, int max)
{
    int i;
    const u8 *oam = s->oamSlot ? ge->oamSnap + (u32)(s->oamSlot - 1) * 0x400u : ge->oam;
    u32 objT = eng ? HDS_G2D_T_OBJ_B : HDS_G2D_T_OBJ_A, viewSize = (u32)ge->nobj * 0x4000u;
    // the shader reads OBJ colours at +200h: a snapshot holds that half only
    u32 palT = s->palSlot ? HDS_G2D_T_OBJPALSNAP + (u32)eng * (HDS_G2D_OBJPAL_SNAPS * 128u) + (u32)(s->palSlot - 1) * 128u - 128u
                          : HDS_G2D_T_PAL + (u32)eng * 256u;
    if (!(s->dispcnt & 0x1000)) return n;   // OBJ layer off: nothing rendered
    for (i = 0; i < 128; i++)
    {
        const u8 *a = oam + i * 8;
        u32 a0 = hds_load_le16(a), a1 = hds_load_le16(a + 2), a2 = hds_load_le16(a + 4), base, stride, vmask, vmod;
        int affine = (a0 & 0x100) != 0, shape = (int)(a0 >> 14), w, h, bw, bh, mode, c256, prio, pal, ox, oy, xs, xe, k;
        u32 attr[24];
        if (!affine && (a0 & 0x200)) continue;
        if (shape == 3) continue;
        mode = (int)((a0 >> 10) & 3);
        if ((mode == 2) != (window != 0)) continue;
        hds2d_obj_size(shape, (int)(a1 >> 14), &w, &h);
        bw = w;
        bh = h;
        if (affine && (a0 & 0x200)) { bw *= 2; bh *= 2; }
        c256 = (a0 & 0x2000) != 0;
        prio = (int)((a2 >> 10) & 3);
        pal = (int)(a2 >> 12);
        if (mode == 3)
        {
            c256 = 0;
            if (pal == 0) continue;   // bitmap OBJ with alpha 0: not displayed
        }
        if (!obj_map(eng, s->dispcnt, mode, c256, w, a2 & 0x3FF, &base, &stride, &vmask)) continue;
        vmod = vmask + 1 < viewSize ? vmask + 1 : viewSize;
        ox = (int)(a1 & 0x1FF);
        if (ox >= 256) ox -= 512;
        oy = (int)(a0 & 0xFF);
        xs = ox < 0 ? 0 : ox;
        xe = ox + bw > 256 ? 256 : ox + bw;
        if (xs >= xe) continue;
        for (k = 0; k < 2; k++)
        {
            // lines l with (l - oy) & 0xFF < bh: [oy, oy + bh) and, wrapped, [oy - 256, oy + bh - 256)
            int y0 = oy - 256 * k, y1 = y0 + bh;
            if (y0 < l0) y0 = l0;
            if (y1 > l1) y1 = l1;
            if (y0 >= y1) continue;
            if ((a0 & 0x1000) && s->mosaicOn) return -1;
            if (n >= max) return -2;
            if (out)
            {
                int flags = (affine ? 1 : 0) | ((!affine && (a1 & 0x1000)) ? 2 : 0) | ((!affine && (a1 & 0x2000)) ? 4 : 0) |
                            (c256 ? 8 : 0) | ((s->dispcnt & 0x80000000u) ? 16 : 0) | (ge->objExt ? 32 : 0);
                const u8 *p = oam + ((a1 >> 9) & 31) * 32;
                s32 pa = affine ? (s16)hds_load_le16(p + 6) : 0, pb = affine ? (s16)hds_load_le16(p + 14) : 0;
                s32 pc = affine ? (s16)hds_load_le16(p + 22) : 0, pd = affine ? (s16)hds_load_le16(p + 30) : 0;
                put4(attr, ox, oy, w, h);
                put4(attr + 4, bw, bh, mode, flags);
                put4(attr + 8, pa, pb, pc, pd);
                put4(attr + 12, (s32)base, (s32)stride, (s32)vmod, pal);
                put4(attr + 16, (s32)objT, (s32)palT,
                     (s32)((eng ? HDS_G2D_T_EXT_B : HDS_G2D_T_EXT_A) + 4u * 2048u),
                     prio | (mode == 1 ? 4 : 0) | (mode == 3 ? 8 : 0) | (pal << 4));
                putraw(attr + 20, rcp_pow2(vmod), 0, 0, 0);
                emit_quad(out + (u32)n * 4u * HDS_G2D_VTX_WORDS, attr, xs, xe, y0, y1, prio * 128 + i);
            }
            n++;
        }
    }
    return n;
}

int hds_g2d_build_objs(const HdsG2dFrame *f, int eng, u32 *out, int maxQuads, int *nWindow)
{
    const HdsG2dEngine *ge = &f->e[eng];
    int pass, n = 0, nColour = 0;
    if (!s_ftabReady) ftab_init();
    for (pass = 0; pass < 2; pass++)
    {
        int l0 = 0;
        while (l0 < 192)
        {
            ObjSeg s, t;
            int l1 = l0 + 1;
            obj_seg(ge, l0, &s);
            while (l1 < 192)
            {
                obj_seg(ge, l1, &t);
                if (t.dispcnt != s.dispcnt || t.palSlot != s.palSlot || t.oamSlot != s.oamSlot || t.mosaicOn != s.mosaicOn) break;
                l1++;
            }
            n = seg_quads(ge, eng, &s, l0, l1, pass, out, n, maxQuads);
            if (n < 0) return n;
            l0 = l1;
        }
        if (pass == 0) nColour = n;
    }
    if (nWindow) *nWindow = n - nColour;
    return n;
}

int hds_g2d_bg_mask(const HdsG2dFrame *f, int eng)
{
    const HdsG2dEngine *ge = &f->e[eng];
    int y, b, mask = 0;
    for (y = 0; y < 192; y++)
    {
        const HdsG2dLine *r = &ge->lines[y];
        u32 dispcnt = r->regs[0];
        int dmode = (int)((dispcnt >> 16) & 3);
        if (eng) dmode &= 1;
        if (!(r->powcnt1 & (eng ? 0x200 : 0x2)) || dmode == 0 || (dispcnt & 0x80)) continue;   // white: no layer read
        for (b = 0; b < 4; b++)
        {
            int is3d = b == 0 && eng == 0 && (dispcnt & 8);
            int kind = (eng == 1 && (dispcnt & 7) == 6) ? (int)HDS2D_BG_NONE : (int)s_kind[dispcnt & 7][b];
            if ((dispcnt & (0x100u << b)) && (is3d || kind != HDS2D_BG_NONE)) mask |= 1 << b;
        }
    }
    return mask;
}
