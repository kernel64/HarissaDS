// HarissaDS - stretches the game's sound in time, its pitch kept, while the
// emulation runs below full speed (it then makes less sound than the speakers
// play). WSOLA (Verhelst and Roucos 1993; first written for HarissaCube's
// player): pieces of the input, taken where they best continue the previous
// one, cross-faded.
//
// Tempo = output frames per input frame. At 1 the input goes straight through:
// the same samples, at once, no delay.
#ifndef HDS_STRETCH_H
#define HDS_STRETCH_H

#include "hds_types.h"

#define HDS_STRETCH_IN 16384      // input frames kept
#define HDS_STRETCH_HOP 768       // output frames a piece
#define HDS_STRETCH_FADE 256      // cross-fade at the start of a piece
#define HDS_STRETCH_SEEK 240      // a piece starts within this of its place
#define HDS_STRETCH_MAX 2.5f      // highest tempo

struct HdsStretch
{
    s16 in[HDS_STRETCH_IN * 2];
    float mono[HDS_STRETCH_IN];   // left + right, for the search
    u32 len;                      // frames in `in`
    u32 next;                     // the input frame that continues what was output
    double pos;                   // where the next piece should start at this tempo
    u32 pieces;                   // pieces cut elsewhere than at `next` (statistics)
};

void hds_stretch_reset(HdsStretch *s);
// Adds input frames (stereo). More than the buffer holds: the oldest are dropped.
void hds_stretch_push(HdsStretch *s, const s16 *frames, u32 count);
// Output frames into out (at most max); returns the count. tempo <= 1: what was
// pushed, as it is. Above: whole pieces of HDS_STRETCH_HOP frames.
u32 hds_stretch_pull(HdsStretch *s, float tempo, s16 *out, u32 max);

// The tempo to use, once per pushed block: real time over sound made in the last
// few blocks (what the game's speed needs), corrected by the queue's level.
struct HdsStretchPace
{
    float real, made;   // ms, decaying sums
    float tempo;        // the last result
};
void hds_stretch_pace_reset(HdsStretchPace *p);
// madeMs: the block's length; realMs: since the last block; queueMs: sound queued
// now, levelMs: the queue to hold below full speed. 1 at full speed.
float hds_stretch_pace(HdsStretchPace *p, float madeMs, float realMs, float queueMs, float levelMs);

#endif
