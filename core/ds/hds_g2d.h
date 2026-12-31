// HarissaDS - 2D engines on a GPU (hds_ds_set_gpu2d): the portable side.
//
// The 2D unit can defer a frame's rendering instead of rendering each line at
// its H-Blank. While a frame is deferred, each line's H-Blank only runs the
// cheap line driver (VRAM views, window and mosaic latches, affine reference
// points) and records what the line's render would read: the engine's
// registers, those latches, POWCNT1 and the 3D line (taken at the same point
// as the software render takes it, so the 3D unit's timing does not change).
// VRAM, palettes and OAM are read at the frame's end (line 191): a write to
// what an engine reads (its BG / OBJ VRAM, its half of the palette or OAM, a
// VRAMCNT change) while its frame is deferred first renders the recorded lines
// in software, exactly as they would have been rendered at their H-Blanks
// (nothing they read has changed yet), and the rest of the frame is rendered
// in software as usual. The same happens for lines the GPU path does not
// cover (display capture, VRAM / main memory display, merged VRAM pages, a
// screen swap mid-frame) and at the frame end for frames the GPU path does
// not cover (mosaic OBJs with a mosaic size). Nothing the emulation reads
// depends on when the 2D unit renders (capture frames are not deferred), so
// emulation results never change.
//
// A write to the BG half of an engine's standard palette does not end its
// deferral (backdrop and palette gradients change entries every few lines):
// the palette as the lines recorded so far read it is kept as a snapshot,
// those lines name it (HdsG2dLine.palSlot) and the GPU reads each line's BG
// colours from its line's palette. A write to the OBJ half still does (OBJ
// quads span lines).
//
// At line 191 the frame is handed to the sink (HdsG2dFrame: per-line records,
// VRAM views, palettes, OAM, 3D lines). The sink must take everything it needs
// during the call (the emulation goes on and writes VRAM in V-Blank). The
// builders below turn a frame into GPU data: a VRAM / palette / 3D data
// texture, a per-line parameter table and the OBJ quads; the shader kernel
// (hds_g2d_kernel.hlsl) renders from them. A GPU frame leaves ds->screen
// as it was for that engine's screen, unless the mode asks for the software
// render too (HDS_G2D_GPU_SOFT: traces, validation).
#ifndef HDS_G2D_H
#define HDS_G2D_H

#include "hds_ds.h"

enum
{
    HDS_G2D_OFF = 0,        // software rendering at each line (default)
    HDS_G2D_GPU = 1,        // deferred frames go to the sink; ds->screen not written for them
    HDS_G2D_GPU_SOFT = 2    // the same, and the software render of every frame too (ds->screen complete)
};

// Why an engine's frame was rendered in software (HdsG2dStats.reason)
enum
{
    HDS_G2D_R_NONE = 0,     // the GPU's frame
    HDS_G2D_R_OFF,          // GPU path off
    HDS_G2D_R_CAPTURE,      // display capture enabled (engine A)
    HDS_G2D_R_DISPMODE,     // VRAM display or main memory display FIFO
    HDS_G2D_R_MERGED,       // a VRAM page shared by several banks
    HDS_G2D_R_SWAP,         // POWCNT1 screen swap changed mid-frame
    HDS_G2D_R_VRAM,         // the engine's BG / OBJ VRAM written mid-frame
    HDS_G2D_R_PAL,          // the engine's palette written mid-frame
    HDS_G2D_R_OAM,          // the engine's OAM written mid-frame
    HDS_G2D_R_REMAP,        // VRAMCNT changed mid-frame (or another sync point)
    HDS_G2D_R_OBJMOSAIC,    // mosaic OBJs with a mosaic size
    HDS_G2D_R_OBJMANY,      // more OBJ quads than HDS_G2D_MAX_QUADS (OBJ state changing on many lines)
    HDS_G2D_R_COUNT
};
const char *hds_g2d_reason_name(int reason);

// One line as its render reads it (copies taken at the line's H-Blank).
struct HdsG2dLine
{
    u32 regs[0x70 / 4];     // the engine's registers 0-6Fh
    s32 refX[2], refY[2];   // BG2 / BG3 internal reference points used by this line
    u8 winV[2];             // window vertical states for this line
    u8 bgMosV;              // BG vertical mosaic counter for this line
    u8 objMosPost;          // OBJ vertical mosaic counter after this line (the next line's OBJs use it)
    u16 powcnt1;
    u8 palSlot;             // the standard palette this line read: 0 the frame's last, n > 0 snapshot n - 1 (HdsG2dEngine.palSnap)
    u8 extSlot;             // the same for the BG extended palettes (HdsG2dEngine.extSnap)
    u8 objPalSlot;          // the same for the OBJ palette, as the OBJs drawn during this line (the next line's) read it (.objPalSnap)
    u8 oamSlot;             // the same for OAM (.oamSnap)
    const u32 *line3d;      // engine A: the 3D line the render read (NULL: none / 3D off)
};

#define HDS_G2D_BANK_PAGES 41   // 16 KB pages of VRAM banks A-I (656 KB)

struct HdsG2dEngine
{
    int gpu;                    // 1: this frame is for the GPU
    int reason;                 // else why not (HDS_G2D_R_*), and the line it happened at
    int reasonLine;
    int screen;                 // 0 top, 1 bottom (POWCNT1 bit 15)
    const HdsG2dLine *lines;    // 192 lines
    // the engine's VRAM views (16 KB pages; NULL never: unmapped pages read a zero page)
    int nbg, nobj;              // 32 / 16 (engine A), 8 / 8 (engine B)
    const u8 *bgPage[32], *objPage[16];
    const u8 *bgExt[4], *objExt;   // extended palette slots (8 KB), NULL = not allocated
    const u8 *pal;              // the engine's palettes (BG at +0, OBJ at +200h; 1 KB)
    const u8 *palSnap;          // palSnaps earlier palettes of this frame, 1 KB each, the BG half valid (lines' palSlot)
    int palSnaps;
    const u8 *objPalSnap;       // objPalSnaps earlier OBJ palettes, 512 bytes each (lines' objPalSlot)
    int objPalSnaps;
    const u8 *extSnap;          // extSnaps earlier states of the BG extended palettes, 4 slots of 8 KB each (lines' extSlot)
    const u8 *extAvail;         // per snapshot: bit n, slot n was allocated (else its 8 KB are not valid)
    int extSnaps;
    const u8 *oam;              // the engine's OAM (1 KB)
    const u8 *oamSnap;          // earlier states of it this frame, 1 KB each (lines' oamSlot)
};

struct HdsG2dFrame
{
    HdsG2dEngine e[2];
    const u8 *vram;             // ds->vram (banks back to back)
    const u32 *pageGen;         // per bank page (HDS_G2D_BANK_PAGES): bumped by each write
    u64 frame;                  // ds->frames at the frame's start
    int gpu3d;                  // engine A's 3D layer: the GPU 3D render's (its line3d pixels are not rendered; not uploaded)
};

typedef void (*HdsG2dSink)(void *user, const HdsG2dFrame *frame);

// Mode HDS_G2D_*; sink called at line 191 of frames with an engine for the
// GPU (may be NULL: the frames are then still deferred and checked, for tests).
// Takes effect at the next frame start.
void hds_ds_set_gpu2d(HdsDs *ds, int mode, HdsG2dSink sink, void *user);

struct HdsG2dStats
{
    u64 frames;                         // frames seen since the last hds_gpu2d_stats(..., 1)
    u64 gpuFrames[2];                   // per engine, frames for the GPU
    u64 reasons[2][HDS_G2D_R_COUNT];    // per engine, software frames by reason
    int lastReason[2], lastLine[2];     // the last frame's
};
void hds_gpu2d_stats(HdsDs *ds, HdsG2dStats *out, int reset);

// ---------------------------------------------------------------------------
// GPU data (hds_g2d_build.cpp). Values are written as 32-bit words for the
// GPU's float textures and vertices: an integer v (|v| < 2^24) as its float's
// bits (hds_g2d_i, built with integer operations: no int-to-float conversion,
// a load-hit-store on Xenon), a few others as raw float bits. (A biased form,
// 12582912 + v subtracted in the shader, was tried first: the Xenos compiler
// reassociates (t - 12582912) * k + w into t * k + (w - 12582912 * k), which
// loses w. Shader inputs stay small integers so that any order is exact.)

static HDS_INLINE u32 hds_g2d_i(s32 v)
{
    u32 s = 0, a = (u32)v, e = 150;   // a's leading one moved to bit 23: exponent 127 + 23 minus the shift
    if (!v) return 0;
    if (v < 0)
    {
        s = 0x80000000u;
        a = 0u - a;
    }
    // (constant shifts only: a shift by a register amount is microcoded on Xenon)
    if (!(a & 0xFFF000u)) { a <<= 12; e -= 12; }
    if (!(a & 0xFC0000u)) { a <<= 6; e -= 6; }
    if (!(a & 0xE00000u)) { a <<= 3; e -= 3; }
    if (!(a & 0xC00000u)) { a <<= 2; e -= 2; }
    if (!(a & 0x800000u)) { a <<= 1; e -= 1; }
    return s | (e << 23) | (a & 0x7FFFFFu);
}

// Data texture: 1024 x 512 texels of 4 bytes (8-bit channels), a texel holding
// 4 consecutive bytes: native u32 = byte0 | byte1 << 8 | byte2 << 16 | byte3 << 24
// (ARGB: B = byte0, G = byte1, R = byte2, A = byte3). Regions (texel offsets):
#define HDS_G2D_DATA_W 1024
#define HDS_G2D_DATA_H 512
#define HDS_G2D_T_BG_A (0 * 1024)          // engine A BG view, 512 KB
#define HDS_G2D_T_OBJ_A (128 * 1024)       // engine A OBJ view, 256 KB
#define HDS_G2D_T_BG_B (192 * 1024)        // engine B BG view, 128 KB
#define HDS_G2D_T_OBJ_B (224 * 1024)       // engine B OBJ view, 128 KB
#define HDS_G2D_T_EXT_A (256 * 1024)       // engine A ext. palettes: BG slots 0-3, OBJ (8 KB each)
#define HDS_G2D_T_EXT_B (266 * 1024)
#define HDS_G2D_T_PAL (276 * 1024)         // palettes: engine A at +0, B at +256 (1 KB each)
#define HDS_G2D_T_PALSNAP (280 * 1024)     // BG palette snapshots, 128 texels each: engine A at +0, B at +24576 (192 each)
#define HDS_G2D_PAL_SNAPS 192              // at most one per line
#define HDS_G2D_T_EXTSNAP (328 * 1024)     // BG ext. palette snapshots, 4 slots of 2048 texels each: engine A at +0, B at +32768
#define HDS_G2D_EXT_SNAPS 4                // a frame with more goes to software
#define HDS_G2D_T_OBJPALSNAP (392 * 1024)  // OBJ palette snapshots, 128 texels each: engine A at +0, B at +2048
#define HDS_G2D_OBJPAL_SNAPS 16            // a frame with more goes to software
#define HDS_G2D_OAM_SNAPS 8      // OAM copies a frame (games that update their OBJs while the picture is displayed)
// (396 * 1024 on: unused; the 3D lines have their own texture, hds_g2d_upload_3d)

// Line table: a float texture 64 x 256 texels of 4 floats (engine A in
// columns 0-31, B in 32-63; rows 0-191 are the lines).
#define HDS_G2D_LINE_W 64
#define HDS_G2D_LINE_H 256
#define HDS_G2D_LINE_TEXELS 28

// Upload cache: what each chunk of a data texture holds (a texture set keeps one).
#define HDS_G2D_CHUNKS (32 + 16 + 8 + 8 + 10)
struct HdsG2dUploadCache
{
    const u8 *src[HDS_G2D_CHUNKS];
    u32 gen[HDS_G2D_CHUNKS];
    int valid;
};
void hds_g2d_upload_reset(HdsG2dUploadCache *c);
// Writes into the data texture `tex` (HDS_G2D_DATA_W words a row, write-only
// accesses: may be write-combined memory) the chunks that changed since this
// cache's last upload and the palettes. Returns the bytes written.
u32 hds_g2d_upload(HdsG2dUploadCache *c, const HdsG2dFrame *f, u32 *tex);
// One engine's line table into `tex` (HDS_G2D_LINE_W texels of 4 words a row; write-only).
void hds_g2d_build_lines(const HdsG2dFrame *f, int engine, u32 *tex);
// Engine A's 3D lines (raw pixels, as data texture texels) into the 3D layer
// texture (256 x 256 texels, pitchWords a row; write-only), unless the frame's
// 3D layer is the GPU's (f->gpu3d). Returns the bytes written.
u32 hds_g2d_upload_3d(const HdsG2dFrame *f, u32 *tex, u32 pitchWords);

// OBJ quads: 4 vertices each (quad list), each vertex 7 x 4 words (floats; integers as hds_g2d_i):
//   pos (4x, 4y in quarter pixels, depth key, 0)
//   t0 (box x, y, OBJ width, height)
//   t1 (box width, height, mode, flags)                 flags: 1 affine, 2 h-flip, 4 v-flip,
//                                                       8 256 colours, 16 ext. palette, 32 ext. palette allocated
//   t2 (PA, PB, PC, PD)
//   t3 (base, row stride, address modulus, palette)
//   t4 (OBJ view texel, palette texel, ext. texel, attribute byte)
//   t5 (1 / address modulus, 0, 0, 0)                   raw floats
// Colour OBJs first, then window OBJs.
#define HDS_G2D_VTX_WORDS 28
#define HDS_G2D_MAX_QUADS 1024
// Returns the number of quads (*nWindow of them window OBJs, at the end), or
// -1 when the frame's OBJs are not covered (mosaic OBJs with a mosaic size),
// -2 when they need more than maxQuads quads.
// out may be NULL (a check only).
int hds_g2d_build_objs(const HdsG2dFrame *f, int engine, u32 *out, int maxQuads, int *nWindow);
// The BG layers (bit b) some graphics line of the frame shows: the other BG
// passes can be skipped (their layer reads as transparent: a zero texture).
int hds_g2d_bg_mask(const HdsG2dFrame *f, int engine);

#endif
