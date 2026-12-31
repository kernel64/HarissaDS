// HarissaDS - the DS 2D engines on the Xenos GPU (core side: core/ds/hds_g2d.h).
//
// The core hands each deferred frame to xb_gpu2d_sink at line 191 (on the
// emulation thread, which is the thread that presents): the changed VRAM
// pages, the palettes and the 3D lines go into a data texture, the per-line
// parameters into a float texture, the OBJ quads into a vertex array, two
// texture sets used in turn behind a fence. xb_gpu2d_draw, before the
// player's own drawing, renders each GPU engine: the OBJ quads into an 8-bit
// target with a depth test (the OBJ layer), then a full-screen pass of the
// kernel (hds_g2d_kernel.hlsl) into a 256 x 192 target, resolved into a
// texture the player shows instead of the software screen. Point sampling
// only, exact integer math (see the kernel).
//
// gpu2dcheck: the result is also resolved into CPU-cached memory, read back
// and compared with the software render (the core renders both then).
#ifndef XB_GPU2D_H
#define XB_GPU2D_H

#include <xtl.h>

#include "../../core/ds/hds_g2d.h"

// Creates the resources (shaders from the microcode cache `cachePath`,
// compiled and added when missing) and runs a self-test of the texture
// formats. Returns 0, or -1 (the GPU path is then unavailable: software).
int xb_gpu2d_init(IDirect3DDevice9 *dev, const char *cachePath, int check);
void xb_gpu2d_shutdown(void);
// Diagnostic (ini gpu2dfullupload=1): no upload cache, every VRAM chunk written every frame.
void xb_gpu2d_set_full_upload(int on);
// gpu2dcheck, ini gpu2ddump=N: the layers of the first N frames that differ, as files in `dir`.
void xb_gpu2d_set_dump(int frames, const char *dir);
// The core's sink (hds_ds_set_gpu2d).
void xb_gpu2d_sink(void *user, const HdsG2dFrame *f);
// The GPU 3D render's layer (xb_gpu3d: 256 x 256, raw 3D pixels as texels),
// composited instead of the software 3D lines for frames whose 3D the GPU
// rendered (HdsG2dFrame.gpu3d); NULL: none. Set before the frame's sink call.
void xb_gpu2d_set_gpu3d_layer(IDirect3DTexture9 *layer);
// The 256 x 256 EDRAM colour and depth / stencil surfaces of the GPU 2D passes,
// shared with xb_gpu3d (each pass resolves out before the next one); 0 when ready.
int xb_gpu2d_surfaces(IDirect3DSurface9 **rt, IDirect3DSurface9 **depth);
// High-resolution 3D (before xb_gpu2d_init; 1 native, 2 = 2x): 512 x 384 EDRAM targets for xb_gpu3d's
// approximate mode, and engine A composited at 512 x 384 in the frames whose 3D the GPU drew (its picture
// is then a 512 x 384 texture; BG0's 3D pixels sampled from the 2x layer, the rest of the 2D doubled).
void xb_gpu2d_set_hires(int scale);
int xb_gpu2d_hires(void);   // the scale in use (1 when the 2x resources could not be made)
// The scale changed after xb_gpu2d_init, between two frames, xb_gpu3d shut down: 0, or -1 (2x not possible: native).
// The pictures xb_gpu2d_draw gave stay valid (the menus go on showing the last one).
int xb_gpu2d_change_hires(int scale);
// A plain texture on every unit the GPU paths use (before their textures are released).
void xb_gpu2d_unbind(void);
// The 512 x 384 colour and depth / stencil surfaces (2x only); 0 when ready.
int xb_gpu2d_surfaces_hi(IDirect3DSurface9 **rt, IDirect3DSurface9 **depth);
// The first EDRAM tile after those surfaces (xb_gpu3d puts its own 256 x 256 targets there).
u32 xb_gpu2d_edram_end(void);
// Renders the GPU engines of the frame handed over since the last call. For
// each screen (0 top, 1 bottom) *out gets the texture to show, or NULL when
// that screen is the software renderer's.
void xb_gpu2d_draw(IDirect3DTexture9 *out[2]);
// gpu2dcheck: compares the last draw with the software screens (ds->screen),
// logs the differences per engine. Waits for the GPU.
void xb_gpu2d_check(const u8 *const screen[2], u64 frame);

// D3D reported a hung GPU (main.cpp, SetHangCallback): its waits return at once and nothing it draws is new.
int xb_gpu_hung(void);

#endif
