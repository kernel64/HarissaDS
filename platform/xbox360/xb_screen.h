// HarissaDS - how the DS screens are drawn on the TV: filters (pixel shaders on the final
// picture only: the emulated screens and every result stay the same), DS LCD colours and
// LCD ghosting (frame blending).
//
// A filter and a screen effect drawn over it, chosen independently (core/common/hds_screenfx.h:
// HDS_SCREEN_* and HDS_SCREEN_FX_*). Filters (the screen picture is sampled in its own texel space,
// so they follow the layouts' rotations):
//   Sharp pixels     point sampling.
//   Smooth           bilinear.
//   Sharp smooth     each DS pixel a solid square, edges blended over one TV pixel (clean at
//                    720p, where the scale is not a whole number).
//   xBR              Hyllian's xBR edge rule (level 1: the corner facing the pixel's quadrant is
//                    cut along a 45-degree edge when the colour distances say an edge runs there;
//                    algorithm under the MIT licence, own HLSL). The edge decisions are made once
//                    per DS pixel by xb_screen_prepare (6 texels a TV pixel instead of 21).
// Effects (over the filtered colour, the picture's own pixel grid, strength from the scale):
//   LCD grid         dark lines between the DS pixels.
//   Scanlines        darker between the DS rows.
// Sharp pixels with an effect, and every filter without one, use the shaders of 0.1.1 unchanged
// (tools/screen_shaders.py --base checks their microcode); the other pairs have their own shader,
// compiled the first time it is drawn.
// DS colours: the DS Lite screen's narrower gamut and lighter mid-tones (own approximation).
// Ghosting (games show objects every other frame for transparency, the DS's slow LCD blended
// them): XB_GHOST_ALL each frame half and half with the one before; XB_GHOST_FLICKER only the
// pixels flickering at 30 Hz (like the frame two before, unlike the last one), so the rest of the
// picture stays sharp in motion.
#ifndef XB_SCREEN_H
#define XB_SCREEN_H

#include <xtl.h>

#include "../../core/common/hds_screenfx.h"

enum { XB_GHOST_OFF, XB_GHOST_ALL, XB_GHOST_FLICKER };

// Shaders from the microcode cache (xb_shcache). Returns 0, or -1 (UiImageRot is used then).
int xb_screen_init(IDirect3DDevice9 *dev);
void xb_screen_set(int filter, int effect, int colours, int ghost);   // HDS_SCREEN_*, HDS_SCREEN_FX_*, XB_GHOST_*
// Draws a screen picture (w x h texels; its texture) in (x, y, w, h) on the TV, rot quarter turns
// clockwise (UiImageRot's convention), with the filter and effect. s: the screen (0 top, 1 bottom): the
// picture xb_screen_prepare made from tex is drawn (ghosted, xBR's decisions) when there is one.
// Inside UiBegin / UiEnd (flushes the UI's batch, restores its state).
void xb_screen_draw(IDirect3DTexture9 *tex, int s, float x, float y, float w, float h, int rot);
// The same with no filter, effect, colours nor ghosting, a DS pixel per TV pixel at (x, y): screenshots.
void xb_screen_draw_native(IDirect3DTexture9 *tex, float x, float y);
// Once per new emulated frame, before the TV picture is drawn (outside UiBegin / UiEnd): 256 x 192
// passes per screen for ghosting (the ghosted picture, then this frame's into the history) and
// xBR's edge decisions. Uses the GPU 2D path's EDRAM surface (xb_gpu2d_surfaces); without it there
// is no ghosting and xBR runs in one pass.
void xb_screen_prepare(IDirect3DTexture9 *shown[2]);
// The size of a screen picture (256 x 192, or larger for a high-resolution 3D layer).
void xb_screen_size(IDirect3DTexture9 *tex, int *w, int *h);

#endif
