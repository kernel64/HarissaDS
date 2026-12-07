// HarissaDS - recompiler lockstep diagnostic, portable (runs on the console
// too): two machines set up identically, `ref` interpreted and `jit` with
// the recompiler attached (hds_ds_jit_enable), run slice by slice. Every
// dispatcher turn of the recompiled CPUs leaves a checkpoint (core/jit
// hds_jit_set_trace); the reference CPUs are then run instruction by
// instruction through the same slice and compared with each checkpoint as
// they reach it, so a difference is caught at the block that made it. Whole
// CPU states are compared after every slice, the memories every memEvery
// slices and at frame ends. The first difference is reported through
// HDS_ERROR (both CPUs' states, the block's guest address and opcodes, its
// generated PowerPC words, the block before it) and the run stops.
#ifndef HDS_JIT_LOCKSTEP_H
#define HDS_JIT_LOCKSTEP_H

#include "hds_ds.h"

struct HdsJitLockstepOptions
{
    u32 frames;        // frames to run (0: 60)
    u32 memEvery;      // slices between memory compares (0: at frame ends only)
    int noLinks;       // 1: blocks not linked: a checkpoint after every block
    u32 maxInsns;      // longest block (0: default; 1: one instruction per block)
    u32 maxCodeWords;  // PowerPC words printed for the failing block (0: all)
};

// Returns 0 when both machines stayed identical, 1 at the first difference
// (reported), -1 when `jit` has no recompiler attached or out of memory.
// `ref` must not have one. Both must be at the same point (e.g. just reset
// with the same ROM, BIOS, firmware, RTC and save settings).
int hds_jit_lockstep_run(HdsDs *ref, HdsDs *jit, const HdsJitLockstepOptions *opt);

#endif
