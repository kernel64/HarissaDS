// HarissaDS - 2D engines A and B: line driver, VRAM views, windows, layer
// compositing and colour special effects, display modes (off, graphics,
// VRAM display, main memory display FIFO), display capture, master
// brightness and the POWCNT1 screen assignment.
//
// Written from GBATEK: "DS Video", "DS Video Stuff", "DS Video BG Modes /
// Control", "DS Window Glitches", "LCD I/O Window Feature", "LCD I/O Color
// Special Effects", "DS Video Capture and Main Memory Display Mode",
// "DS Memory Control - VRAM", "DS 3D Final 2D Output", "DS Power Control".
// Choices where GBATEK is silent follow the reference's observed output; they
// are listed in docs/REFERENCE.md (decisions log).
#include "hds_gpu2d.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "hds_state.h"
#include "../common/hds_atomic.h"
#include "../common/hds_endian.h"
#include "../common/hds_log.h"
#include "../common/hds_prof.h"
#include "../common/hds_thread.h"

static HdsGpu2d *G(HdsDs *ds) { return (HdsGpu2d *)ds->gpu2d; }

// ---------------------------------------------------------------------------
// Pure colour helpers (18-bit colours, 6-bit channels)

static HDS_INLINE int clamp16(int v) { return v > 16 ? 16 : v; }

u32 hds2d_blend(u32 a, u32 b, int eva, int evb)
{
    u32 r = 0;
    int k;
    eva = clamp16(eva);
    evb = clamp16(evb);
    for (k = 0; k < 18; k += 6)
    {
        int v = ((int)((a >> k) & 63) * eva + (int)((b >> k) & 63) * evb + 8) >> 4;
        if (v > 63) v = 63;
        r |= (u32)v << k;
    }
    return r;
}

u32 hds2d_brighten(u32 a, int evy)
{
    u32 r = 0;
    int k;
    evy = clamp16(evy);
    for (k = 0; k < 18; k += 6)
    {
        int c = (int)((a >> k) & 63);
        r |= (u32)(c + (((63 - c) * evy + 8) >> 4)) << k;
    }
    return r;
}

u32 hds2d_darken(u32 a, int evy)
{
    u32 r = 0;
    int k;
    evy = clamp16(evy);
    for (k = 0; k < 18; k += 6)
    {
        int c = (int)((a >> k) & 63);
        r |= (u32)(c - ((c * evy + 7) >> 4)) << k;
    }
    return r;
}

u32 hds2d_master(u32 c, u32 reg)
{
    u32 mode = (reg >> 14) & 3, r = 0;
    int f = clamp16((int)(reg & 31)), k;
    if ((mode != 1 && mode != 2) || f == 0) return c;
    for (k = 0; k < 18; k += 6)
    {
        int v = (int)((c >> k) & 63);
        if (mode == 1) v += ((63 - v) * f) >> 4;
        else v -= (v * f) >> 4;
        r |= (u32)v << k;
    }
    return r;
}

u32 hds2d_capture_blend(u32 a, u32 b, int eva, int evb)
{
    u32 r = 0;
    int k, aa = (a >> 15) & 1, ab = (b >> 15) & 1;
    eva = clamp16(eva);
    evb = clamp16(evb);
    for (k = 0; k < 15; k += 5)
    {
        int v = ((int)((a >> k) & 31) * aa * eva + (int)((b >> k) & 31) * ab * evb) >> 4;
        if (v > 31) v = 31;
        r |= (u32)v << k;
    }
    if ((aa && eva > 0) || (ab && evb > 0)) r |= 0x8000;
    return r;
}

// X1 = 0 is the left edge, X2 = 0 the right edge (256); X1 = X2 = 0 shows
// nothing (GBATEK "DS Window Glitches"). X1 > X2 wraps around the line.
int hds2d_win_x(u32 winh, int x)
{
    int x1 = (int)((winh >> 8) & 0xFF), x2 = (int)(winh & 0xFF);
    if (x2 == 0) x2 = 256;
    if (x1 == 0 && x2 == 256 && (winh & 0xFFFF) == 0) return 0;
    if (x1 <= x2) return x >= x1 && x < x2;
    return x >= x1 || x < x2;
}

// Only the lower 8 bits of the line (0-262) are compared with Y1 / Y2.
int hds2d_win_v(int active, u32 winv, int line)
{
    int y1 = (int)((winv >> 8) & 0xFF), y2 = (int)(winv & 0xFF), l = line & 0xFF;
    if (l == y2) active = 0;
    else if (l == y1) active = 1;
    return active;
}

// ---------------------------------------------------------------------------
// VRAM views

static const u8 *bank_page(HdsDs *ds, int page, int b)
{
    // (banks are mapped at multiples of their size: see hds_vram_remap)
    return ds->vram + ds->vramBankOffset[b] + (((u32)page << 14) & (ds->vramBankSize[b] - 1));
}

static const u8 *resolve_page(HdsDs *ds, HdsGpu2d *g, const u16 *table, int page, u8 *merge, int *merged)
{
    u16 mask = table[page];
    int b, n = 0;
    const u8 *one = g->zero;
    if (!mask) return g->zero;
    for (b = 0; b < 9; b++)
        if (mask & (1u << b)) { one = bank_page(ds, page, b); n++; }
    if (n == 1) return one;
    *merged = 1;
    memset(merge, 0, 0x4000);
    for (b = 0; b < 9; b++)
        if (mask & (1u << b))
        {
            const u8 *p = bank_page(ds, page, b);
            int i;
            for (i = 0; i < 0x4000; i++) merge[i] |= p[i];
        }
    return merge;
}

// Extended palette slots are not CPU-mapped: they come from VRAMCNT directly
// (GBATEK "DS Memory Control - VRAM").
static const u8 *ext_slot(HdsDs *ds, HdsGpu2d *g, int engine, int kind, int slot, int *merged)
{
    // up to 3 sources per slot: (bank, offset)
    int src[3], off[3], n = 0, b;
    for (b = 4; b <= 8; b++)
    {
        u8 c = ds->vramcnt[b];
        u32 mst = c & 7, ofs = (c >> 3) & 3;
        if (!(c & 0x80)) continue;
        if (b >= 7) mst &= 3;
        if (engine == 0 && kind == 0)
        {
            if (b == 4 && mst == 4) { src[n] = b; off[n] = slot * 0x2000; n++; }
            if ((b == 5 || b == 6) && mst == 4 && (int)(ofs & 1) == (slot >> 1))
            { src[n] = b; off[n] = (slot & 1) * 0x2000; n++; }
        }
        else if (engine == 0 && kind == 1)
        {
            if ((b == 5 || b == 6) && mst == 5) { src[n] = b; off[n] = 0; n++; }
        }
        else if (engine == 1 && kind == 0)
        {
            if (b == 7 && mst == 2) { src[n] = b; off[n] = slot * 0x2000; n++; }
        }
        else
        {
            if (b == 8 && mst == 3) { src[n] = b; off[n] = 0; n++; }
        }
        if (n == 3) break;
    }
    if (n == 0) return 0;
    if (n == 1) return ds->vram + ds->vramBankOffset[src[0]] + off[0];
    *merged = 1;
    {
        u8 *m = g->extMerge[engine][kind ? 4 : slot];
        int i, k;
        memset(m, 0, 0x2000);
        for (k = 0; k < n; k++)
        {
            const u8 *p = ds->vram + ds->vramBankOffset[src[k]] + off[k];
            for (i = 0; i < 0x2000; i++) m[i] |= p[i];
        }
        return m;
    }
}

// The views only change with the mapping (VRAMCNT: hds_vram_remap), except
// pages several banks share, whose merged contents follow VRAM: then they are
// resolved again at every line.
static void resolve_vram(HdsDs *ds, HdsGpu2d *g, Gpu2dEngine *e)
{
    const u16 *bg = e->id ? ds->vramBgB : ds->vramBgA, *obj = e->id ? ds->vramObjB : ds->vramObjA;
    int nbg = e->id ? 8 : 32, nobj = e->id ? 8 : 16, p, merged = 0;
    if (e->viewValid && e->viewGen == ds->vramGen) return;
    for (p = 0; p < nbg; p++) e->bgPage[p] = resolve_page(ds, g, bg, p, g->merge[e->id][p], &merged);
    for (p = 0; p < nobj; p++) e->objPage[p] = resolve_page(ds, g, obj, p, g->merge[e->id][32 + p], &merged);
    e->bgPageMask = (u32)nbg - 1;
    e->objPageMask = (u32)nobj - 1;
    for (p = 0; p < 4; p++) e->bgExt[p] = ext_slot(ds, g, e->id, 0, p, &merged);
    e->objExt = ext_slot(ds, g, e->id, 1, 0, &merged);
    e->viewValid = !merged;
    e->viewGen = ds->vramGen;
}

// A bank A-D as LCDC memory (VRAM display, capture), NULL when not allocated to LCDC.
static u8 *lcdc_bank(HdsDs *ds, int b)
{
    if ((ds->vramcnt[b] & 0x87) != 0x80) return 0;
    return ds->vram + ds->vramBankOffset[b];
}

// ---------------------------------------------------------------------------
// State

static s32 ref28(u32 v) { return (s32)(v << 4) >> 4; }

static void reload_ref(Gpu2dEngine *e, int i, int which)
{
    u32 base = 0x28 + 0x10 * (u32)i;
    if (which & 1) e->refX[i] = ref28(hds2d_reg32(e, base));
    if (which & 2) e->refY[i] = ref28(hds2d_reg32(e, base + 4));
}

void hds_gpu2d_reset(HdsDs *ds)
{
    HdsGpu2d *g = G(ds);
    int i;
    if (!g)
    {
        g = (HdsGpu2d *)calloc(1, sizeof(HdsGpu2d));
        ds->gpu2d = g;
        if (!g) return;
    }
    hds_gpu2d_sync(ds);
    {
        struct Gpu2dWorker *w = g->worker;
        int failed = g->workerFailed;
        memset(g, 0, sizeof(*g));
        g->worker = w;
        g->workerFailed = failed;
    }
    for (i = 0; i < 2; i++)
    {
        Gpu2dEngine *e = &g->e[i];
        e->id = i;
        e->regs = i ? ds->io2dB : ds->io2dA;
        e->pal = ds->palette + (i ? 0x400 : 0);
        e->oam = ds->oam + (i ? 0x400 : 0);
        e->objLine = -1;
        reload_ref(e, 0, 3);
        reload_ref(e, 1, 3);
    }
    memset(ds->screen, 0, sizeof(ds->screen));
    for (i = 0; i < HDS_G2D_BANK_PAGES; i++) ds->vramPageGen[i]++;   // VRAM may have been replaced
    for (i = 0; i < (HDS_VRAM_SIZE >> 10); i++) ds->vramSubGen[i]++;
    ds->g2dDefer = 0;
}

static void worker_free(struct Gpu2dWorker *w);

void hds_gpu2d_destroy(HdsDs *ds)
{
    HdsGpu2d *g = G(ds);
    if (!g) return;
    hds_gpu2d_sync(ds);
    worker_free(g->worker);
    free(g);
    ds->gpu2d = 0;
}

// ---------------------------------------------------------------------------
// Main memory display FIFO

static void fifo_push(HdsGpu2d *g, u32 w)
{
    g->fifo[g->fifoWr] = (u16)w;
    g->fifo[g->fifoWr + 1] = (u16)(w >> 16);
    g->fifoWr = (g->fifoWr + 2) & 15;
}

// The 256 pixels of a line; the FIFO asks the DMA (start mode 4) for 4 words
// (8 pixels) ahead of each group of 8 pixels it sends to the display. Without
// a DMA the ring is read again as it is.
static void fifo_line(HdsDs *ds, HdsGpu2d *g)
{
    int i, k;
    if (g->fifoLineValid) return;
    for (i = 0; i < 256; i += 8)
    {
        hds_dma_trigger(ds, 0, 4);
        for (k = 0; k < 8; k++)
        {
            g->fifoLine[i + k] = g->fifo[g->fifoRd];
            g->fifoRd = (g->fifoRd + 1) & 15;
        }
    }
    g->fifoLineValid = 1;
}

static void engine_queue(HdsDs *ds, HdsGpu2d *g, int eng, int type, int arg);
enum { JOB_LINE, JOB_VBLANK, JOB_RELOAD };

// An engine's lines go to the 2D worker (its latches live there until hds_gpu2d_sync_worker)
static HDS_INLINE int on_worker(const HdsDs *ds, const HdsGpu2d *g, int eng)
{
    return (eng ? ds->gx2dThread : ds->gx2dThreadA) && !g->workerFailed;
}

// Called after a write to a 2D register (off = offset in the engine's block).
void hds_gpu2d_reg_written(HdsDs *ds, int engine, u32 off)
{
    HdsGpu2d *g = G(ds);
    Gpu2dEngine *e;
    if (!g) return;
    e = &g->e[engine & 1];
    off &= 0xFFE;
    // (engine B's latches stay on this thread while its frame is deferred: no line is queued then)
    if (on_worker(ds, g, engine & 1) && !e->defer && !g->skip && ((off >= 0x28 && off < 0x30) || (off >= 0x38 && off < 0x40)))
    {
        engine_queue(ds, g, engine & 1, JOB_RELOAD, off);   // in order with the engine's lines
        return;
    }
    if (off >= 0x28 && off < 0x30) reload_ref(e, 0, off < 0x2C ? 1 : 2);
    else if (off >= 0x38 && off < 0x40) reload_ref(e, 1, off < 0x3C ? 1 : 2);
    else if (engine == 0 && off == 0x6A) fifo_push(g, hds2d_reg32(e, 0x68));
}

// ---------------------------------------------------------------------------
// Compositing

// A line's colour effects with constant factors, as per-channel tables
// (built when first needed: the same values as hds2d_blend / _brighten /
// _darken, without a multiply per channel and pixel).
struct FxTables
{
    int blendBuilt, yBuilt;
    u16 ta[64], tb[64];         // c * EVA; c * EVB + 8 (rounding)
    u8 clamp[128];              // min(v, 63)
    u8 ty[64];                  // brightness increase or decrease of a channel
};

static void fx_blend_build(FxTables *t, int eva, int evb)
{
    int c;
    eva = clamp16(eva);
    evb = clamp16(evb);
    for (c = 0; c < 64; c++)
    {
        t->ta[c] = (u16)(c * eva);
        t->tb[c] = (u16)(c * evb + 8);
    }
    for (c = 0; c < 128; c++) t->clamp[c] = (u8)(c > 63 ? 63 : c);
    t->blendBuilt = 1;
}

static HDS_INLINE u32 fx_blend(const FxTables *t, u32 a, u32 b)
{
    return (u32)t->clamp[(t->ta[a & 63] + t->tb[b & 63]) >> 4] |
           ((u32)t->clamp[(t->ta[(a >> 6) & 63] + t->tb[(b >> 6) & 63]) >> 4] << 6) |
           ((u32)t->clamp[(t->ta[(a >> 12) & 63] + t->tb[(b >> 12) & 63]) >> 4] << 12);
}

static void fx_y_build(FxTables *t, int effect, int evy)
{
    int c;
    evy = clamp16(evy);
    for (c = 0; c < 64; c++)
        t->ty[c] = (u8)(effect == 2 ? c + (((63 - c) * evy + 8) >> 4) : c - ((c * evy + 7) >> 4));
    t->yBuilt = 1;
}

static HDS_INLINE u32 fx_y(const FxTables *t, u32 a)
{
    return (u32)t->ty[a & 63] | ((u32)t->ty[(a >> 6) & 63] << 6) | ((u32)t->ty[(a >> 12) & 63] << 12);
}

// Each pixel's two front-most opaque layers (top and second, with their
// layer numbers: 0-3 BG, 4 OBJ, 5 backdrop) are found back to front in
// registers: a BG is behind the BGs of a lower priority value and, at equal
// priority, behind the BGs of a lower number; an OBJ pixel is in front of the
// BGs whose priority value is at least its own (GBATEK "LCD Color Special
// Effects", "BG/OBJ priority"). Then the colour effects; one store a pixel
// (on Xenon, whose L1 data cache writes through, stores are the expensive
// part of a pass over the line).
static void compose_pixels(HdsDs *ds, Gpu2dEngine *e, int line)
{
    u32 dispcnt = hds2d_reg32(e, 0);
    u32 bld = hds2d_reg16(e, 0x50), bldAlpha = hds2d_reg16(e, 0x52), bldy = hds2d_reg16(e, 0x54);
    int eva = (int)(bldAlpha & 31), evb = (int)((bldAlpha >> 8) & 31), evy = (int)(bldy & 31);
    int effect = (int)((bld >> 6) & 3);
    u32 backdrop = hds2d_expand(hds2d_le16(e->pal));
    u32 winEn = (dispcnt >> 13) & 7, winin = hds2d_reg16(e, 0x48), winout = hds2d_reg16(e, 0x4A);
    u32 win0h = hds2d_reg16(e, 0x40), win1h = hds2d_reg16(e, 0x42);
    u32 layersOn = ((dispcnt >> 8) & 0x1F) | 0x20;
    int order[4], prio[4], n = 0, bg, x, i;
    // no effect can change a pixel: only the top layer matters
    int plain = (bld & 0x3F00) == 0 && (effect < 2 || (bld & 0x3F) == 0);
    u8 mask[256];
    FxTables fx;
    u8 firstT[6], secondT[6];
    // back to front: the BGs (number, its mask bit, priority), from the last of `order`
    const u32 *bsrc[4];
    u32 bbit[4];
    int bnum[4], bprio[4];

    // BG layers, sorted by priority (BG index breaks ties)
    for (bg = 0; bg < 4; bg++)
    {
        int is3d = bg == 0 && e->id == 0 && (dispcnt & 8);
        if (!(dispcnt & (0x100u << bg))) continue;
        if (!is3d && hds2d_bg_kind(e, bg) == HDS2D_BG_NONE) continue;
        {
            HDS2D_PROF(prof, e, 2, HDS_PROF_2D_BG);
            hds2d_render_bg(ds, e, bg, line);
            HDS_PROF_END(prof);
        }
        prio[bg] = (int)(hds2d_reg16(e, 8 + 2 * bg) & 3);
        for (i = n; i > 0 && prio[order[i - 1]] > prio[bg]; i--) order[i] = order[i - 1];
        order[i] = bg;
        n++;
    }
    if (e->objLine != line) hds2d_render_obj(ds, e, line);
    for (i = 0; i < n; i++)
    {
        int b = order[n - 1 - i];
        bsrc[i] = e->bg[b];
        bbit[i] = 1u << b;
        bnum[i] = b;
        bprio[i] = prio[b];
    }

    // windows: per pixel, the enabled layers (bits 0-4) and effects (bit 5),
    // with the DISPCNT layer enables
    {
        HDS2D_PROF(prof, e, 3, HDS_PROF_2D_WIN);
        if (!winEn) memset(mask, (int)layersOn, sizeof(mask));
        else
            for (x = 0; x < 256; x++)
            {
                u32 m = winout & 0x3F;
                if ((winEn & 4) && e->objWin[x]) m = (winout >> 8) & 0x3F;
                if ((winEn & 2) && e->winV[1] && hds2d_win_x(win1h, x)) m = (winin >> 8) & 0x3F;
                if ((winEn & 1) && e->winV[0] && hds2d_win_x(win0h, x)) m = winin & 0x3F;
                mask[x] = (u8)(m & layersOn);
            }
        HDS_PROF_END(prof);
    }

    fx.blendBuilt = fx.yBuilt = 0;
    // first / second target flags of each layer number (0-5), as bytes
    for (i = 0; i < 6; i++)
    {
        firstT[i] = (u8)((bld >> i) & 1);
        secondT[i] = (u8)((bld >> (8 + i)) & 1);
    }
    {
        HDS2D_PROF(prof, e, 3, HDS_PROF_2D_COMP);
        for (x = 0; x < 256; x++)
        {
            u32 m = mask[x], t = backdrop, sec = backdrop, op = e->objColor[x], c;
            int tlx = 5, slx = 5, objPending = (m & 0x10) && (op & HDS2D_OPAQUE), objP = objPending ? e->objPrio[x] : 0, k;
                for (k = 0; k < n; k++)
                {
                    u32 p;
                    if (objPending && bprio[k] < objP)
                    {
                        // the OBJ pixel: in front of the BGs so far, behind this one
                        sec = t;
                        slx = tlx;
                        t = op;
                        tlx = 4;
                        objPending = 0;
                    }
                    p = bsrc[k][x];
                    if ((p & HDS2D_OPAQUE) && (m & bbit[k]))
                    {
                        sec = t;
                        slx = tlx;
                        t = p;
                        tlx = bnum[k];
                    }
                }
            if (objPending)
            {
                sec = t;
                slx = tlx;
                t = op;
                tlx = 4;
            }
            c = t & HDS2D_RGB;
            if (!plain)
            {
                int secondTarget = secondT[slx];
                sec &= HDS2D_RGB;
                if (tlx == 4 && (e->objFlags[x] & (HDS2D_OBJ_SEMI | HDS2D_OBJ_BITMAP)) && secondTarget)
                {
                    if (e->objFlags[x] & HDS2D_OBJ_BITMAP)
                    {
                        int a = e->objAlpha[x] + 1;
                        c = hds2d_blend(c, sec, a, 16 - a);
                    }
                    else
                    {
                        if (!fx.blendBuilt) fx_blend_build(&fx, eva, evb);
                        c = fx_blend(&fx, c, sec);
                    }
                }
                else if (tlx == 0 && (t & HDS2D_3D) && secondTarget)
                    c = hds2d_blend3d(c, (int)HDS_3D_A(t), sec);
                else if ((m & 0x20) && firstT[tlx])
                {
                    if (effect == 1)
                    {
                        if (secondTarget)
                        {
                            if (!fx.blendBuilt) fx_blend_build(&fx, eva, evb);
                            c = fx_blend(&fx, c, sec);
                        }
                    }
                    else if (effect >= 2)
                    {
                        if (!fx.yBuilt) fx_y_build(&fx, effect, evy);
                        c = fx_y(&fx, c);
                    }
                }
            }
            e->out[x] = c;
        }
        HDS_PROF_END(prof);
    }
}

// The layers are stacked a layer at a time over the whole line, back to
// front, keeping each pixel's two front-most opaque layers (top and second,
// with their layer numbers: 0-3 BG, 4 OBJ, 5 backdrop); then the colour
// effects run per pixel on that pair. A BG is behind the BGs of a lower
// priority value and, at equal priority, behind the BGs of a lower number;
// an OBJ pixel is in front of the BGs whose priority value is at least its
// own (GBATEK "LCD Color Special Effects", "BG/OBJ priority"). This is the
// same result as searching each pixel's layers front to back, with far fewer
// branches per pixel.
static void compose_layers(HdsDs *ds, Gpu2dEngine *e, int line)
{
    u32 dispcnt = hds2d_reg32(e, 0);
    u32 bld = hds2d_reg16(e, 0x50), bldAlpha = hds2d_reg16(e, 0x52), bldy = hds2d_reg16(e, 0x54);
    int eva = (int)(bldAlpha & 31), evb = (int)((bldAlpha >> 8) & 31), evy = (int)(bldy & 31);
    int effect = (int)((bld >> 6) & 3);
    u32 backdrop = hds2d_expand(hds2d_le16(e->pal));
    u32 winEn = (dispcnt >> 13) & 7, winin = hds2d_reg16(e, 0x48), winout = hds2d_reg16(e, 0x4A);
    u32 win0h = hds2d_reg16(e, 0x40), win1h = hds2d_reg16(e, 0x42);
    u32 layersOn = ((dispcnt >> 8) & 0x1F) | 0x20;
    int order[4], prio[4], n = 0, bg, x, i, k, pr;
    // no effect can change a pixel: only the top layer matters
    int plain = (bld & 0x3F00) == 0 && (effect < 2 || (bld & 0x3F) == 0);
    u8 mask[256];
    u32 top[256], second[256];
    u8 tl[256], sl[256];
    u32 objPrios = 0;   // bit p: an OBJ pixel of priority p can show
    FxTables fx;
    u8 firstT[6], secondT[6];

    // BG layers, sorted by priority (BG index breaks ties)
    for (bg = 0; bg < 4; bg++)
    {
        int is3d = bg == 0 && e->id == 0 && (dispcnt & 8);
        if (!(dispcnt & (0x100u << bg))) continue;
        if (!is3d && hds2d_bg_kind(e, bg) == HDS2D_BG_NONE) continue;
        {
            HDS2D_PROF(prof, e, 2, HDS_PROF_2D_BG);
            hds2d_render_bg(ds, e, bg, line);
            HDS_PROF_END(prof);
        }
        prio[bg] = (int)(hds2d_reg16(e, 8 + 2 * bg) & 3);
        for (i = n; i > 0 && prio[order[i - 1]] > prio[bg]; i--) order[i] = order[i - 1];
        order[i] = bg;
        n++;
    }
    if (e->objLine != line) hds2d_render_obj(ds, e, line);

    // windows: per pixel, the enabled layers (bits 0-4) and effects (bit 5),
    // with the DISPCNT layer enables
    if (!winEn) memset(mask, (int)layersOn, sizeof(mask));
    else
        for (x = 0; x < 256; x++)
        {
            u32 m = winout & 0x3F;
            if ((winEn & 4) && e->objWin[x]) m = (winout >> 8) & 0x3F;
            if ((winEn & 2) && e->winV[1] && hds2d_win_x(win1h, x)) m = (winin >> 8) & 0x3F;
            if ((winEn & 1) && e->winV[0] && hds2d_win_x(win0h, x)) m = winin & 0x3F;
            mask[x] = (u8)(m & layersOn);
        }

    for (x = 0; x < 256; x++)
    {
        top[x] = second[x] = backdrop;
        tl[x] = sl[x] = 5;
    }
    if (layersOn & 0x10)
    {
        // (flags in bytes: a shift by a register amount is microcoded on Xenon)
        u8 seen[8];
        memset(seen, 0, sizeof(seen));
        for (x = 0; x < 256; x++)
            if (e->objColor[x] & HDS2D_OPAQUE) seen[e->objPrio[x] & 7] = 1;
        for (pr = 0; pr < 8; pr++)
            if (seen[pr]) objPrios |= 1u << pr;
    }

    // back to front: priority 3 to 0; at each, its BGs (higher numbers first), then its OBJ pixels
    k = n - 1;
    for (pr = 3; pr >= 0; pr--)
    {
        for (; k >= 0 && prio[order[k]] == pr; k--)
        {
            const u32 *src = e->bg[order[k]];
            u8 b = (u8)order[k];
            u32 bit = 1u << b;
            for (x = 0; x < 256; x++)
            {
                u32 p = src[x];
                if ((p & HDS2D_OPAQUE) && (mask[x] & bit))
                {
                    second[x] = top[x];
                    sl[x] = tl[x];
                    top[x] = p;
                    tl[x] = b;
                }
            }
        }
        if (objPrios & (1u << pr))
            for (x = 0; x < 256; x++)
            {
                u32 p = e->objColor[x];
                if ((p & HDS2D_OPAQUE) && e->objPrio[x] == pr && (mask[x] & 0x10))
                {
                    second[x] = top[x];
                    sl[x] = tl[x];
                    top[x] = p;
                    tl[x] = 4;
                }
            }
    }

    if (plain)
    {
        for (x = 0; x < 256; x++) e->out[x] = top[x] & HDS2D_RGB;
        return;
    }
    fx.blendBuilt = fx.yBuilt = 0;
    // first / second target flags of each layer number (0-5), as bytes
    for (i = 0; i < 6; i++)
    {
        firstT[i] = (u8)((bld >> i) & 1);
        secondT[i] = (u8)((bld >> (8 + i)) & 1);
    }
    for (x = 0; x < 256; x++)
    {
        u32 m = mask[x], t = top[x], c = t & HDS2D_RGB, sec = second[x] & HDS2D_RGB;
        int tlx = tl[x];
        int secondTarget = secondT[sl[x]];
        if (tlx == 4 && (e->objFlags[x] & (HDS2D_OBJ_SEMI | HDS2D_OBJ_BITMAP)) && secondTarget)
        {
            if (e->objFlags[x] & HDS2D_OBJ_BITMAP)
            {
                int a = e->objAlpha[x] + 1;
                c = hds2d_blend(c, sec, a, 16 - a);
            }
            else
            {
                if (!fx.blendBuilt) fx_blend_build(&fx, eva, evb);
                c = fx_blend(&fx, c, sec);
            }
        }
        else if (tlx == 0 && (t & HDS2D_3D) && secondTarget)
            c = hds2d_blend3d(c, (int)HDS_3D_A(t), sec);
        else if ((m & 0x20) && firstT[tlx])
        {
            if (effect == 1)
            {
                if (secondTarget)
                {
                    if (!fx.blendBuilt) fx_blend_build(&fx, eva, evb);
                    c = fx_blend(&fx, c, sec);
                }
            }
            else if (effect >= 2)
            {
                if (!fx.yBuilt) fx_y_build(&fx, effect, evy);
                c = fx_y(&fx, c);
            }
        }
        e->out[x] = c;
    }
}

// Two equal implementations (same output, bit for bit), chosen by
// hds_ds_set_compose2d: per pixel in registers (default), or a layer at a time.
static void compose(HdsDs *ds, Gpu2dEngine *e, int line)
{
    if (ds->compose2dLayers)
    {
        HDS2D_PROF(prof, e, 3, HDS_PROF_2D_COMP);   // (the BG and OBJ sections inside stay theirs)
        compose_layers(ds, e, line);
        HDS_PROF_END(prof);
    }
    else compose_pixels(ds, e, line);
}

// ---------------------------------------------------------------------------
// Line driver

// A line to ds->screen (R, G, B bytes): 4 pixels as 3 big-endian words (the
// same bytes; a word store instead of 3 byte stores a pixel).
static void put_line(u8 *o, const u32 *px, u32 master)
{
    u32 mode = (master >> 14) & 3;
    int x;
    if ((mode != 1 && mode != 2) || (master & 31) == 0)
    {
        // no master brightness change (hds2d_master returns the colour as it is)
        for (x = 0; x < 256; x += 4, o += 12)
        {
            u32 c0 = px[x], c1 = px[x + 1], c2 = px[x + 2], c3 = px[x + 3];
            hds_store_be32(o, ((c0 & 63) << 24) | (((c0 >> 6) & 63) << 16) | (((c0 >> 12) & 63) << 8) | (c1 & 63));
            hds_store_be32(o + 4, (((c1 >> 6) & 63) << 24) | (((c1 >> 12) & 63) << 16) | ((c2 & 63) << 8) | ((c2 >> 6) & 63));
            hds_store_be32(o + 8, (((c2 >> 12) & 63) << 24) | ((c3 & 63) << 16) | (((c3 >> 6) & 63) << 8) | ((c3 >> 12) & 63));
        }
        return;
    }
    for (x = 0; x < 256; x++, o += 3)
    {
        u32 c = hds2d_master(px[x], master);
        o[0] = (u8)(c & 63);
        o[1] = (u8)((c >> 6) & 63);
        o[2] = (u8)((c >> 12) & 63);
    }
}

static void capture_line(HdsDs *ds, HdsGpu2d *g, Gpu2dEngine *e, int line, int dmode)
{
    static const u8 capH[4] = { 128, 64, 128, 192 };
    u32 cap = hds2d_reg32(e, 0x64), dispcnt = hds2d_reg32(e, 0);
    int size = (int)((cap >> 20) & 3), width = size ? 256 : 128, sel = (int)((cap >> 29) & 3), x;
    int eva = (int)(cap & 31), evb = (int)((cap >> 8) & 31);
    u8 *dst = lcdc_bank(ds, (int)((cap >> 16) & 3));
    u32 dOff = ((cap >> 18) & 3) * 0x8000u + (u32)line * (u32)width * 2u;
    u32 a[256], b[256];
    u16 v[256];
    const u32 *p3d = 0;
    const u8 *src = 0;
    u32 sOff = 0;
    int srcA3d = (cap & 0x01000000u) != 0, srcBFifo = (cap & 0x02000000u) != 0;
    if (line >= capH[size] || !dst) return;
    if (sel != 1 && srcA3d) p3d = e->onWorker ? e->given3d : hds_gpu3d_line(ds, line);
    if (sel != 0)
    {
        if (srcBFifo)
        {
            const u16 *f = e->onWorker ? e->givenFifo : g->fifoLine;
            if (!e->onWorker) fifo_line(ds, g);
            for (x = 0; x < width; x++) b[x] = f[x];
        }
        else
        {
            src = lcdc_bank(ds, (int)((dispcnt >> 18) & 3));
            sOff = (dmode == 2 ? 0 : ((cap >> 26) & 3) * 0x8000u) + (u32)line * 512u;
            if (!src) for (x = 0; x < width; x++) b[x] = 0;
            else if (sOff + (u32)width * 2u <= 0x20000u) for (x = 0; x < width; x++) b[x] = hds_load_le16(src + sOff + (u32)x * 2u);
            else for (x = 0; x < width; x++) b[x] = hds_load_le16(src + ((sOff + (u32)x * 2u) & 0x1FFFF));
        }
    }
    if (sel != 1)
    {
        if (!srcA3d) for (x = 0; x < width; x++) a[x] = hds2d_reduce(e->out[x]) | 0x8000u;
        else if (!p3d) for (x = 0; x < width; x++) a[x] = 0;
        else for (x = 0; x < width; x++) a[x] = hds2d_reduce(p3d[x] & HDS2D_RGB) | (HDS_3D_A(p3d[x]) ? 0x8000u : 0);
    }
    if (sel == 0) for (x = 0; x < width; x++) v[x] = (u16)a[x];
    else if (sel == 1) for (x = 0; x < width; x++) v[x] = (u16)b[x];
    else
    {
        u32 ea = (u32)clamp16(eva), eb = (u32)clamp16(evb);
        for (x = 0; x < width; x++) v[x] = (u16)hds2d_capture_blend_fast(a[x], b[x], ea, eb);
    }
    if (dOff + (u32)width * 2u <= 0x20000u)
        for (x = 0; x < width; x++) hds_store_le16(dst + dOff + (u32)x * 2u, v[x]);
    else
        for (x = 0; x < width; x++) hds_store_le16(dst + ((dOff + (u32)x * 2u) & 0x1FFFF), v[x]);
    {
        // the bank's pages changed (GPU upload caches, hds_g2d.h)
        u32 pg = (u32)(dst - ds->vram) >> 14, k;
        for (k = 0; k < 8; k++) ds->vramPageGen[pg + k]++;
        // (a line is 512 bytes at most: one KB, or two)
        k = (u32)(dst - ds->vram) >> 10;
        ds->vramSubGen[k + ((dOff & 0x1FFFF) >> 10)]++;
        ds->vramSubGen[k + (((dOff + (u32)width * 2u - 1u) & 0x1FFFF) >> 10)]++;
    }
}

static void engine_line(HdsDs *ds, HdsGpu2d *g, Gpu2dEngine *e, int line, u32 powcnt1)
{
    u32 dispcnt = hds2d_reg32(e, 0), cap = hds2d_reg32(e, 0x64);
    int powered = (powcnt1 & (e->id ? 0x200 : 0x2)) != 0;
    int dmode = (int)((dispcnt >> 16) & 3), x;
    int capturing = e->id == 0 && (e->onWorker ? e->capture : g->captureOn);
    u32 px[256];
    const u32 *show = px;   // the line shown
    int screen = ((powcnt1 >> 15) & 1) ? e->id : 1 - e->id;
    if (e->id) dmode &= 1;
    if (!powered) dmode = 0;
    if (dmode == 1 || (capturing && ((cap >> 29) & 3) != 1 && !(cap & 0x01000000u)))
        compose(ds, e, line);
    switch (dmode)
    {
    case 0:
        for (x = 0; x < 256; x++) px[x] = 0x3FFFF;   // display off: white
        break;
    case 1:
        if (dispcnt & 0x80) for (x = 0; x < 256; x++) px[x] = 0x3FFFF;   // forced blank: white
        else show = e->out;   // (not changed by the capture below)
        break;
    case 2:
        {
            const u8 *src = lcdc_bank(ds, (int)((dispcnt >> 18) & 3));
            for (x = 0; x < 256; x++) px[x] = src ? hds2d_expand(hds2d_le16(src + line * 512 + x * 2)) : 0;
        }
        break;
    default:
        {
            const u16 *f = e->onWorker ? e->givenFifo : g->fifoLine;
            if (!e->onWorker) fifo_line(ds, g);
            for (x = 0; x < 256; x++) px[x] = hds2d_expand(f[x] & 0x7FFF);
        }
        break;
    }
    if (capturing) capture_line(ds, g, e, line, dmode);
    // master brightness applies to graphics, VRAM and FIFO display, not to the white of display off
    {
        HDS2D_PROF(prof, e, 3, HDS_PROF_2D_OUT);
        put_line(ds->screen[screen] + line * 256 * 3, show, dmode ? hds2d_reg16(e, 0x6C) : 0);
        HDS_PROF_END(prof);
    }
}

static void advance_line(Gpu2dEngine *e)
{
    u32 mosaic = hds2d_reg16(e, 0x4C);
    int bgV = (int)((mosaic >> 4) & 15), objV = (int)((mosaic >> 12) & 15), i;
    for (i = 0; i < 2; i++)
    {
        u32 base = 0x20 + 0x10 * (u32)i;
        e->refX[i] += (s16)hds2d_reg16(e, base + 2);
        e->refY[i] += (s16)hds2d_reg16(e, base + 6);
    }
    e->bgMosV = e->bgMosV >= bgV ? 0 : e->bgMosV + 1;
    e->objMosV = e->objMosV >= objV ? 0 : e->objMosV + 1;
}

static void update_windows(Gpu2dEngine *e, int line)
{
    e->winV[0] = hds2d_win_v(e->winV[0], hds2d_reg16(e, 0x44), line);
    e->winV[1] = hds2d_win_v(e->winV[1], hds2d_reg16(e, 0x46), line);
}

// One engine's line: its VRAM views, the V-Blank catch-up at line 0, the
// line's picture, the line-end latches, the next line's OBJs.
static void engine_step(HdsDs *ds, HdsGpu2d *g, Gpu2dEngine *e, int line, u32 powcnt1)
{
    {
        HDS2D_PROF(prof, e, 3, HDS_PROF_2D_VRAM);
        resolve_vram(ds, g, e);
        HDS_PROF_END(prof);
    }
    if (line == 0)
    {
        int l;
        // V-Blank lines 193-262 (with the registers as they are now), then line 0
        for (l = 193; l < 263; l++) update_windows(e, l);
        e->bgMosV = e->objMosV = 0;
        hds2d_render_obj(ds, e, 0);
    }
    update_windows(e, line);
    engine_line(ds, g, e, line, powcnt1);
    advance_line(e);
    // OBJs are drawn one line ahead, during the previous line
    if (line + 1 < 192) hds2d_render_obj(ds, e, line + 1);
}

static void engine_vblank(Gpu2dEngine *e)
{
    update_windows(e, 192);
    reload_ref(e, 0, 3);
    reload_ref(e, 1, 3);
    e->objLine = -1;
}

// ---------------------------------------------------------------------------
// Deferred frames (hds_g2d.h). A recorded line holds what engine_step's
// render reads that can change during the frame without a write the bus
// reports: the registers, the latches (reference points, window states, BG
// mosaic counter; the OBJ mosaic counter after the line, which the next
// line's OBJs use), POWCNT1 and the 3D line. Rendering the recorded lines
// later in order (replay_lines) runs engine_step's render with those values:
// the same output, since VRAM, palettes, OAM and the VRAM mapping have not
// changed meanwhile (a write to them renders the lines first).

static int line_dmode(const Gpu2dEngine *e, u32 powcnt1)
{
    int dmode = (int)((hds2d_reg32(e, 0) >> 16) & 3);
    if (e->id) dmode &= 1;
    if (!(powcnt1 & (e->id ? 0x200 : 0x2))) dmode = 0;
    return dmode;
}

// The recorded lines in software, as engine_step would have rendered them.
static void replay_lines(HdsDs *ds, HdsGpu2d *g, Gpu2dEngine *e)
{
    u32 *regs = e->regs;
    s32 refX[2], refY[2];
    int winV[2], bgMosV = e->bgMosV, objMosV = e->objMosV, l;
    const u8 *pal = e->pal, *oam = e->oam, *bgExt[4];
    memcpy(refX, e->refX, sizeof(refX));
    memcpy(refY, e->refY, sizeof(refY));
    memcpy(winV, e->winV, sizeof(winV));
    memcpy(bgExt, e->bgExt, sizeof(bgExt));
    for (l = 0; l < e->recLines; l++)
    {
        HdsG2dLine *r = &e->rec[l];
        e->regs = r->regs;
        memcpy(e->refX, r->refX, sizeof(e->refX));
        memcpy(e->refY, r->refY, sizeof(e->refY));
        e->winV[0] = r->winV[0];
        e->winV[1] = r->winV[1];
        e->bgMosV = r->bgMosV;
        // the palette the line read (and the next line's OBJs, drawn during it)
        if (!r->palSlot && !r->objPalSlot) e->pal = pal;
        else
        {
            if (l == 0 || r->palSlot != e->rec[l - 1].palSlot || r->objPalSlot != e->rec[l - 1].objPalSlot)
            {
                memcpy(e->replayPal, r->palSlot ? e->palSnap[r->palSlot - 1] : pal, 0x200);
                memcpy(e->replayPal + 0x200, r->objPalSlot ? e->objPalSnap[r->objPalSlot - 1] : pal + 0x200, 0x200);
            }
            e->pal = e->replayPal;
        }
        {
            int s, x = r->extSlot - 1;
            for (s = 0; s < 4; s++) e->bgExt[s] = x < 0 ? bgExt[s] : ((e->extAvail[x] >> s) & 1) ? e->extSnap[x][s] : 0;
        }
        e->oam = r->oamSlot ? e->oamSnap[r->oamSlot - 1] : oam;   // (the next line's OBJs, drawn during this one)
        if (l == 0)
        {
            e->objMosV = 0;
            hds2d_render_obj(ds, e, 0);
        }
        e->replaying = 1;
        e->replay3d = r->line3d;
        engine_line(ds, g, e, l, r->powcnt1);
        e->replaying = 0;
        e->objMosV = r->objMosPost;
        if (l + 1 < 192) hds2d_render_obj(ds, e, l + 1);
    }
    e->regs = regs;
    e->pal = pal;
    e->oam = oam;
    memcpy(e->bgExt, bgExt, sizeof(bgExt));
    memcpy(e->refX, refX, sizeof(refX));
    memcpy(e->refY, refY, sizeof(refY));
    memcpy(e->winV, winV, sizeof(winV));
    e->bgMosV = bgMosV;
    e->objMosV = objMosV;
}

// Ends an engine's deferral: the recorded lines in software; the rest of the
// frame is rendered as usual. `reason` (HDS_G2D_R_*; 0: keep the frame's) and
// the line it happened at go to the statistics.
static void defer_flush(HdsDs *ds, HdsGpu2d *g, Gpu2dEngine *e, int reason, int line)
{
    if (!e->defer) return;
    e->defer = 0;
    ds->g2dDefer &= ~(1 << e->id);
    if (reason && !e->reason)
    {
        e->reason = reason;
        e->reasonLine = line;
    }
    replay_lines(ds, g, e);
}

void hds_gpu2d_defer_write(HdsDs *ds, int engine, int reason)
{
    HdsGpu2d *g = G(ds);
    if (g) defer_flush(ds, g, &g->e[engine & 1], reason, ds->line);
}

// The display lines OBJ `k` covers (attr0 / attr1 given), as a test against lines [0, lim): 1 if it shows on
// one of them. A hidden OBJ covers none; an undefined shape counts as covering everything.
static int obj_hits(u16 a0, u16 a1, int lim)
{
    static const u8 s_h[3][4] = { { 8, 16, 32, 64 }, { 8, 8, 16, 32 }, { 16, 32, 32, 64 } };
    int shape = a0 >> 14, h, y, r;
    if ((a0 & 0x300) == 0x200) return 0;   // not affine, disabled
    if (shape == 3) return 1;
    h = s_h[shape][a1 >> 14];
    if ((a0 & 0x300) == 0x300) h *= 2;      // affine, double size
    y = a0 & 0xFF;
    for (r = 0; r < h; r++)
        if (((y + r) & 0xFF) < lim) return 1;
    return 0;
}

void hds_gpu2d_oam_write(HdsDs *ds, int engine, u32 off, int size, u32 v)
{
    HdsGpu2d *g = G(ds);
    Gpu2dEngine *e;
    const u8 *oam;
    u8 obj[8];
    int lim, k, j, hw;
    if (!g) return;
    e = &g->e[engine & 1];
    if (!e->defer) return;
    if (!e->recLines) return;   // no line has read OAM yet: the frame end reads the new values
    if (e->oamSnapLines == e->recLines) return;   // every recorded line has its copy already
    // The recorded lines (and one more: OBJs are fetched a line ahead) read OAM at the frame end: a write
    // changes nothing for them if the OBJ it touches shows on none of them, before or after the write (for an
    // affine parameter: every affine OBJ using that group). Otherwise they get a copy of OAM as it was (Castlevania
    // PoR updates its OBJs around line 60 when a frame takes too long, issue #14).
    lim = e->recLines + 1;
    oam = ds->oam + (e->id ? 0x400 : 0);
    off &= 0x3FF;
    k = (int)(off >> 3);
    for (hw = 0; hw < size / 2; hw++)
    {
        int at = (int)(off & 7) + hw * 2;
        if (hds_load_le16(oam + k * 8 + at) == (u16)(v >> (hw * 16))) continue;   // this half keeps its value
        if (at < 6)
        {
            memcpy(obj, oam + k * 8, 8);
            hds_store_le16(obj + at, (u16)(v >> (hw * 16)));
            if (obj_hits(hds_load_le16(oam + k * 8), hds_load_le16(oam + k * 8 + 2), lim) ||
                obj_hits(hds_load_le16(obj), hds_load_le16(obj + 2), lim))
                break;
        }
        else
        {
            int grp = k >> 2;
            for (j = 0; j < 128; j++)
            {
                u16 a0 = hds_load_le16(oam + j * 8), a1 = hds_load_le16(oam + j * 8 + 2);
                if ((a0 & 0x100) && ((a1 >> 9) & 31) == grp && obj_hits(a0, a1, lim)) break;
            }
            if (j < 128) break;
        }
    }
    if (hw == size / 2) return;
    if (e->oamSnaps == HDS_G2D_OAM_SNAPS)
    {
        defer_flush(ds, g, e, HDS_G2D_R_OAM, ds->line);
        return;
    }
    memcpy(e->oamSnap[e->oamSnaps], oam, 0x400);
    e->oamSnaps++;
    for (k = e->oamSnapLines; k < e->recLines; k++) e->rec[k].oamSlot = (u8)e->oamSnaps;
    e->oamSnapLines = e->recLines;
}

void hds_gpu2d_pal_write(HdsDs *ds, int engine, u32 off)
{
    HdsGpu2d *g = G(ds);
    Gpu2dEngine *e;
    int l;
    if (!g) return;
    e = &g->e[engine & 1];
    if (!e->defer || !e->recLines) return;   // no line has read the palette yet
    if (off & 0x200)
    {
        // OBJ half
        if (e->objPalSnapLines == e->recLines) return;
        if (e->objPalSnaps == HDS_G2D_OBJPAL_SNAPS)
        {
            defer_flush(ds, g, e, HDS_G2D_R_PAL, ds->line);
            return;
        }
        memcpy(e->objPalSnap[e->objPalSnaps], ds->palette + (e->id ? 0x600 : 0x200), 0x200);
        e->objPalSnaps++;
        for (l = e->objPalSnapLines; l < e->recLines; l++) e->rec[l].objPalSlot = (u8)e->objPalSnaps;
        e->objPalSnapLines = e->recLines;
        return;
    }
    if (e->palSnapLines == e->recLines) return;   // every recorded line has its snapshot already
    memcpy(e->palSnap[e->palSnaps], ds->palette + (e->id ? 0x400 : 0), 0x400);
    e->palSnaps++;
    for (l = e->palSnapLines; l < e->recLines; l++) e->rec[l].palSlot = (u8)e->palSnaps;
    e->palSnapLines = e->recLines;
}

// What VRAM bank `b` with control value `c` gives `engine`: 0 nothing, 1 BG extended palette slots only,
// 2 anything else it reads (BG / OBJ views, the OBJ extended palette).
static int bank_use(int engine, int b, u8 c)
{
    int mst = c & 7;
    if (!(c & 0x80)) return 0;
    if (b < 2 || b > 6) mst &= 3;
    if (mst == 0) return 0;   // LCDC
    switch (b)
    {
    case 0: case 1: return engine == 0 && mst != 3 ? 2 : 0;
    case 2: case 3: return mst == 1 ? (engine == 0 ? 2 : 0) : mst == 4 ? (engine == 1 ? 2 : 0) : 0;
    case 4: case 5: case 6: return engine != 0 || mst == 3 ? 0 : mst == 4 ? 1 : mst <= 5 ? 2 : 0;
    case 7: return engine != 1 ? 0 : mst == 2 ? 1 : mst == 1 ? 2 : 0;
    default: return engine == 1 ? 2 : 0;
    }
}

void hds_gpu2d_vramcnt(HdsDs *ds, int bank, u8 value)
{
    HdsGpu2d *g = G(ds);
    int i;
    if (ds->g2dDefer && g)
        for (i = 0; i < 2; i++)
        {
            Gpu2dEngine *e = &g->e[i];
            int use = bank_use(i, bank, ds->vramcnt[bank]) | bank_use(i, bank, value), s, l;
            if (!e->defer || !use || !e->recLines) continue;   // no recorded line reads this bank
            if (use & 2)
            {
                defer_flush(ds, g, e, HDS_G2D_R_REMAP, ds->line);
                continue;
            }
            // Only the BG extended palettes change (games take the bank to rewrite it, then give it back,
            // with lines displayed in between): the recorded lines that have no copy of them yet get one.
            if (e->extSnapLines == e->recLines) continue;
            if (e->extSnaps == HDS_G2D_EXT_SNAPS)
            {
                defer_flush(ds, g, e, HDS_G2D_R_REMAP, ds->line);
                continue;
            }
            e->extAvail[e->extSnaps] = 0;
            for (s = 0; s < 4; s++)
                if (e->bgExt[s])
                {
                    e->extAvail[e->extSnaps] |= (u8)(1 << s);
                    memcpy(e->extSnap[e->extSnaps][s], e->bgExt[s], 0x2000);
                }
            e->extSnaps++;
            for (l = e->extSnapLines; l < e->recLines; l++) e->rec[l].extSlot = (u8)e->extSnaps;
            e->extSnapLines = e->recLines;
        }
    hds_gpu2d_sync_worker(ds);   // the queued lines read VRAMCNT (extended palettes) and the mapping
}

// Frame start (line 0): which engines defer this frame.
static void defer_start(HdsDs *ds, HdsGpu2d *g)
{
    int i;
    if (ds->g2dDefer) for (i = 0; i < 2; i++) defer_flush(ds, g, &g->e[i], HDS_G2D_R_REMAP, ds->line);
    if (ds->g2dMode && ds->gx2dPending) hds_gpu2d_sync(ds);   // engine B's latches come back to this thread
    g->g2dFrame = ds->frames;
    for (i = 0; i < 2; i++)
    {
        Gpu2dEngine *e = &g->e[i];
        e->defer = 0;
        e->recLines = 0;
        e->palSnaps = e->palSnapLines = 0;
        e->extSnaps = e->extSnapLines = 0;
        e->objPalSnaps = e->objPalSnapLines = 0;
        e->oamSnaps = e->oamSnapLines = 0;
        e->reason = ds->g2dMode ? HDS_G2D_R_NONE : HDS_G2D_R_OFF;
        e->reasonLine = 0;
        e->recPowcnt0 = ds->powcnt1;
        if (!ds->g2dMode) continue;
        if (i == 0 && g->captureOn)
        {
            e->reason = HDS_G2D_R_CAPTURE;
            continue;
        }
        e->defer = 1;
        ds->g2dDefer |= 1 << i;
    }
}

// A deferred engine's line: engine_step without the render, recorded.
// Returns 0 when the line is not covered (the frame goes on in software:
// the caller renders this line).
static int engine_record(HdsDs *ds, HdsGpu2d *g, Gpu2dEngine *e, int line, u32 powcnt1)
{
    HdsG2dLine *r;
    int dmode, reason = 0;
    u32 dispcnt;
    {
        HDS2D_PROF(prof, e, 3, HDS_PROF_2D_VRAM);
        resolve_vram(ds, g, e);
        HDS_PROF_END(prof);
    }
    dispcnt = hds2d_reg32(e, 0);
    dmode = line_dmode(e, powcnt1);
    if (!e->viewValid) reason = HDS_G2D_R_MERGED;
    else if (dmode >= 2) reason = HDS_G2D_R_DISPMODE;
    else if ((powcnt1 ^ e->recPowcnt0) & 0x8000) reason = HDS_G2D_R_SWAP;
    if (reason)
    {
        defer_flush(ds, g, e, reason, line);
        return 0;
    }
    if (line == 0)
    {
        int l;
        for (l = 193; l < 263; l++) update_windows(e, l);
        e->bgMosV = e->objMosV = 0;
    }
    update_windows(e, line);
    r = &e->rec[line];
    memcpy(r->regs, e->regs, sizeof(r->regs));
    memcpy(r->refX, e->refX, sizeof(r->refX));
    memcpy(r->refY, e->refY, sizeof(r->refY));
    r->winV[0] = (u8)e->winV[0];
    r->winV[1] = (u8)e->winV[1];
    r->bgMosV = (u8)e->bgMosV;
    r->powcnt1 = (u16)powcnt1;
    r->palSlot = 0;
    r->extSlot = 0;
    r->objPalSlot = 0;
    r->oamSlot = 0;
    // the 3D line, where and when the render would have taken it (compose's BG0)
    r->line3d = 0;
    if (e->id == 0 && dmode == 1 && (dispcnt & 0x108) == 0x108) r->line3d = hds_gpu3d_line_ref(ds, line);
    advance_line(e);
    r->objMosPost = (u8)e->objMosV;
    e->recLines = line + 1;
    return 1;
}

static void frame_engine(HdsDs *ds, HdsGpu2d *g, int i, HdsG2dEngine *o)
{
    Gpu2dEngine *e = &g->e[i];
    int p;
    o->gpu = e->defer;
    o->reason = e->reason;
    o->reasonLine = e->reasonLine;
    o->screen = ((e->recPowcnt0 >> 15) & 1) ? i : 1 - i;
    o->lines = e->rec;
    o->nbg = (int)e->bgPageMask + 1;
    o->nobj = (int)e->objPageMask + 1;
    for (p = 0; p < 32; p++) o->bgPage[p] = p < o->nbg ? e->bgPage[p] : g->zero;
    for (p = 0; p < 16; p++) o->objPage[p] = p < o->nobj ? e->objPage[p] : g->zero;
    for (p = 0; p < 4; p++) o->bgExt[p] = e->bgExt[p];
    o->objExt = e->objExt;
    o->pal = ds->palette + (i ? 0x400 : 0);
    o->palSnap = e->palSnap[0];
    o->palSnaps = e->palSnaps;
    o->objPalSnap = e->objPalSnap[0];
    o->objPalSnaps = e->objPalSnaps;
    o->extSnap = e->extSnap[0][0];
    o->extAvail = e->extAvail;
    o->extSnaps = e->extSnaps;
    o->oam = ds->oam + (i ? 0x400 : 0);
    o->oamSnap = e->oamSnap[0];
}

// Line 191 recorded: the deferred engines' frames to the sink.
static void defer_close(HdsDs *ds, HdsGpu2d *g)
{
    HdsG2dFrame f;
    int i, any = 0, nw;
    hds_gpu2d_sync_a(ds);   // engine A's views, VRAM page generations (capture) final
    memset(&f, 0, sizeof(f));
    f.vram = ds->vram;
    f.pageGen = ds->vramPageGen;
    f.frame = g->g2dFrame;
    f.gpu3d = hds_gpu3d_gpu_frame(ds, g->e[0].defer);
    for (i = 0; i < 2; i++)
    {
        Gpu2dEngine *e = &g->e[i];
        if (e->defer)
        {
            int n;
            frame_engine(ds, g, i, &f.e[i]);
            n = hds_g2d_build_objs(&f, i, 0, HDS_G2D_MAX_QUADS, &nw);
            if (n < 0) defer_flush(ds, g, e, n == -2 ? HDS_G2D_R_OBJMANY : HDS_G2D_R_OBJMOSAIC, 191);
        }
        frame_engine(ds, g, i, &f.e[i]);
        any |= e->defer;
    }
    if (any && ds->g2dSink) ds->g2dSink(ds->g2dUser, &f);
    for (i = 0; i < 2; i++)
    {
        Gpu2dEngine *e = &g->e[i];
        HdsG2dStats *s = &g->g2dStats;
        if (e->defer) s->gpuFrames[i]++;
        else s->reasons[i][e->reason < HDS_G2D_R_COUNT ? e->reason : 0]++;
        s->lastReason[i] = e->defer ? HDS_G2D_R_NONE : e->reason;
        s->lastLine[i] = e->reasonLine;
        // the software render too (traces, validation): exact, nothing changed since the lines
        if (e->defer && ds->g2dMode == HDS_G2D_GPU_SOFT) replay_lines(ds, g, e);
        e->defer = 0;
    }
    g->g2dStats.frames++;
    ds->g2dDefer = 0;
}

static const char *const s_reasonNames[HDS_G2D_R_COUNT] = {
    "gpu", "off", "capture", "display mode", "merged VRAM", "screen swap", "VRAM write", "palette write",
    "OAM write", "VRAMCNT", "mosaic OBJ", "OBJ quads"
};

const char *hds_g2d_reason_name(int reason)
{
    return reason >= 0 && reason < HDS_G2D_R_COUNT ? s_reasonNames[reason] : "?";
}

void hds_ds_set_gpu2d(HdsDs *ds, int mode, HdsG2dSink sink, void *user)
{
    hds_gpu2d_sync(ds);
    ds->g2dMode = mode == HDS_G2D_GPU || mode == HDS_G2D_GPU_SOFT ? mode : HDS_G2D_OFF;
    ds->g2dSink = sink;
    ds->g2dUser = user;
}

void hds_gpu2d_stats(HdsDs *ds, HdsG2dStats *out, int reset)
{
    HdsGpu2d *g = G(ds);
    if (!g)
    {
        memset(out, 0, sizeof(*out));
        return;
    }
    *out = g->g2dStats;
    if (reset)
    {
        int i;
        memset(&g->g2dStats, 0, sizeof(g->g2dStats));
        for (i = 0; i < 2; i++)
        {
            g->g2dStats.lastReason[i] = out->lastReason[i];
            g->g2dStats.lastLine[i] = out->lastLine[i];
        }
    }
}

// ---------------------------------------------------------------------------
// Engines B and A on a worker thread (hds_ds_set_gx2d_thread, _thread_a)
//
// Engine B's work for a line (its picture in ds->screen, its internal
// latches) is queued at the point the synchronous path does it, after
// engine A's line, with copies of everything it reads that can change
// meanwhile without a wait: its registers, palette and OAM, POWCNT1. The
// rest it reads only changes through the bus, which first waits for the
// queued work (hds_gpu2d_sync): engine B's BG / OBJ VRAM (the only VRAM a CPU
// or DMA can write while engine B reads it: extended palette banks are not
// CPU-mapped, display capture writes LCDC banks), the VRAM mapping and
// VRAMCNT. Its V-Blank latches and the BGxX/Y reloads go through the same
// queue, in order. Engine B never reads what engine A writes (capture,
// display FIFO, 3D are engine A's), and the two write different screens of
// a line. Every point that reads or resets engine B's state, or needs both
// screens (frame end, save states, reset, destroy, the option), waits for
// the queue first. So each line is rendered from the same inputs as the
// synchronous path, bit for bit, whatever the threads' timing. (The same
// shape as the 3D worker: hds_gpu3d.cpp.)
//
// Engine A's software lines go through the same queue (in order with engine
// B's), the same way, plus what only engine A has, done on the emulation
// thread when the line is queued, where the synchronous path does it:
//  - its 3D line: hds_gpu3d_line_async (the render point, a GPU frame's
//    software render) under the conditions engine_line / compose / capture_line
//    ask for it; the worker waits for that line of the render itself
//    (hds_gpu3d_line_wait_async). Whatever writes the 3D frame again (a new
//    render, state, reset) waits for engine A's queued lines first
//    (hds_gpu2d_sync_a in hds_gpu3d.cpp).
//  - the display FIFO (fifo_line triggers DMA: emulation state): run here,
//    its 256 pixels copied into the job.
//  - the capture writes LCDC memory and reads it (source B, VRAM display):
//    the bus waits before any CPU / DMA access to the LCDC region, and before
//    writes to engine A's BG / OBJ VRAM.
//  - deferred GPU frames stay here: defer_start and defer_close wait first.

// (a whole frame of both engines fits: the emulation thread does not stop at a full queue while engine
// A's lines wait for the 3D render)
#define GX2D_JOBS 512

struct Gpu2dJob
{
    int eng;                    // 0 = engine A, 1 = engine B
    int type, arg;              // JOB_*; the line, or the register offset (JOB_RELOAD)
    int palNew, oamNew;         // pal / oam hold a new copy (else: unchanged since the last one)
    u32 powcnt1;
    int capture;                // engine A: capture running in this frame
    int wait3d;                 // engine A: p3d is a line of a render still running
    const u32 *p3d;             // engine A: its 3D line (hds_gpu3d_line_async), or NULL
    u32 regs[0x70 / 4];         // the engine's registers (4000000h / 4001000h - +6Fh)
    u8 pal[0x400];              // the engine's palettes (BG, OBJ)
    u8 oam[0x400];
    u16 fifo[256];              // engine A: the display FIFO pixels of the line (when fifo_line ran)
};

struct Gpu2dWorker
{
    HdsThread *thread;
    HdsSignal *start;           // main -> worker: jobs posted (or quit)
    HdsSignal *progress;        // worker -> main: done reached waitFor
    // (fields written by the main thread and by the worker on separate 128-byte
    // cache lines: each side polls the other's without the line bouncing back)
    u8 pad0[128];
    volatile u32 posted;        // jobs posted (main)
    volatile u32 waitFor;       // the count main waits for (0: not waiting) (main)
    volatile int quit;          // (main)
    u8 pad1[128];
    volatile u32 done;          // jobs done, published after their results (worker)
    volatile int sleeping;      // the worker is (about to be) waiting on `start` (worker)
    u8 pad2[128];
    HdsDs *ds;
    u64 busy;                   // worker time in jobs (profiler, read by main after a full wait)
    u64 busyTaken;
    u8 pal[2][0x400], oam[2][0x400];   // the worker's copies of each engine's palette and OAM
    Gpu2dJob jobs[GX2D_JOBS];
};

static void job_run(Gpu2dWorker *w, Gpu2dJob *j)
{
    HdsDs *ds = w->ds;
    HdsGpu2d *g = G(ds);
    int k = j->eng;
    Gpu2dEngine *e = &g->e[k];
    if (j->palNew) memcpy(w->pal[k], j->pal, sizeof(w->pal[k]));
    if (j->oamNew) memcpy(w->oam[k], j->oam, sizeof(w->oam[k]));
    e->regs = j->regs;
    e->pal = w->pal[k];
    e->oam = w->oam[k];
    e->onWorker = 1;
    if (j->type == JOB_LINE)
    {
        if (k == 0)
        {
            e->capture = j->capture;
            e->given3d = j->p3d;
            e->givenFifo = j->fifo;
            if (j->wait3d) hds_gpu3d_line_wait_async(ds, j->arg);
        }
        engine_step(ds, g, e, j->arg, j->powcnt1);
    }
    else if (j->type == JOB_VBLANK) engine_vblank(e);
    else
    {
        u32 off = (u32)j->arg;
        if (off < 0x30) reload_ref(e, 0, off < 0x2C ? 1 : 2);
        else reload_ref(e, 1, off < 0x3C ? 1 : 2);
    }
}

static void worker_main(void *arg)
{
    Gpu2dWorker *w = (Gpu2dWorker *)arg;
    for (;;)
    {
        u32 n;
        u64 t0;
        // sleep when nothing is posted: `sleeping` then `posted` here, `posted`
        // then `sleeping` in engine_post (full barriers): a post is never missed
        while (w->done == w->posted && !w->quit)
        {
            w->sleeping = 1;
            hds_sync();
            if (w->done == w->posted && !w->quit) hds_signal_wait(w->start);
            w->sleeping = 0;
        }
        if (w->done == w->posted) return;   // quit, nothing left
        hds_lwsync();                       // the count before the job's contents
        t0 = hds_prof_now();
        job_run(w, &w->jobs[w->done % GX2D_JOBS]);
        if (t0) w->busy += hds_prof_now() - t0;
        n = w->done + 1;
        hds_lwsync();                       // the job's results before the count
        w->done = n;
        hds_sync();                         // the count before reading `waitFor`
        if (w->waitFor && (s32)(n - w->waitFor) >= 0) hds_signal_post(w->progress);
    }
}

// Waits until `done` reaches n (main thread). While engine A's lines wait for the 3D render, the main
// thread draws blocks of it rather than sleep (hds_gpu3d_help_step: hds_ds_set_gx_help, the same pixels).
static void worker_wait(Gpu2dWorker *w, u32 n)
{
    if ((s32)(w->done - n) < 0)
    {
        hds_sync();                         // `posted` before reading `sleeping`
        if (w->sleeping) hds_signal_post(w->start);   // jobs may wait without a wake-up
        for (;;)
        {
            if (w->ds->gx2dPendingA && hds_gpu3d_help_step(w->ds))
            {
                if ((s32)(w->done - n) >= 0) break;
                continue;
            }
            w->waitFor = n;
            hds_sync();                     // `waitFor` before reading the count
            if ((s32)(w->done - n) >= 0) break;
            hds_signal_wait(w->progress);
        }
        w->waitFor = 0;
    }
    hds_lwsync();                           // the count before the results
}

static void worker_free(Gpu2dWorker *w)
{
    if (!w) return;
    if (w->thread)
    {
        w->quit = 1;
        hds_sync();
        hds_signal_post(w->start);
        hds_thread_join(w->thread);
    }
    if (w->start) hds_signal_destroy(w->start);
    if (w->progress) hds_signal_destroy(w->progress);
    free(w);
}

static Gpu2dWorker *worker_get(HdsDs *ds, HdsGpu2d *g)
{
    Gpu2dWorker *w;
    if (g->worker || g->workerFailed) return g->worker;
    w = (Gpu2dWorker *)calloc(1, sizeof(Gpu2dWorker));
    if (w && hds_thread_available())
    {
        w->ds = ds;
        w->start = hds_signal_create();
        w->progress = hds_signal_create();
        if (w->start && w->progress) w->thread = hds_thread_create(worker_main, w, HDS_THREAD_ROLE_GX2D);
    }
    ds->gx2dPalDirty = ds->gx2dOamDirty = 1;   // the worker's copies start empty
    ds->gx2dPalDirtyA = ds->gx2dOamDirtyA = 1;
    if (!w || !w->thread)
    {
        worker_free(w);
        g->workerFailed = 1;
        HDS_WARN("[gx2d] no worker thread: 2D engines synchronous");
        return 0;
    }
    HDS_INFO("[gx2d] 2D worker thread (engine B %s, engine A %s)", ds->gx2dThread ? "on" : "off", ds->gx2dThreadA ? "on" : "off");
    g->worker = w;
    return w;
}

// Engine A's line: what the synchronous path does on the emulation thread for it (the 3D line, the display
// FIFO), in its order (engine_line: compose's BG0, VRAM-display FIFO, then capture_line). Before the job's
// slot is taken: the FIFO's DMA may write registers (a reload is queued then).
struct Gpu2dGather
{
    int capture, wait3d, fifo;
    const u32 *p3d;
};

static void engine_a_gather(HdsDs *ds, HdsGpu2d *g, Gpu2dGather *j, int line)
{
    static const u8 capH[4] = { 128, 64, 128, 192 };
    u32 dispcnt = ds->io2dA[0], cap = ds->io2dA[0x64 >> 2];
    int dmode = (int)((dispcnt >> 16) & 3), sel = (int)((cap >> 29) & 3), w3d, fifo = 0;
    int srcA3d = (cap & 0x01000000u) != 0;
    if (!(ds->powcnt1 & 0x2)) dmode = 0;
    j->capture = g->captureOn;
    j->p3d = 0;
    j->wait3d = 0;
    j->fifo = 0;
    if ((dmode == 1 || (g->captureOn && sel != 1 && !srcA3d)) && (dispcnt & 0x108) == 0x108)
    {
        j->p3d = hds_gpu3d_line_async(ds, line, &w3d);
        j->wait3d |= w3d;
    }
    if (dmode == 3)
    {
        fifo_line(ds, g);
        fifo = 1;
    }
    if (g->captureOn && line < capH[(cap >> 20) & 3] && lcdc_bank(ds, (int)((cap >> 16) & 3)))
    {
        if (sel != 1 && srcA3d)
        {
            j->p3d = hds_gpu3d_line_async(ds, line, &w3d);
            j->wait3d |= w3d;
        }
        if (sel != 0 && (cap & 0x02000000u))
        {
            fifo_line(ds, g);
            fifo = 1;
        }
    }
    j->fifo = fifo;
}

// Queues an engine's work (main thread); 0 when there is no worker.
static int engine_post(HdsDs *ds, HdsGpu2d *g, int eng, int type, int arg)
{
    Gpu2dWorker *w = worker_get(ds, g);
    Gpu2dJob *j;
    Gpu2dGather ga;
    int *palDirty = eng ? &ds->gx2dPalDirty : &ds->gx2dPalDirtyA, *oamDirty = eng ? &ds->gx2dOamDirty : &ds->gx2dOamDirtyA;
    if (!w) return 0;
    memset(&ga, 0, sizeof(ga));
    if (eng == 0 && type == JOB_LINE) engine_a_gather(ds, g, &ga, arg);
    if (w->posted - w->done >= GX2D_JOBS) worker_wait(w, w->posted - GX2D_JOBS + 1);   // queue full
    j = &w->jobs[w->posted % GX2D_JOBS];
    j->eng = eng;
    j->type = type;
    j->arg = arg;
    j->palNew = j->oamNew = 0;
    if (type == JOB_LINE)
    {
        if (eng == 0)
        {
            j->capture = ga.capture;
            j->p3d = ga.p3d;
            j->wait3d = ga.wait3d;
            if (ga.fifo) memcpy(j->fifo, g->fifoLine, sizeof(j->fifo));
        }
        // the palette and OAM only when written since the last copy (the bus
        // marks writes to each engine's halves; hds_gpu2d_sync marks all)
        j->powcnt1 = ds->powcnt1;
        if (*palDirty)
        {
            memcpy(j->pal, ds->palette + (eng ? 0x400 : 0), sizeof(j->pal));
            j->palNew = 1;
            *palDirty = 0;
        }
        if (*oamDirty)
        {
            memcpy(j->oam, ds->oam + (eng ? 0x400 : 0), sizeof(j->oam));
            j->oamNew = 1;
            *oamDirty = 0;
        }
    }
    memcpy(j->regs, eng ? ds->io2dB : ds->io2dA, sizeof(j->regs));
    hds_lwsync();                           // the job before the count
    w->posted = w->posted + 1;
    ds->gx2dPending = 1;
    if (eng == 0) ds->gx2dPendingA = 1;
    // a sleeping worker is woken once 8 jobs wait (a wake-up costs a system
    // call; every wait for the worker wakes it first)
    hds_sync();                             // the count before reading `sleeping`
    if (w->sleeping && w->posted - w->done >= 8) hds_signal_post(w->start);
    return 1;
}

static void engine_queue(HdsDs *ds, HdsGpu2d *g, int eng, int type, int arg)
{
    if (engine_post(ds, g, eng, type, arg)) return;
    // no worker: as without the option
    {
        Gpu2dEngine *e = &g->e[eng];
        u32 off = (u32)arg;
        if (type == JOB_LINE) engine_step(ds, g, e, arg, ds->powcnt1);
        else if (type == JOB_VBLANK) engine_vblank(e);
        else if (off < 0x30) reload_ref(e, 0, off < 0x2C ? 1 : 2);
        else reload_ref(e, 1, off < 0x3C ? 1 : 2);
    }
}

void hds_gpu2d_sync(HdsDs *ds)
{
    HdsGpu2d *g = G(ds);
    // a deferred frame's lines are rendered first (VRAMCNT, state, reset, options)
    if (ds->g2dDefer && g)
    {
        defer_flush(ds, g, &g->e[0], HDS_G2D_R_REMAP, ds->line);
        defer_flush(ds, g, &g->e[1], HDS_G2D_R_REMAP, ds->line);
    }
    hds_gpu2d_sync_worker(ds);
}

void hds_gpu2d_sync_a(HdsDs *ds)
{
    if (ds->gx2dPendingA) hds_gpu2d_sync_worker(ds);
}

void hds_gpu2d_sync_worker(HdsDs *ds)
{
    HdsGpu2d *g = G(ds);
    Gpu2dWorker *w;
    int i;
    // anything may change from here on outside the bus (state load, reset,
    // cheats): the next queued line copies the palettes and OAM again
    ds->gx2dPalDirty = ds->gx2dOamDirty = 1;
    ds->gx2dPalDirtyA = ds->gx2dOamDirtyA = 1;
    if (!ds->gx2dPending) return;
    w = g ? g->worker : 0;
    if (w)
    {
        int prof = hds_prof_active ? hds_prof_switch(HDS_PROF_2D_B) : -1;   // waiting: charged to engine B
        worker_wait(w, w->posted);
        // the engines as the synchronous path leaves them
        for (i = 0; i < 2; i++)
        {
            Gpu2dEngine *e = &g->e[i];
            e->regs = i ? ds->io2dB : ds->io2dA;
            e->pal = ds->palette + (i ? 0x400 : 0);
            e->oam = ds->oam + (i ? 0x400 : 0);
            e->onWorker = 0;
        }
        if (w->busy != w->busyTaken)
        {
            hds_prof_add(HDS_PROF_2D_B_THREAD, w->busy - w->busyTaken);
            w->busyTaken = w->busy;
        }
        HDS_PROF_END(prof);
    }
    ds->gx2dPending = 0;
    ds->gx2dPendingA = 0;
}

// A line of a frame that is not drawn: engine_step's latches (windows, reference points, mosaic counters) and the
// display FIFO's DMA, which the program can see; nothing else.
static void engine_skip(HdsDs *ds, HdsGpu2d *g, Gpu2dEngine *e, int line)
{
    if (line == 0)
    {
        int l;
        for (l = 193; l < 263; l++) update_windows(e, l);
        e->bgMosV = e->objMosV = 0;
    }
    update_windows(e, line);
    if (e->id == 0 && line_dmode(e, ds->powcnt1) == 3) fifo_line(ds, g);
    advance_line(e);
}

void hds_gpu2d_line(HdsDs *ds, int line)
{
    HdsGpu2d *g = G(ds);
    if (!g) return;
    if (line == 0)
    {
        // frame start; capture enabled during the previous frame starts now, and
        // the display FIFO starts over (its contents stay)
        g->captureOn = (ds->io2dA[0x64 >> 2] & 0x80000000u) != 0;
        g->fifoWr = g->fifoRd = 0;
        g->skip = ds->drawSkipped = ds->skipDraw && !g->captureOn;
        if (g->skip)
        {
            hds_gpu2d_sync(ds);   // the engines' latches come back to this thread
            hds_gpu3d_skip(ds);
        }
        else defer_start(ds, g);
    }
    g->fifoLineValid = 0;
    if (g->skip)
    {
        HDS_PROF_BEGIN(prof, HDS_PROF_2D_A);
        engine_skip(ds, g, &g->e[0], line);
        engine_skip(ds, g, &g->e[1], line);
        if (line == 191) g->skip = 0;   // V-Blank and its register writes go the usual way
        HDS_PROF_END(prof);
        return;
    }
    {
        HDS_PROF_BEGIN(prof, HDS_PROF_2D_A);
        if (g->e[0].defer && engine_record(ds, g, &g->e[0], line, ds->powcnt1)) {}
        else if (on_worker(ds, g, 0)) engine_queue(ds, g, 0, JOB_LINE, line);
        else engine_step(ds, g, &g->e[0], line, ds->powcnt1);
        HDS_PROF_END(prof);
    }
    {
        HDS_PROF_BEGIN(prof, HDS_PROF_2D_B);
        if (g->e[1].defer && engine_record(ds, g, &g->e[1], line, ds->powcnt1)) {}
        else if (on_worker(ds, g, 1)) engine_queue(ds, g, 1, JOB_LINE, line);
        else engine_step(ds, g, &g->e[1], line, ds->powcnt1);
        HDS_PROF_END(prof);
    }
    if (line == 191 && ds->g2dMode) defer_close(ds, g);
}

void hds_gpu2d_vblank(HdsDs *ds)
{
    HdsGpu2d *g = G(ds);
    int i;
    if (!g) return;
    for (i = 0; i < 2; i++)
    {
        if (on_worker(ds, g, i)) engine_queue(ds, g, i, JOB_VBLANK, 0);
        else engine_vblank(&g->e[i]);
    }
    if (g->captureOn)
    {
        ds->io2dA[0x64 >> 2] &= 0x7FFFFFFFu;   // capture done: enable/busy bit cleared at line 192
        g->captureOn = 0;
    }
}

// ---------------------------------------------------------------------------
// Micro-benchmark (hds_gpu2d_bench): each stage over lines 0-191, on a copy
// of the 2D unit (its line buffers, latches, merge buffers) with copies of the
// registers in which engine A's 3D layer is off (the 3D unit is not touched),
// the output to a scratch buffer: the machine itself is not changed.

#define BENCH_EVICT (4u << 20)   // bytes written between cold runs (more than the 1 MB L2)

static u64 s_benchSink;

static void bench_evict(u8 *buf)
{
    u32 i;
    for (i = 0; i < BENCH_EVICT; i += 64) buf[i] = (u8)(buf[i] + 1);
    s_benchSink += buf[BENCH_EVICT / 2];
}

enum { BS_VRAM, BS_BG0, BS_BG1, BS_BG2, BS_BG3, BS_OBJ, BS_COMPOSE_PX, BS_COMPOSE_LAYERS, BS_OUT, BS_COUNT };

static void bench_stage(HdsDs *ds, HdsGpu2d *g, Gpu2dEngine *e, int stage, u8 *scratch)
{
    int line;
    for (line = 0; line < 192; line++)
        switch (stage)
        {
        case BS_VRAM: e->viewValid = 0; resolve_vram(ds, g, e); break;
        case BS_BG0: case BS_BG1: case BS_BG2: case BS_BG3: hds2d_render_bg(ds, e, stage - BS_BG0, line); break;
        case BS_OBJ: hds2d_render_obj(ds, e, line); break;
        case BS_COMPOSE_PX: e->objLine = line; compose_pixels(ds, e, line); break;     // includes its BGs
        case BS_COMPOSE_LAYERS: e->objLine = line; compose_layers(ds, e, line); break;
        default: put_line(scratch + line * 768, e->out, hds2d_reg16(e, 0x6C)); break;
        }
}

void hds_gpu2d_bench(HdsDs *ds, int reps)
{
    static const char *const names[BS_COUNT] = { "vram views", "BG0", "BG1", "BG2", "BG3", "OBJ",
                                                  "compose per pixel (incl. BGs)", "compose by layer (incl. BGs)", "output" };
    static const char *const kinds[5] = { "text", "affine", "extended", "large bitmap", "off" };
    HdsGpu2d *g = G(ds), *c;
    u8 *scratch, *evict;
    u32 regs[2][0x70 / 4];
    u64 freq = hds_prof_frequency();
    int i, st, r;
    if (!g || !hds_prof_clock() || !freq) { HDS_WARN("[bench2d] no clock"); return; }
    if (reps < 1) reps = 1;
    hds_gpu2d_sync(ds);
    c = (HdsGpu2d *)malloc(sizeof(HdsGpu2d));
    scratch = (u8 *)malloc(256 * 192 * 3);
    evict = (u8 *)calloc(1, BENCH_EVICT);
    if (!c || !scratch || !evict) { free(c); free(scratch); free(evict); HDS_WARN("[bench2d] out of memory"); return; }
    memcpy(c, g, sizeof(*c));
    c->worker = 0;
    memcpy(regs[0], ds->io2dA, sizeof(regs[0]));
    memcpy(regs[1], ds->io2dB, sizeof(regs[1]));
    regs[0][0] &= ~8u;   // engine A's BG0 as a 2D BG: the 3D unit stays as it is
    HDS_INFO("[bench2d] frame %llu, %d runs a stage, cycles per pixel at 3.2 GHz (cache-warm / after evicting the caches)",
             (unsigned long long)ds->frames, reps);
    for (i = 0; i < 2; i++)
    {
        Gpu2dEngine *e = &c->e[i];
        u32 dispcnt = regs[i][0];
        e->regs = regs[i];
        e->pal = ds->palette + (i ? 0x400 : 0);
        e->oam = ds->oam + (i ? 0x400 : 0);
        e->onWorker = 1;   // no profiler calls from here
        HDS_INFO("[bench2d] engine %c: DISPCNT %08x, BG mode %u, BLDCNT %04x, windows %u, OBJ %s", i ? 'B' : 'A', dispcnt,
                 dispcnt & 7, hds2d_reg16(e, 0x50), (dispcnt >> 13) & 7, (dispcnt & 0x1000) ? "on" : "off");
        for (st = 0; st < BS_COUNT; st++)
        {
            u64 warm = 0, cold = 0, t0;
            double px = 256.0 * 192.0 * (double)reps, k = 3.2e9 / (double)freq;
            char what[64];
            if (st >= BS_BG0 && st <= BS_BG3)
            {
                int bg = st - BS_BG0, kind = hds2d_bg_kind(e, bg);
                if (!(dispcnt & (0x100u << bg)) || kind == HDS2D_BG_NONE) continue;
                sprintf(what, "BG%d %s%s", bg, kinds[kind], kind == HDS2D_BG_EXT && (hds2d_reg16(e, 8 + 2 * bg) & 0x80) ? " bitmap" : "");
            }
            else
                sprintf(what, "%s", names[st]);
            bench_stage(ds, c, e, st, scratch);   // warm-up
            t0 = hds_prof_clock();
            for (r = 0; r < reps; r++) bench_stage(ds, c, e, st, scratch);
            warm = hds_prof_clock() - t0;
            for (r = 0; r < reps; r++)
            {
                bench_evict(evict);
                t0 = hds_prof_clock();
                bench_stage(ds, c, e, st, scratch);
                cold += hds_prof_clock() - t0;
            }
            HDS_INFO("[bench2d] %c %-30s warm %7.1f  cold %7.1f cycles/px  (%.2f / %.2f ms a frame)", i ? 'B' : 'A', what,
                     (double)warm * k / px, (double)cold * k / px, (double)warm * 1000.0 / (double)freq / reps,
                     (double)cold * 1000.0 / (double)freq / reps);
        }
    }
    free(c);
    free(scratch);
    free(evict);
}

// ---------------------------------------------------------------------------
// Save state: the internal registers and latches, and the line buffers (at
// a frame boundary they are rewritten before use, but they are saved so a
// state is exact at any point). The VRAM page views and merge buffers are
// resolved again at every line.

void hds_gpu2d_state(HdsStateIO *io, HdsDs *ds)
{
    HdsGpu2d *g = G(ds);
    int i;
    hds_sio_marker(io, "2D  ");
    for (i = 0; i < 2; i++)
    {
        Gpu2dEngine *e = &g->e[i];
        hds_sio_s32s(io, e->refX, 2);
        hds_sio_s32s(io, e->refY, 2);
        hds_sio_ints(io, e->winV, 2);
        hds_sio_int(io, &e->bgMosV);
        hds_sio_int(io, &e->objMosV);
        hds_sio_words(io, &e->bg[0][0], 4 * 256);
        hds_sio_words(io, e->objColor, 256);
        hds_sio_raw(io, e->objPrio, 256);
        hds_sio_raw(io, e->objFlags, 256);
        hds_sio_raw(io, e->objAlpha, 256);
        hds_sio_raw(io, e->objWin, 256);
        hds_sio_range(io, &e->objLine, -1, 262);
        hds_sio_words(io, e->out, 256);
    }
    hds_sio_u16s(io, g->fifo, 16);
    {
        int wr = (int)g->fifoWr, rd = (int)g->fifoRd;
        hds_sio_range(io, &wr, 0, 14);
        hds_sio_range(io, &rd, 0, 15);
        if (hds_sio_loading(io))
        {
            g->fifoWr = (u32)wr;
            g->fifoRd = (u32)rd;
        }
    }
    hds_sio_u16s(io, g->fifoLine, 256);
    hds_sio_int(io, &g->fifoLineValid);
    hds_sio_int(io, &g->captureOn);
    if (hds_sio_loading(io))
    {
        int k;
        for (k = 0; k < HDS_G2D_BANK_PAGES; k++) ds->vramPageGen[k]++;   // VRAM replaced (GPU upload caches)
        for (k = 0; k < (HDS_VRAM_SIZE >> 10); k++) ds->vramSubGen[k]++;
    }
}

// Diagnostic (hdstest --dump-video FRAME): both engines' control registers and
// what their OBJs are (the first 3 of each kind), to find a missing layer.
void hds_gpu2d_debug_dump(HdsDs *ds)
{
    HdsGpu2d *g = (HdsGpu2d *)ds->gpu2d;
    int i, k;
    if (!g) return;
    for (i = 0; i < 2; i++)
    {
        Gpu2dEngine *e = &g->e[i];
        const u8 *oam = ds->oam + i * 0x400;
        int cnt[4][4];
        memset(cnt, 0, sizeof(cnt));
        HDS_INFO("[video] engine %c DISPCNT %08x BGCNT %04x %04x %04x %04x BLDCNT %04x BLDALPHA %04x BLDY %04x WININ %04x WINOUT %04x MASTER_BRIGHT %04x",
                 'A' + i, hds2d_reg32(e, 0), hds2d_reg16(e, 8), hds2d_reg16(e, 0xA), hds2d_reg16(e, 0xC), hds2d_reg16(e, 0xE),
                 hds2d_reg16(e, 0x50), hds2d_reg16(e, 0x52), hds2d_reg16(e, 0x54), hds2d_reg16(e, 0x48), hds2d_reg16(e, 0x4A), hds2d_reg16(e, 0x6C));
        if (!i) HDS_INFO("[video] engine A DISPCAPCNT %08x (capturing this frame: %d)", hds2d_reg32(e, 0x64), g->captureOn);
        for (k = 0; k < 128; k++)
        {
            u32 a0 = oam[k * 8] | (oam[k * 8 + 1] << 8), a1 = oam[k * 8 + 2] | (oam[k * 8 + 3] << 8), a2 = oam[k * 8 + 4] | (oam[k * 8 + 5] << 8);
            int rs = (a0 >> 8) & 3, mode = (a0 >> 10) & 3;
            if (rs == 2) continue;
            cnt[mode][rs]++;
            if (cnt[mode][rs] <= 3) HDS_INFO("[video]   OBJ %3d attributes %04x %04x %04x", k, a0, a1, a2);
        }
        for (k = 0; k < 4; k++)
            if (cnt[k][0] + cnt[k][1] + cnt[k][3])
                HDS_INFO("[video]   OBJ mode %d: %d plain, %d affine, %d double-size", k, cnt[k][0], cnt[k][1], cnt[k][3]);
    }
    HDS_INFO("[video] VRAMCNT A-I %02x %02x %02x %02x %02x %02x %02x %02x %02x, POWCNT1 %04x", ds->vramcnt[0], ds->vramcnt[1], ds->vramcnt[2],
             ds->vramcnt[3], ds->vramcnt[4], ds->vramcnt[5], ds->vramcnt[6], ds->vramcnt[7], ds->vramcnt[8], (unsigned)ds->powcnt1);
}
