// Scripted pad input (the mdsoracle --input format), shared by hdstest --input
// and the Xbox player's ini input=: one rule per line,
//   FRAME[-LAST] KEY[+KEY...] [touch X,Y]     # comment
// keys A B SELECT START RIGHT LEFT UP DOWN R L X Y, and MIC (sound into the
// microphone) / LID (lid closed), ours only; frames are inclusive and
// count from the run's first frame. Overlapping rules OR their keys; the last
// matching touch wins.
#ifndef HDS_INPUT_SCRIPT_H
#define HDS_INPUT_SCRIPT_H

#include "hds_types.h"

struct HdsInputRule
{
    long a, b;      // first and last frame
    u16 keys;       // DS key bits (bit 0 = A ... bit 11 = Y)
    int touch, x, y;
};

struct HdsInputScript
{
    HdsInputRule *rules;
    int count;
    long lastFrame;     // the last frame any rule covers (-1: none)
};

// Parses `text` (len bytes, need not be terminated). Returns 0, or -1 with
// the 1-based line number of the first error in *errLine (unknown key, bad
// frame range); the script is then empty. Free with hds_input_free.
int hds_input_parse(HdsInputScript *s, const char *text, u32 len, int *errLine);
void hds_input_free(HdsInputScript *s);
// The keys (DS bit order) and touch state for one frame.
void hds_input_at(const HdsInputScript *s, long frame, u16 *keys, int *touch, int *x, int *y);

#endif
