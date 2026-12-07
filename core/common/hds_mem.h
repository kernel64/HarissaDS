// HarissaDS - (from HarissaCube / Harissa64 V2) big memory blocks (guest memories, snapshots).
//
// On the Xbox 360 they come in large pages: the CPU's TLB holds 1024
// entries, and an 8 MB block in 4 KB pages (2048 of them) missed it all the
// time (the graphics worker's texture loads cost ~200 cycles per 8 bytes).
// Elsewhere: malloc.
#ifndef HDS_MEM_H
#define HDS_MEM_H

#include "hds_types.h"

// Uninitialised, like malloc; NULL on failure.
void *hds_big_alloc(size_t bytes);
void hds_big_free(void *p);
// Xbox 360: 0 makes hds_big_alloc use the heap instead of XPhysicalAlloc
// (diagnostics: guest memories at heap addresses); elsewhere nothing.
void hds_mem_set_big_physical(int on);
// Linux (diagnostics): nonzero, hds_big_alloc maps its blocks at this fixed
// address and up (e.g. 0xBF1E0000, the console's physical-memory address of
// main RAM, bit 31 set); elsewhere nothing.
void hds_mem_set_big_address(uintptr_t at);
// Xbox 360 (diagnostics): 1 puts 64 KB of a pattern (0xA5) before and after
// each physical block, 2 random bytes instead (a xorshift seeded from the
// timebase: different every run; hds_mem_guard_seed gives the seed);
// hds_mem_check_guards returns how many of those bytes changed (*firstOff:
// the first one, relative to its block's start; 0 when off or elsewhere).
void hds_mem_set_big_guard(int mode);
u32 hds_mem_check_guards(u32 *firstOff);
u32 hds_mem_guard_seed(void);
// memcpy for large copies (the Xbox 360: XMemCpy, which prefetches the
// source and zeroes destination lines instead of reading them first).
void hds_copy(void *dst, const void *src, size_t n);

// An address range reserved with nothing behind it (an access faults), the
// parts given memory with hds_window_commit (zeroed): the recompiler's
// fastmem window. NULL if the platform cannot (then *pageKb = 0). *pageKb:
// the page size in KB (64 on the console: large pages, see above).
u8 *hds_window_reserve(size_t bytes, u32 *pageKb);
int hds_window_commit(u8 *at, size_t bytes);   // 0 or -1
void hds_window_free(u8 *base, size_t bytes);

// Allocation poisoning (an exactness check): the core's and the recompiler's
// uninitialised allocations (hds_malloc, hds_big_alloc's users, the JIT's
// pools, its generator scratch and code memory) filled with a pattern at
// creation, so that a read before a write shows as a difference instead of
// depending on what the host's heap happens to hold. mode: 0 off (default),
// 1 zeros, 2 0xFF, 3 0xCD, 4 bytes from a xorshift seeded with `seed`.
// Set before creating the machine and attaching the recompiler.
void hds_mem_set_poison(int mode, u32 seed);
int hds_mem_poison_mode(void);
void hds_mem_poison(void *p, size_t bytes);   // fills with the pattern (nothing when off)
void *hds_malloc(size_t bytes);               // malloc, then hds_mem_poison

#endif
