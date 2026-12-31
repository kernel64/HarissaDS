// HarissaDS - 2D engines A and B: internal interface between the 2D files
// (hds_gpu2d.cpp: line driver, VRAM views, windows, compositing, display
// modes, capture, master brightness; hds_gpu2d_bg.cpp: backgrounds;
// hds_gpu2d_obj.cpp: OBJs) and the pure helpers checked by the unit tests.
//
// Written from GBATEK ("DS Video", "LCD I/O ...", "LCD OBJ ...",
// "DS Video Capture and Main Memory Display Mode", "DS 3D Final 2D Output").
//
// Colours inside the 2D unit are 18-bit: bits 0-5 R, 6-11 G, 12-17 B (the
// 3D format of hds_gpu.h); BGR555 colours are expanded with c6 = c5 * 2.
#ifndef HDS_GPU2D_H
#define HDS_GPU2D_H

#include "hds_gpu.h"
#include "hds_g2d.h"
#include "../common/hds_prof.h"

// A profiler section of the 2D unit at `level` (hds_prof.h), on the emulation
// thread only (not from engine B's worker), ended by HDS_PROF_END.
#define HDS2D_PROF(var, e, level, section) \
    int var = (!(e)->onWorker && hds_prof_active >= (level)) ? hds_prof_switch(section) : -1

// Line buffer pixel flags (on top of the 18-bit colour)
#define HDS2D_OPAQUE 0x80000000u
#define HDS2D_3D 0x40000000u          // BG0 pixel from the 3D engine; alpha in bits 18-22
#define HDS2D_RGB 0x0003FFFFu

// OBJ pixel flags (Gpu2dEngine::objFlags)
#define HDS2D_OBJ_SEMI 1              // semi-transparent OBJ (mode 1)
#define HDS2D_OBJ_BITMAP 2            // bitmap OBJ (mode 3): alpha in objAlpha
#define HDS2D_OBJ_MOSAIC 4            // drawn by an OBJ with the mosaic flag

enum { HDS2D_BG_TEXT = 0, HDS2D_BG_AFFINE, HDS2D_BG_EXT, HDS2D_BG_LARGE, HDS2D_BG_NONE };

struct Gpu2dEngine
{
    int id;                         // 0 = engine A, 1 = engine B
    u32 *regs;                      // ds->io2dA / io2dB (4000000h-400006Fh as written)
    const u8 *pal;                  // standard palettes: BG at +0, OBJ at +200h
    const u8 *oam;
    // internal affine reference points of BG2 / BG3 (sign-extended 28-bit, 20.8 fixed point)
    s32 refX[2], refY[2];
    int winV[2];                    // window 0/1 vertical "inside" flags
    int bgMosV, objMosV;            // vertical mosaic counters (0 = first line of a block)
    // VRAM as this engine sees it, resolved once per line (16 KB pages)
    const u8 *bgPage[32];
    const u8 *objPage[16];
    u32 bgPageMask, objPageMask;    // number of pages - 1
    int onWorker;                   // rendered by the 2D worker thread now (no profiler calls)
    // engine A's line on the 2D worker: what the emulation thread gathered for it when it queued it
    int capture;                    // capture running in this frame (HdsGpu2d::captureOn then)
    const u32 *given3d;             // its 3D line (hds_gpu3d_line_async; waited for)
    const u16 *givenFifo;           // its display FIFO pixels (fifo_line ran then)
    int viewValid;                  // the views above are those of mapping viewGen without merged pages
    u32 viewGen;                    // (else they are resolved again at each line)
    const u8 *bgExt[4];             // BG extended palette slots (8 KB), NULL = not allocated
    const u8 *objExt;               // OBJ extended palette (8 KB), NULL = not allocated
    // line buffers
    u32 bg[4][256];
    u32 objColor[256];              // 18-bit colour | HDS2D_OPAQUE
    u8 objPrio[256], objFlags[256], objAlpha[256];
    u8 objWin[256];
    int objLine;                    // line the OBJ buffers were rendered for (-1: none)
    u32 out[256];                   // composited line (18-bit), before master brightness
    // deferred frame (hds_g2d.h): the lines recorded so far, rendered later by the GPU or in software
    int defer;                      // this frame is being recorded
    int recLines;                   // lines recorded (0..192)
    int reason, reasonLine;         // this frame's HDS_G2D_R_* (software) and its line
    u16 recPowcnt0;                 // POWCNT1 at line 0 (screen swap check)
    const u32 *replay3d;            // while a recorded line is rendered: its 3D line
    int replaying;
    int palSnaps, palSnapLines;     // palette snapshots taken this frame, and the recorded lines that have theirs
    HdsG2dLine rec[192];
    u8 palSnap[HDS_G2D_PAL_SNAPS][0x400];
    int objPalSnaps, objPalSnapLines;   // the same for the OBJ palette
    u8 objPalSnap[HDS_G2D_OBJPAL_SNAPS][0x200];
    int oamSnaps, oamSnapLines;     // the same for OAM
    u8 oamSnap[HDS_G2D_OAM_SNAPS][0x400];
    u8 replayPal[0x400];            // the palettes of the recorded line being rendered, when one is a snapshot
    int extSnaps, extSnapLines;     // the same for the BG extended palettes (a VRAMCNT write re-allocates their bank)
    u8 extAvail[HDS_G2D_EXT_SNAPS]; // per snapshot: bit n, slot n allocated
    u8 extSnap[HDS_G2D_EXT_SNAPS][4][0x2000];
};

struct HdsGpu2d
{
    Gpu2dEngine e[2];
    // pages shared by several banks are OR-merged here (rare); 48 pages per engine
    u8 merge[2][48][0x4000];
    u8 extMerge[2][5][0x2000];
    u8 zero[0x4000];
    // main memory display FIFO (4000068h): a ring of 16 pixels, written a word
    // (2 pixels) at a time, read a pixel at a time even when nothing new came in
    u16 fifo[16];
    u32 fifoWr, fifoRd;
    u16 fifoLine[256];              // the FIFO pixels of the current line
    int fifoLineValid;
    int captureOn;                  // capture running in this frame (enabled at line 0)
    int skip;                       // lines 0-191 of a frame that is not drawn (hds_ds_set_skip_draw)
    struct Gpu2dWorker *worker;     // engine B's worker thread (kept across resets; NULL: none yet)
    int workerFailed;               // no worker could be created: engine B synchronous
    HdsG2dStats g2dStats;           // GPU path counts (hds_gpu2d_stats)
    u64 g2dFrame;                   // ds->frames at the current frame's line 0
};

// ---- helpers shared by the 2D files ----
static HDS_INLINE u32 hds2d_reg16(const Gpu2dEngine *e, u32 off) { return (e->regs[off >> 2] >> ((off & 2) * 8)) & 0xFFFF; }
static HDS_INLINE u32 hds2d_reg32(const Gpu2dEngine *e, u32 off) { return e->regs[off >> 2]; }

static HDS_INLINE u32 hds2d_bg8(const Gpu2dEngine *e, u32 off) { return e->bgPage[(off >> 14) & e->bgPageMask][off & 0x3FFF]; }
static HDS_INLINE u32 hds2d_bg16(const Gpu2dEngine *e, u32 off)
{
    const u8 *p = e->bgPage[(off >> 14) & e->bgPageMask] + (off & 0x3FFE);
    return (u32)p[0] | ((u32)p[1] << 8);
}
static HDS_INLINE u32 hds2d_obj8(const Gpu2dEngine *e, u32 off) { return e->objPage[(off >> 14) & e->objPageMask][off & 0x3FFF]; }
static HDS_INLINE u32 hds2d_obj16(const Gpu2dEngine *e, u32 off)
{
    const u8 *p = e->objPage[(off >> 14) & e->objPageMask] + (off & 0x3FFE);
    return (u32)p[0] | ((u32)p[1] << 8);
}
static HDS_INLINE u32 hds2d_le16(const u8 *p) { return (u32)p[0] | ((u32)p[1] << 8); }

// ---- pure helpers (unit-tested) ----
// BGR555 -> 18-bit (c6 = c5 * 2)
static HDS_INLINE u32 hds2d_expand(u32 c)
{
    return ((c & 0x1F) << 1) | ((c & 0x3E0) << 2) | ((c & 0x7C00) << 3);
}
// 18-bit -> BGR555 (c5 = c6 / 2)
static HDS_INLINE u32 hds2d_reduce(u32 c)
{
    return ((c >> 1) & 0x1F) | ((c >> 2) & 0x3E0) | ((c >> 3) & 0x7C00);
}
u32 hds2d_blend(u32 a, u32 b, int eva, int evb);          // BLDALPHA blending (EVA/EVB clamped to 16)
u32 hds2d_brighten(u32 a, int evy);                       // BLDY brightness increase
u32 hds2d_darken(u32 a, int evy);                         // BLDY brightness decrease
u32 hds2d_master(u32 c, u32 reg);                         // MASTER_BRIGHT
// 3D BG0 over a 2nd target with its own alpha (0-31): (c3d * (alpha + 1) + b * (31 - alpha)) >> 5 per 6-bit
// channel. The channels in 12-bit lanes of a 64-bit word (a lane's sum is at most 63 * 32): two multiplications
// instead of six (Xenon's multiplier is not pipelined); alpha 31 gives the 3D colour.
static HDS_INLINE u64 hds2d_lanes12(u32 c) { return (c & 63) | ((u64)(c & 0xFC0) << 6) | ((u64)(c & 0x3F000) << 12); }
static HDS_INLINE u32 hds2d_blend3d(u32 c3d, int alpha, u32 b)
{
    u64 s;
    if (alpha == 31) return c3d & HDS2D_RGB;
    s = hds2d_lanes12(c3d) * (u32)(alpha + 1) + hds2d_lanes12(b) * (u32)(31 - alpha);
    return (u32)((s >> 5) & 63) | ((u32)(s >> 11) & 0xFC0) | ((u32)(s >> 17) & 0x3F000);
}
// Capture blending of two BGR555+alpha values (bit 15 = alpha)
u32 hds2d_capture_blend(u32 a, u32 b, int eva, int evb);
// The same with the three channels in 10-bit lanes of one word; eva / evb already clamped to 16
static HDS_INLINE u32 hds2d_spread15(u32 c) { return (c & 0x1F) | ((c & 0x3E0) << 5) | ((c & 0x7C00) << 10); }
static HDS_INLINE u32 hds2d_capture_blend_fast(u32 a, u32 b, u32 eva, u32 evb)
{
    u32 fa = (a & 0x8000) ? eva : 0, fb = (b & 0x8000) ? evb : 0;
    u32 c = ((hds2d_spread15(a) * fa + hds2d_spread15(b) * fb) >> 4) & 0x03F0FC3Fu;   // each lane 0-62
    u32 over = c & 0x02008020u;                                                       // lanes past 31
    c = (c | (over - (over >> 5))) & 0x01F07C1Fu;                                     // ... clamped to 31
    return (c & 0x1F) | ((c >> 5) & 0x3E0) | ((c >> 10) & 0x7C00) | ((fa | fb) ? 0x8000u : 0u);
}
// Window horizontal test (WINxH): 1 when x is inside [X1, X2) with the DS rules
int hds2d_win_x(u32 winh, int x);
// Window vertical state update for a scanline (lower 8 bits compared)
int hds2d_win_v(int active, u32 winv, int line);
// OBJ sizes: shape 0-2, size 0-3 -> width / height in pixels (0 for shape 3)
void hds2d_obj_size(int shape, int size, int *w, int *h);

// ---- renderers ----
int hds2d_bg_kind(const Gpu2dEngine *e, int bg);           // HDS2D_BG_* of a BG in the current mode
void hds2d_render_bg(HdsDs *ds, Gpu2dEngine *e, int bg, int line);
void hds2d_render_obj(HdsDs *ds, Gpu2dEngine *e, int line);

#endif
