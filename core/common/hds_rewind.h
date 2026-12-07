// Rewind buffer: save states taken every few frames, kept in a bounded amount of memory.
//
// The newest state is kept whole; each older one as the XOR of it with the state after it,
// coded as runs of zero bytes and literal bytes (raw states, hds_state.h HDS_STATE_RAW, differ
// in a small part of the machine from one to the next: most of the XOR is zero). Taking a state
// off (hds_rewind_pop) gives the newest and rebuilds the one before it from its delta. When a
// push would pass the capacity, the oldest deltas are dropped.
//
// With a worker (hds_rewind_set_worker; hds_thread.h, role HDS_THREAD_ROLE_REWIND) a push only
// hands the state over: the delta is coded on the worker, and a push while it is still busy
// drops that state (the next one is taken a few frames later). Without one, the same work runs
// in the push. Portable (no platform headers); the player calls it between frames.
#ifndef HDS_REWIND_H
#define HDS_REWIND_H

#include "hds_types.h"

struct HdsRewind;

HdsRewind *hds_rewind_create(u32 capacityBytes);
void hds_rewind_destroy(HdsRewind *r);
// Starts (on = 1) or stops the worker; 0, or -1 when no thread could be made (pushes then work inline).
int hds_rewind_set_worker(HdsRewind *r, int on);
void hds_rewind_clear(HdsRewind *r);
// Adds a state the buffer takes over (malloc'd: freed by it). Returns 0, 1 when dropped because
// the worker was busy, -1 when out of memory (the buffer is then cleared).
int hds_rewind_push(HdsRewind *r, u8 *state, u32 size);
// The same for a buffer of cap bytes (cap >= size), e.g. from hds_rewind_spare: it is reused later.
int hds_rewind_push_buf(HdsRewind *r, u8 *state, u32 size, u32 cap);
// 1 when a push now would be taken (no worker, or the worker idle): check it before taking a
// state, so a state the push would drop is never made.
int hds_rewind_ready(HdsRewind *r);
// A state buffer the buffer no longer needs (malloc'd, *cap bytes; NULL when none, or while the
// worker is busy), for hds_state_save_buf: consecutive states then reuse two or three buffers
// instead of a new allocation each (one spare is kept on top of the capacity).
u8 *hds_rewind_spare(HdsRewind *r, u32 *cap);
// The newest state, taken off; *state stays valid until the next call on r. Returns 0, -1 when empty.
int hds_rewind_pop(HdsRewind *r, const u8 **state, u32 *size);
u32 hds_rewind_count(HdsRewind *r);     // states held (waits for the worker)
u32 hds_rewind_bytes(HdsRewind *r);     // memory they take (deltas + the newest whole)

// The delta coding, exposed for the unit test: codes a XOR b (sizes na, nb; missing bytes are
// zeros) into out (capacity cap); returns the coded length (0 when they are equal), or ~0u when
// it does not fit. Applying XORs the delta into dst (n bytes).
u32 hds_rewind_delta_encode(const u8 *a, u32 na, const u8 *b, u32 nb, u8 *out, u32 cap);
int hds_rewind_delta_apply(u8 *dst, u32 n, const u8 *code, u32 len);

#endif
