// Recompiler tests: small programs and random instruction blocks run on two
// CPUs, one interpreted and one recompiled, with a flat bus (1 MB of RAM at
// 0x02000000, cycle costs that differ by width and sequentiality), compared
// after every run of a few cycles: registers, banks, flags, cycles,
// instruction counts, fetch / interlock state and RAM.
// Skipped (one passing check) where the recompiler cannot run (x86 hosts, no
// code memory).
#include "unit_tests.h"

#include <stdlib.h>
#include <string.h>

#include "../../core/arm/hds_arm.h"
#include "../../core/common/hds_endian.h"
#include "../../core/common/hds_log.h"
#include "../../core/jit/hds_jit.h"

#define TJ_RAM 0x100000u
#define TJ_BASE 0x02000000u

// s_tjMath (ARM9): a maths-unit-like register block at TJ_MATH (64 bytes):
// word i of `w` (results computed from the parameters at each start), two
// controls (words 0 and 12: bits 0-1 kept, bit 15 busy) and their busy ends;
// no event ever ends a busy period, only a control read once the time base
// (cycles rounded down to even) has reached the end, as hds_math_read does.
#define TJ_MATH 0x04000280u
struct TjMath
{
    u32 w[16];
    s64 end[2];
};
struct TjSys
{
    u8 *ram;
    HdsJitDomain *dom;
    TjMath math;
};
static u32 s_tjMath;

static int tj_in_math(const HdsArm *c, u32 a) { return s_tjMath && c->arch == 5 && a - TJ_MATH < 0x40; }

static u32 tj_math_read(HdsArm *c, u32 a, int size)
{
    TjMath *m = &((TjSys *)c->sys)->math;
    u32 off = a - TJ_MATH, v, k;
    if ((off & ~3u) == 0 || (off & ~3u) == 0x30)
    {
        s64 now = c->cycles & ~(s64)1;
        for (k = 0; k < 2; k++)
            if ((m->w[k * 12] & 0x8000) && now >= m->end[k]) m->w[k * 12] &= ~0x8000u;
    }
    v = m->w[off >> 2];
    if (size == 4) return v;
    if (size == 2) return (v >> ((off & 2) * 8)) & 0xFFFF;
    return (v >> ((off & 3) * 8)) & 0xFF;
}

// what a store gives (any size; the recompiler sends aligned words and halfwords here)
static void tj_math_store(TjSys *s, s64 cycles, u32 a, u32 v, int size)
{
    TjMath *m = &s->math;
    u32 off = a - TJ_MATH, i = off >> 2, sh = (off & 3) * 8, mask = size == 4 ? 0xFFFFFFFFu : size == 2 ? 0xFFFFu : 0xFFu, k;
    u32 keep = (i == 0 || i == 12) ? 3u : (i >= 8 && i <= 11) || i == 13 ? 0u : 0xFFFFFFFFu;   // results read-only
    m->w[i] = (m->w[i] & ~((mask << sh) & keep)) | ((v << sh) & (mask << sh) & keep);
    k = off >= 0x30 ? 1 : 0;
    if (k)
        m->w[13] = m->w[14] * 3u + (m->w[15] ^ m->w[12]);
    else
    {
        m->w[8] = m->w[4] ^ m->w[6] ^ (m->w[0] & 3);
        m->w[9] = m->w[5] + m->w[7];
        m->w[10] = m->w[4] - m->w[6];
        m->w[11] = m->w[5] ^ 0x5A5A5A5Au;
        if (!m->w[6]) m->w[0] |= 0x4000;
        else m->w[0] &= ~0x4000u;
    }
    m->w[k * 12] |= 0x8000;
    m->end[k] = (cycles & ~(s64)1) + (k ? 26 : (m->w[0] & 3) ? 68 : 36);
}

static TjSys *s_tjMathSys;   // the recompiled CPU's (HdsJitConfig.mathWrite has no CPU argument)
static HdsArm *s_tjMathCpu;
static void tj_math_write_cb(void *user, u32 a, u32 v, int size)
{
    (void)user;
    tj_math_store(s_tjMathSys, s_tjMathCpu->cycles, a, v, size);
}
u32 hds_test_math_program(u32 *code, u32 seed, u32 nops, u32 log, u32 wrap);   // test_jitmath.cpp

static u8 *tj_ptr(HdsArm *cpu, u32 a)
{
    TjSys *s = (TjSys *)cpu->sys;
    if ((a >> 24) != 0x02) return 0;
    return s->ram + (a & (TJ_RAM - 1));
}

// RAM timing class of a 16 KB page (0-3, the fast pages' class too)
static u32 tj_class(u32 a) { return ((a >> 14) + (a >> 19) + 2) & 3; }

// costs: 32-bit N 3 / S 2, 16/8-bit N 2 / S 1, plus the page's class; I/O-like
// region 0x04xxxxxx 5 (ARM9: into dataCycles, as the DS bus; its fetches cost
// tj_code_cost's)
static void tj_charge(HdsArm *cpu, u32 a, int size, int seq)
{
    s64 *t = cpu->arch == 5 ? 0 : &cpu->cycles;
    s32 n = (a >> 24) == 0x04 ? 5 : (size == 4 ? (seq ? 2 : 3) : (seq ? 1 : 2)) + (s32)tj_class(a);
    if (t) *t += n;
    else cpu->dataCycles += n;
}

static u32 tj_r32(HdsArm *c, u32 a, int s)
{
    u8 *p = tj_ptr(c, a & ~3u);
    tj_charge(c, a, 4, s);
    if (tj_in_math(c, a)) return tj_math_read(c, a, 4);
    return p ? hds_load_le32(p) : 0x1234u;
}
static u32 tj_r16(HdsArm *c, u32 a, int s)
{
    u8 *p = tj_ptr(c, a & ~1u);
    tj_charge(c, a, 2, s);
    if (tj_in_math(c, a)) return tj_math_read(c, a & ~1u, 2);
    return p ? hds_load_le16(p) : 0x56u;
}
static u32 tj_r8(HdsArm *c, u32 a, int s)
{
    u8 *p = tj_ptr(c, a);
    tj_charge(c, a, 1, s);
    if (tj_in_math(c, a)) return tj_math_read(c, a, 1);
    return p ? *p : 0x78u;
}
static void tj_w32(HdsArm *c, u32 a, u32 v, int s)
{
    u8 *p = tj_ptr(c, a & ~3u);
    tj_charge(c, a, 4, s);
    if (tj_in_math(c, a)) { tj_math_store((TjSys *)c->sys, c->cycles, a, v, 4); return; }
    if (p) { hds_store_le32(p, v); hds_jit_wrote(((TjSys *)c->sys)->dom, p); }
}
static void tj_w16(HdsArm *c, u32 a, u32 v, int s)
{
    u8 *p = tj_ptr(c, a & ~1u);
    tj_charge(c, a, 2, s);
    if (tj_in_math(c, a)) { tj_math_store((TjSys *)c->sys, c->cycles, a & ~1u, v & 0xFFFF, 2); return; }
    if (p) { hds_store_le16(p, (u16)v); hds_jit_wrote(((TjSys *)c->sys)->dom, p); }
}
static void tj_w8(HdsArm *c, u32 a, u32 v, int s)
{
    u8 *p = tj_ptr(c, a);
    tj_charge(c, a, 1, s);
    if (tj_in_math(c, a)) { tj_math_store((TjSys *)c->sys, c->cycles, a, v & 0xFF, 1); return; }
    if (p) { *p = (u8)v; hds_jit_wrote(((TjSys *)c->sys)->dom, p); }
}
static u32 tj_f32(HdsArm *c, u32 a, int s)
{
    u8 *p = tj_ptr(c, a & ~3u);
    if (c->arch != 5) { c->cycles += s ? 1 : 4; c->lastFetchAddr = a; }
    return p ? hds_load_le32(p) : 0;
}
static u32 tj_f16(HdsArm *c, u32 a, int s)
{
    u8 *p = tj_ptr(c, a & ~1u);
    if (c->arch != 5) { c->cycles += s ? 1 : 3; c->lastFetchAddr = a; }
    return p ? hds_load_le16(p) : 0;
}
// ARM9 fetch time: 4 after a jump, 3 at a 32-byte line start, else 1
static u32 tj_code_cost(HdsArm *c, u32 a, int branch) { (void)c; return branch ? 4u : (a & 0x1F) ? 1u : 3u; }
static void tj_cp15(HdsArm *c) { (void)c; }

static const u8 *tj_code_at(void *user, HdsArm *cpu, u32 addr, u32 *avail)
{
    u8 *p = tj_ptr(cpu, addr);
    (void)user;
    *avail = p ? 0x4000 - (addr & 0x3FFF) : 0;
    return p;
}

static void tj_fill(void *user, HdsArm *cpu, HdsJitPage *rd, HdsJitPage *wr, u32 first, u32 last)
{
    u32 pg;
    (void)user;
    for (pg = first; pg <= last; pg++)
    {
        u8 *p = tj_ptr(cpu, pg << 14);
        rd[pg] = p ? (HdsJitPage)(uintptr_t)p | tj_class(pg << 14) : 0;
        wr[pg] = rd[pg];
    }
}

static void tj_setup(HdsArm *cpu, TjSys *sys, int arch)
{
    memset(cpu, 0, sizeof(*cpu));
    cpu->bus.read32 = tj_r32;
    cpu->bus.read16 = tj_r16;
    cpu->bus.read8 = tj_r8;
    cpu->bus.write32 = tj_w32;
    cpu->bus.write16 = tj_w16;
    cpu->bus.write8 = tj_w8;
    cpu->bus.fetch32 = tj_f32;
    cpu->bus.fetch16 = tj_f16;
    cpu->bus.codeCost = tj_code_cost;
    cpu->bus.cp15Changed = tj_cp15;
    cpu->sys = sys;
    hds_arm_reset(cpu, arch, arch == 5 ? 0 : 1);
}

static u32 s_tjOpts;   // HDS_JIT_OPT_* for the recompiled CPU (0: HDS_JIT_OPTS_DEFAULT)

// Sliced runs (s_tjSlice cycles, 0: off): each tj_run step is cut into
// slices; the interpreted CPU runs them one by one, the recompiled one gets
// the slice end hooks (HdsJitConfig.sliceEnd, sliceEndFast) and goes on from
// one slice to the next inside its run. At each slice end but the last,
// tj_slice_effect: an IRQ line raised or dropped (masked: CPSR I stays set),
// the fast hook declining some slice ends and those with an effect.
static u32 s_tjSlice;
struct TjSlicer
{
    HdsArm *cpu;
    s64 end;   // the tj_run step's target
    u32 k;     // slice ends so far
    u64 seen;  // a hash of the cycles at each slice end (what a hook reads must be the interpreter's)
};
static TjSlicer s_tjSlicer;

// s_tjWork: the general hook does what a system's would at slice ends (an
// "other CPU" step, events), the same on the interpreted CPU between its
// slices: data memory written, the code written (s_tjPatch: that word, in
// turn s_tjPatchOps[0] / [1]; else word k % s_tjCodeWords rewritten with its
// own value: blocks invalidated, same code), the CPU's cycles moved (a DMA
// stall), the IRQ line raised at slice end s_tjIrqAt (CPSR I clear in these
// runs), slice lengths that vary, and the hook declining some slice ends (0:
// as outside a frame). HDS_JIT_OPT_INPLACEGEN runs all of it in place.
static u32 s_tjWork;
static s32 s_tjPatch = -1;
static u32 s_tjPatchOps[2];
static u32 s_tjIrqAt;
static u32 s_tjCodeWords, s_tjThumb;   // (set by tj_run)
static u64 s_tjGen[2 + HDS_JIT_IPD_COUNT];   // general slice ends in place, through hds_jit_slice_end, declined by reason

static int tj_effect_any(u32 k)
{
    if (!s_tjWork) return k % 5 == 2 || k % 7 == 3;
    return k % 4 == 1 || k % 6 == 4 || k % 9 == 5 || (s_tjIrqAt && k == s_tjIrqAt);
}

static int tj_hook_declines(u32 k) { return s_tjWork && k % 11 == 7; }

// the target after slice end r (k: slice ends so far, this one counted)
static s64 tj_next(s64 r, s64 end, u32 k)
{
    s64 n = r + (s64)s_tjSlice + (s_tjWork ? (s64)(k % 3) * 5 : 0);
    return n < end ? n : end;
}

static void tj_slice_effect(HdsArm *cpu, u32 k)
{
    TjSys *s = (TjSys *)cpu->sys;
    if (!s_tjWork)
    {
        if (k % 5 == 2) cpu->irqLine = 1;
        if (k % 7 == 3) cpu->irqLine = 0;
        return;
    }
    if (k % 4 == 1)
    {
        u8 *p = s->ram + 0x80000 + ((k * 52) & 0xFFC);
        hds_store_le32(p, k * 0x9E3779B1u);
        hds_jit_wrote(s->dom, p);
    }
    if (k % 6 == 4) cpu->cycles += 1 + k % 5;
    if (k % 9 == 5 && s_tjCodeWords)
    {
        u32 sz = s_tjThumb ? 2u : 4u, idx = s_tjPatch >= 0 ? (u32)s_tjPatch : k % s_tjCodeWords;
        u8 *p = s->ram + idx * sz;
        u32 v = s_tjPatch >= 0 ? s_tjPatchOps[(k / 9) & 1] : (sz == 2 ? hds_load_le16(p) : hds_load_le32(p));
        if (sz == 2) hds_store_le16(p, (u16)v);
        else hds_store_le32(p, v);
        hds_jit_wrote(s->dom, p);
    }
    if (s_tjIrqAt && k == s_tjIrqAt) cpu->irqLine = 1;
}

static s64 tj_slice_end(void *user, HdsArm *cpu)
{
    TjSlicer *t = (TjSlicer *)user;
    s64 r = cpu->runTarget, n;
    if (r >= t->end || tj_hook_declines(t->k)) return 0;
    t->seen = t->seen * 31 + (u64)cpu->cycles;
    tj_slice_effect(cpu, t->k++);
    n = tj_next(r, t->end, t->k);
    cpu->runTarget = n;
    return n;
}

static s64 tj_slice_end_fast(void *user)
{
    TjSlicer *t = (TjSlicer *)user;
    s64 r = t->cpu->runTarget, n = tj_next(r, t->end, t->k + 1);
    if (r >= t->end || t->k % 3 == 1 || tj_effect_any(t->k) || tj_hook_declines(t->k) || t->cpu->cycles >= n) return 0;
    t->seen = t->seen * 31 + (u64)t->cpu->cycles;
    t->k++;
    t->cpu->runTarget = n;
    return n;
}

static int tj_attach(HdsArm *cpu, TjSys *sys, int fast)
{
    HdsJitConfig cfg;
    int i, k;
    static const u8 cost[4] = { 3, 2, 2, 1 };
    sys->dom = hds_jit_domain_create();
    hds_jit_domain_add_memory(sys->dom, sys->ram, TJ_RAM);
    memset(&cfg, 0, sizeof(cfg));
    cfg.domain = sys->dom;
    cfg.codeBytes = 1u << 20;
    cfg.codeAt = tj_code_at;
    cfg.fillPages = fast ? tj_fill : 0;
    for (i = 0; i < 4; i++)
        for (k = 0; k < 4; k++) cfg.cost[i][k] = (u8)(cost[k] + i);
    cfg.scanFirst = TJ_BASE >> 14;
    cfg.scanLast = (TJ_BASE >> 14) + 0x3FF;
    if (s_tjSlice)
    {
        s_tjSlicer.cpu = cpu;
        cfg.user = &s_tjSlicer;
        cfg.sliceEnd = tj_slice_end;
        cfg.sliceEndFast = tj_slice_end_fast;
    }
    if (s_tjMath)
    {
        cfg.mathRegsAddr = TJ_MATH;
        cfg.mathWrite = tj_math_write_cb;
    }
    if (hds_jit_attach(cpu, &cfg)) return -1;
    if (s_tjMath && cpu->arch == 5)
    {
        HdsJitMathRegs m;
        memset(&m, 0, sizeof(m));
        for (i = 0; i < 16; i++) m.word[i] = (i == 0 || i == 12) ? 0 : &sys->math.w[i];
        m.cnt[0] = &sys->math.w[0];
        m.cnt[1] = &sys->math.w[12];
        m.end[0] = &sys->math.end[0];
        m.end[1] = &sys->math.end[1];
        memset(m.cost, 5, 4);   // tj_charge's I/O-like region
        s_tjMathSys = sys;
        s_tjMathCpu = cpu;
        hds_jit_set_math_regs(cpu, &m);
    }
    if (s_tjOpts) hds_jit_set_options(cpu, s_tjOpts);
    return 0;
}

static int tj_same(const HdsArm *a, const HdsArm *b)
{
    return !memcmp(a->r, b->r, sizeof(a->r)) && a->cpsr == b->cpsr && a->spsr == b->spsr && a->cycles == b->cycles &&
           a->instructions == b->instructions && a->lastFetchAddr == b->lastFetchAddr && a->branched == b->branched && a->codeCached == b->codeCached &&
           a->interlockCycles == b->interlockCycles && (!a->interlockCycles || a->interlockReg == b->interlockReg) &&
           !memcmp(a->bankR13, b->bankR13, sizeof(a->bankR13)) && !memcmp(a->bankR14, b->bankR14, sizeof(a->bankR14)) &&
           !memcmp(a->bankSpsr, b->bankSpsr, sizeof(a->bankSpsr)) && !memcmp(a->bankFiq, b->bankFiq, sizeof(a->bankFiq)) &&
           !memcmp(a->bankUsr8, b->bankUsr8, sizeof(a->bankUsr8));
}

// Runs `code` (words for ARM, halfwords for Thumb, at TJ_BASE) on both CPUs
// for `total` cycles in runs of 1-17 cycles. Returns 1 when they agree.
static HdsJitStats s_tjStats;   // the recompiled CPU's statistics of the last tj_run
static u32 s_tjStep;            // tj_run's run length in cycles (0: 1-17 in turn)
static u64 s_tjBody[2];         // body links, body entries of the recompiled CPUs so far (HDS_JIT_OPT_ENTRY)
static u64 s_tjChain[2];        // slice ends chained (hooks), of them in place (HDS_JIT_OPT_INPLACE)

// HDS_JIT_OPT_PROF (diagnostic): blocks reported, their entries, and blocks
// whose parts do not add up to their words (hds_jit_prof_blocks)
static u64 s_tjProf[3];

static void tj_prof_block(void *user, const HdsJitBlockProf *p)
{
    u32 k, h = 0, c = 0;
    (void)user;
    for (k = 0; k < HDS_JIT_PART_COUNT; k++)
    {
        h += p->hot[k];
        c += p->cold[k];
    }
    s_tjProf[0]++;
    s_tjProf[1] += p->entries;
    if (h != p->hotWords || c != p->coldWords || !p->hot[HDS_JIT_PART_PROF] || !p->hot[HDS_JIT_PART_CHECK]) s_tjProf[2]++;
}

static int tj_run(HdsTestContext *ctx, int arch, int thumb, const u32 *code, u32 n, const u32 *regs, u32 cpsrFlags,
                  s64 total, int fast)
{
    TjSys si, sj;
    HdsArm ci, cj;
    u32 i;
    s64 t = 0;
    int ok = 1, k = 0;
    si.ram = (u8 *)calloc(1, TJ_RAM);
    sj.ram = (u8 *)calloc(1, TJ_RAM);
    si.dom = 0;
    memset(&si.math, 0, sizeof(si.math));
    memset(&sj.math, 0, sizeof(sj.math));
    for (i = 0; i < n; i++)
    {
        if (thumb) hds_store_le16(si.ram + i * 2, (u16)code[i]);
        else hds_store_le32(si.ram + i * 4, code[i]);
    }
    for (i = 0; i < 0x1000; i++) si.ram[0x80000 + i] = (u8)(i * 37 + 11);   // data
    memcpy(sj.ram, si.ram, TJ_RAM);
    tj_setup(&ci, &si, arch);
    tj_setup(&cj, &sj, arch);
    if (tj_attach(&cj, &sj, fast))
    {
        HDS_CHECK(ctx, 0);
        return 0;
    }
    for (i = 0; i < 15; i++) ci.r[i] = cj.r[i] = regs ? regs[i] : 0;
    ci.cpsr = cj.cpsr = (ci.cpsr & 0x0FFFFFFFu) | cpsrFlags | (thumb ? HDS_PSR_T : 0);
    if (s_tjWork) ci.cpsr = cj.cpsr = ci.cpsr & ~HDS_PSR_I;   // (s_tjIrqAt: an IRQ taken)
    s_tjCodeWords = n;
    s_tjThumb = (u32)thumb;
    hds_arm_jump(&ci, TJ_BASE | (thumb ? 1u : 0u), 0);
    hds_arm_jump(&cj, TJ_BASE | (thumb ? 1u : 0u), 0);
    ci.cycles = cj.cycles = 0;
    s_tjSlicer.k = 0;
    s_tjSlicer.seen = 0;
    {
        u32 ki = 0;
        u64 seenI = 0;
        while (t < total && ok)
        {
            s64 t0 = t, r;
            t += s_tjStep ? (s64)s_tjStep : 1 + (k++ % 17);
            if (!s_tjSlice)
            {
                hds_arm_run(&ci, t);
                hds_arm_run(&cj, t);
            }
            else
            {
                // the same slices on both: the interpreter one by one, the recompiler through its hooks
                for (r = tj_next(t0, t, ki);; r = tj_next(r, t, ki))
                {
                    hds_arm_run(&ci, r);
                    if (r >= t) break;
                    seenI = seenI * 31 + (u64)ci.cycles;
                    tj_slice_effect(&ci, ki++);
                }
                s_tjSlicer.end = t;
                for (r = tj_next(t0, t, s_tjSlicer.k);; r = tj_next(r, t, s_tjSlicer.k))
                {
                    hds_arm_run(&cj, r);
                    r = cj.runTarget;   // (the hooks may have gone on)
                    if (r >= t) break;
                    s_tjSlicer.seen = s_tjSlicer.seen * 31 + (u64)cj.cycles;
                    tj_slice_effect(&cj, s_tjSlicer.k++);
                }
            }
            ok = tj_same(&ci, &cj) && !memcmp(si.ram, sj.ram, TJ_RAM) && ci.irqLine == cj.irqLine && seenI == s_tjSlicer.seen &&
                 !memcmp(&si.math, &sj.math, sizeof(si.math));
        }
    }
    if (!ok)
    {
        HDS_WARN("jit differs (arch %d %s, run up to %lld): pc %08X/%08X cpsr %08X/%08X cycles %lld/%lld insns %llu/%llu",
                      arch, thumb ? "thumb" : "arm", (long long)t, ci.r[15], cj.r[15], ci.cpsr, cj.cpsr, (long long)ci.cycles,
                      (long long)cj.cycles, (unsigned long long)ci.instructions, (unsigned long long)cj.instructions);
        for (i = 0; i < 16; i++)
            if (ci.r[i] != cj.r[i]) HDS_WARN("  r%u %08X / %08X", i, ci.r[i], cj.r[i]);
        HDS_WARN("  last %08X/%08X il %d:%d/%d:%d br %d/%d", ci.lastFetchAddr, cj.lastFetchAddr, ci.interlockReg,
                      ci.interlockCycles, cj.interlockReg, cj.interlockCycles, ci.branched, cj.branched);
    }
    HDS_CHECK(ctx, ok);
    hds_jit_get_stats(&cj, &s_tjStats);
    s_tjBody[0] += s_tjStats.bodyLinks;
    s_tjBody[1] += s_tjStats.bodyEntries;
    s_tjChain[0] += s_tjStats.chained;
    s_tjChain[1] += s_tjStats.inPlace;
    s_tjGen[0] += s_tjStats.inPlaceGen;
    s_tjGen[1] += s_tjStats.sliceFull;
    for (i = 0; i < HDS_JIT_IPD_COUNT; i++) s_tjGen[2 + i] += s_tjStats.ipDeclined[i];
    if (s_tjOpts & HDS_JIT_OPT_PROF) hds_jit_prof_blocks(&cj, tj_prof_block, 0);
    hds_jit_detach(&cj);
    hds_jit_domain_destroy(sj.dom);
    free(si.ram);
    free(sj.ram);
    return ok;
}

// A countdown loop with loads, stores, flags and a self-branch at the end.
static const u32 s_armLoop[] = {
    0xE3A0000A,   // mov r0, #10
    0xE59F1020,   // ldr r1, [pc, #32] (= 0x02080000)
    0xE3A02000,   // mov r2, #0
    0xE4913004,   // loop: ldr r3, [r1], #4
    0xE0822003,   // add r2, r2, r3
    0xE5812100,   // str r2, [r1, #256]
    0xE2500001,   // subs r0, r0, #1
    0x1AFFFFFA,   // bne loop
    0xE1B04102,   // movs r4, r2, lsl #2
    0xE0D45002,   // sbcs r5, r4, r2
    0xEAFFFFFE,   // b .
    0x02080000,
};

static const u32 s_thumbLoop[] = {
    0x200A,   // movs r0, #10
    0x4906,   // ldr r1, [pc, #24]
    0x2200,   // movs r2, #0
    0x680B,   // loop: ldr r3, [r1]
    0x18D2,   // adds r2, r2, r3
    0x3104,   // adds r1, #4
    0x604A,   // str r2, [r1, #4]
    0x3801,   // subs r0, #1
    0xD1F9,   // bne loop
    0x0094,   // lsls r4, r2, #2
    0x4194,   // sbcs r4, r2
    0xE7FE,   // b .
    0x0000,
    0x0000,
    0x0000,   // (pad to the literal)
    0x0000,
};

static u32 tj_rand(u32 *s)
{
    *s ^= *s << 13;
    *s ^= *s >> 17;
    *s ^= *s << 5;
    return *s;
}

// Random ARM data processing / multiply / load / store instructions (no r15
// as destination, memory through r11 = 0x02080800 with small offsets).
static u32 tj_rand_arm(u32 *s, int arch)
{
    u32 r = tj_rand(s), cond = (r & 7) ? 14u : (r >> 4) % 14;
    u32 rd = tj_rand(s) % 11, rn = tj_rand(s) % 13, rm = tj_rand(s) % 13, rs = tj_rand(s) % 13;
    u32 kind = tj_rand(s) % 10, op;
    if (rn == 11) rn = 12;
    switch (kind)
    {
    case 0: case 1: case 2:   // data processing, immediate shift
        op = (cond << 28) | (((tj_rand(s) >> 3) & 15) << 21) | ((tj_rand(s) & 1) << 20) | (rn << 16) | (rd << 12) |
             ((tj_rand(s) & 31) << 7) | ((tj_rand(s) & 3) << 5) | rm;
        break;
    case 3:   // register shift
        op = (cond << 28) | (((tj_rand(s) >> 3) & 15) << 21) | ((tj_rand(s) & 1) << 20) | (rn << 16) | (rd << 12) |
             (rs << 8) | ((tj_rand(s) & 3) << 5) | 0x10 | rm;
        break;
    case 4:   // immediate
        op = (cond << 28) | (1u << 25) | (((tj_rand(s) >> 3) & 15) << 21) | ((tj_rand(s) & 1) << 20) | (rn << 16) | (rd << 12) |
             (tj_rand(s) & 0xFFF);
        break;
    case 5:   // multiplies
        if (tj_rand(s) & 1)
            op = (cond << 28) | ((tj_rand(s) & 3) << 20) | (rd << 16) | (rn << 12) | (rs << 8) | 0x90 | rm;
        else
        {
            u32 lo = (rd + 1) % 11;
            op = (cond << 28) | 0x00800090u | ((tj_rand(s) & 7) << 20) | (rd << 16) | (lo << 12) | (rs << 8) | rm;
        }
        break;
    case 6:   // LDR / STR / LDRB / STRB [r11, #+-imm] with or without writeback (none on r11 itself: kept)
        op = (cond << 28) | 0x05000000u | ((tj_rand(s) & 1) << 23) | ((tj_rand(s) & 1) << 22) | ((tj_rand(s) & 1) << 20) |
             (11u << 16) | (rd << 12) | (tj_rand(s) & 0x3F);
        break;
    case 7:   // halfword / signed
    {
        u32 sh = 1 + tj_rand(s) % 3, load = sh == 1 ? (tj_rand(s) & 1) : 1;
        op = (cond << 28) | 0x01C00090u | ((tj_rand(s) & 1) << 23) | (load << 20) | (11u << 16) | (rd << 12) |
             (sh << 5) | (tj_rand(s) & 0xF) | ((tj_rand(s) & 3) << 8);
        break;
    }
    case 8:   // LDM / STM r11 without writeback
        op = (cond << 28) | 0x08000000u | ((tj_rand(s) & 3) << 23) | ((tj_rand(s) & 1) << 20) | (11u << 16) |
             (tj_rand(s) & 0x17FF);
        if (!(op & 0xFFFF)) op |= 1;
        break;
    default:   // CLZ / MRS / conditional nothing
        op = arch == 5 ? ((cond << 28) | 0x016F0F10u | (rd << 12) | rm) : ((cond << 28) | 0x010F0000u | (rd << 12));
        break;
    }
    return op;
}

// A random ARM LDM / STM on sp (r13): every addressing mode, with or without
// writeback, r0-r12 / r14 (LDM never loads sp or pc here), STM sometimes with
// r15 or (without writeback) sp itself; sometimes conditional.
static u32 tj_rand_block_arm(u32 *s)
{
    u32 r = tj_rand(s), load = r & 1, mode = (r >> 1) & 3, wb = (r >> 3) & 1;
    u32 list = tj_rand(s) & ((r >> 12) & 1 ? 0x400Fu : 0x5FFFu);
    u32 cond = (r >> 8) & 7 ? 14u : (r >> 13) % 14;
    if (!load && !((r >> 4) & 3)) list |= 0x8000;
    if (!load && !wb && !((r >> 6) & 3)) list |= 0x2000;
    if (!list) list = 1u << ((r >> 16) & 7);
    return (cond << 28) | 0x08000000u | (mode << 23) | (wb << 21) | (load << 20) | (13u << 16) | list;
}

// A random Thumb PUSH / POP (POP: r0-r6) or STMIA / LDMIA r7! (r0-r6), or an
// sp adjustment.
static u32 tj_rand_block_thumb(u32 *s)
{
    u32 r = tj_rand(s), list = (tj_rand(s) & 0x7F) | 1u << ((r >> 8) % 7);
    switch (r & 7)
    {
    case 0: case 1: return 0xB400u | ((r >> 4) & 1) << 8 | list | ((r >> 5) & 1) << 7;   // PUSH {.., r7?, lr?}
    case 2: case 3: return 0xBC00u | list;                                               // POP
    case 4: return 0xC700u | list;                                                       // STMIA r7!
    case 5: return 0xCF00u | list;                                                       // LDMIA r7!
    case 6: return 0xB000u | ((r >> 4) & 1) << 7 | ((r >> 5) & 7);                       // ADD / SUB sp, #n
    default: return 0x1C00u | ((r >> 4) & 7) << 6 | ((r >> 7) & 7) << 3 | ((r >> 10) % 7); // ADDS rd, rn, #n
    }
}

// Block transfers around the 16 KB page edge `edge`: sp (and Thumb r7) a few
// words before or after it, sometimes unaligned, so that transfers end in the
// page, cross into the next one, or start in it (pages of different timing
// classes, tj_class); then a push {.., lr} / pop {.., pc} returning to "b .".
static void tj_block_runs(HdsTestContext *ctx, u32 *seed, u32 count)
{
    static const u32 edges[4] = { 0x02080000u, 0x02084000u, 0x0208C000u, 0x02004000u };   // the last: the code page below
    u32 b, i;
    for (b = 0; b < count; b++)
    {
        u32 code[32], regs[15], n = 2 + tj_rand(seed) % 14, r = tj_rand(seed), arch = (b & 1) ? 5 : 4, edge = edges[b % 4];
        int thumb = (b & 2) != 0;
        for (i = 0; i < 15; i++) regs[i] = 0x01010101u * (i + 1);
        regs[13] = edge + 4 * ((r % 25) - 12) + ((r >> 8) & 3 ? 0 : (r >> 10) & 3);
        regs[7] = edges[(b + 1) % 4] + 4 * (((r >> 12) % 25) - 12);
        if (thumb)
        {
            u32 l1 = tj_rand(seed) & 0xFF, l2 = ((l1 << 3) | (l1 >> 5)) & 0xFF;   // as many registers
            for (i = 0; i < n; i++) code[i] = tj_rand_block_thumb(seed);
            regs[14] = (TJ_BASE + 2 * (n + 2)) | 1u;   // the "b ."
            code[n] = 0xB500u | l1;                    // push {.., lr}
            code[n + 1] = 0xBD00u | l2;                // pop {.., pc}
            code[n + 2] = 0xE7FEu;
            code[n + 3] = 0;
            if (!tj_run(ctx, (int)arch, 1, code, n + 4, regs, (b & 12) << 26, 400, (b & 28) != 4)) break;
        }
        else
        {
            // the pop's list: as many registers as the push's (pc gets the lr pushed)
            u32 l1 = tj_rand(seed) & 0x1FFF, l2 = ((l1 << 5) | (l1 >> 8)) & 0x1FFF;
            for (i = 0; i < n; i++) code[i] = tj_rand_block_arm(seed);
            code[n] = 0xE28FE004u;   // add lr, pc, #4 (the "b .")
            if ((r >> 20) & 1)
            {
                code[n + 1] = 0xE92D4000u | l1;   // stmdb sp!, {.., lr}
                code[n + 2] = 0xE8BD8000u | l2;   // ldmia sp!, {.., pc}
            }
            else
            {
                code[n + 1] = 0xE82D4000u | l1;   // stmda sp!, {.., lr}
                code[n + 2] = 0xE9BD8000u | l2;   // ldmib sp!, {.., pc}
            }
            code[n + 3] = 0xEAFFFFFEu;
            if (!tj_run(ctx, (int)arch, 0, code, n + 4, regs, (b & 15) << 28, 400, (b & 28) != 4)) break;
        }
    }
}

// Word loads at any alignment (rotated reads, ARM9 latency 2 when unaligned),
// each sometimes followed by an instruction reading the loaded register: ARM
// LDR [r11, #+-n] (pre, post, writeback) and [r11, r12]; Thumb LDR [r1, #n],
// [r1, r2], [sp, #n]. Bases and offsets unaligned in most runs, sometimes
// just before a page edge (0x02084000).
static void tj_unaligned_runs(HdsTestContext *ctx, u32 *seed, u32 count)
{
    u32 b, i;
    for (b = 0; b < count; b++)
    {
        u32 code[40], regs[15], n = 0, m = 3 + tj_rand(seed) % 12, r = tj_rand(seed), arch = (b & 1) ? 5 : 4;
        int thumb = (b & 2) != 0;
        u32 base = ((r >> 4) & 1 ? 0x02083FF0u : 0x02080800u) + (r & 3);
        for (i = 0; i < 15; i++) regs[i] = i + 1;
        regs[11] = regs[1] = regs[13] = base;
        regs[12] = regs[2] = (r >> 8) & 7;
        for (i = 0; i < m; i++)
        {
            u32 q = tj_rand(seed), rd = q % 8 + (q % 8 >= 1 ? 2 : 0);   // r0, r3-r9 (ARM), r0-r7 below for Thumb
            if (thumb)
            {
                u32 td = (q >> 4) & 1 ? 0 : 3 + (q >> 5) % 5;
                switch ((q >> 8) % 3)
                {
                case 0: code[n++] = 0x6800u | ((q >> 10) & 7) << 6 | 1u << 3 | td; break;   // ldr td, [r1, #n * 4]
                case 1: code[n++] = 0x5800u | 2u << 6 | 1u << 3 | td; break;              // ldr td, [r1, r2]
                default: code[n++] = 0x9800u | td << 8 | ((q >> 10) & 7); break;          // ldr td, [sp, #n * 4]
                }
                if ((q >> 16) & 1) code[n++] = 0x1C40u | td << 3 | 7u;                    // adds r7, td, #1
            }
            else
            {
                u32 off = (q >> 10) & 15, up = (q >> 14) & 1, k = (q >> 8) & 3;
                if (k == 0) code[n++] = 0xE5100000u | up << 23 | 11u << 16 | rd << 12 | off;            // ldr rd, [r11, #+-n]
                else if (k == 1) code[n++] = 0xE4900000u | up << 23 | 11u << 16 | rd << 12 | (off & 3); // ldr rd, [r11], #+-n
                else if (k == 2) code[n++] = 0xE7900000u | 1u << 23 | 11u << 16 | rd << 12 | 12u;       // ldr rd, [r11, r12]
                else code[n++] = 0xE5300000u | up << 23 | 11u << 16 | rd << 12 | (off & 3);             // ldr rd, [r11, #+-n]!
                if ((q >> 16) & 1) code[n++] = 0xE2800001u | 10u << 12 | rd << 16;                    // add r10, rd, #1
            }
        }
        if (thumb)
        {
            code[n] = 0xE7FEu;
            code[n + 1] = 0;
            if (!tj_run(ctx, (int)arch, 1, code, n + 2, regs, 0, 300, (b & 12) != 4)) break;
        }
        else
        {
            code[n] = 0xEAFFFFFEu;
            if (!tj_run(ctx, (int)arch, 0, code, n + 1, regs, 0, 300, (b & 12) != 4)) break;
        }
    }
}

// Word copy loops to an I/O port (HDS_JIT_OPT_SENDLOOP's shape, MI_CpuSend32):
//   add rE, rS, rN; L: cmp rS, rE; ldm<cc>ia rS!, {rX}; str<cc> rX, [rD]; b<cc> L; b .
// with rD = 0x04000400 (a slow, I/O-like address), sources near 16 KB page
// edges (the timing class changes) and lengths of 0-80 words, stopped every
// 1-17 cycles, or every 23-211 (several turns in one run). Returns the turns
// run in the store's slow path.
static u64 tj_send_runs(HdsTestContext *ctx, u32 *seed, u32 count)
{
    u64 turns = 0;
    u32 b, i;
    for (b = 0; b < count; b++)
    {
        static const u32 conds[2] = { 0xB, 0x3 };   // LT, CC
        u32 code[8], regs[15], r = tj_rand(seed), cc = conds[b & 1];
        u32 rs = 3 + (r & 1), rx = 5 + ((r >> 1) & 1), re = 8 + ((r >> 2) & 1), rd = (r >> 3) & 1 ? 1 : 10, rn = 2;
        u32 src = ((r >> 4) & 1 ? 0x02083FC0u : 0x02087F00u) + ((r >> 5) & 7) * 4;
        for (i = 0; i < 15; i++) regs[i] = i + 1;
        regs[rs] = src;
        regs[rn] = ((r >> 8) % 81) * 4;
        regs[rd] = (r >> 16) & 1 ? 0x04000400u : 0x02090000u;   // also a fast page: no helper
        code[0] = 0xE0800000u | rs << 16 | re << 12 | rn;                                // add rE, rS, rN
        code[1] = 0xE1500000u | rs << 16 | re;                                           // cmp rS, rE
        code[2] = cc << 28 | 0x08B00000u | rs << 16 | 1u << rx;                          // ldm<cc>ia rS!, {rX}
        code[3] = cc << 28 | 0x05800000u | rd << 16 | rx << 12;                          // str<cc> rX, [rD]
        code[4] = cc << 28 | 0x0AFFFFFBu;                                                // b<cc> L
        code[5] = 0xEAFFFFFEu;                                                           // b .
        s_tjStep = (b & 8) ? 23 + (r >> 20) % 189 : 0;
        if (!tj_run(ctx, 5, 0, code, 6, regs, 0, 900, (b & 6) != 6)) { s_tjStep = 0; break; }
        turns += s_tjStats.sendTurns;
    }
    s_tjStep = 0;
    return turns;
}

// Random Thumb ALU / shift / add / load / store instructions (memory through
// r1 = 0x02080800, never written; r0, r2-r7 as destinations).
static u32 tj_rand_thumb(u32 *s)
{
    u32 r = tj_rand(s), rd = (r >> 4) % 7, rm = (r >> 8) % 7, imm = (r >> 12) & 31;
    if (rd == 1) rd = 0;
    if (rm == 1) rm = 7;
    switch (r & 7)
    {
    case 0: return 0x6800u | imm << 6 | 1u << 3 | rd;                   // ldr rd, [r1, #n * 4]
    case 1: return 0x6000u | imm << 6 | 1u << 3 | rd;                   // str rd, [r1, #n * 4]
    case 2: return 0x7800u | imm << 6 | 1u << 3 | rd;                   // ldrb rd, [r1, #n]
    case 3: return 0x1C00u | (imm & 7) << 6 | rm << 3 | rd;             // adds rd, rm, #n
    case 4: return (imm & 1 ? 0x0000u : 0x0800u) | imm << 6 | rm << 3 | rd;   // lsls / lsrs rd, rm, #n
    default: return 0x4000u | ((r >> 17) & 15) << 6 | rm << 3 | rd;     // ALU rd, rm (MUL, flags...)
    }
}

// HDS_JIT_OPT_ENTRY: straight runs longer than a block looping back, so that
// blocks fall through into each other (loads or conditional accesses just
// before the boundary), sometimes across the 16 KB page edge at 0x02004000
// (other fetch costs there); ARM and Thumb, both CPUs; runs stopped every
// 1-17 cycles (entries inside blocks) or every 150-1499 (links taken).
// Returns 0 on the first difference.
static int tj_chain_runs(HdsTestContext *ctx, u32 *seed, u32 count)
{
    static u32 code[8400];
    u32 b, i;
    for (b = 0; b < count; b++)
    {
        u32 r = tj_rand(seed), arch = (b & 1) ? 5 : 4, n = 50 + r % 120, regs[15], start;
        int thumb = (b & 4) != 0;
        memset(code, 0, sizeof(code));
        for (i = 0; i < 15; i++) regs[i] = i + 1;
        regs[1] = regs[11] = 0x02080800u;
        if (thumb)
        {
            u32 off;
            start = (b & 2) ? 8192 - (r >> 8) % 120 : 2;
            off = start * 2 - 4;
            code[0] = 0xF000u | ((off >> 12) & 0x7FF);   // bl start
            code[1] = 0xF800u | ((off >> 1) & 0x7FF);
            for (i = 0; i < n; i++) code[start + i] = tj_rand_thumb(seed);
            code[start + n] = 0xE000u | ((0u - (n + 2)) & 0x7FF);   // b start
        }
        else
        {
            start = (b & 2) ? 4096 - (r >> 8) % 120 : 1;
            code[0] = 0xEA000000u | ((start - 2) & 0xFFFFFF);          // b start
            for (i = 0; i < n; i++) code[start + i] = tj_rand_arm(seed, (int)arch);
            code[start + n] = 0xEA000000u | ((0u - (n + 2)) & 0xFFFFFF);   // b start
        }
        s_tjStep = (b & 8) ? 150 + (r >> 16) % 1350 : 0;
        if (!tj_run(ctx, (int)arch, thumb, code, start + n + 2, regs, (b & 0x30) << 24, (b & 8) ? 6000 : 1500, (b & 0x40) == 0))
        {
            s_tjStep = 0;
            return 0;
        }
    }
    s_tjStep = 0;
    return 1;
}

// HDS_JIT_OPT_ENTRY links to entries inside blocks and links undone:
// (a) a run entered at S5 of a random straight run S0... compiles a block
// from there, then the block from S0 falls through into the middle of it
// (the link's instruction count patched); (b) a loop whose block ends at the
// 16 KB page edge with a load, falling through to P at 0x02004000, which a
// store rewrites every 8 turns with an instruction that reads the loaded
// register (ARM9 interlock charged by the predecessor) or one that does not
// (the link is undone with P's block, then made again only for the opcode
// the predecessor was compiled for).
static int tj_link_runs(HdsTestContext *ctx, u32 *seed, u32 count)
{
    static u32 code[4200];
    u32 b, i;
    for (b = 0; b < count; b++)
    {
        u32 r = tj_rand(seed), arch = (b & 1) ? 5 : 4, regs[15], n;
        memset(code, 0, sizeof(code));
        for (i = 0; i < 15; i++) regs[i] = i + 1;
        regs[11] = 0x02080800u;
        if (b & 2)
        {
            u32 m = 100 + r % 40;
            code[0] = 0xEA000006u;                                   // b S5 (index 8)
            code[1] = 0xE28DD001u;                                   // add sp, sp, #1
            code[2] = 0xEAFFFFFFu;                                   // b S0 (index 3)
            for (i = 0; i < m; i++) code[3 + i] = tj_rand_arm(seed, (int)arch);
            code[3 + m] = 0xEA000000u | ((0u - (m + 4)) & 0xFFFFFF);   // b 1
            n = m + 4;
        }
        else
        {
            const u32 L = 4096 - 9;
            regs[0] = r & 0xFF;
            regs[5] = 0x02004000u;   // P
            regs[8] = 0xE0822006u;   // add r2, r2, r6 (reads the loaded r6)
            regs[9] = 0xE0822001u;   // add r2, r2, r1
            code[0] = 0xEA000000u | ((L - 2) & 0xFFFFFF);   // b L
            code[L + 0] = 0xE2800001u;   // L: add r0, r0, #1
            code[L + 1] = 0xE2007007u;   // and r7, r0, #7
            code[L + 2] = 0xE3570000u;   // cmp r7, #0
            code[L + 3] = 0x1A000002u;   // bne L + 7
            code[L + 4] = 0xE3100008u;   // tst r0, #8
            code[L + 5] = 0x15858000u;   // strne r8, [r5]
            code[L + 6] = 0x05859000u;   // streq r9, [r5]
            code[L + 7] = (r >> 8) & 1 ? 0x13A0A000u : 0xE3A0A000u;   // mov(ne) r10, #0 (ARM7: a conditional instruction)
            code[L + 8] = (r >> 9) & 1 ? 0xE59B6000u : 0xE5DB6001u;   // ldr r6, [r11] / ldrb r6, [r11, #1] (page end)
            code[L + 9] = regs[(r >> 10) & 1 ? 8 : 9];                  // P
            code[L + 10] = 0xEAFFFFF4u;  // b L
            n = L + 11;
        }
        s_tjStep = (b & 4) ? 100 + (r >> 16) % 900 : 0;
        if (!tj_run(ctx, (int)arch, 0, code, n, regs, 0, (b & 4) ? 8000 : 2000, (b & 8) == 0))
        {
            s_tjStep = 0;
            return 0;
        }
    }
    s_tjStep = 0;
    return 1;
}

// Interpreter fallbacks among random instructions in runs longer than a
// block, looping back (HDS_JIT_OPT_STUBS: through the shared thunk; some at
// a block's end, before a fall-through): MSR CPSR_c to IRQ mode and back
// (sometimes conditional; with MSRC the compiled MSR's mode-change path),
// ARM9 also LDRD / STRD and SMLABB. Runs stopped every 1-17 cycles or every
// 150-1499. Returns 0 on the first difference.
static int tj_fallback_runs(HdsTestContext *ctx, u32 *seed, u32 count)
{
    static u32 code[256];
    u32 b, i;
    for (b = 0; b < count; b++)
    {
        u32 r = tj_rand(seed), arch = (b & 1) ? 5 : 4, n = 40 + r % 150, regs[15];
        for (i = 0; i < 15; i++) regs[i] = i + 1;
        regs[11] = 0x02080800u;
        for (i = 0; i < n; i++)
        {
            u32 q = tj_rand(seed), cond = (q >> 8) & 3 ? 0xE0000000u : 0x10000000u;
            switch (q % 12)
            {
            case 0: code[i] = cond | 0x0321F0D2u; break;   // msr cpsr_c, #0xD2 (IRQ mode)
            case 1: code[i] = cond | 0x0321F0D3u; break;   // msr cpsr_c, #0xD3 (supervisor)
            case 2:
                if (arch == 5)
                {
                    static const u32 dsp[3] = { 0xE1CB00D8u, 0xE1CB21F0u, 0xE1003281u };   // ldrd r0, [r11, #8]; strd r2, [r11, #16]; smlabb r0, r1, r2, r3
                    code[i] = dsp[(q >> 4) % 3];
                    break;
                }
                code[i] = tj_rand_arm(seed, (int)arch);
                break;
            default: code[i] = tj_rand_arm(seed, (int)arch); break;
            }
        }
        code[n] = 0xEA000000u | ((0u - (n + 2)) & 0xFFFFFF);   // b TJ_BASE
        s_tjStep = (b & 2) ? 150 + (r >> 16) % 1350 : 0;
        if (!tj_run(ctx, (int)arch, 0, code, n + 1, regs, (b & 0x30) << 24, (b & 2) ? 5000 : 1200, (b & 4) == 0))
        {
            s_tjStep = 0;
            return 0;
        }
    }
    s_tjStep = 0;
    return 1;
}

// Many short blocks (3 instructions and a branch to the next chunk,
// sometimes conditional): `chunks` of them, then "b ." or (loop) back to the
// first, run for `total` cycles in runs of `step`. 6000 make more generated
// code than the 1 MB of code memory: HDS_JIT_OPT_ARENA fills regions, moves
// to the next, and starts again when none is left; 400 fit, in a few
// regions, and a loop runs the first regions' blocks again (their cold parts
// at slice ends) after the later regions were filled. Returns the flushes of
// the run (0 on a difference; set_options counts one).
static u32 tj_many_blocks(HdsTestContext *ctx, u32 *seed, int arch, u32 chunks, int loop, u32 step, s64 total)
{
    static u32 code[24004];
    u32 i, k, regs[15];
    for (i = 0; i < 15; i++) regs[i] = i + 1;
    regs[11] = 0x02080800u;
    for (k = 0; k < chunks; k++)
    {
        u32 r = tj_rand(seed), at = k * 4, to = at + 4;
        for (i = 0; i < 3; i++)
        {
            static const u32 ops[6] = {
                0xE2800001u,   // add r0, r0, #1
                0xE59B1004u,   // ldr r1, [r11, #4]
                0xE0822001u,   // add r2, r2, r1
                0xE58B2010u,   // str r2, [r11, #16]
                0xE2533001u,   // subs r3, r3, #1
                0xE1A04182u,   // mov r4, r2, lsl #3
            };
            code[at + i] = ops[tj_rand(seed) % 6];
        }
        // b<cond> to the next chunk (a branch link), or not taken: a fall-through to it
        code[at + 3] = ((r >> 8) & 3 ? 0xE0000000u : ((r >> 10) % 14) << 28) | 0x0A000000u | ((to - (at + 3) - 2) & 0xFFFFFF);
    }
    code[chunks * 4] = loop ? 0xEA000000u | ((0u - (chunks * 4 + 2)) & 0xFFFFFF) : 0xEAFFFFFEu;   // b 0 / b .
    s_tjStep = step;
    if (!tj_run(ctx, arch, 0, code, chunks * 4 + 1, regs, 0, total, 1))
    {
        s_tjStep = 0;
        return 0;
    }
    s_tjStep = 0;
    return (u32)s_tjStats.flushes;
}

void test_jit(HdsTestContext *ctx)
{
    static const u32 regs[15] = { 1, 2, 3, 0x80000000u, 0xFFFFFFFFu, 5, 6, 7, 8, 9, 10, 0x02080800u, 12, 0x02090000u, 0 };
    // every HDS_JIT_OPT_* but the diagnostic PROF
    static const u32 s_allOpts = (HDS_JIT_OPT_MATHREGS << 1) - 1 - HDS_JIT_OPT_PROF;
    u32 seed = 12345, b, i, arch, o;
    if (!hds_jit_available())
    {
        HDS_CHECK(ctx, 1);   // no recompiler here: the interpreter is the only CPU
        return;
    }
    // with the default options, then with every option (diagnostics excepted)
    for (o = 0; o < 2; o++)
    {
        u32 seed1 = seed, seed2 = 777;
        s_tjOpts = o ? s_allOpts : 0;
        for (arch = 4; arch <= 5; arch++)
        {
            tj_run(ctx, (int)arch, 0, s_armLoop, HDS_ARRAY_COUNT(s_armLoop), regs, 0, 600, 1);
            tj_run(ctx, (int)arch, 0, s_armLoop, HDS_ARRAY_COUNT(s_armLoop), regs, 0, 600, 0);
            tj_run(ctx, (int)arch, 1, s_thumbLoop, HDS_ARRAY_COUNT(s_thumbLoop), regs, 0, 600, 1);
        }
        // random straight-line blocks ending in "b .", all flag inputs
        for (b = 0; b < 300; b++)
        {
            u32 code[24];
            u32 n = 4 + tj_rand(&seed1) % 18;
            arch = (b & 1) ? 5 : 4;
            for (i = 0; i < n; i++) code[i] = tj_rand_arm(&seed1, (int)arch);
            code[n] = 0xEAFFFFFE;
            if (!tj_run(ctx, (int)arch, 0, code, n + 1, regs, (b & 15) << 28, 120, (b & 2) != 0)) break;
        }
        // ... with literal loads (LDR / LDRB [pc, #+-n], pre and post, any
        // alignment; below the RAM: through the bus) among them
        for (b = 0; b < 200; b++)
        {
            u32 code[24];
            u32 n = 4 + tj_rand(&seed2) % 18;
            arch = (b & 1) ? 5 : 4;
            for (i = 0; i < n; i++)
            {
                u32 r = tj_rand(&seed2);
                if (r & 3) code[i] = tj_rand_arm(&seed2, (int)arch);
                else
                    code[i] = ((r & 0x70) ? 0xE0000000u : ((r >> 8) % 14) << 28) | 0x041F0000u | ((r >> 12) & 1) << 24 |
                              ((r >> 13) & 1) << 22 | (((r >> 14) & 7) ? 1u << 23 : 0) | ((tj_rand(&seed2) % 11) << 12) |
                              (tj_rand(&seed2) & ((r >> 17) & 1 ? 0xFFFu : 0x3Fu));
            }
            code[n] = 0xEAFFFFFE;
            if (!tj_run(ctx, (int)arch, 0, code, n + 1, regs, (b & 15) << 28, 120, (b & 6) != 0)) break;
        }
        // block transfers at page edges
        {
            u32 seed3 = 4242;
            tj_block_runs(ctx, &seed3, 400);
            tj_unaligned_runs(ctx, &seed3, 300);
        }
        // copy loops to an I/O port (with every option: some turns in the store's slow path)
        {
            u32 seed4 = 9001;
            u64 turns = tj_send_runs(ctx, &seed4, 200);
            HDS_CHECK(ctx, o == 0 || turns > 0);
        }
        // fall-through chains, links into blocks and links undone (with every
        // option: through bodies, with links made and entries charged in C)
        {
            u32 seed5 = 31337;
            s_tjBody[0] = s_tjBody[1] = 0;
            if (tj_chain_runs(ctx, &seed5, 160) && tj_link_runs(ctx, &seed5, 64)) tj_fallback_runs(ctx, &seed5, 96);
            HDS_CHECK(ctx, o == 0 ? s_tjBody[0] == 0 && s_tjBody[1] == 0 : s_tjBody[0] > 0 && s_tjBody[1] > 0);
        }
        // sliced runs: slice ends through the hooks (with every option: most of them in place, at
        // boundaries with a pending latency, conditional ARM7 accesses, fallbacks, Thumb)
        {
            static const u32 lens[3] = { 3, 11, 37 };
            u32 seed7 = 8642, q;
            s_tjChain[0] = s_tjChain[1] = 0;
            for (q = 0; q < 3; q++)
            {
                s_tjSlice = lens[q];
                for (arch = 4; arch <= 5; arch++)
                {
                    tj_run(ctx, (int)arch, 0, s_armLoop, HDS_ARRAY_COUNT(s_armLoop), regs, 0, 600, 1);
                    tj_run(ctx, (int)arch, 1, s_thumbLoop, HDS_ARRAY_COUNT(s_thumbLoop), regs, 0, 600, 1);
                }
                if (!tj_chain_runs(ctx, &seed7, 48) || !tj_fallback_runs(ctx, &seed7, 24)) break;
            }
            s_tjSlice = 0;
            HDS_CHECK(ctx, s_tjChain[0] > 0 && (o == 0 ? s_tjChain[1] == 0 : s_tjChain[1] > 0));
        }
        // ... with a general hook doing work (s_tjWork: memory and code written, the CPU's cycles moved,
        // slice lengths varied, the hook declining some, an IRQ taken), runs of 1-17 cycles and long
        // ones (with every option: the general slice ends in place, some of them stored after the hook
        // for each reason; one length with the stale state poisoned around the hook)
        {
            static const u32 lens[3] = { 3, 11, 37 };
            static const u32 patchLoop[] = {
                0xE3A000C8u,   // mov r0, #200
                0xE3A02000u,   // mov r2, #0
                0xE59B3000u,   // ldr r3, [r11]
                0xE2822001u,   // loop: add r2, r2, #1 (rewritten: add r2, r2, #3)
                0xE59B3000u,   // ldr r3, [r11]
                0xE0822003u,   // add r2, r2, r3
                0xE58B2004u,   // str r2, [r11, #4]
                0xE2500001u,   // subs r0, r0, #1
                0x1AFFFFF9u,   // bne loop
                0xEAFFFFF5u,   // b 0
            };
            // the CPU rewrites an instruction of its own loop every turn (its block runs again after
            // each store: generated code must leave at once, also in runs gone on from a slice end in place)
            static const u32 smcLoop[] = {
                0xE3A000C8u,   // mov r0, #200
                0xE3A02000u,   // mov r2, #0
                0xE28F9008u,   // add r9, pc, #8 (= the add below)
                0xE5998000u,   // loop: ldr r8, [r9]
                0xE2288002u,   // eor r8, r8, #2 (add #1 <-> add #3)
                0xE5898000u,   // str r8, [r9]
                0xE2822001u,   // add r2, r2, #1
                0xE2500001u,   // subs r0, r0, #1
                0x1AFFFFF9u,   // bne loop
                0xEAFFFFF5u,   // b 0
            };
            u32 seed9 = 4711, q, st;
            memset(s_tjGen, 0, sizeof(s_tjGen));
            s_tjWork = 1;
            for (q = 0; q < 3; q++)
            {
                s_tjSlice = lens[q];
                hds_jit_inplace_check = q == 1;
                for (arch = 4; arch <= 5; arch++)
                    for (st = 0; st < 2; st++)
                    {
                        s_tjStep = st ? 23 + 47 * q : 0;   // 1-17 cycles, or long runs
                        s_tjPatch = 3;
                        s_tjPatchOps[0] = 0xE2822003u;
                        s_tjPatchOps[1] = 0xE2822001u;
                        tj_run(ctx, (int)arch, 0, patchLoop, HDS_ARRAY_COUNT(patchLoop), regs, 0, st ? 9000 : 3000, 1);
                        tj_run(ctx, (int)arch, 0, patchLoop, HDS_ARRAY_COUNT(patchLoop), regs, 0, 2000, 0);
                        s_tjPatch = 4;
                        s_tjPatchOps[0] = 0xE0422003u;   // add r2, r2, r3 <-> sub r2, r2, r3
                        s_tjPatchOps[1] = 0xE0822003u;
                        tj_run(ctx, (int)arch, 0, s_armLoop, HDS_ARRAY_COUNT(s_armLoop), regs, 0, 600, 1);
                        s_tjPatchOps[0] = 0x1AD2u;       // adds r2, r2, r3 <-> subs r2, r2, r3
                        s_tjPatchOps[1] = 0x18D2u;
                        tj_run(ctx, (int)arch, 1, s_thumbLoop, HDS_ARRAY_COUNT(s_thumbLoop), regs, 0, 600, 1);
                        s_tjPatch = 3;
                        s_tjPatchOps[0] = 0xE2822003u;
                        s_tjPatchOps[1] = 0xE2822001u;
                        s_tjIrqAt = 9 + 4 * q;
                        tj_run(ctx, (int)arch, 0, patchLoop, HDS_ARRAY_COUNT(patchLoop), regs, 0, 1500, 1);
                        s_tjIrqAt = 0;
                        s_tjPatch = -1;
                        tj_run(ctx, (int)arch, 0, smcLoop, HDS_ARRAY_COUNT(smcLoop), regs, 0, st ? 9000 : 3000, 1);
                    }
                s_tjStep = 0;
                if (!tj_chain_runs(ctx, &seed9, 24) || !tj_fallback_runs(ctx, &seed9, 12)) break;
            }
            hds_jit_inplace_check = 0;
            s_tjWork = 0;
            s_tjSlice = 0;
            s_tjStep = 0;
            s_tjPatch = -1;
            HDS_CHECK(ctx, s_tjGen[2 + HDS_JIT_IPD_BREACH] == 0);
            if (o == 0) HDS_CHECK(ctx, s_tjGen[0] == 0 && s_tjGen[1] > 0);
            else
            {
                HDS_CHECK(ctx, s_tjGen[0] > 0 && s_tjGen[2 + HDS_JIT_IPD_HOOK] > 0 && s_tjGen[2 + HDS_JIT_IPD_CODE] > 0 &&
                               s_tjGen[2 + HDS_JIT_IPD_IRQ] > 0);
                if (s_tjGen[0] == 0 || !s_tjGen[2 + HDS_JIT_IPD_CODE] || !s_tjGen[2 + HDS_JIT_IPD_IRQ])
                    HDS_WARN("general in place %llu, stored first %llu, declined hook %llu code %llu irq %llu",
                             (unsigned long long)s_tjGen[0], (unsigned long long)s_tjGen[1],
                             (unsigned long long)s_tjGen[2], (unsigned long long)s_tjGen[3], (unsigned long long)s_tjGen[4]);
            }
        }
        // HDS_JIT_OPT_MATHREGS against a maths-unit model without completion events (s_tjMath: a busy
        // period ends only at a control read at or after its end): the generated program of
        // test_jitmath (every access kind, polling loops, delays), runs of 1-17 cycles and long ones,
        // sliced (with every option: the thunks answer the reads, stores go to mathWrite)
        {
            static u32 mcode[4096];
            u32 seedM = 5150, q;
            s_tjMath = 1;
            for (q = 0; q < 12; q++)
            {
                u32 s = tj_rand(&seedM), n = hds_test_math_program(mcode, s, 30 + s % 120, 0x02080000u, 0xE3CAAA02u);
                s_tjStep = (q & 1) ? 23 + s % 189 : 0;
                s_tjSlice = (q % 3 == 2) ? 11 : 0;
                if (!tj_run(ctx, 5, 0, mcode, n, regs, 0, 6000, q & 2 ? 0 : 1)) break;
            }
            s_tjStep = 0;
            s_tjSlice = 0;
            s_tjMath = 0;
        }
        // more code than the code memory holds (with every option: regions filled, then a flush)
        {
            u32 seed6 = 2468;
            u32 set = o ? 1 : 0;   // (hds_jit_set_options flushed once)
            HDS_CHECK(ctx, tj_many_blocks(ctx, &seed6, 5, 6000, 0, 4000, 600000) > set);
            HDS_CHECK(ctx, tj_many_blocks(ctx, &seed6, 4, 6000, 0, 4000, 600000) > set);
            HDS_CHECK(ctx, tj_many_blocks(ctx, &seed6, 5, 400, 1, 97, 60000) == set);
            HDS_CHECK(ctx, tj_many_blocks(ctx, &seed6, 4, 400, 1, 97, 60000) == set);
        }
    }
    // HDS_JIT_OPT_PROF (diagnostic, with every other option): the same results as
    // the interpreter, and every block reported with its words by part
    {
        u32 seed8 = 1357;
        s_tjOpts = s_allOpts | HDS_JIT_OPT_PROF;
        s_tjProf[0] = s_tjProf[1] = s_tjProf[2] = 0;
        for (arch = 4; arch <= 5; arch++)
        {
            tj_run(ctx, (int)arch, 0, s_armLoop, HDS_ARRAY_COUNT(s_armLoop), regs, 0, 600, 1);
            tj_run(ctx, (int)arch, 1, s_thumbLoop, HDS_ARRAY_COUNT(s_thumbLoop), regs, 0, 600, 1);
        }
        if (tj_chain_runs(ctx, &seed8, 32) && tj_fallback_runs(ctx, &seed8, 16)) tj_block_runs(ctx, &seed8, 40);
        HDS_CHECK(ctx, s_tjProf[0] > 0 && s_tjProf[1] > 0 && s_tjProf[2] == 0);
    }
    s_tjOpts = 0;
    // a long straight run stopped every 1-17 cycles resumes inside its blocks
    // (an entry per instruction): each instruction is compiled about once,
    // not once per stop (salsa_cpuarm filled the code memory over and over)
    {
        static u32 sled[2049];
        u64 host0;
        for (i = 0; i < 2048; i++) sled[i] = 0xE2800001u;   // add r0, r0, #1
        sled[2048] = 0xEAFFFFFE;
        tj_run(ctx, 5, 0, sled, 2049, regs, 0, 20000, 1);
        HDS_CHECK(ctx, s_tjStats.guestInsns <= 2 * 2049);
        HDS_CHECK(ctx, s_tjStats.flushes == 0);
        host0 = s_tjStats.hostBytes;
        tj_run(ctx, 4, 0, sled, 2049, regs, 0, 20000, 1);
        HDS_CHECK(ctx, s_tjStats.guestInsns <= 2 * 2049);
        HDS_CHECK(ctx, host0 != 0 && s_tjStats.hostBytes == host0);   // fixed at attach
    }
}
