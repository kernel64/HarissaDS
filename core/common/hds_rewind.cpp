// Rewind buffer (hds_rewind.h).
#include <stdlib.h>
#include <string.h>

#include "hds_atomic.h"
#include "hds_rewind.h"
#include "hds_thread.h"

// An older state: the XOR of it with the state after it, coded.
struct RewindRec
{
    RewindRec *newer, *older;
    u32 len;        // coded bytes
    u32 size;       // the state's own size
    u8 data[1];
};

struct HdsRewind
{
    u32 capacity;
    u8 *cur;            // the newest state (owned), curSize bytes in a buffer of curCap
    u32 curSize, curCap;
    u8 *out;            // the state last handed out by pop (recycled at the next call), outCap bytes
    u32 outCap;
    u8 *spare;          // a state buffer no longer used (spareCap bytes), handed back by hds_rewind_spare
    u32 spareCap;
    RewindRec *newest, *oldest;
    u32 count, bytes;   // deltas held, their bytes (records)
    u8 *code;           // encode scratch
    u32 codeCap;
    // worker
    HdsThread *thread;
    HdsSignal *job, *done;
    volatile long busy;     // a job handed over and not finished
    volatile long quit;
    u8 *jobState;
    u32 jobSize, jobCap;
    int jobResult;
};

static u64 load64(const u8 *p)
{
    u64 v;
    memcpy(&v, p, 8);
    return v;
}

static u8 *put_var(u8 *p, u32 v)
{
    while (v >= 0x80)
    {
        *p++ = (u8)(v | 0x80);
        v >>= 7;
    }
    *p++ = (u8)v;
    return p;
}

static const u8 *get_var(const u8 *p, const u8 *end, u32 *v)
{
    u32 r = 0;
    int sh = 0;
    while (p < end && sh < 35)
    {
        u8 b = *p++;
        r |= (u32)(b & 0x7F) << sh;
        if (!(b & 0x80))
        {
            *v = r;
            return p;
        }
        sh += 7;
    }
    return 0;
}

// Code: (zero run, literal count, literal bytes)*, both counts as LEB128; positions past the
// last literal are zeros.
u32 hds_rewind_delta_encode(const u8 *a, u32 na, const u8 *b, u32 nb, u8 *out, u32 cap)
{
    u32 i = 0, pos = 0, m = na < nb ? na : nb, n = na > nb ? na : nb;
    u8 *o = out, *end = out + cap;
    while (i < m)
    {
        u32 z = i, l, eq = 0, k;
        while (z + 8 <= m && load64(a + z) == load64(b + z)) z += 8;
        while (z < m && a[z] == b[z]) z++;
        if (z == m) break;
        // literal bytes until 8 equal bytes in a row (or the end of the common part)
        for (l = z; l < m; l++)
        {
            if (a[l] != b[l]) { eq = 0; continue; }
            if (++eq == 8) { l -= 7; break; }
        }
        if (end - o < 10 || (u32)(end - o) - 10 < l - z) return ~0u;
        o = put_var(o, z - pos);
        o = put_var(o, l - z);
        for (k = z; k < l; k++) *o++ = (u8)(a[k] ^ b[k]);
        pos = i = l;
    }
    if (n > m)
    {
        // the longer one's tail XOR zeros: its bytes
        const u8 *t = na > nb ? a : b;
        if (end - o < 10 || (u32)(end - o) - 10 < n - m) return ~0u;
        o = put_var(o, m - pos);
        o = put_var(o, n - m);
        memcpy(o, t + m, n - m);
        o += n - m;
    }
    return (u32)(o - out);
}

int hds_rewind_delta_apply(u8 *dst, u32 n, const u8 *code, u32 len)
{
    const u8 *p = code, *end = code + len;
    u32 i = 0;
    while (p < end)
    {
        u32 z, l, k;
        if (!(p = get_var(p, end, &z)) || !(p = get_var(p, end, &l))) return -1;
        if (z > n - i || l > n - i - z || l > (u32)(end - p)) return -1;
        i += z;
        for (k = 0; k < l; k++) dst[i + k] ^= p[k];
        i += l;
        p += l;
    }
    return 0;
}

// A state buffer done with: kept as the spare (the larger of two), so the next state reuses it.
static void recycle(HdsRewind *r, u8 *buf, u32 cap)
{
    if (!buf) return;
    if (r->spare && r->spareCap >= cap)
    {
        free(buf);
        return;
    }
    free(r->spare);
    r->spare = buf;
    r->spareCap = cap;
}

static void drop_oldest(HdsRewind *r)
{
    RewindRec *t = r->oldest;
    if (!t) return;
    r->oldest = t->newer;
    if (r->oldest) r->oldest->older = 0;
    else r->newest = 0;
    r->bytes -= (u32)sizeof(RewindRec) + t->len;
    r->count--;
    free(t);
}

static void clear_all(HdsRewind *r)
{
    while (r->oldest) drop_oldest(r);
    recycle(r, r->cur, r->curCap);
    r->cur = 0;
    r->curSize = r->curCap = 0;
}

// The push's work: the delta from the new state back to the current one, then the new state current.
static int push_work(HdsRewind *r, u8 *state, u32 size, u32 cap)
{
    if (r->cur)
    {
        u32 n = size > r->curSize ? size : r->curSize, len;
        RewindRec *rec;
        if (r->codeCap < n + n / 4 + 64)
        {
            u8 *c = (u8 *)realloc(r->code, n + n / 4 + 64);
            if (!c) { clear_all(r); recycle(r, state, cap); return -1; }
            r->code = c;
            r->codeCap = n + n / 4 + 64;
        }
        len = hds_rewind_delta_encode(r->cur, r->curSize, state, size, r->code, r->codeCap);
        rec = len != ~0u ? (RewindRec *)malloc(sizeof(RewindRec) + len) : 0;   // len 0: the same state again
        if (!rec)
        {
            // no memory for the delta: the history before this state is lost
            clear_all(r);
        }
        else
        {
            memcpy(rec->data, r->code, len);
            rec->len = len;
            rec->size = r->curSize;
            rec->older = r->newest;
            rec->newer = 0;
            if (r->newest) r->newest->newer = rec;
            else r->oldest = rec;
            r->newest = rec;
            r->count++;
            r->bytes += (u32)sizeof(RewindRec) + len;
            recycle(r, r->cur, r->curCap);
        }
    }
    r->cur = state;
    r->curSize = size;
    r->curCap = cap;
    while (r->oldest && r->bytes + r->curSize > r->capacity) drop_oldest(r);
    return 0;
}

static void worker(void *arg)
{
    HdsRewind *r = (HdsRewind *)arg;
    for (;;)
    {
        hds_signal_wait(r->job);
        if (r->quit) break;
        r->jobResult = push_work(r, r->jobState, r->jobSize, r->jobCap);
        hds_sync();
        r->busy = 0;
        hds_signal_post(r->done);
    }
}

static void wait_idle(HdsRewind *r)
{
    while (r->thread && r->busy) hds_signal_wait(r->done);
    hds_sync();
}

HdsRewind *hds_rewind_create(u32 capacityBytes)
{
    HdsRewind *r = (HdsRewind *)calloc(1, sizeof(HdsRewind));
    if (r) r->capacity = capacityBytes;
    return r;
}

int hds_rewind_set_worker(HdsRewind *r, int on)
{
    if (!r) return -1;
    if (on && !r->thread)
    {
        if (!hds_thread_available()) return -1;
        r->job = hds_signal_create();
        r->done = hds_signal_create();
        r->quit = 0;
        r->busy = 0;
        if (r->job && r->done) r->thread = hds_thread_create(worker, r, HDS_THREAD_ROLE_REWIND);
        if (!r->thread)
        {
            if (r->job) hds_signal_destroy(r->job);
            if (r->done) hds_signal_destroy(r->done);
            r->job = r->done = 0;
            return -1;
        }
    }
    else if (!on && r->thread)
    {
        wait_idle(r);
        r->quit = 1;
        hds_sync();
        hds_signal_post(r->job);
        hds_thread_join(r->thread);
        r->thread = 0;
        hds_signal_destroy(r->job);
        hds_signal_destroy(r->done);
        r->job = r->done = 0;
    }
    return 0;
}

void hds_rewind_clear(HdsRewind *r)
{
    if (!r) return;
    wait_idle(r);
    clear_all(r);
    recycle(r, r->out, r->outCap);
    r->out = 0;
    r->outCap = 0;
}

void hds_rewind_destroy(HdsRewind *r)
{
    if (!r) return;
    hds_rewind_set_worker(r, 0);
    hds_rewind_clear(r);
    free(r->spare);
    free(r->code);
    free(r);
}

int hds_rewind_push(HdsRewind *r, u8 *state, u32 size)
{
    return hds_rewind_push_buf(r, state, size, size);
}

int hds_rewind_push_buf(HdsRewind *r, u8 *state, u32 size, u32 cap)
{
    if (!r || !state || !size) { free(state); return -1; }
    if (!r->thread) return push_work(r, state, size, cap);
    if (r->busy)
    {
        // still coding the last one: this state is dropped
        free(state);   // (not recycled: the worker owns the spare while it is busy)
        return 1;
    }
    r->jobState = state;
    r->jobSize = size;
    r->jobCap = cap;
    r->busy = 1;
    hds_sync();
    hds_signal_post(r->job);
    return 0;
}

int hds_rewind_pop(HdsRewind *r, const u8 **state, u32 *size)
{
    RewindRec *rec;
    u8 *prev;
    u32 n;
    u32 prevCap = 0;
    if (!r) return -1;
    wait_idle(r);
    recycle(r, r->out, r->outCap);
    r->out = 0;
    r->outCap = 0;
    if (!r->cur) return -1;
    *state = r->out = r->cur;
    *size = r->curSize;
    r->outCap = r->curCap;
    r->cur = 0;
    r->curCap = 0;
    rec = r->newest;
    if (!rec) return 0;
    // the state before: the one handed out XOR its delta (into the spare buffer when it is large enough)
    n = rec->size > r->curSize ? rec->size : r->curSize;
    if (r->spare && r->spareCap >= n)
    {
        prev = r->spare;
        prevCap = r->spareCap;
        r->spare = 0;
        r->spareCap = 0;
    }
    else
    {
        prev = (u8 *)malloc(n);
        prevCap = n;
    }
    if (prev)
    {
        memcpy(prev, r->out, r->curSize);
        memset(prev + r->curSize, 0, n - r->curSize);
        if (hds_rewind_delta_apply(prev, n, rec->data, rec->len) != 0)
        {
            recycle(r, prev, prevCap);
            prev = 0;
        }
    }
    r->newest = rec->older;
    if (r->newest) r->newest->newer = 0;
    else r->oldest = 0;
    r->bytes -= (u32)sizeof(RewindRec) + rec->len;
    r->count--;
    if (prev)
    {
        r->cur = prev;
        r->curSize = rec->size;
        r->curCap = prevCap;
    }
    else
    {
        while (r->oldest) drop_oldest(r);   // cannot rebuild: the rest is lost
        r->curSize = 0;
    }
    free(rec);
    return 0;
}

int hds_rewind_ready(HdsRewind *r)
{
    return r && !(r->thread && r->busy);
}

u8 *hds_rewind_spare(HdsRewind *r, u32 *cap)
{
    u8 *b;
    *cap = 0;
    if (!hds_rewind_ready(r)) return 0;
    hds_sync();   // the worker's last recycle is seen
    b = r->spare;
    *cap = r->spareCap;
    r->spare = 0;
    r->spareCap = 0;
    return b;
}

u32 hds_rewind_count(HdsRewind *r)
{
    if (!r) return 0;
    wait_idle(r);
    return r->count + (r->cur ? 1u : 0u);
}

u32 hds_rewind_bytes(HdsRewind *r)
{
    if (!r) return 0;
    wait_idle(r);
    return r->bytes + (r->cur ? r->curSize : 0u);
}
