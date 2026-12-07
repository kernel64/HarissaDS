// HarissaDS - 3D engine internals shared by hds_gpu3d.cpp (I/O, FIFO, timing),
// hds_gx_geom.cpp (geometry engine), hds_gx_raster.cpp (rendering engine) and
// hds_gx_tex.cpp (texture VRAM view and texel fetch).
//
// Hardware facts from GBATEK (Martin Korth) "DS 3D ..." chapters, the
// polygon edge model of StrikerX3's nds-interp research (MIT, see CREDITS.md)
// and the hardware datasets listed in docs/REFERENCE.md. Not derived from
// other emulators' code.
//
// The rasterizer is a pure function of an HdsGxRenderIn (polygon/vertex
// snapshot, rendering registers, texture VRAM view) and a scratch context,
// so it can run on another hardware thread (hds_gpu3d.cpp).
#ifndef HDS_GX_H
#define HDS_GX_H

#include "../common/hds_types.h"

#define HDS_GX_MAX_POLYS 2048
#define HDS_GX_MAX_VERTS 6144
#define HDS_GX_POLY_MAXV 10        // a quad clipped by the 6 planes of the view volume

// A vertex as stored in vertex RAM.
struct HdsGxVertex
{
    s32 x, y, z, w;                // clip coordinates (after clipping)
    s32 sx, sy;                    // screen position: x 0..256, y 0..192 (0 = top)
    s32 depth;                     // 24-bit Z value, or W when W-buffering
    s32 r, g, b;                   // colour: 6-bit << 3 (9 bits, interpolated)
    s32 s, t;                      // texture coordinates, 1.11.4
};

// A polygon as stored in polygon RAM.
struct HdsGxPoly
{
    u16 v[HDS_GX_POLY_MAXV];       // vertex RAM indices, in polygon order
    u8 nv;
    u8 front;                      // 1: front side facing the viewer
    u8 wbuffer;                    // depth values are W (SWAP_BUFFERS bit 1 at creation)
    u8 cw;                         // clockwise on screen (from the clip coordinates, sub-pixel exact)
    u32 attr;                      // POLYGON_ATTR (latched at BEGIN_VTXS)
    u32 tex;                       // TEXIMAGE_PARAM
    u32 pltt;                      // PLTT_BASE
    s32 ytop, ybot;                // screen extent (sorting)
};

// Rendering registers (4000330h-40003BFh) and DISP3DCNT, as the rendering
// engine reads them.
struct HdsGxRenderRegs
{
    u16 disp3dcnt;
    u16 edgeColor[8];
    u8 alphaRef;
    u32 clearColor;
    u16 clearDepth;                // 15 bits
    u16 clearOffset;               // CLRIMAGE_OFFSET
    u32 fogColor;
    u16 fogOffset;
    u8 fogTable[32];
    u16 toon[32];
};

struct HdsGxRenderIn
{
    const HdsGxPoly *polys;
    int npolys;
    const HdsGxVertex *verts;
    int manualSort;                // SWAP_BUFFERS bit 0 of the list
    HdsGxRenderRegs regs;
    const u8 *texImage[4];         // texture image slots, 128 KB each (NULL: unmapped)
    const u8 *texPal[6];           // texture palette slots, 16 KB each (NULL: unmapped)
};

// Diagnostic (NULL: off, the default): when set, 256 x 192 entries the
// rasterizer fills as it renders: for each pixel, the index in the job's
// polygon list of the polygon that last wrote its colour (bit 15: as a
// translucent pixel), 0xFFFF where only the rear plane is. Hosts use it to
// attribute differences between renderers to polygons (hdstest --dump-3d).
extern u16 *hds_gx_dbg_polymap;
// ... and (when also set; single rasterizer thread only) for each pixel an opaque
// polygon wrote: [0] the texel (hds_gx_tex_fetch format, 0 untextured), [1] the
// vertex colour (6-bit R | G << 6 | B << 12), [2] the texel coordinates after
// wrapping (s | t << 16)
extern u32 *hds_gx_dbg_shade;

// Scratch buffers of one rasterizer instance (one per thread).
struct HdsGxRaster;
HdsGxRaster *hds_gx_raster_create(void);
void hds_gx_raster_destroy(HdsGxRaster *r);
// Renders a whole frame: 256 x 192 pixels in the hds_gpu3d_line format
// (bits 0-5 R, 6-11 G, 12-17 B, 18-22 alpha).
void hds_gx_render(HdsGxRaster *r, const HdsGxRenderIn *in, u32 *out);
// The same, telling lineDone(user, y) as soon as line y of out is final
// (lines come in order 0-191; the last call is the render's last access to
// out, the raster and the input).
typedef void (*HdsGxLineFn)(void *user, int y);
void hds_gx_render_lines(HdsGxRaster *r, const HdsGxRenderIn *in, u32 *out, HdsGxLineFn lineDone, void *user);

// The same frame on several threads (same output): hds_gx_mt_setup on one
// thread, then hds_gx_mt_run on each of `threads` threads (index 0 ..
// threads - 1), each with its own HdsGxRasterThread, all on the same raster
// and HdsGxMt. Lines go in blocks of HDS_GX_MT_BLOCK, each thread taking the
// next block not taken yet (threads sharing a core take fewer); lineDone(user,
// y) comes from the thread that finished line y, in no particular order (once
// per line).
#define HDS_GX_MT_BLOCK 8
#define HDS_GX_MT_BLOCKS (192 / HDS_GX_MT_BLOCK)
struct HdsGxRasterThread;
struct HdsGxMt
{
    volatile long border[HDS_GX_MT_BLOCKS];   // sides drawn at the border above block b
    volatile long next;    // blocks taken (hds_gx_mt_setup clears it)
    volatile long abort;   // set by the caller: threads take no more blocks (the frame is left unfinished;
                           // cleared by the caller before the run, not by hds_gx_mt_setup)
};
// The rendering order the rasterizer uses: polygon indices into order
// (in->npolys of them; tmp: as many scratch entries), opaque first (their
// count in *nopaqueOut when not NULL). Returns the count.
int hds_gx_render_order(const HdsGxRenderIn *in, u16 *order, u16 *tmp, int *nopaqueOut);
// Whether a polygon renders as translucent (alpha 1-30, or an alpha texture format with blending on).
int hds_gx_poly_translucent(const HdsGxPoly *p, u16 disp3dcnt);
HdsGxRasterThread *hds_gx_raster_thread_create(void);
void hds_gx_raster_thread_destroy(HdsGxRasterThread *t);
// Rasterizer statistics, gathered while hds_gx_stats is set (the micro-
// benchmark, one thread at a time): profiler-clock ticks per phase of
// hds_gx_render_lines, polygon lines drawn, pixels depth-tested and shaded.
struct HdsGxStats
{
    u64 setup, merge, draw, finish;
    u64 polyLines, tested, shaded;
    u64 fastTested;   // pixels tested by the specialised inside-span loop (hds_gx_raster_fast)
};
extern HdsGxStats *hds_gx_stats;
// The rasterizer's specialised paths (same results for every value: A/B checks; default all, 0 = the general
// loop only): bit 0 inside-span loops, 1 edge parts, 2 layer under an edge, 3 translucent blend, 4 fog pass,
// 5 shadow polygons, 6 edge attributes, 7 opaque writes of edge parts in line.
#define HDS_GX_RASTER_FAST_ALL 0xFF
extern int hds_gx_raster_fast;
void hds_gx_mt_setup(HdsGxRaster *r, const HdsGxRenderIn *in, HdsGxMt *mt);
void hds_gx_mt_run(HdsGxRaster *r, const HdsGxRenderIn *in, HdsGxRasterThread *t, HdsGxMt *mt, int index,
                   int threads, u32 *out, HdsGxLineFn lineDone, void *user);
// One block of hds_gx_mt_run's loop: the next block not taken yet drawn by the caller (any thread with its own
// HdsGxRasterThread, after hds_gx_mt_setup returned); 0 when none is left or the run is aborted.
int hds_gx_mt_step(HdsGxRaster *r, const HdsGxRenderIn *in, HdsGxRasterThread *t, HdsGxMt *mt, u32 *out,
                   HdsGxLineFn lineDone, void *user);

// ---- GPU span records (hds_gx_raster.cpp; the Xenos renderer's exact mode) ----
// One record per (polygon, line): the rasterizer's span set-up of that line
// (poly_span: edges, fill rules, attributes at both ends), from which a pixel
// shader redoes the rasterizer's per-pixel loop exactly in 32-bit floats
// (coverage, depth, vertex colour, texture coordinates). HDS_GX_SPAN_WORDS
// words a record, each the float 2^23 + v for an integer 0 <= v < 2^23
// (an OR, no int-to-float conversion; the shader subtracts 2^23 exactly):
//   0  (x0 + 16) | xmax << 10           span interpolation: x0, width (xr = x - x0)
//   1  w0          2  w1                 W at both ends (16 bits; equal: linear span)
//   3  xstart | xend << 8 | drawL << 17 | drawR << 18 | drawI << 19 | edgeLine << 20
//        (edgeLine: the polygon's first or last line, or a single-line polygon: every pixel is an edge)
//                                        visited pixels xstart <= x < xend; which parts are drawn
//   4  (xle + 1) | (xrs + 1) << 9        left edge span x <= xle, right edge span x >= xrs (clamped to -1..256)
//   5  zL & FFFh | rL << 12   6  zL >> 12 | rR << 12   7  zR & FFFh | gL << 12   8  zR >> 12 | gR << 12
//   9  sL + 8000h   10  sR + 8000h   11  tL + 8000h   12  tR + 8000h   13  bL | bR << 9
//   14, 15  anti-aliasing coverage of the left / right edge span: the constant (0-31), or
//           1 << 21 | n << 10 | (xs + 16): the ramp of an X-major edge over its n pixels from xs
// (L / R: the attribute at the span's left / right end: depth 24 bits, colour 9 bits, texture coordinates s16.)
#define HDS_GX_SPAN_WORDS 16
struct HdsGxSpanInfo
{
    s32 y0, lines;                 // the records are lines y0 .. y0 + lines - 1
    s32 xmin, xmax;                // visited pixels' extent (xmax < xmin: none)
    u32 bad;                       // lines with pixels whose values do not fit a record (left out: not exact)
};
// Polygon `index` of the job: its records into out (room for maxRecs; write-only, may be
// write-combined memory). Returns the record count (0: draws nothing, -1: no room).
// spans (NULL: not wanted): per record, the visited pixels xstart | xend << 16 (CPU memory, for overlap tests).
int hds_gx_span_records(const HdsGxRenderIn *in, int index, u32 *out, int maxRecs, HdsGxSpanInfo *info, u32 *spans);
// Diagnostic: every pixel polygon `index` covers, with the depth and attributes the rasterizer's
// pixel loop computes there (whatever the depth test would say), line by line (the same code).
struct HdsGxSpanPixel
{
    int poly, x, y;
    s32 z, r, g, b, s, t;
    int cov;                       // anti-aliasing coverage (31: full)
    int edge;                      // an edge pixel (edge marking)
};
typedef void (*HdsGxSpanPixelFn)(void *user, const HdsGxSpanPixel *px);
void hds_gx_dbg_poly_pixels(const HdsGxRenderIn *in, int index, HdsGxSpanPixelFn fn, void *user);
// The texel coordinates the rasterizer samples for texture coordinates (s, t) (wrapped / clamped / flipped).
void hds_gx_texel_coords(u32 texParam, s32 s, s32 t, int *ss, int *tt);
// The shader's per-pixel math on the CPU (hds_gx_span_twin.cpp: hds_gx_span_kernel.hlsl as C++),
// for a record and a pixel x; wbuf: the polygon's depth is W.
struct HdsGxSpanModel
{
    int covered;
    s32 z, r, g, b, s, t;
    int cov;                       // anti-aliasing coverage of the pixel (0-31)
    int edge;                      // an edge pixel (edge marking)
    int big;                       // the perspective factor is past the kernel's exact range there
};
void hds_gx_span_model(const u32 *rec, int x, int wbuf, HdsGxSpanModel *o);
void hds_gx_span_model_texel(u32 texParam, s32 s, s32 t, int *ss, int *tt);
// The fog pass (DISP3DCNT bit 7) of one flagged pixel: the rasterizer's (colour as its 6:6:6:5 pixels:
// r | g << 6 | b << 12 | a << 18; depth 24 bits), and the GPU exact path's packing-pass math on the CPU (twin).
u32 hds_gx_dbg_fog_pixel(const HdsGxRenderRegs *rg, u32 color, s32 depth);
// The same pixel by the fog pass's fast version (hds_gx_raster_fast bit 4), and the fast translucent blend of
// two packed colours' r, g, b ((c * (a + 1) + d * (31 - a)) >> 5 each; bit 3)
u32 hds_gx_dbg_fog_pixel_fast(const HdsGxRenderRegs *rg, u32 color, s32 depth);
u32 hds_gx_dbg_blend_pack(u32 c, u32 d, int a);
// The edges' attribute interpolation: its packed version (bit 6) against the plain one, n random edges; the
// number that differ
u32 hds_gx_dbg_edge_attr_check(u32 seed, int n);
u32 hds_gx_fog_model(const HdsGxRenderRegs *rg, u32 color, s32 depth);
// The anti-aliasing mix of one colour channel (antialias_line): (top * cov + below * (31 - cov)) / 31, twin.
int hds_gx_aa_mix_model(int top, int cov, int below);
// The twin's reciprocal (tests): 0 correctly rounded, 1 / -1 one ulp up / down, 2 / -2 a relative 2^-16 up / down.
extern int hds_gx_span_rcp_mode;

// ---- Texture view (hds_gx_tex.cpp) ----
struct HdsGxTexel
{
    int r, g, b;                   // 6-bit
    int a;                         // 5-bit (0 = transparent)
};
// Texel at integer coordinates (s, t), already wrapped / clamped.
void hds_gx_tex_fetch(const HdsGxRenderIn *in, u32 texParam, u32 pltt, int s, int t, HdsGxTexel *out);
u8 hds_gx_tex_image8(const HdsGxRenderIn *in, u32 addr);
u16 hds_gx_tex_image16(const HdsGxRenderIn *in, u32 addr);
u16 hds_gx_tex_pal16(const HdsGxRenderIn *in, u32 addr);

// ---- Geometry engine (hds_gx_geom.cpp) ----
struct HdsGxGeom
{
    s32 proj[16], pos[16], vec[16], tex[16], clip[16];
    int clipDirty;                 // clip is stale: hds_gx_clip() recomputes it from pos x proj
    s32 projStack[16], texStack[16];
    s32 posStack[32][16], vecStack[32][16];
    int projSp, posSp, texSp;      // 1, 6 and 1 bits
    int mtxMode;
    int stackError;

    s32 vx, vy, vz;                // last vertex (s16 range)
    s32 cr, cg, cb;                // current vertex colour (9-bit, see HdsGxVertex)
    s32 rawS, rawT;                // TEXCOORD as written
    s32 texS, texT;                // texture coordinates for the next vertex
    u32 difAmb, speEmi;
    s32 lightDir[4][3];            // light vectors times the vector matrix (1.0 = 4096)
    s32 halfDir[4][3];
    u32 lightColor[4];
    u8 shininess[128];

    u32 attrPending, attr;         // POLYGON_ATTR written / latched at BEGIN_VTXS
    u32 texParam, pltt;
    int prim, inList;
    HdsGxVertex pend[4];           // vertices of the polygon being built (see pendBase)
    int npend;
    int pendBase;                  // pend[] is a ring: vertex k of the polygon is pend[(pendBase + k) & 3]
    int stripN;                    // vertices since BEGIN_VTXS
    int stripPolys;                // polygons completed in this strip
    int shared[2];                 // vertex RAM indices of the shared strip vertices (-1: none)

    u32 viewport;
    u16 dot1Depth;                 // DISP_1DOT_DEPTH (not through the FIFO)
    u32 swapFlags;                 // SWAP_BUFFERS bits used for the polygons being built

    HdsGxPoly *polys;              // geometry-side polygon / vertex RAM
    HdsGxVertex *verts;
    int npolys, nverts;
    int overflow;                  // a polygon did not fit (DISP3DCNT bit 13)

    s32 posResult[4];
    s32 vecResult[3];
    int boxResult;
};

void hds_gx_geom_reset(HdsGxGeom *g);
// Executes one geometry command with its parameters (params[0..n-1]).
void hds_gx_geom_exec(HdsGxGeom *g, int cmd, const u32 *params);
// Parameter count of a command (-1: invalid command, ignored by the hardware).
int hds_gx_cmd_params(int cmd);
// The table behind it (commands 0-127; -1 = invalid), for inline use
extern const s8 hds_gx_param_count[128];
static HDS_INLINE int hds_gx_cmd_params_fast(int cmd) { return (u32)cmd < 128 ? hds_gx_param_count[cmd] : -1; }
// Execution time in 33 MHz cycles (GBATEK "DS 3D I/O Map").
int hds_gx_cmd_cycles(const HdsGxGeom *g, int cmd);

// The part of the geometry state that the command timing and GXSTAT read
// (matrix mode, POLYGON_ATTR, matrix stack pointers, stack error), kept by
// the emulation thread from the command stream alone while the geometry
// engine runs on a worker (hds_gpu3d.cpp): after the same commands it equals
// the engine's fields (hds_gx_shadow_same).
struct HdsGxShadow
{
    int mtxMode, projSp, texSp, posSp, stackError;
    u32 attrPending, attr;
};
void hds_gx_shadow_from(HdsGxShadow *s, const HdsGxGeom *g);
int hds_gx_shadow_same(const HdsGxShadow *s, const HdsGxGeom *g);
// What hds_gx_geom_exec(cmd, params) does to those fields.
void hds_gx_shadow_exec(HdsGxShadow *s, int cmd, const u32 *params);
int hds_gx_shadow_cycles(const HdsGxShadow *s, int cmd);
// The clip matrix (position x projection), recomputed when needed.
const s32 *hds_gx_clip(HdsGxGeom *g);
// 4x4 product a x b (rows of a times columns of b), 64-bit sums >> 12.
void hds_gx_mtx_mult(s32 *out, const s32 *a, const s32 *b);

// ---- Save states (hds_gx_geom.cpp) ----
struct HdsStateIO;
void hds_gx_verts_state(HdsStateIO *io, HdsGxVertex *v, u32 n);
void hds_gx_polys_state(HdsStateIO *io, HdsGxPoly *p, u32 n);
// Everything but the polygon / vertex RAM pointers and counts (the 3D unit
// owns the buffers and visits them with their counts).
void hds_gx_geom_state(HdsStateIO *io, HdsGxGeom *g);

#endif
