// HarissaDS - recompiler runtime: code memory, code domains (invalidation),
// block cache and linking, the dispatcher, and the helpers generated code
// calls. Code generation: hds_jit_gen.cpp. Design: hds_jit_int.h.
#include "hds_jit_int.h"
#if defined(_XBOX)
#include <ppcintrinsics.h>
#endif
#include "../common/hds_mem.h"

#include <stdlib.h>
#include <string.h>

#include <algorithm>

#include "../common/hds_log.h"

// ---------------------------------------------------------------------------
// Code memory

static u32 *s_codeBase;
static u32 s_codeWords, s_codeUsed;
static void (*s_codeFlush)(void *p, u32 bytes);

void hds_jit_set_code_memory(void *base, u32 bytes, void (*flush)(void *p, u32 bytes))
{
    s_codeBase = (u32 *)base;
    s_codeWords = base ? bytes / 4 : 0;
    if (base && hds_mem_poison_mode())
    {
        hds_mem_poison(base, bytes);   // never-written code reads as the pattern
        if (flush) flush(base, bytes);
    }
    s_codeUsed = 0;
    s_codeFlush = flush;
}

int hds_jit_available(void)
{
    return HDS_JIT_ENABLED && s_codeBase != 0;
}

// Always whole 128-byte cache lines (Xenon's line size; QEMU does not care):
// a flush routine that only covers [p, p + bytes) line by line from p would
// miss the last partial line, which then runs stale on real hardware.
void hds_jit_flush_icache(HdsJit *j, void *p, u32 bytes)
{
    uintptr_t a, e;
    (void)j;
    if (!s_codeFlush || !bytes) return;
    a = (uintptr_t)p & ~(uintptr_t)(HDS_JIT_LINE - 1);
    e = ((uintptr_t)p + bytes + HDS_JIT_LINE - 1) & ~(uintptr_t)(HDS_JIT_LINE - 1);
    s_codeFlush((void *)a, (u32)(e - a));
}

// Debug (exactness checks): a seed moving the code layout (hds_jit_set_layout_seed).
static u32 s_layoutSeed;

void hds_jit_set_layout_seed(u32 seed) { s_layoutSeed = seed; }

u32 hds_jit_align_pos(HdsJit *j, u32 pos)
{
    uintptr_t a;
    if (s_layoutSeed)
    {
        // a pseudo-random gap of 0-63 words before the next block
        s_layoutSeed ^= s_layoutSeed << 13;
        s_layoutSeed ^= s_layoutSeed >> 17;
        s_layoutSeed ^= s_layoutSeed << 5;
        pos += s_layoutSeed & 63;
    }
    a = (uintptr_t)(j->mem + pos);
    a = (a + HDS_JIT_LINE - 1) & ~(uintptr_t)(HDS_JIT_LINE - 1);
    return (u32)((const u32 *)a - j->mem);
}

u32 hds_jit_layout_gap(void)
{
    if (!s_layoutSeed) return 0;
    s_layoutSeed ^= s_layoutSeed << 13;
    s_layoutSeed ^= s_layoutSeed >> 17;
    s_layoutSeed ^= s_layoutSeed << 5;
    return s_layoutSeed & 63;
}

void hds_jit_arena_reset(HdsJit *j)
{
    // regions start on cache lines (firstBlockWord is on one, regions are 240 lines)
    j->hotPos = j->coldPos = j->regionEnd = j->firstBlockWord;
    j->arenaFull = 0;
}

// ---------------------------------------------------------------------------
// Domains

struct DomRange
{
    const u8 *host;
    u32 size, phys;
};

struct DomNode
{
    HdsJit *jit;
    JitBlock *blk;
    u32 gen;
    s32 next;
};

#define DOM_MAX_JITS 4

struct HdsJitDomain
{
    DomRange ranges[8];
    int nranges;
    u32 physSize;
    s32 *pageHead;        // per 1 KB: first node, -1: no code
    u8 *code16;           // per 16 KB: code was compiled from it (write entries dropped)
    DomNode *nodes;
    DomNode *spare;       // the compaction's destination (swapped with nodes: no allocation)
    u32 nnodes, maxNodes;
    HdsJit *jits[DOM_MAX_JITS];
    int njits;
};

HdsJitDomain *hds_jit_domain_create(void)
{
    HdsJitDomain *d = (HdsJitDomain *)calloc(1, sizeof(HdsJitDomain));
    if (!d) return 0;
    d->maxNodes = 1u << 16;
    d->nodes = (DomNode *)hds_malloc(d->maxNodes * sizeof(DomNode));
    d->spare = (DomNode *)hds_malloc(d->maxNodes * sizeof(DomNode));
    if (!d->nodes || !d->spare)
    {
        free(d->nodes);
        free(d->spare);
        free(d);
        return 0;
    }
    return d;
}

void hds_jit_domain_destroy(HdsJitDomain *d)
{
    if (!d) return;
    free(d->pageHead);
    free(d->code16);
    free(d->nodes);
    free(d->spare);
    free(d);
}

void hds_jit_domain_add_memory(HdsJitDomain *d, const u8 *host, u32 size)
{
    u32 pages, i;
    s32 *ph;
    u8 *c16;
    if (!d || d->nranges >= 8 || (size & 0x3FFF)) return;
    d->ranges[d->nranges].host = host;
    d->ranges[d->nranges].size = size;
    d->ranges[d->nranges].phys = d->physSize;
    d->nranges++;
    d->physSize += size;
    pages = d->physSize >> 10;
    ph = (s32 *)realloc(d->pageHead, pages * sizeof(s32));
    c16 = (u8 *)realloc(d->code16, d->physSize >> 14);
    if (ph) d->pageHead = ph;
    if (c16) d->code16 = c16;
    for (i = (d->physSize - size) >> 10; i < pages; i++) d->pageHead[i] = -1;
    memset(d->code16 + ((d->physSize - size) >> 14), 0, size >> 14);
}

u32 hds_jit_phys(HdsJitDomain *d, const u8 *p)
{
    int i;
    for (i = 0; i < d->nranges; i++)
        if (p >= d->ranges[i].host && p < d->ranges[i].host + d->ranges[i].size)
            return d->ranges[i].phys + (u32)(p - d->ranges[i].host);
    return 0xFFFFFFFFu;
}

const u8 *hds_jit_host(HdsJitDomain *d, u32 phys)
{
    int i;
    for (i = 0; i < d->nranges; i++)
        if (phys - d->ranges[i].phys < d->ranges[i].size) return d->ranges[i].host + (phys - d->ranges[i].phys);
    return 0;
}

static void block_invalidate(HdsJit *j, JitBlock *b);

static int node_live(const DomNode *n)
{
    return n->gen == n->jit->gen && n->blk->valid;
}

#if HDS_JIT_ENABLED
// Rebuilds the node lists from the live blocks (the pool is full of stale nodes).
static void dom_compact(HdsJitDomain *d)
{
    u32 k = 0, p;
    DomNode *out = d->spare;
    for (p = 0; p < (d->physSize >> 10); p++)
    {
        s32 n = d->pageHead[p], head = -1;
        while (n >= 0)
        {
            const DomNode *cur = &d->nodes[n];
            if (node_live(cur))
            {
                out[k] = *cur;
                out[k].next = head;
                head = (s32)k++;
            }
            n = cur->next;
        }
        d->pageHead[p] = head;
    }
    d->spare = d->nodes;
    d->nodes = out;
    d->nnodes = k;
}
#endif

static void dom_running_exit(HdsJitDomain *d)
{
    int i;
    for (i = 0; i < d->njits; i++)
        if (d->jits[i]->running) d->jits[i]->ctx.exitBias = JIT_BIAS;
}

void hds_jit_domain_wrote(HdsJitDomain *d, const u8 *p)
{
    u32 phys = hds_jit_phys(d, p), pg;
    s32 n;
    if (phys == 0xFFFFFFFFu) return;
    pg = phys >> 10;
    n = d->pageHead[pg];
    if (n < 0) return;
    d->pageHead[pg] = -1;
    while (n >= 0)
    {
        DomNode *nd = &d->nodes[n];
        if (node_live(nd))
        {
            nd->jit->stats.invalidations++;
            block_invalidate(nd->jit, nd->blk);
        }
        n = nd->next;
    }
    dom_running_exit(d);
}

static void jit_flush(HdsJit *j);

void hds_jit_domain_flush(HdsJitDomain *d)
{
    int i;
    if (!d) return;
    for (i = 0; i < d->njits; i++) jit_flush(d->jits[i]);
    for (i = 0; i < (int)(d->physSize >> 10); i++) d->pageHead[i] = -1;
    d->nnodes = 0;
    dom_running_exit(d);
}

#if HDS_JIT_ENABLED
// Drops the write entries of every CPU of the domain that point into the
// 16 KB host page `host` (stores there must reach the bus, which reports them).
static void dom_unfast(HdsJitDomain *d, const u8 *host)
{
    int i;
    for (i = 0; i < d->njits; i++)
    {
        HdsJit *j = d->jits[i];
        u32 p;
        if (!j->wr) continue;
        for (p = j->cfg.scanFirst; p <= j->cfg.scanLast && p < HDS_JIT_PAGES; p++)
            if ((const u8 *)(j->wr[p] & ~(HdsJitPage)3) == host) j->wr[p] = 0;
    }
}

static int dom_add_block(HdsJitDomain *d, HdsJit *j, JitBlock *b)
{
    u32 p, last;
    if (!b->physEnd) return 0;
    last = (b->physEnd - 1) >> 10;
    if (d->nnodes + (last - (b->physFirst >> 10) + 1) > d->maxNodes)
    {
        dom_compact(d);
        if (d->nnodes + (last - (b->physFirst >> 10) + 1) > d->maxNodes) return -1;
    }
    for (p = b->physFirst >> 10; p <= last; p++)
    {
        DomNode *n = &d->nodes[d->nnodes];
        n->jit = j;
        n->blk = b;
        n->gen = j->gen;
        n->next = d->pageHead[p];
        d->pageHead[p] = (s32)d->nnodes++;
    }
    for (p = b->physFirst >> 14; p <= (b->physEnd - 1) >> 14; p++)
        if (!d->code16[p])
        {
            d->code16[p] = 1;
            dom_unfast(d, hds_jit_host(d, p << 14));
        }
    return 0;
}
#endif

// ---------------------------------------------------------------------------
// Block cache

static HDS_INLINE u32 key_hash(u32 key)
{
    return ((key >> 1) * 0x9E3779B1u) >> (32 - 15);
}

#if HDS_JIT_ENABLED
// An entry for (key, latch): a block's first instruction when there is one
// (startOnly: only that), else any block's entry at that instruction.
static JitEntry *lookup(HdsJit *j, u32 key, int latch, int startOnly)
{
    JitEntry *e = j->hash[key_hash(key)], *any = 0;
    for (; e; e = e->hashNext)
        if (e->key == key && e->latch == latch)
        {
            if (e->start) return e;
            if (!any) any = e;
        }
    return startOnly ? 0 : any;
}
#endif

static void write_branch(HdsJit *j, u32 *site, const u32 *target)
{
    s32 off = (s32)((const u8 *)target - (const u8 *)site);
    *site = (18u << 26) | ((u32)off & 0x03FFFFFCu);
    hds_jit_flush_icache(j, site, 4);
}

// JIT_LINK_BODY: the addi before the site counts the instructions of the
// block it leaves (l->cnt) less the index of the entry it goes to (0 while unlinked).
static void site_count(HdsJit *j, JitLink *l, u32 idx)
{
    l->site[-1] = (l->site[-1] & 0xFFFF0000u) | ((l->cnt - idx) & 0xFFFFu);
    hds_jit_flush_icache(j, l->site - 1, 4);
}

static void unlink_in(JitLink *l)
{
    JitLink **pp;
    if (!l->to) return;
    pp = &l->to->incoming;
    while (*pp && *pp != l) pp = &(*pp)->nextIn;
    if (*pp) *pp = l->nextIn;
    l->to = 0;
    l->nextIn = 0;
}

static void block_invalidate(HdsJit *j, JitBlock *b)
{
    JitLink *l;
    u32 i;
    if (!b->valid) return;
    b->valid = 0;
    j->invals++;
    for (i = 0; i < b->nentries; i++)
    {
        JitEntry *e = &b->entries[i], **pp = &j->hash[key_hash(e->key)];
        JitJump *jj = &j->jmp[jit_jmp_index(j->opts, e->key)];
        while (*pp && *pp != e) pp = &(*pp)->hashNext;
        if (*pp) *pp = e->hashNext;
        if (jj->code == (u64)(uintptr_t)e->code || (e->start && jj->code == (u64)(uintptr_t)b->brEntry))
            jj->key = JIT_JMP_EMPTY;
    }
    for (l = b->incoming; l;)
    {
        JitLink *next = l->nextIn;
        if (l->kind == JIT_LINK_BODY) site_count(j, l, 0);
        write_branch(j, l->site, l->unlinked);
        l->to = 0;
        l->nextIn = 0;
        l = next;
    }
    b->incoming = 0;
    for (i = 0; i < b->nlinks; i++) unlink_in(&b->links[i]);
}

// Boundary exits at the target call HdsJitConfig.sliceEnd (sliceCommon).
static void update_slice_ok(HdsJit *j)
{
    j->ctx.sliceOk = j->cfg.sliceEnd && !j->trace && (j->opts & HDS_JIT_OPT_CHAIN) && j->chainOn;
}

static void jmp_clear(HdsJit *j)
{
    u32 i;
    if (!j->jmp) return;
    for (i = 0; i < JIT_JMP; i++) j->jmp[i].key = JIT_JMP_EMPTY;
}

static void jit_flush(HdsJit *j)
{
    jmp_clear(j);
    memset(j->hash, 0, sizeof(j->hash));
    j->nblocks = 0;
    j->nlinkPool = 0;
    j->nentryPool = 0;
    j->pos = j->firstBlockWord;
    hds_jit_arena_reset(j);
    j->gen++;
    j->stats.flushes++;
    if (j->running) j->ctx.exitBias = JIT_BIAS;
}

JitLink *hds_jit_new_links(HdsJit *j, u32 n)
{
    JitLink *l;
    if (j->nlinkPool + n > j->maxLinks) return 0;
    l = j->linkPool + j->nlinkPool;
    j->nlinkPool += n;
    memset(l, 0, n * sizeof(JitLink));
    return l;
}

#if HDS_JIT_ENABLED
#define BLOCK_ROOM_WORDS (24u * 1024u)   // the largest block, cold part included, with room to spare

static JitBlock *compile(HdsJit *j, u32 pc, int thumb, int latch)
{
    JitBlock *b;
    JitEntry ent[HDS_JIT_MAX_INSNS];
    u32 i;
    // full: start again (this CPU's domain nodes go stale, dropped by the next compaction)
    if ((!(j->opts & HDS_JIT_OPT_ARENA) && j->memWords - j->pos < BLOCK_ROOM_WORDS) || j->nblocks >= j->maxBlocks ||
        j->maxLinks - j->nlinkPool < 64 || j->maxEntries - j->nentryPool < HDS_JIT_MAX_INSNS)
        jit_flush(j);
    b = &j->blocks[j->nblocks];
    memset(b, 0, sizeof(*b));
    if (!hds_jit_gen_block(j, pc, thumb, latch, b, ent))
    {
        // HDS_JIT_OPT_ARENA: no region left for it: start again
        if (!j->arenaFull) return 0;
        jit_flush(j);
        b = &j->blocks[j->nblocks];
        memset(b, 0, sizeof(*b));
        if (!hds_jit_gen_block(j, pc, thumb, latch, b, ent)) return 0;
    }
    b->key = pc | (u32)thumb;
    b->latch = latch;
    b->valid = 1;
    j->nblocks++;
    b->entries = j->entryPool + j->nentryPool;
    b->nentries = 0;
    for (i = 0; i < b->ninsns; i++)
        if (ent[i].code || ent[i].body)
        {
            JitEntry *e = &b->entries[b->nentries++];
            u32 h;
            *e = ent[i];
            e->key = (pc + i * (thumb ? 2u : 4u)) | (u32)thumb;
            e->latch = latch;
            e->start = i == 0;
            e->b = b;
            h = key_hash(e->key);
            e->hashNext = j->hash[h];
            j->hash[h] = e;
        }
    j->nentryPool += b->nentries;
    j->stats.blocks++;
    if (j->dom && dom_add_block(j->dom, j, b))
    {
        // node pool exhausted even after compaction: start again
        hds_jit_domain_flush(j->dom);
        return 0;
    }
    return b;
}

// Links l to entry e when the kinds agree (0: not linked).
static int do_link(HdsJit *j, JitLink *l, JitEntry *e)
{
    JitBlock *to = e->b;
    const u32 *at = l->kind == JIT_LINK_BR ? to->brEntry : l->kind == JIT_LINK_DYN ? e->code : e->body;
    if (!at || (l->kind == JIT_LINK_BR && !e->start) || (l->kind == JIT_LINK_BODY && e->op != l->op)) return 0;
    if (l->kind == JIT_LINK_BODY)
    {
        site_count(j, l, e->idx);
        j->stats.bodyLinks++;
    }
    write_branch(j, l->site, at);
    l->to = to;
    l->nextIn = to->incoming;
    to->incoming = l;
    j->stats.links++;
    return 1;
}

// The code the dispatcher enters at e (the state in memory, cycles < target):
// its dynamic entry, or (HDS_JIT_OPT_ENTRY) what that code did, then its
// body: the fetch time from lastFetchAddr (ARM7), the interlock (ARM9; then
// none pending, as generated code keeps it in memory), the instruction count
// less the entry's index (exits add their index in the block).
static const u32 *entry_body(HdsJit *j, const JitEntry *e)
{
    HdsArm *cpu = j->cpu;
    if ((j->opts & HDS_JIT_OPT_PROF) && !e->start)
    {
        // (entries at a block's first instruction count themselves in its profiling code)
        e->b->profMid[0]++;
        e->b->profMid[1] += e->b->ninsns - e->idx;
    }
    if (e->code) return e->code;
    if (j->arch == 5)
    {
        if (cpu->interlockCycles)
        {
            if ((u32)cpu->interlockReg < 16 && ((e->mask >> cpu->interlockReg) & 1)) cpu->cycles += cpu->interlockCycles;
            cpu->interlockCycles = 0;
        }
    }
    else
        cpu->cycles += cpu->lastFetchAddr == (e->key & ~1u) - ((e->key & 1) ? 2u : 4u) ? e->costS : e->costN;
    cpu->instructions -= e->idx;
    j->ctx.runInsns -= e->idx;
    j->stats.bodyEntries++;
    return e->body;
}
#endif

// ---------------------------------------------------------------------------
// Dispatcher

#if HDS_JIT_ENABLED
typedef u64 (*JitEnterFn)(HdsJitCtx *ctx, const u32 *code, s64 target);

// Runs generated code from `code` (ctx.target == target); returns the
// instructions it ran.
static u32 enter(HdsJit *j, const u32 *code, s64 target)
{
#if defined(HDS_JIT_ABI_ELFV1)
    // ELFv1: called through a function descriptor (entry, TOC, environment),
    // kept in j (an escaped object: the stores are not dropped as dead, as
    // they would be for a local the call does not visibly read)
    return (u32)((JitEnterFn)(void *)j->enterDesc)(&j->ctx, code, target);
#elif HDS_JIT_ENABLED
    return (u32)((JitEnterFn)(void *)j->enter)(&j->ctx, code, target);
#else
    (void)j;
    (void)code;
    (void)target;
    return 0;
#endif
}

static void alu_pc_s(HdsArm *cpu, u32 v)
{
    if (hds_arm_has_spsr(cpu->cpsr)) hds_arm_set_cpsr(cpu, cpu->spsr);
    hds_arm_jump(cpu, v, 0);
}

static void trace_cp(HdsJit *j, int kind, u32 key, const JitBlock *b)
{
    HdsJitTrace *t = j->trace;
    HdsJitCheckpoint *c;
    if (t->n >= t->max)
    {
        t->overflow = 1;
        return;
    }
    c = &t->cp[t->n++];
    c->kind = kind;
    c->key = key;
    c->state = *j->cpu;
    c->code = b ? b->code : 0;
    c->coldCode = b ? b->cold : 0;
    c->hotWords = b ? b->hotWords : 0;
    c->coldWords = b ? b->words - b->hotWords : 0;
    c->guestInsns = b ? b->ninsns : 0;
}

// HDS_JIT_OPT_PROF: the time base generated code reads (mftb), from C
static HDS_INLINE u32 prof_tb(void)
{
#if defined(_XBOX)
    return (u32)__mftb();
#elif defined(__powerpc__) || defined(__powerpc64__)
    return (u32)__builtin_ppc_get_timebase();
#else
    return 0;
#endif
}

// leaving generated code: the time since the last block entry to that block
static HDS_INLINE void prof_out(HdsJit *j)
{
    u32 *c = j->ctx.profCur;
    if (!(j->opts & HDS_JIT_OPT_PROF) || !c) return;
    c[0] += prof_tb() - j->ctx.profLast;
    j->ctx.profCur = j->ctx.profDummy;
}

// entering it: nothing charged until the first block entry
static HDS_INLINE void prof_in(HdsJit *j)
{
    if (!(j->opts & HDS_JIT_OPT_PROF)) return;
    j->ctx.profCur = j->ctx.profDummy;
    j->ctx.profLast = prof_tb();
}

static u32 jit_run(HdsArm *cpu, s64 target)
{
    HdsJit *j = (HdsJit *)cpu->jit;
    u32 n = 0;
    // target == cpu->runTarget (just stored by hds_arm_run; re-read after each
    // turn: the system lowers it when an event is scheduled earlier)
    j->stats.runs++;
    for (; cpu->cycles < target; target = cpu->runTarget)
    {
        u32 thumb, pc, key, gen0, i0;
        JitBlock *b;
        JitEntry *e;
        if (cpu->halted)
        {
            j->fillKey = 0;
            if (!cpu->irqLine)
            {
                cpu->cycles = cpu->runTarget;
                break;
            }
            cpu->halted = 0;
        }
        if (cpu->irqLine && !(cpu->cpsr & HDS_PSR_I))
        {
            j->fillKey = 0;
            hds_arm_exception(cpu, 0x18);
            j->stats.irqs++;
            n++;
            if (j->trace) trace_cp(j, HDS_JIT_CP_IRQ, 0, 0);
            continue;
        }
        j->stats.turns++;
        thumb = (cpu->cpsr & HDS_PSR_T) ? 1 : 0;
        pc = cpu->r[15] - (thumb ? 4 : 8);
        key = pc | thumb;
        e = lookup(j, key, cpu->codeCached, 0);
        // HDS_JIT_OPT_ENTRY: the jump cache holds branch entries (a block's
        // first instruction): after a jump the dispatcher completed, a block
        // from its target
        if (e && !e->start && (j->opts & HDS_JIT_OPT_ENTRY) && j->fillKey == key &&
            ((j->fillMeta >> 16) & 0xFF) == (u32)cpu->codeCached && compile(j, pc, (int)thumb, cpu->codeCached))
            e = lookup(j, key, cpu->codeCached, 0);
        if (!e && compile(j, pc, (int)thumb, cpu->codeCached)) e = lookup(j, key, cpu->codeCached, 1);
        b = e ? e->b : 0;
        if (!b)
        {
            j->fillKey = 0;
            j->stats.interpreted++;
            n += hds_arm_interp_one(cpu, cpu->runTarget);
            if (j->trace) trace_cp(j, HDS_JIT_CP_INTERP, key, 0);
            continue;
        }
        if (j->fillKey == key && ((j->fillMeta >> 16) & 0xFF) == (u32)cpu->codeCached)
        {
            // entered right after a jump the dispatcher completed: generated
            // code can do the same from now on
            const u32 *jc = (j->opts & HDS_JIT_OPT_ENTRY) ? (e->start ? b->brEntry : 0) : e->code;
            if (jc)
            {
                JitJump *jj = &j->jmp[jit_jmp_index(j->opts, key)];
                jj->key = key;
                jj->meta = j->fillMeta;
                jj->code = (u64)(uintptr_t)jc;
            }
        }
        j->fillKey = 0;
        j->recent[j->recentPos++ & (JIT_RECENT - 1)] = key;
        j->stats.entries++;
        j->ctx.target = target;   // (ctx.exitBias is 0 between runs)
        j->ctx.exitKind = JIT_EXIT_NONE;
        j->ctx.exitLink = 0;
        gen0 = j->gen;
        j->running = 1;
        prof_in(j);
        i0 = enter(j, entry_body(j, e), target);
        prof_out(j);
        j->running = 0;
        n += i0;
        if (j->ctx.exitKind != JIT_EXIT_NONE && j->ctx.exitKind != JIT_EXIT_ALUPC_S)
        {
            // a jump generated code leaves to the dispatcher (not in the jump cache)
            u32 from = cpu->lastFetchAddr;   // the jump's pc
            s64 c0 = cpu->cycles;
            u32 to;
            s64 c1;
            u32 last = 0;
            if (j->ctx.exitKind == JIT_EXIT_LOADPC || j->ctx.exitKind == JIT_EXIT_LOADPC_M) hds_arm_load_pc(cpu, j->ctx.exitValue);
            else hds_arm_jump(cpu, j->ctx.exitValue, j->ctx.exitKind == JIT_EXIT_BX);
            c1 = cpu->cycles;
            if (cpu->arch == 5) last = hds_arm9_jump_code(cpu);
            if (j->ctx.exitKind == JIT_EXIT_LOADPC_M) hds_arm9_ldm_pc_done(cpu);
            thumb = (cpu->cpsr & HDS_PSR_T) ? 1 : 0;
            to = cpu->r[15] - (thumb ? 4 : 8);
            // not cached: ARM9 Thumb targets in the jump's own word (the
            // refill fetch may then be free, see b9_fetch16; generated code
            // leaves those to the dispatcher too), links off
            if ((j->opts & HDS_JIT_OPT_JUMPCACHE) && !j->noLinks && c1 - c0 < 0x10000 && last < 0x100 &&
                !(cpu->arch == 5 && !((to ^ from) & ~3u)))
            {
                j->fillKey = to | thumb;
                j->fillMeta = (last << 24) | ((u32)cpu->codeCached << 16) | (u32)(c1 - c0);
            }
        }
        else if (j->ctx.exitKind == JIT_EXIT_ALUPC_S)
            alu_pc_s(cpu, j->ctx.exitValue);
        if (j->ctx.exitKind != JIT_EXIT_NONE)
        {
            j->stats.exitJump[(j->ctx.exitKind - 1) & 3]++;
            if (j->trace) trace_cp(j, HDS_JIT_CP_BLOCK, key, b);
            continue;
        }
        // an exit without a jump: a link site taken, link it to the next block
        if (j->ctx.exitLink) j->stats.exitUnlinked++;
        else if (cpu->cycles >= cpu->runTarget) j->stats.exitTarget++;
        else j->stats.exitStop++;
        if (j->trace && i0) trace_cp(j, HDS_JIT_CP_BLOCK, key, b);
        if (j->ctx.exitLink && j->gen == gen0 && !j->noLinks)
        {
            JitLink *l = j->ctx.exitLink;
            JitEntry *to;
            thumb = (cpu->cpsr & HDS_PSR_T) ? 1 : 0;
            pc = cpu->r[15] - (thumb ? 4 : 8);
            if ((pc | thumb) == l->key && l->latch == cpu->codeCached && !l->to && l->from->valid)
            {
                // a branch links to a block's first instruction, a fall-through to any entry
                to = lookup(j, l->key, l->latch, l->kind == JIT_LINK_BR);
                if (!to && compile(j, pc, (int)thumb, l->latch)) to = lookup(j, l->key, l->latch, 1);
                if (to && j->gen == gen0 && l->from->valid) do_link(j, l, to);
            }
        }
    }
    return n;
}
#endif

int hds_jit_inplace_check;

#if HDS_JIT_ENABLED
// What hds_jit_slice_end does after its hook returned t (the state in memory).
static const u32 *slice_next(HdsJit *j, s64 t)
{
    HdsArm *cpu = j->cpu;
    JitEntry *e;
    u32 thumb, pc, key;
    if (t <= 0) return 0;
    // a new run (as hds_arm_run would start it, cpu->runTarget = t): its
    // first turn as the dispatcher's, when that turn enters a block
    j->stats.runs++;
    if (cpu->cycles >= t || cpu->halted || (cpu->irqLine && !(cpu->cpsr & HDS_PSR_I))) return 0;
    thumb = (cpu->cpsr & HDS_PSR_T) ? 1 : 0;
    pc = cpu->r[15] - (thumb ? 4 : 8);
    key = pc | thumb;
    e = lookup(j, key, cpu->codeCached, 0);
    if (!e) return 0;
    j->fillKey = 0;
    j->stats.turns++;
    j->stats.entries++;
    j->stats.chained++;
    j->recent[j->recentPos++ & (JIT_RECENT - 1)] = key;
    j->ctx.target = t;
    j->ctx.exitLink = 0;
    j->running = 1;
    prof_in(j);
    return entry_body(j, e);
}

// hds_jit_inplace_check: the state stale in memory while a hook runs in place
struct IpStale
{
    u32 r[16], cpsr, last;
    u64 insns;
    int branched, ilReg, ilCycles;
};

static void ip_stale_get(const HdsArm *c, IpStale *s)
{
    memset(s, 0, sizeof(*s));   // (compared with memcmp: no stray padding bytes)
    memcpy(s->r, c->r, sizeof(s->r));
    s->cpsr = c->cpsr;
    s->last = c->lastFetchAddr;
    s->insns = c->instructions;
    s->branched = c->branched;
    s->ilReg = c->interlockReg;
    s->ilCycles = c->interlockCycles;
}

static void ip_stale_put(HdsArm *c, const IpStale *s)
{
    memcpy(c->r, s->r, sizeof(s->r));
    c->cpsr = s->cpsr;
    c->lastFetchAddr = s->last;
    c->instructions = s->insns;
    c->branched = s->branched;
    c->interlockReg = s->ilReg;
    c->interlockCycles = s->ilCycles;
}

// garbage of the same shape (the CPSR's control bits kept: they are current)
static void ip_poison(const IpStale *s, IpStale *p)
{
    u32 i;
    memset(p, 0, sizeof(*p));
    for (i = 0; i < 16; i++) p->r[i] = s->r[i] ^ (0xA5C3F00Fu + i * 0x01010101u);
    p->cpsr = s->cpsr ^ 0xF0000000u;
    p->last = s->last ^ 0x5A5A5A5Au;
    p->insns = s->insns + 0x0123456789ull;
    p->branched = s->branched ^ 0x55;
    p->ilReg = s->ilReg ^ 0x33;
    p->ilCycles = s->ilCycles + 77;
}
#endif

const u32 *hds_jit_slice_end(HdsJitCtx *ctx)
{
#if HDS_JIT_ENABLED
    HdsJit *j = (HdsJit *)(void *)ctx;   // ctx is its first member
    j->running = 0;
    prof_out(j);
    j->stats.sliceFull++;
    return slice_next(j, j->cfg.sliceEnd(j->cfg.user, j->cpu));
#else
    (void)ctx;
    return 0;
#endif
}

s64 hds_jit_slice_end_ip(HdsJitCtx *ctx)
{
#if HDS_JIT_ENABLED
    HdsJit *j = (HdsJit *)(void *)ctx;
    HdsArm *cpu = j->cpu;
    u32 gen0 = j->gen, inv0 = j->invals, cpsr0 = cpu->cpsr, pc0 = cpu->r[15];
    int latch0 = cpu->codeCached, why;
    IpStale st, po;
    s64 t;
    // as hds_jit_slice_end (no profiling: INPLACE is off with HDS_JIT_OPT_PROF)
    j->running = 0;
    if (hds_jit_inplace_check)
    {
        ip_stale_get(cpu, &st);
        ip_poison(&st, &po);
        ip_stale_put(cpu, &po);
    }
    t = j->cfg.sliceEndSlow ? j->cfg.sliceEndSlow(j->cfg.user, cpu) : j->cfg.sliceEnd(j->cfg.user, cpu);
    ctx->ipTarget = t;
    why = -1;
    if (hds_jit_inplace_check)
    {
        IpStale now;
        ip_stale_get(cpu, &now);
        if (memcmp(&now, &po, sizeof(now))) why = HDS_JIT_IPD_BREACH;
        ip_stale_put(cpu, &st);
    }
    if (why < 0)
    {
        if (cpu->cpsr != cpsr0 || cpu->r[15] != pc0 || cpu->codeCached != latch0 || ctx->exitBias)
            why = HDS_JIT_IPD_BREACH;
        else if (t <= 0)
            why = HDS_JIT_IPD_HOOK;
        else if (j->gen != gen0 || j->invals != inv0)
            why = HDS_JIT_IPD_CODE;   // the block suspended here may be stale or gone
        else if (cpu->cycles >= t || cpu->halted || (cpu->irqLine && !(cpu->cpsr & HDS_PSR_I)))
            why = HDS_JIT_IPD_IRQ;
    }
    if (why >= 0)
    {
        j->stats.ipDeclined[why]++;
        return 0;
    }
    // the next run goes on here: what slice_next counts, the entry being this boundary's
    j->stats.runs++;
    j->stats.turns++;
    j->stats.entries++;
    j->stats.chained++;
    j->stats.inPlaceGen++;
    ctx->target = t;
    j->running = 1;
    return t;
#else
    (void)ctx;
    return 0;
#endif
}

const u32 *hds_jit_slice_resume(HdsJitCtx *ctx)
{
#if HDS_JIT_ENABLED
    HdsJit *j = (HdsJit *)(void *)ctx;
    j->running = 0;
    return slice_next(j, ctx->ipTarget);
#else
    (void)ctx;
    return 0;
#endif
}

// ---------------------------------------------------------------------------
// Helpers called by generated code

// After a bus callback or an interpreted instruction: stop at the next
// instruction boundary when the CPU halted or an IRQ is now pending, and take
// a lowered run target (an event scheduled meanwhile) into account
// (generated code recomputes cycles - target from ctx.target after the call).
static HDS_INLINE void check_exit(HdsArm *cpu)
{
    HdsJit *j = (HdsJit *)cpu->jit;
    // stored only when it changed (rarely): the thunk reads ctx.target right after the return, and a fresh store
    // there is a load-hit-store on Xenon
    if (j->ctx.target != cpu->runTarget) j->ctx.target = cpu->runTarget;
    if (cpu->halted || (cpu->irqLine && !(cpu->cpsr & HDS_PSR_I))) j->ctx.exitBias = JIT_BIAS;
}

u32 hds_jit_rd32(HdsArm *cpu, u32 addr, u32 seq)
{
    u32 v = cpu->bus.read32(cpu, addr, (int)seq);
    check_exit(cpu);
    return v;
}

u32 hds_jit_rd32_rot(HdsArm *cpu, u32 addr, u32 seq)
{
    u32 v = hds_ror(cpu->bus.read32(cpu, addr, (int)seq), (addr & 3) * 8);
    check_exit(cpu);
    return v;
}

u32 hds_jit_rd16(HdsArm *cpu, u32 addr, u32 seq)
{
    u32 v = cpu->bus.read16(cpu, addr, (int)seq);
    if (cpu->arch == 4 && (addr & 1)) v = hds_ror(v, 8);
    check_exit(cpu);
    return v;
}

u32 hds_jit_rds16(HdsArm *cpu, u32 addr, u32 seq)
{
    u32 v;
    if (cpu->arch == 4 && (addr & 1)) v = (u32)(s32)(s8)cpu->bus.read8(cpu, addr, (int)seq);
    else v = (u32)(s32)(s16)cpu->bus.read16(cpu, addr, (int)seq);
    check_exit(cpu);
    return v;
}

u32 hds_jit_rd8(HdsArm *cpu, u32 addr, u32 seq)
{
    u32 v = cpu->bus.read8(cpu, addr, (int)seq);
    check_exit(cpu);
    return v;
}

u32 hds_jit_rds8(HdsArm *cpu, u32 addr, u32 seq)
{
    u32 v = (u32)(s32)(s8)cpu->bus.read8(cpu, addr, (int)seq);
    check_exit(cpu);
    return v;
}

void hds_jit_wr32(HdsArm *cpu, u32 addr, u32 v, u32 seq)
{
    cpu->bus.write32(cpu, addr, v, (int)seq);
    check_exit(cpu);
}

// (the bus's charge9 for these registers, then what its write leads to)
void hds_jit_math_wr32(HdsArm *cpu, u32 addr, u32 v, u32 seq)
{
    HdsJit *j = (HdsJit *)cpu->jit;
    cpu->dataCycles += j->ctx.mathCost[seq ? 1 : 0];
    j->stats.mathWrites++;
    j->cfg.mathWrite(j->cfg.user, addr, v, 4);
    check_exit(cpu);
}

void hds_jit_math_wr16(HdsArm *cpu, u32 addr, u32 v, u32 seq)
{
    HdsJit *j = (HdsJit *)cpu->jit;
    cpu->dataCycles += j->ctx.mathCost[seq ? 3 : 2];
    j->stats.mathWrites++;
    j->cfg.mathWrite(j->cfg.user, addr, v & 0xFFFF, 2);
    check_exit(cpu);
}

void hds_jit_wr16(HdsArm *cpu, u32 addr, u32 v, u32 seq)
{
    cpu->bus.write16(cpu, addr, v & 0xFFFF, (int)seq);
    check_exit(cpu);
}

void hds_jit_wr8(HdsArm *cpu, u32 addr, u32 v, u32 seq)
{
    cpu->bus.write8(cpu, addr, v & 0xFF, (int)seq);
    check_exit(cpu);
}

// CMP's NZCV (CPSR bits 28-31) for a - b
static HDS_INLINE u32 cmp_flags(u32 a, u32 b)
{
    u32 r = a - b;
    return (r & 0x80000000u) | (r == 0 ? 0x40000000u : 0u) | (a >= b ? 0x20000000u : 0u) |
           ((((a ^ b) & (a ^ r)) >> 31) << 28);
}

// ARM9 fetch time c and the data time so far, overlapped (hds_arm.cpp arm9_add_cd)
static HDS_INLINE void send_add_cd(HdsArm *cpu, s32 c)
{
    s32 d = cpu->dataCycles, m = c < d ? c : d;
    cpu->dataCycles = 0;
    cpu->cycles += c + d - (m < 6 ? m : 6);
}

// HDS_JIT_OPT_SENDLOOP. The generator found, at L (ARM, all in this block):
//   L:      CMP   rS, rE
//   L + 4:  LDMccIA rS!, {rX}
//   L + 8:  STRcc rX, [rD]        <- this store (r15 = L + 16)
//   L + 12: Bcc   L
// This word goes through the bus as hds_jit_wr32 sends it; then each next
// turn runs here as the interpreter runs it (step9 / arm9_finish): the STR's
// end (fetch of L + 16 with its data time), the B (only a jump: the refill of
// L and L + 4), the CMP (fetch of L + 8; no interlock: the LDM's register
// was read by nobody), the LDM (fetch of L + 12 with the bus read's time; its
// interlock on rX is cleared by the STR, which does not read rX as an
// operand), then the STR's write, at the same point of the same STR again.
// A turn runs only when the run would not stop at any of its instruction
// boundaries (the last one, after the LDM, below the target: time only
// grows), with the CMP's flags those the block's CMP left (so the host
// flags stay right) and its condition true; the read is from memory without
// effects (not I/O), so a turn that would reach the target is undone. Stops
// at an exit (an IRQ taken, a halt; check_exit after every write).
void hds_jit_wr32_send(HdsArm *cpu, u32 addr, u32 v, u32 seq, u32 desc)
{
    HdsJit *j = (HdsJit *)cpu->jit;
    u32 s = desc & 15, x = (desc >> 4) & 15, e = (desc >> 8) & 15, cond = (desc >> 12) & 15;
    u32 l, flags, end;
    s32 cStr, cJmp, cCmp, cLdm;
    cpu->r[x] = v;   // (the generated code reloads rX after: also when no turn runs here)
    cpu->bus.write32(cpu, addr, v, (int)seq);
    check_exit(cpu);
    if (j->ctx.exitBias || (addr & 0xFFFFFE00u) != 0x04000400u) return;
    l = cpu->r[15] - 16;
    end = cpu->r[e];
    flags = cmp_flags(cpu->r[s] - 4, end);   // the block's CMP (before the LDM's writeback)
    if (!hds_arm_cond(flags, cond)) return;
    cStr = (s32)cpu->bus.codeCost(cpu, l + 16, 0);
    cJmp = (s32)(cpu->bus.codeCost(cpu, l, 1) + cpu->bus.codeCost(cpu, l + 4, 0));
    cCmp = (s32)cpu->bus.codeCost(cpu, l + 8, 0);
    cLdm = (s32)cpu->bus.codeCost(cpu, l + 12, 0);
    for (;;)
    {
        u32 src = cpu->r[s], w;
        s64 t0 = cpu->cycles;
        s32 d0 = cpu->dataCycles;
        if (cmp_flags(src, end) != flags || (src >> 24) == 0x04) break;
        send_add_cd(cpu, cStr);
        cpu->cycles += cJmp + cCmp;
        w = cpu->bus.read32(cpu, src, 0);
        send_add_cd(cpu, cLdm);
        if (cpu->cycles >= j->ctx.target)
        {
            cpu->cycles = t0;
            cpu->dataCycles = d0;
            break;
        }
        cpu->r[x] = w;
        cpu->r[s] = src + 4;
        cpu->instructions += 4;
        j->stats.sendTurns++;
        cpu->bus.write32(cpu, addr, w, (int)seq);
        check_exit(cpu);
        if (j->ctx.exitBias) break;
    }
}

// One instruction through the interpreter, as step_one runs it after the
// fetch and the interlock check (done by generated code, as is the condition).
static u32 fallback_done(HdsArm *cpu, u32 size)
{
    HdsJit *j = (HdsJit *)cpu->jit;
    j->stats.fallbacks++;
    if (!cpu->branched) cpu->r[15] += size;
    check_exit(cpu);
    return cpu->branched || j->ctx.exitBias ? 1u : 0u;
}

void (*hds_jit_fallback_hook)(const HdsArm *cpu, u32 op, int thumb);

u32 hds_jit_fallback_arm(HdsArm *cpu, u32 op)
{
    u32 cond = op >> 28;
    if (hds_jit_fallback_hook) hds_jit_fallback_hook(cpu, op, 0);
    cpu->lastFetchAddr = cpu->r[15] - 8;
    cpu->branched = 0;
    if (cpu->arch == 5) hds_arm9_exec_arm(cpu, op);   // with its fetch and data time
    else if (cond == 14 || cond == 15 || hds_arm_cond(cpu->cpsr, cond)) hds_arm_exec_arm(cpu, op);
    return fallback_done(cpu, 4);
}

u32 hds_jit_fallback_thumb(HdsArm *cpu, u32 op)
{
    if (hds_jit_fallback_hook) hds_jit_fallback_hook(cpu, op, 1);
    cpu->lastFetchAddr = cpu->r[15] - 4;
    cpu->branched = 0;
    if (cpu->arch == 5) hds_arm9_exec_thumb(cpu, op);
    else hds_arm_exec_thumb(cpu, op);
    return fallback_done(cpu, 2);
}

// ---------------------------------------------------------------------------
// Attach / detach

static void refill(HdsJit *j)
{
    u32 p;
    if (!j->rd) return;
    j->cfg.fillPages(j->cfg.user, j->cpu, j->rd, j->wr, 0, HDS_JIT_PAGES - 1);
    if (!j->dom) return;
    for (p = j->cfg.scanFirst; p <= j->cfg.scanLast && p < HDS_JIT_PAGES; p++)
        if (j->wr[p])
        {
            u32 phys = hds_jit_phys(j->dom, (const u8 *)(j->wr[p] & ~(HdsJitPage)3));
            if (phys != 0xFFFFFFFFu && j->dom->code16[phys >> 14]) j->wr[p] = 0;
        }
}

int hds_jit_attach(HdsArm *cpu, const HdsJitConfig *cfg)
{
#if HDS_JIT_ENABLED
    HdsJit *j;
    u32 words = cfg->codeBytes / 4, i;
    if (!s_codeBase || cpu->jit || words < 2 * BLOCK_ROOM_WORDS || s_codeUsed + words > s_codeWords) return -1;
    if (cpu->refTiming) return -1;   // reference timing: an interpreter diagnostic
    j = (HdsJit *)calloc(1, sizeof(HdsJit));
    if (!j) return -1;
    j->cpu = cpu;
    j->cfg = *cfg;
    j->dom = cfg->domain;
    j->arch = cfg->arch ? cfg->arch : cpu->arch;
    j->ctx.cpu = cpu;
    j->ctx.user = cfg->user;
    j->maxBlocks = 1u << 15;
    j->maxLinks = 1u << 17;
    j->maxEntries = 1u << 17;
    j->maxInsns = HDS_JIT_MAX_INSNS;
    j->blocks = (JitBlock *)hds_malloc(j->maxBlocks * sizeof(JitBlock));
    j->linkPool = (JitLink *)hds_malloc(j->maxLinks * sizeof(JitLink));
    j->entryPool = (JitEntry *)hds_malloc(j->maxEntries * sizeof(JitEntry));
    j->coldCap = 16u * 1024u;
    j->coldBuf = (u32 *)hds_malloc(j->coldCap * 4);
    j->hotBuf = (u32 *)hds_malloc(JIT_HOTBUF_WORDS * 4);
    j->jmp = (JitJump *)hds_malloc(JIT_JMP * sizeof(JitJump));
    if (cfg->fillPages)
    {
        j->rd = (HdsJitPage *)calloc(HDS_JIT_PAGES, sizeof(HdsJitPage));
        j->wr = (HdsJitPage *)calloc(HDS_JIT_PAGES, sizeof(HdsJitPage));
    }
    if (!j->blocks || !j->linkPool || !j->entryPool || !j->coldBuf || !j->hotBuf || !j->jmp || (cfg->fillPages && (!j->rd || !j->wr)) ||
        (j->dom && j->dom->njits >= DOM_MAX_JITS))
    {
        free(j->jmp);
        free(j->blocks);
        free(j->linkPool);
        free(j->entryPool);
        free(j->coldBuf);
        free(j->hotBuf);
        free(j->rd);
        free(j->wr);
        free(j);
        return -1;
    }
    for (i = 0; i < 16; i++)
    {
        int k;
        j->ctx.cost[i] = cfg->cost[i >> 2][i & 3];
        for (k = 1; k <= 6; k++) j->ctx.costOv[k - 1][i] = (u8)(j->ctx.cost[i] > k ? j->ctx.cost[i] - k : 0);
    }
    for (i = 0; i < 4; i++)
    {
        int k, n;
        for (k = 0; k <= 6; k++)
            for (n = 1; n <= 16; n++)
            {
                s32 d = (s32)j->ctx.cost[i * 4] + (n - 1) * (s32)j->ctx.cost[i * 4 + 1] - k;
                j->ctx.blkCost[k][i][n - 1] = (u16)(d > 0 ? d : 0);
            }
    }
    j->ctx.irqIme = j->ctx.irqIe = j->ctx.irqIf = 0;
    {
        int m;
        for (m = 0; m < 32; m++) j->ctx.modeBank[m] = (u8)hds_arm_mode_bank[m];
    }
    j->ctx.irqZero = 0;
    j->ctx.irqAckSlow = cfg->irqAckSlow ? cfg->irqAckSlow : &j->ctx.irqZero;
    jmp_clear(j);
    j->ctx.jmp = j->jmp;
    j->opts = HDS_JIT_OPTS_DEFAULT;
    j->chainOn = 1;
    update_slice_ok(j);
    j->ctx.rd = j->rd;
    j->ctx.wr = j->wr;
    j->mem = s_codeBase + s_codeUsed;
    j->memWords = words;
    s_codeUsed += words;
    if (hds_jit_gen_trampoline(j))
    {
        s_codeUsed -= words;
        free(j->jmp);
        free(j->blocks);
        free(j->linkPool);
        free(j->entryPool);
        free(j->coldBuf);
        free(j->hotBuf);
        free(j->rd);
        free(j->wr);
        free(j);
        return -1;
    }
    j->enterDesc[0] = (u64)(uintptr_t)j->enter;
    j->enterDesc[1] = ((const u64 *)(const void *)&hds_jit_available)[1];   // ELFv1: our TOC
    j->enterDesc[2] = 0;
    j->firstBlockWord = hds_jit_align_pos(j, j->pos);
    j->pos = j->firstBlockWord;
    hds_jit_arena_reset(j);
    j->stats.codeSize = words * 4;
    // every host allocation of this CPU's recompiler, made here once: the
    // block cache, links, entries, tables, cold buffer are fixed pools that
    // a full flush reuses (nothing is allocated while running)
    j->stats.hostBytes = (u64)sizeof(HdsJit) + (u64)j->maxBlocks * sizeof(JitBlock) +
                         (u64)j->maxLinks * sizeof(JitLink) + (u64)j->maxEntries * sizeof(JitEntry) +
                         (u64)j->coldCap * 4 + (u64)JIT_JMP * sizeof(JitJump) +
                         (j->rd ? 2ull * HDS_JIT_PAGES * sizeof(HdsJitPage) : 0);
    if (j->dom) j->dom->jits[j->dom->njits++] = j;
    cpu->jit = j;
    cpu->jitRun = jit_run;
    refill(j);
    return 0;
#else
    (void)cpu;
    (void)cfg;
    return -1;
#endif
}

void hds_jit_detach(HdsArm *cpu)
{
    HdsJit *j = (HdsJit *)cpu->jit;
    if (!j) return;
    if (j->dom)
    {
        int i, k = 0;
        hds_jit_domain_flush(j->dom);
        for (i = 0; i < j->dom->njits; i++)
            if (j->dom->jits[i] != j) j->dom->jits[k++] = j->dom->jits[i];
        j->dom->njits = k;
    }
    if (j->mem + j->memWords == s_codeBase + s_codeUsed) s_codeUsed -= j->memWords;   // the last one: give it back
    free(j->blocks);
    free(j->profParts);
    free(j->linkPool);
    free(j->entryPool);
    free(j->coldBuf);
    free(j->hotBuf);
    free(j->jmp);
    free(j->rd);
    free(j->wr);
    free(j);
    cpu->jit = 0;
    cpu->jitRun = 0;
}

void hds_jit_flush(HdsArm *cpu)
{
    HdsJit *j = (HdsJit *)cpu->jit;
    if (j) jit_flush(j);
}

void hds_jit_remap(HdsArm *cpu)
{
    HdsJit *j = (HdsJit *)cpu->jit;
    if (!j) return;
    jit_flush(j);
    refill(j);
}

void hds_jit_set_trace(HdsArm *cpu, HdsJitTrace *trace, int noLinks)
{
    HdsJit *j = (HdsJit *)cpu->jit;
    if (!j) return;
    j->trace = trace;
    update_slice_ok(j);
    if (noLinks != j->noLinks)
    {
        j->noLinks = noLinks;
        jit_flush(j);   // drops the existing links with the blocks
    }
}

void hds_jit_set_irq_regs(HdsArm *cpu, u32 *ime, u32 *ie, u32 *iflags, const u8 *cost)
{
#if HDS_JIT_ENABLED
    HdsJit *j = (HdsJit *)cpu->jit;
    if (!j) return;
    if (!ie || !iflags || !cost) ime = 0;
    j->ctx.irqIme = ime;
    j->ctx.irqIe = ie;
    j->ctx.irqIf = iflags;
    if (ime) memcpy(j->ctx.irqCost, cost, 4);
#else
    (void)cpu; (void)ime; (void)ie; (void)iflags; (void)cost;
#endif
}

void hds_jit_set_math_regs(HdsArm *cpu, const HdsJitMathRegs *m)
{
#if HDS_JIT_ENABLED
    HdsJit *j = (HdsJit *)cpu->jit;
    u32 i;
    if (!j) return;
    if (!m || !m->cnt[0] || !m->cnt[1] || !m->end[0] || !m->end[1] || !j->cfg.mathWrite)
    {
        memset(j->ctx.mathRd, 0, sizeof(j->ctx.mathRd));
        memset(j->ctx.mathCnt, 0, sizeof(j->ctx.mathCnt));
        memset(j->ctx.mathEnd, 0, sizeof(j->ctx.mathEnd));
        return;
    }
    // (a word without a host word reads 0: the gaps)
    for (i = 0; i < 16; i++) j->ctx.mathRd[i] = m->word[i] ? m->word[i] : &j->ctx.irqZero;
    for (i = 0; i < 2; i++)
    {
        j->ctx.mathCnt[i] = m->cnt[i];
        j->ctx.mathEnd[i] = m->end[i];
    }
    memcpy(j->ctx.mathCost, m->cost, 4);
#else
    (void)cpu;
    (void)m;
#endif
}

void hds_jit_set_io_cost(HdsArm *cpu, const u8 *cost)
{
#if HDS_JIT_ENABLED
    HdsJit *j = (HdsJit *)cpu->jit;
    if (!j) return;
    j->ctx.ioOn = cost && j->cfg.ioRead && j->cfg.ioWrite ? 1u : 0u;
    if (j->ctx.ioOn) memcpy(j->ctx.ioCost, cost, 4);
#else
    (void)cpu;
    (void)cost;
#endif
}

int hds_jit_set_options(HdsArm *cpu, u32 opts)
{
#if HDS_JIT_ENABLED
    HdsJit *j = (HdsJit *)cpu->jit;
    if (!j || j->running) return -1;
    opts &= HDS_JIT_OPT_CHAIN | HDS_JIT_OPT_JUMPCACHE | HDS_JIT_OPT_TRAMP2 | HDS_JIT_OPT_DIRECTCALL | HDS_JIT_OPT_JUMPEARLY |
            HDS_JIT_OPT_MFOCRF | HDS_JIT_OPT_SHAREDJUMP | HDS_JIT_OPT_MEMTHUNK | HDS_JIT_OPT_COSTOV | HDS_JIT_OPT_JMPHASH |
            HDS_JIT_OPT_PROF | HDS_JIT_OPT_MSRC | HDS_JIT_OPT_LITERAL | HDS_JIT_OPT_ISEL | HDS_JIT_OPT_BLOCK |
            HDS_JIT_OPT_ALIGNED | HDS_JIT_OPT_IRQREGS | HDS_JIT_OPT_SENDLOOP | HDS_JIT_OPT_ENTRY |
            HDS_JIT_OPT_STUBS | HDS_JIT_OPT_ARENA | HDS_JIT_OPT_INPLACE | HDS_JIT_OPT_INPLACEGEN | HDS_JIT_OPT_MATHREGS | HDS_JIT_OPT_IODIRECT |
            HDS_JIT_OPT_PSR;
    if (opts == j->opts) return 0;
    if ((opts & HDS_JIT_OPT_ALIGNED) && j->rd && !j->rdWide)
    {
        // the read table with room for the low address bits (the generator
        // falls back to the rotating loads when this allocation fails)
        HdsJitPage *rd = (HdsJitPage *)calloc(4u * HDS_JIT_PAGES, sizeof(HdsJitPage));
        if (rd)
        {
            memcpy(rd, j->rd, HDS_JIT_PAGES * sizeof(HdsJitPage));
            free(j->rd);
            j->rd = rd;
            j->ctx.rd = rd;
            j->rdWide = 1;
            j->stats.hostBytes += 3ull * HDS_JIT_PAGES * sizeof(HdsJitPage);
        }
    }
    // the trampoline and every block depend on them: the blocks go and the
    // trampoline is regenerated in place (a few hundred words at most, in a
    // code memory attach made at least 2 * BLOCK_ROOM_WORDS long)
    j->opts = opts;
    jit_flush(j);
    if (hds_jit_gen_trampoline(j)) return -1;   // (cannot overflow, see above)
    j->enterDesc[0] = (u64)(uintptr_t)j->enter;
    j->firstBlockWord = hds_jit_align_pos(j, j->pos);
    j->pos = j->firstBlockWord;
    hds_jit_arena_reset(j);
    update_slice_ok(j);
    return 0;
#else
    (void)cpu;
    (void)opts;
    return -1;
#endif
}

u32 hds_jit_get_options(HdsArm *cpu)
{
    HdsJit *j = (HdsJit *)cpu->jit;
    return j ? j->opts : 0;
}

void hds_jit_set_chain(HdsArm *cpu, int on)
{
    HdsJit *j = (HdsJit *)cpu->jit;
    if (!j) return;
    j->chainOn = on != 0;
    update_slice_ok(j);
}

void hds_jit_set_max_insns(HdsArm *cpu, u32 n)
{
    HdsJit *j = (HdsJit *)cpu->jit;
    if (!j) return;
    if (n < 1) n = 1;
    if (n > HDS_JIT_MAX_INSNS) n = HDS_JIT_MAX_INSNS;
    j->maxInsns = n;
    jit_flush(j);
}

void hds_jit_get_stats(HdsArm *cpu, HdsJitStats *out)
{
    HdsJit *j = (HdsJit *)cpu->jit;
    memset(out, 0, sizeof(*out));
    if (!j) return;
    *out = j->stats;
    out->codeUsed = ((j->opts & HDS_JIT_OPT_ARENA) ? j->regionEnd : j->pos) * 4;
    out->inPlace = j->ctx.inPlace;
    out->chained += j->ctx.inPlace;
    out->runs += j->ctx.inPlace;
}

u32 hds_jit_recent_blocks(HdsArm *cpu, u32 *pcs, u32 max)
{
    HdsJit *j = (HdsJit *)cpu->jit;
    u32 i, n = 0;
    if (!j) return 0;
    for (i = 0; i < JIT_RECENT && n < max && i < j->recentPos; i++)
        pcs[n++] = j->recent[(j->recentPos - 1 - i) & (JIT_RECENT - 1)];
    return n;
}

u32 hds_jit_prof_blocks(HdsArm *cpu, void (*fn)(void *user, const HdsJitBlockProf *p), void *user)
{
    HdsJit *j = (HdsJit *)cpu->jit;
    u32 i, n = 0;
    int k;
    if (!j || !(j->opts & HDS_JIT_OPT_PROF)) return 0;
    for (i = 0; i < j->nblocks; i++)
    {
        const JitBlock *b = &j->blocks[i];
        HdsJitBlockProf p;
        if (!b->valid) continue;
        memset(&p, 0, sizeof(p));
        p.key = b->key;
        p.latch = b->latch;
        p.guestInsns = b->ninsns;
        p.hotWords = b->hotWords;
        p.coldWords = b->words - b->hotWords;
        p.entries = b->prof[1];
        p.ticks = b->prof[0];
        p.midEntries = b->profMid[0];
        p.midInsns = b->profMid[1];
        if (j->profParts)
            for (k = 0; k < HDS_JIT_PART_COUNT; k++)
            {
                p.hot[k] = j->profParts[(size_t)i * 2 * HDS_JIT_PART_COUNT + k];
                p.cold[k] = j->profParts[(size_t)i * 2 * HDS_JIT_PART_COUNT + HDS_JIT_PART_COUNT + k];
            }
        fn(user, &p);
        n++;
    }
    return n;
}

void hds_jit_prof_clear(HdsArm *cpu)
{
    HdsJit *j = (HdsJit *)cpu->jit;
    u32 i;
    if (!j) return;
    for (i = 0; i < j->nblocks; i++) j->blocks[i].prof[0] = j->blocks[i].prof[1] = j->blocks[i].profMid[0] = j->blocks[i].profMid[1] = 0;
}

void hds_jit_prof_report(HdsArm *cpu, int top, const char *name)
{
    HdsJit *j = (HdsJit *)cpu->jit;
    u32 i, best[32], nbest = 0;
    u64 total = 0, insnTicks = 0;
    if (!j || !(j->opts & HDS_JIT_OPT_PROF)) return;
    if (top > 32) top = 32;
    for (i = 0; i < j->nblocks; i++)
    {
        const JitBlock *b = &j->blocks[i];
        u32 k;
        if (!b->valid || !b->prof[1]) continue;
        total += b->prof[0];
        insnTicks += (u64)b->prof[1] * b->ninsns;
        // insertion into the top list (by ticks, descending)
        for (k = nbest; k > 0 && j->blocks[best[k - 1]].prof[0] < b->prof[0]; k--)
            if (k < (u32)top) best[k] = best[k - 1];
        if (k < (u32)top)
        {
            best[k] = i;
            if (nbest < (u32)top) nbest++;
        }
    }
    HDS_INFO("[jitprof] %s: %llu ticks in blocks, %llu block instructions run (%.1f ticks per 100 instructions)", name,
             (unsigned long long)total, (unsigned long long)insnTicks, insnTicks ? total * 100.0 / (double)insnTicks : 0.0);
    {
        // footprint: the blocks run in the window by time, the hot code they span and how much of it covers
        // 50 / 90 / 99 % of the time (against L1I 32 KB, L2 1 MB on the Xbox 360)
        u64 *key = (u64 *)malloc(sizeof(u64) * (j->nblocks ? j->nblocks : 1));
        u32 n = 0, k, mark = 0;
        u64 cum = 0, words = 0, allWords = 0;
        static const u32 pct[3] = { 50, 90, 99 };
        u32 atB[3] = { 0, 0, 0 };
        u64 atW[3] = { 0, 0, 0 };
        if (key)
        {
            for (i = 0; i < j->nblocks; i++)
            {
                const JitBlock *b = &j->blocks[i];
                if (!b->valid || !b->prof[1]) continue;
                // ticks (high bits) and the block index (low 20 bits)
                key[n++] = ((u64)b->prof[0] << 20) | (i & 0xFFFFF);
                allWords += b->hotWords;
            }
            std::sort(key, key + n);
            for (k = n; k > 0 && mark < 3; k--)
            {
                const JitBlock *b = &j->blocks[key[k - 1] & 0xFFFFF];
                cum += b->prof[0];
                words += b->hotWords;
                while (mark < 3 && total && cum * 100 >= total * pct[mark])
                {
                    atB[mark] = n - k + 1;
                    atW[mark] = words;
                    mark++;
                }
            }
            free(key);
        }
        {
            // by entries in the window: the cost per guest instruction of rarely and often entered blocks
            static const u32 lim[4] = { 300, 3000, 30000, 0xFFFFFFFFu };
            u64 bt[4] = { 0, 0, 0, 0 }, bi[4] = { 0, 0, 0, 0 }, bw[4] = { 0, 0, 0, 0 };
            u32 bn[4] = { 0, 0, 0, 0 };
            for (i = 0; i < j->nblocks; i++)
            {
                const JitBlock *b = &j->blocks[i];
                int q = 0;
                if (!b->valid || !b->prof[1]) continue;
                while (q < 3 && b->prof[1] >= lim[q]) q++;
                bt[q] += b->prof[0];
                bi[q] += (u64)b->prof[1] * b->ninsns;
                bw[q] += b->hotWords;
                bn[q]++;
            }
            for (k = 0; k < 4; k++)
                HDS_INFO("[jitprof] %s entries %s: %u blocks (%llu KB hot), %.1f %% of the time, %llu instructions, %.1f ticks per 100",
                         name, k == 0 ? "< 300" : k == 1 ? "300-3k" : k == 2 ? "3k-30k" : ">= 30k", bn[k],
                         (unsigned long long)(bw[k] * 4 / 1024), total ? bt[k] * 100.0 / (double)total : 0.0,
                         (unsigned long long)bi[k], bi[k] ? bt[k] * 100.0 / (double)bi[k] : 0.0);
        }
        HDS_INFO("[jitprof] %s footprint: %u blocks run, %llu KB hot code; 50 %% of the time in %u blocks (%llu KB), 90 %% in %u (%llu KB), 99 %% in %u (%llu KB)",
                 name, n, (unsigned long long)(allWords * 4 / 1024), atB[0], (unsigned long long)(atW[0] * 4 / 1024), atB[1],
                 (unsigned long long)(atW[1] * 4 / 1024), atB[2], (unsigned long long)(atW[2] * 4 / 1024));
    }
    for (i = 0; i < nbest; i++)
    {
        const JitBlock *b = &j->blocks[best[i]];
        HDS_INFO("[jitprof] %s %2u: pc %08x%s %3u insns, %7u entries, %5.1f%%, %6.1f ticks/entry, %5.2f ticks/insn, %u+%u words",
                 name, i, b->key & ~1u, (b->key & 1) ? " T" : "  ", b->ninsns, b->prof[1],
                 total ? b->prof[0] * 100.0 / (double)total : 0.0, (double)b->prof[0] / b->prof[1],
                 (double)b->prof[0] / ((double)b->prof[1] * (b->ninsns ? b->ninsns : 1)), b->hotWords, b->words - b->hotWords);
    }
    for (i = 0; i < j->nblocks; i++) j->blocks[i].prof[0] = j->blocks[i].prof[1] = j->blocks[i].profMid[0] = j->blocks[i].profMid[1] = 0;
}
