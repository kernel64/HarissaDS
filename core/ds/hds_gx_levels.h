// HarissaDS - overlap levels of translucent polygons, for a GPU that draws them in groups.
//
// What was drawn on each line is kept as runs of pixels that share their levels and polygon ID: a full-screen layer
// (fog, water, a fade) is one run a line. Asking and drawing cost a few runs instead of every pixel.
#ifndef HDS_GX_LEVELS_H
#define HDS_GX_LEVELS_H

#include "../common/hds_types.h"

struct HdsGxLvRun
{
    u8 x0, x1;    // first and last pixel
    u8 id, pad;
    u16 m, s;     // the levels, see hds_gx_lv_top
};

struct HdsGxLevels
{
    u16 count[192];
    HdsGxLvRun run[192][256];   // sorted, never overlapping
};

void hds_gx_lv_reset(HdsGxLevels *lv);

// Raises *m and *s to the highest levels under the pixels of `spans` (one x0 | x1 << 16 a line from y0, x1 excluded):
// *m counts one less where the pixel belongs to the same polygon ID (id + 1; 0 is none).
void hds_gx_lv_top(const HdsGxLevels *lv, const u32 *spans, int y0, int lines, int id, int *m, int *s);

// Those pixels now have levels m, s and this ID.
void hds_gx_lv_draw(HdsGxLevels *lv, const u32 *spans, int y0, int lines, int id, int m, int s);

#endif
