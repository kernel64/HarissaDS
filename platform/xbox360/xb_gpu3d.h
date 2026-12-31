// HarissaDS - the DS 3D rendering engine on the Xenos GPU (hds_ds_set_gpu3d).
//
// Not bit-exact (a speed option, ini gpu3d=1, off by default): the frame's
// polygon list is drawn with Direct3D at the core's render point (the sink is
// called on the emulation thread), in the software rasterizer's order, into
// the GPU 2D path's 256 x 256 EDRAM target; a pass then packs the result into
// the raw 3D pixel layout (bits 0-5 R, 6-11 G, 12-17 B, 18-22 alpha) the GPU
// 2D compositor reads (xb_gpu2d_set_gpu3d_layer). Emulation results do not
// change: the core still renders a frame in software when something needs its
// pixels (hds_ds_set_gpu3d).
//
// Phase 1: textured / untextured polygons with the DS shading formulas
// (modulation, decal, toon, highlight) on the 6-bit scale, alpha test,
// blending, both depth tests, depth writes, the rear plane's colour and
// depth. Left to the software rasterizer: frames with the rear-plane bitmap.
// Not drawn yet: shadow polygons, wire-frames, line / dot polygons, edge
// marking, fog, anti-aliasing.
//
// The idea of drawing the DS polygon list with the host GPU after the
// geometry engine is melonDS's OpenGL renderer's (GPU3D_OpenGL.cpp, GPL-3.0:
// studied, not copied).
#ifndef XB_GPU3D_H
#define XB_GPU3D_H

#include <xtl.h>

#include "../../core/common/hds_types.h"

struct HdsDs;
struct HdsGxRenderIn;

// After xb_gpu2d_init (shares its EDRAM target). Returns 0 or -1.
int xb_gpu3d_init(IDirect3DDevice9 *dev);
void xb_gpu3d_shutdown(void);   // (init may follow: another mode, set by the functions below)
// What the renderer does since its init: OFF not running, EXACT, 2X (approximate, 512 x 384), REDUCED the approximate
// mode at the DS's size, or the exact one without its fog / anti-aliasing targets (asked for, or for want of memory)
enum { XB_GPU3D_OFF, XB_GPU3D_EXACT, XB_GPU3D_2X, XB_GPU3D_REDUCED };
int xb_gpu3d_mode(void);
// The core's sink (hds_ds_set_gpu3d, user = the HdsDs): 1 when it rendered the frame.
int xb_gpu3d_sink(void *user, const struct HdsGxRenderIn *in);
// The core's join (hds_ds_set_gpu3d_join; also called by the 2D compositor before it reads the layer): a frame the
// exact mode started (span records on helper threads) is drawn now. No-op otherwise.
// Returns 1 when a frame the sink took could not be drawn (no layer: the core renders it in software).
int xb_gpu3d_join(void *user);
// gpu3dpixels=1: the core's pixel requests (hds_ds_set_gpu3d_pixels, user = the HdsDs) answered with the exact
// mode's layer read back (waits for the GPU); -1 (software render) without exact mode or a GPU layer for the frame.
// xb_gpu3d_set_pixels before xb_gpu3d_init.
int xb_gpu3d_pixels(void *user, u32 *frame);
void xb_gpu3d_set_pixels(int on);
// Statistics line ("[gpu3d] ..."), counts cleared.
void xb_gpu3d_log(void);
// gpu3dcheck: the GPU layer of each taken frame is read back (waits for the
// GPU) and compared with the software render of the same frame (the core
// renders both: hds_ds_set_gpu3d_check): "[gpu3dcheck]" lines every 60
// frames; the first `dumps` frames with more than 1 % of pixels differing go
// to dir as PNG pairs (_gpu / _soft). Call once per frame after it ran.
void xb_gpu3d_set_check(int on, int dumps, const char *dir);
// gpu3dcheck: also dump these frames whatever their difference (ini gpu3ddumpat=F1,F2,..., 16 at most)
void xb_gpu3d_set_check_frames(const char *list);
void xb_gpu3d_check(struct HdsDs *ds, u64 frame);
// Exact mode (ini gpu3dexact, before xb_gpu3d_init; ON by default since 2026-12-01, gpu3dexact=0
// for the faster approximate mode): each polygon is a
// screen rectangle whose pixels fetch their line's span record (hds_gx_span_records,
// uploaded each frame) and redo the rasterizer's pixel loop exactly
// (core/ds/hds_gx_span_kernel.hlsl): coverage, depth, vertex colour, texel; polygons in the
// rasterizer's order (no texture grouping), wire-frames drawn. Frames with more records than
// the texture holds go to the software rasterizer. Fog, anti-aliasing, edge marking, the
// shadows' same-ID rule and translucent blending are done exactly too (extra EDRAM targets,
// blending in the shader from a resolved copy, by groups of non-overlapping polygons).
// zenc (ini gpu3dzenc): how depth reaches the D24 buffer: 0 the value round(d * (2^24 - 1))
// maps back to the DS depth (D3D's float-to-unorm rule), 1 plain d = z / 2^24 (A/B test).
void xb_gpu3d_set_exact(int on, int zenc);
// Exact mode debug (ini gpu3dexactdbg): 1 texel coordinates, 2 vertex colours written instead of the colour.
void xb_gpu3d_set_exact_debug(int mode);
// depth test "equal" within 200h of the depth there, as the DS (default); 0: plain "<="
void xb_gpu3d_set_equal(int on);
void xb_gpu3d_set_shadow_run(int on);   // exact mode: one copy for a run of shadow polygons (default)
// Exact mode: polygons drawn as bands of lines as wide as their spans (1, default) or as their rectangles (0)
void xb_gpu3d_set_exact_bands(int on);
void xb_gpu3d_set_exact_band_pad(int px);
void xb_gpu3d_set_exact_inval(int on);
// Exact mode: translucent polygons drawn by overlap level (fewer copies of the target; same picture). Default on.
void xb_gpu3d_set_exact_reorder(int on);
// Debug: no anti-aliasing layer pass in exact mode (not exact; measures that pass's cost)
void xb_gpu3d_set_exact_noaa(int on);
// Exact mode: the anti-aliasing layer pass skips, by hi-stencil, the 4x4 tiles with no edge pixel (same picture,
// less GPU time). Default on.
void xb_gpu3d_set_exact_his(int on);
// GPU hang of 2026-12-17 (see s_exAaFence): GPU fences in the anti-aliasing pass, printed by the next function after a hang;
// quiet 0 = without the draw that avoids it. Default 0, 1.
void xb_gpu3d_set_aa_test(int fences, int quiet);
void xb_gpu3d_log_aa_fences(void);
void xb_gpu3d_set_hiz(int on);   // exact mode: hierarchical Z updates during the 3D frame (ini gpu3dhiz=)
// High-resolution 3D (before xb_gpu3d_init, after xb_gpu2d_set_hires(2) + xb_gpu2d_init): the approximate mode
// draws at 2x (512 x 384, the 2D path's surfaces) into a 512 x 512 layer. Ignored in exact mode. No gpu3dcheck.
void xb_gpu3d_set_hires(int scale);

#endif
