// HarissaDS - sound unit (ARM7): 16 channels, 2 capture units, mixer.
// State lives behind ds->spu (allocated by the sound module).
#ifndef HDS_SPU_H
#define HDS_SPU_H

#include "hds_ds.h"

void hds_spu_reset(HdsDs *ds);
void hds_spu_destroy(HdsDs *ds);
// ARM7 I/O 4000400h-400051Fh. size 1, 2 or 4; aligned addresses.
u32 hds_spu_io_read(HdsDs *ds, u32 addr, int size);
void hds_spu_io_write(HdsDs *ds, u32 addr, u32 value, int size);
// Scheduler event HDS_EV_SPU: produces the next output sample(s).
void hds_spu_event(HdsDs *ds);
// Moves up to `max` stereo samples (interleaved L, R, signed 16-bit) produced
// so far into `out`; returns the number of stereo samples.
u32 hds_spu_take(HdsDs *ds, s16 *out, u32 max);
// A/B switch (same results): 1 (default) the cached mixer and the channels'
// per-format loops, 0 the reference path (the mixer recomputed from the
// registers, every overflow through next_sample). Before or after a reset.
void hds_spu_set_fast(HdsDs *ds, int on);
// A/B switch (same results): with the fast path and a sound batch above 1 (hds_ds_set_spu_batch), 1 (default) the
// event's periods a channel at a time (batch_fast), 0 a period at a time. Process-wide, not machine state.
void hds_spu_set_batch_path(int on);
// Speaker output interpolation (melonDS has the same option; the DS has none): 0 off (default), 1 linear,
// 2 cosine between each channel's sample and the one before. Output only: captures, guest memory and every
// other state are the same (only the audio samples differ). Process-wide; batches go a period at a time.
void hds_spu_set_interp(int mode);
int hds_spu_get_interp(void);
// Micro-benchmark (log line "[benchspu] ..."): 547 output samples (a frame)
// from the current state through each path, best of `reps`; changes nothing
// in the machine. Needs the profiler clock (hds_prof_set_clock).
void hds_spu_bench(HdsDs *ds, int reps);
// Diagnostic (fast path only): the mixer cache, the active mask and the
// independence flag compared with a recomputation from the channels' state;
// returns the number of fields that differ (logged as "[spucheck]", then the
// cache is rebuilt). 0 in an exact run: call it between frames.
int hds_spu_check(HdsDs *ds);

#endif
