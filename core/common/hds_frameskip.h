#pragma once
// Frame skip: which DS frames are emulated without being drawn, to catch up with real time.
#include "hds_types.h"

#define HDS_FRAMESKIP_MAX 2   // most frames left out in a row

typedef struct HdsFrameSkip
{
    double late;   // ms behind real time (0: on time or ahead)
    int run;       // frames left out in a row so far
} HdsFrameSkip;

void hds_frameskip_reset(HdsFrameSkip *s);

// Once a frame: elapsedMs since the last call (one whole turn of the player's loop), max = frames left out in a row
// at most (0: never). Returns 1 when the next frame should not be drawn.
int hds_frameskip_next(HdsFrameSkip *s, int max, double elapsedMs);
