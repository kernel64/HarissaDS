// HarissaDS - Action Replay DS cheat codes.
//
// Code types, condition rules and registers from GBATEK "DS Cart Cheat
// Action Replay DS" (firmware v1.54 behaviour). Codes run once per frame
// (the device's code handler runs about once per frame through its ARM7
// hook), through the ARM7's view of memory: like the real device, no VRAM,
// TCM or cache access.
#ifndef HDS_ARDS_H
#define HDS_ARDS_H

#include "../common/hds_types.h"

struct HdsDs;

#define HDS_ARDS_MAX_CODES 32768   // code lines (two 32-bit words each)

struct HdsArdsList
{
    u32 code[HDS_ARDS_MAX_CODES][2];
    int count;
    // device registers, kept between frames like the device keeps them
    u32 counter;                  // C5 code counter
};

// Parses lines of "XXXXXXXX YYYYYYYY", one or more codes a line (hex, separators ignored, '#'/';' comments,
// other lines skipped) and appends them. Returns the number of code lines added.
int hds_ards_parse(HdsArdsList *list, const char *text);

// Runs the list once (call after each frame).
void hds_ards_run(HdsDs *ds, HdsArdsList *list);

#endif
