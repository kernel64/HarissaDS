#include "hds_mem.h"

#include <stdlib.h>

#if defined(_XBOX)
#include <xtl.h>
#include <string.h>

// Blocks from XPhysicalAlloc, to give back with XPhysicalFree (others: free):
// the pointer given out, the allocation's start (they differ with guards).
static void *s_physical[16], *s_physBase[16];
static u32 s_physBytes[16];   // given out (guards: the block's size)
static int s_noPhysical;   // hds_mem_set_big_physical(0): plain malloc (diagnostics)
static int s_guard;        // hds_mem_set_big_guard: 1 0xA5, 2 random (seeded from the timebase)
static u8 *s_pad[16];      // the pads as written: before the block, after it
static u32 s_padSeed, s_padSeed0;

#define GUARD_BYTES 0x10000u

void hds_mem_set_big_physical(int on) { s_noPhysical = !on; }
void hds_mem_set_big_guard(int on) { s_guard = on; }
u32 hds_mem_guard_seed(void) { return s_padSeed0; }

static void fill_pad(u8 *d, size_t n)
{
    size_t k;
    if (s_guard != 2) { memset(d, 0xA5, n); return; }
    if (!s_padSeed) s_padSeed = s_padSeed0 = (u32)__mftb() | 1;
    for (k = 0; k < n; k++)
    {
        s_padSeed ^= s_padSeed << 13;
        s_padSeed ^= s_padSeed >> 17;
        s_padSeed ^= s_padSeed << 5;
        d[k] = (u8)(s_padSeed >> 24);
    }
}
void hds_mem_set_big_address(uintptr_t at) { (void)at; }

static void remember(void *p, void *base, size_t bytes)
{
    int i;
    for (i = 0; i < 16; i++)
        if (!s_physical[i])
        {
            s_physical[i] = p;
            s_physBase[i] = base;
            s_physBytes[i] = (u32)bytes;
            if (p != base && (s_pad[i] = (u8 *)malloc(2 * GUARD_BYTES)) != 0)
            {
                memcpy(s_pad[i], (const u8 *)p - GUARD_BYTES, GUARD_BYTES);
                memcpy(s_pad[i] + GUARD_BYTES, (const u8 *)p + bytes, GUARD_BYTES);
            }
            return;
        }
}

u32 hds_mem_check_guards(u32 *firstOff)
{
    u32 bad = 0, first = 0;
    int i;
    if (!s_guard) return 0;
    for (i = 0; i < 16; i++)
    {
        const u8 *p = (const u8 *)s_physical[i];
        u32 k;
        const u8 *q = s_pad[i];
        if (!p || !q) continue;
        if (!memcmp(p - GUARD_BYTES, q, GUARD_BYTES) && !memcmp(p + s_physBytes[i], q + GUARD_BYTES, GUARD_BYTES)) continue;
        for (k = 0; k < GUARD_BYTES; k++)
        {
            // before the block (offset as negative), after it
            if (p[(s32)k - (s32)GUARD_BYTES] != q[k]) { if (!bad) first = (u32)((s32)k - (s32)GUARD_BYTES); bad++; }
            if (p[s_physBytes[i] + k] != q[GUARD_BYTES + k]) { if (!bad) first = s_physBytes[i] + k; bad++; }
        }
    }
    if (firstOff) *firstOff = first;
    return bad;
}

void *hds_big_alloc(size_t bytes)
{
    const size_t mb16 = 16u << 20, kb64 = 64u << 10;
    void *p = 0;
    int i;
    for (i = 0; i < 16 && s_physical[i]; i++) {}
    if (i < 16 && !s_noPhysical)
    {
        // 16 MB pages for blocks of 8 MB or more (one TLB entry),
        // else 64 KB pages.
        if (s_guard)
        {
            // diagnostics: 64 KB of a pattern on each side, checked by
            // hds_mem_check_guards (accesses past the block's ends read it)
            size_t len = (bytes + kb64 - 1) & ~(kb64 - 1);
            u8 *b = (u8 *)XPhysicalAlloc(len + 2 * GUARD_BYTES, MAXULONG_PTR, kb64, PAGE_READWRITE | MEM_LARGE_PAGES);
            if (b)
            {
                fill_pad(b, GUARD_BYTES);
                fill_pad(b + GUARD_BYTES + bytes, len - bytes + GUARD_BYTES);
                remember(b + GUARD_BYTES, b, bytes);
                return b + GUARD_BYTES;
            }
        }
        if (bytes >= (8u << 20))
            p = XPhysicalAlloc((bytes + mb16 - 1) & ~(mb16 - 1), MAXULONG_PTR, mb16, PAGE_READWRITE | MEM_16MB_PAGES);
        if (!p) p = XPhysicalAlloc((bytes + kb64 - 1) & ~(kb64 - 1), MAXULONG_PTR, kb64, PAGE_READWRITE | MEM_LARGE_PAGES);
        if (p)
        {
            remember(p, p, bytes);
            return p;
        }
    }
    return malloc(bytes);
}

void hds_big_free(void *p)
{
    int i;
    if (!p) return;
    for (i = 0; i < 16; i++)
        if (s_physical[i] == p)
        {
            s_physical[i] = 0;
            free(s_pad[i]);
            s_pad[i] = 0;
            XPhysicalFree(s_physBase[i]);
            return;
        }
    free(p);
}

void hds_copy(void *dst, const void *src, size_t n) { XMemCpy(dst, src, n); }

// Large pages (64 KB) first: in 4 KB pages RAM would miss the TLB.
static DWORD s_windowFlags;

u8 *hds_window_reserve(size_t bytes, u32 *pageKb)
{
    static const DWORD flags[2] = { MEM_LARGE_PAGES, 0 };
    int i;
    for (i = 0; i < 2; i++)
    {
        void *p = VirtualAlloc(NULL, bytes, MEM_RESERVE | flags[i], PAGE_READWRITE);
        if (p)
        {
            s_windowFlags = flags[i];
            *pageKb = flags[i] ? 64 : 4;
            return (u8 *)p;
        }
    }
    *pageKb = 0;
    return 0;
}

int hds_window_commit(u8 *at, size_t bytes)
{
    void *p = VirtualAlloc(at, bytes, MEM_COMMIT | s_windowFlags, PAGE_READWRITE);
    if (!p) return -1;
    memset(p, 0, bytes);
    return 0;
}

void hds_window_free(u8 *base, size_t) { VirtualFree(base, 0, MEM_RELEASE); }

#elif defined(_WIN32)

// The Windows host (hdstest): plain allocations, and a reserved range for
// a recompiler fastmem window (the recompiler does not run on this host, so no
// fastmem window is asked for).
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <string.h>

void *hds_big_alloc(size_t bytes) { return malloc(bytes); }
void hds_mem_set_big_physical(int on) { (void)on; }
void hds_mem_set_big_guard(int on) { (void)on; }
u32 hds_mem_check_guards(u32 *firstOff) { if (firstOff) *firstOff = 0; return 0; }
u32 hds_mem_guard_seed(void) { return 0; }
void hds_mem_set_big_address(uintptr_t at) { (void)at; }
void hds_big_free(void *p) { free(p); }
void hds_copy(void *dst, const void *src, size_t n) { memcpy(dst, src, n); }

u8 *hds_window_reserve(size_t bytes, u32 *pageKb)
{
    void *p = VirtualAlloc(NULL, bytes, MEM_RESERVE, PAGE_READWRITE);
    *pageKb = p ? 4 : 0;
    return (u8 *)p;
}

int hds_window_commit(u8 *at, size_t bytes)
{
    void *p = VirtualAlloc(at, bytes, MEM_COMMIT, PAGE_READWRITE);
    if (!p) return -1;
    memset(p, 0, bytes);
    return 0;
}

void hds_window_free(u8 *base, size_t) { VirtualFree(base, 0, MEM_RELEASE); }

#elif defined(__linux__)

#include <string.h>
#include <sys/mman.h>

// Debug (exactness checks, hds_mem_set_big_address): the guest memories at a
// fixed address (e.g. 0xBF1E0000, where the console's XPhysicalAlloc puts them,
// bit 31 set), one block after another from there.
static uintptr_t s_bigAt;

void hds_mem_set_big_address(uintptr_t at) { s_bigAt = at; }

void *hds_big_alloc(size_t bytes)
{
    if (s_bigAt)
    {
        // [64 KB guard][block at the address][64 KB guard]: an access past
        // either end faults (on the console the next pages are someone else's)
        const size_t guard = 0x10000;
        size_t len = (bytes + guard - 1) & ~(guard - 1);
        u8 *base = (u8 *)s_bigAt - guard;
        void *p = mmap(base, len + 2 * guard, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED_NOREPLACE, -1, 0);
        if (p != (void *)base)
        {
            if (p != MAP_FAILED) munmap(p, len + 2 * guard);
            return 0;
        }
        if (mprotect(base + guard, len, PROT_READ | PROT_WRITE)) return 0;
        s_bigAt += len + 2 * guard;
        return base + guard;
    }
    return malloc(bytes);
}
void hds_mem_set_big_physical(int on) { (void)on; }
void hds_mem_set_big_guard(int on) { (void)on; }
u32 hds_mem_check_guards(u32 *firstOff) { if (firstOff) *firstOff = 0; return 0; }
u32 hds_mem_guard_seed(void) { return 0; }
void hds_big_free(void *p) { if (!s_bigAt) free(p); }   // (fixed-address blocks: kept)
void hds_copy(void *dst, const void *src, size_t n) { memcpy(dst, src, n); }

u8 *hds_window_reserve(size_t bytes, u32 *pageKb)
{
    void *p = mmap(0, bytes, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (p == MAP_FAILED)
    {
        *pageKb = 0;
        return 0;
    }
    *pageKb = 4;
    return (u8 *)p;
}

int hds_window_commit(u8 *at, size_t bytes)
{
    if (mprotect(at, bytes, PROT_READ | PROT_WRITE)) return -1;
    memset(at, 0, bytes);
    return 0;
}

void hds_window_free(u8 *base, size_t bytes) { munmap(base, bytes); }

#else

#include <string.h>

void *hds_big_alloc(size_t bytes) { return malloc(bytes); }
void hds_mem_set_big_physical(int on) { (void)on; }
void hds_mem_set_big_guard(int on) { (void)on; }
u32 hds_mem_check_guards(u32 *firstOff) { if (firstOff) *firstOff = 0; return 0; }
u32 hds_mem_guard_seed(void) { return 0; }
void hds_mem_set_big_address(uintptr_t at) { (void)at; }
void hds_big_free(void *p) { free(p); }
void hds_copy(void *dst, const void *src, size_t n) { memcpy(dst, src, n); }

u8 *hds_window_reserve(size_t, u32 *pageKb)
{
    *pageKb = 0;
    return 0;
}
int hds_window_commit(u8 *, size_t) { return -1; }
void hds_window_free(u8 *, size_t) {}

#endif

int hds_same_words(const void *a, const void *b, unsigned bytes)
{
    const unsigned *x = (const unsigned *)a, *y = (const unsigned *)b;
    unsigned i, d = 0;
    for (i = 0; i < bytes / 4; i++) d |= x[i] ^ y[i];
    return d == 0;
}

// ---------------------------------------------------------------------------
// Allocation poisoning (hds_mem.h)

#include <string.h>

static int s_poison;
static u32 s_poisonSeed;

void hds_mem_set_poison(int mode, u32 seed)
{
    s_poison = mode >= 0 && mode <= 4 ? mode : 0;
    s_poisonSeed = seed ? seed : 0x9E3779B9u;
}

int hds_mem_poison_mode(void) { return s_poison; }

void hds_mem_poison(void *p, size_t bytes)
{
    static const u8 fill[4] = { 0x00, 0x00, 0xFF, 0xCD };
    u8 *b = (u8 *)p;
    size_t i;
    if (!s_poison || !p) return;
    if (s_poison < 4)
    {
        memset(p, fill[s_poison], bytes);
        return;
    }
    for (i = 0; i < bytes; i++)
    {
        // xorshift32, a new state for every block (the seed moves on)
        s_poisonSeed ^= s_poisonSeed << 13;
        s_poisonSeed ^= s_poisonSeed >> 17;
        s_poisonSeed ^= s_poisonSeed << 5;
        b[i] = (u8)s_poisonSeed;
    }
}

void *hds_malloc(size_t bytes)
{
    void *p = malloc(bytes);
    hds_mem_poison(p, bytes);
    return p;
}
