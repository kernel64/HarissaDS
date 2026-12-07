// HarissaDS - the GPU 2D path's twin on the CPU: a deferred frame (hds_g2d.h)
// rendered from the same GPU data (upload, line table, OBJ quads) by the same
// kernel source (hds_g2d_kernel.hlsl compiled as C++), with the texture
// fetches, the OBJ pass's depth test and the 8-bit render targets emulated.
// The host runner compares its output with the software renderer's
// (hdstest --run ... --gpu2d-twin); slow (a few ms a frame), for tests only.
#ifndef HDS_G2D_TWIN_H
#define HDS_G2D_TWIN_H

#include "hds_g2d.h"

struct HdsG2dTwin;

HdsG2dTwin *hds_g2d_twin_create(void);
void hds_g2d_twin_destroy(HdsG2dTwin *t);
// Renders the frame's GPU engines (two texture sets used in turn, as on the
// console: the upload caches are exercised too).
void hds_g2d_twin_render(HdsG2dTwin *t, const HdsG2dFrame *f);
// An engine's last rendered frame (256 x 192 6-bit R, G, B bytes), NULL if the
// last frame was not the GPU's for that engine.
const u8 *hds_g2d_twin_screen(const HdsG2dTwin *t, int engine);
// The screen (0 top, 1 bottom) it belongs to.
int hds_g2d_twin_screen_index(const HdsG2dTwin *t, int engine);
// An engine's last pass results, 256 x 256 texels of 4 bytes (R, G, B, A as
// the 8-bit targets hold them): layer 0-3 the BG layers, 4 the OBJ layer.
const u8 *hds_g2d_twin_layer(const HdsG2dTwin *t, int engine, int layer);
// The last frame's OBJ quads per engine (statistics).
int hds_g2d_twin_quads(const HdsG2dTwin *t, int engine);

#endif
