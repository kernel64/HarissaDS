// HarissaDS - blow detection for a real microphone.
//
// A DS is blown into from a few centimetres: the breath saturates its microphone with deep turbulence, and games
// look for that. A Kinect or a headset hears the same breath 10 to 20 dB too low and without its deep part
// (measured on a Kinect), so no gain makes a game accept it. This recognises a blow: loud enough, lasting, and
// without a pitch. Voice has one (its waveform repeats 70 to 400 times a second); the "s" of speech and claps
// have none but are short. Brightness is no criterion: a close blow is as dull as a voice. The player then holds
// the DS's blow control (HDS_KEY_MIC), whose sound is the one games expect.
#ifndef HDS_BLOW_H
#define HDS_BLOW_H

#include "hds_types.h"

#define HDS_BLOW_WINDOW 512   // samples at 8 kHz looked at (64 ms)
#define HDS_BLOW_HOP 256      // a decision every 32 ms

struct HdsBlow
{
    float buf[HDS_BLOW_WINDOW];
    float half;    // first sample of a 16 kHz pair
    int haveHalf;
    int n;         // samples in buf
    int score;     // 0 .. 10: breath adds 1, voice takes 2, quiet 1
    int on;
    float scale;   // of the loudness asked for: the gain the capture adds (0, after a reset: 1)
};

void hds_blow_reset(HdsBlow *b);
void hds_blow_push(HdsBlow *b, float sample);   // 16 kHz, 16-bit scale, without DC

#endif
