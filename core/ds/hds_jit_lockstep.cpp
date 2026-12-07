// HarissaDS - recompiler lockstep diagnostic (see hds_jit_lockstep.h).
#include "hds_jit_lockstep.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../common/hds_log.h"
#include "../arm/hds_arm_int.h"
#include "../jit/hds_jit.h"

#define LS_MAX_CP 1024

struct LsShadow
{
    HdsJitTrace trace;     // filled by the recompiled CPU
    u32 k;                 // next checkpoint to reach
    int failed;            // 1: a checkpoint differed (failK, field)
    u32 failK;
    const char *field;
    HdsArm refAt;          // reference state at the failing checkpoint
    HdsJitCheckpoint last; // last checkpoint of the previous slice
    int haveLast;
};

static const char *cpu_diff(const HdsArm *a, const HdsArm *b)
{
    int i;
    for (i = 0; i < 16; i++)
        if (a->r[i] != b->r[i]) return "registers";
    if (a->cpsr != b->cpsr) return "cpsr";
    if (a->spsr != b->spsr) return "spsr";
    if (memcmp(a->bankFiq, b->bankFiq, sizeof(a->bankFiq)) || memcmp(a->bankUsr8, b->bankUsr8, sizeof(a->bankUsr8)) ||
        memcmp(a->bankR13, b->bankR13, sizeof(a->bankR13)) || memcmp(a->bankR14, b->bankR14, sizeof(a->bankR14)) ||
        memcmp(a->bankSpsr, b->bankSpsr, sizeof(a->bankSpsr)))
        return "banked registers";
    if (a->cycles != b->cycles) return "cycles";
    if (a->instructions != b->instructions) return "instructions";
    if (a->halted != b->halted) return "halted";
    if (a->irqLine != b->irqLine) return "irqLine";
    if (a->lastFetchAddr != b->lastFetchAddr) return "lastFetchAddr";
    if (a->branched != b->branched) return "branched";
    if (a->codeCached != b->codeCached) return "codeCached";
    if (a->interlockCycles != b->interlockCycles || (a->interlockCycles && a->interlockReg != b->interlockReg))
        return "interlock";
    if (memcmp(&a->cp15, &b->cp15, sizeof(a->cp15))) return "cp15";
    return 0;
}

static const char *mem_diff(const HdsDs *a, const HdsDs *b, u32 *where)
{
    struct M
    {
        const char *name;
        const u8 *pa, *pb;
        u32 size;
    };
    M m[9];
    u32 i, k;
    m[0].name = "main RAM"; m[0].pa = a->mainRam; m[0].pb = b->mainRam; m[0].size = HDS_MAIN_RAM_SIZE;
    m[1].name = "shared WRAM"; m[1].pa = a->swram; m[1].pb = b->swram; m[1].size = HDS_SWRAM_SIZE;
    m[2].name = "ARM7 WRAM"; m[2].pa = a->wram7; m[2].pb = b->wram7; m[2].size = HDS_WRAM7_SIZE;
    m[3].name = "ITCM"; m[3].pa = a->itcm; m[3].pb = b->itcm; m[3].size = HDS_ITCM_SIZE;
    m[4].name = "DTCM"; m[4].pa = a->dtcm; m[4].pb = b->dtcm; m[4].size = HDS_DTCM_SIZE;
    m[5].name = "palette"; m[5].pa = a->palette; m[5].pb = b->palette; m[5].size = HDS_PALETTE_SIZE;
    m[6].name = "OAM"; m[6].pa = a->oam; m[6].pb = b->oam; m[6].size = HDS_OAM_SIZE;
    m[7].name = "VRAM"; m[7].pa = a->vram; m[7].pb = b->vram; m[7].size = HDS_VRAM_SIZE;
    m[8].name = "wifi"; m[8].pa = (const u8 *)&a->wifi; m[8].pb = (const u8 *)&b->wifi; m[8].size = sizeof(HdsWifi);
    for (i = 0; i < 9; i++)
        if (memcmp(m[i].pa, m[i].pb, m[i].size))
        {
            for (k = 0; k < m[i].size && m[i].pa[k] == m[i].pb[k]; k++) {}
            *where = k;
            return m[i].name;
        }
    if (memcmp(&a->io9, &b->io9, sizeof(a->io9))) return "ARM9 I/O state";
    if (memcmp(&a->io7, &b->io7, sizeof(a->io7))) return "ARM7 I/O state";
    if (memcmp(a->evTime, b->evTime, sizeof(a->evTime)) || a->now != b->now) return "scheduler";
    return 0;
}

// The reference CPU's hds_arm_run during lockstep: the interpreter's loop
// turn by turn, compared with the recompiled CPU's checkpoints as it reaches them.
static u32 shadow_run(HdsArm *cpu, s64 target)
{
    LsShadow *sh = (LsShadow *)cpu->jit;
    u32 n = 0;
    (void)target;
    while (cpu->cycles < cpu->runTarget)
    {
        int irq = cpu->irqLine && !(cpu->cpsr & HDS_PSR_I);
        n += hds_arm_interp_one(cpu, cpu->runTarget);
        if (sh->failed || sh->k >= sh->trace.n) continue;
        {
            const HdsJitCheckpoint *cp = &sh->trace.cp[sh->k];
            int match = irq ? cp->kind == HDS_JIT_CP_IRQ
                            : (cp->kind != HDS_JIT_CP_IRQ && cpu->instructions == cp->state.instructions);
            if (!match && !irq && cpu->instructions < cp->state.instructions) continue;   // inside the block
            if (!match)
            {
                sh->failed = 1;
                sh->field = irq ? "IRQ entry (the recompiled CPU did not take it here)"
                                : "position (the recompiled CPU stopped at another instruction)";
            }
            else if ((sh->field = cpu_diff(cpu, &cp->state)) != 0)
                sh->failed = 1;
            if (sh->failed)
            {
                sh->failK = sh->k;
                sh->refAt = *cpu;
            }
            sh->k++;
        }
    }
    return n;
}

static void report_cpu(const char *tag, const HdsArm *c)
{
    HDS_ERROR("  %s: r0 %08X r1 %08X r2 %08X r3 %08X r4 %08X r5 %08X r6 %08X r7 %08X", tag, c->r[0], c->r[1], c->r[2],
              c->r[3], c->r[4], c->r[5], c->r[6], c->r[7]);
    HDS_ERROR("  %s: r8 %08X r9 %08X r10 %08X r11 %08X r12 %08X r13 %08X r14 %08X r15 %08X", tag, c->r[8], c->r[9],
              c->r[10], c->r[11], c->r[12], c->r[13], c->r[14], c->r[15]);
    HDS_ERROR("  %s: cpsr %08X spsr %08X cycles %lld instructions %llu halted %d irqLine %d lastFetch %08X branched %d "
              "interlock r%d/%d codeCached %d",
              tag, c->cpsr, c->spsr, (long long)c->cycles, (unsigned long long)c->instructions, c->halted, c->irqLine,
              c->lastFetchAddr, c->branched, c->interlockReg, c->interlockCycles, c->codeCached);
    HDS_ERROR("  %s: r13/r14 usr %08X %08X irq %08X %08X svc %08X %08X; spsr irq %08X svc %08X", tag, c->bankR13[0],
              c->bankR14[0], c->bankR13[2], c->bankR14[2], c->bankR13[3], c->bankR14[3], c->bankSpsr[2], c->bankSpsr[3]);
}

// The guest opcodes of a block (read with the bus fetch on a copy of the CPU:
// blocks only come from RAM / TCM / BIOS, without read side effects).
static void report_guest(const HdsArm *cpu, u32 key, u32 n)
{
    HdsArm t = *cpu;
    int thumb = key & 1;
    u32 pc = key & ~1u, i;
    char line[512];
    int len = 0;
    if (n > 64) n = 64;
    for (i = 0; i < n; i++)
    {
        u32 op = thumb ? t.bus.fetch16(&t, pc + 2 * i, 0) : t.bus.fetch32(&t, pc + 4 * i, 0);
        len += sprintf(line + len, thumb ? " %04X" : " %08X", op);
        if ((i & 7) == 7 || i + 1 == n)
        {
            HDS_ERROR("    guest %08X:%s", pc + (i & ~7u) * (thumb ? 2u : 4u), line);
            len = 0;
        }
    }
}

static void report_block(const char *label, const HdsJitCheckpoint *cp, const HdsArm *cpu, u32 maxWords)
{
    static const char *kinds[3] = { "block", "IRQ entry", "interpreted instruction" };
    u32 i, words;
    char line[512];
    int len = 0;
    if (cp->kind == HDS_JIT_CP_IRQ)
    {
        HDS_ERROR("  %s: IRQ entry", label);
        return;
    }
    HDS_ERROR("  %s: %s at %08X (%s), %u guest instructions, %u hot + %u cold PowerPC words at %p", label,
              kinds[cp->kind], cp->key & ~1u, (cp->key & 1) ? "Thumb" : "ARM", cp->guestInsns, cp->hotWords,
              cp->coldWords, (const void *)cp->code);
    report_guest(cpu, cp->key, cp->kind == HDS_JIT_CP_BLOCK ? cp->guestInsns : 1);
    if (!cp->code) return;
    words = cp->hotWords + cp->coldWords;
    if (maxWords && words > maxWords) words = maxWords;
    for (i = 0; i < words; i++)
    {
        // (hot words, then the cold ones: apart with HDS_JIT_OPT_ARENA)
        len += sprintf(line + len, " %08x", i < cp->hotWords ? cp->code[i] : cp->coldCode[i - cp->hotWords]);
        if ((i & 7) == 7 || i + 1 == words)
        {
            HDS_ERROR("    ppc +%04X:%s%s", (i & ~7u) * 4, line, (i & ~7u) < cp->hotWords && i + 1 > cp->hotWords ? " (cold from here on)" : "");
            len = 0;
        }
    }
}

static void report_cps(const char *name, const LsShadow *sh, const HdsArm *jitCpu, u32 maxWords)
{
    u32 i, first = sh->trace.n > 8 ? sh->trace.n - 8 : 0;
    if (sh->haveLast) HDS_ERROR("  %s: last block of the previous slice at %08X", name, sh->last.key & ~1u);
    HDS_ERROR("  %s: %u dispatcher turns this slice%s; the last ones:", name, sh->trace.n,
              sh->trace.overflow ? " (more not recorded)" : "");
    for (i = first; i < sh->trace.n; i++)
    {
        const HdsJitCheckpoint *c = &sh->trace.cp[i];
        HDS_ERROR("    turn %u: %s %08X -> cycles %lld instructions %llu pc %08X", i,
                  c->kind == HDS_JIT_CP_IRQ ? "IRQ" : c->kind == HDS_JIT_CP_INTERP ? "interp" : "block", c->key & ~1u,
                  (long long)c->state.cycles, (unsigned long long)c->state.instructions, c->state.r[15]);
    }
    if (sh->trace.n) report_block("last block", &sh->trace.cp[sh->trace.n - 1], jitCpu, maxWords);
}

int hds_jit_lockstep_run(HdsDs *ref, HdsDs *jit, const HdsJitLockstepOptions *opt)
{
    LsShadow *sh;
    u32 frames = opt && opt->frames ? opt->frames : 60, memEvery = opt ? opt->memEvery : 0, f, c;
    u32 maxWords = opt ? opt->maxCodeWords : 0;
    unsigned long long slices = 0;
    int result = 0;
    HdsArm *refCpu[2], *jitCpu[2];
    static const char *names[2] = { "ARM9", "ARM7" };
    if (!jit->arm9.jit && !jit->arm7.jit) return -1;
    if (ref->arm9.jit || ref->arm7.jit) return -1;
    sh = (LsShadow *)calloc(2, sizeof(LsShadow));
    if (!sh) return -1;
    refCpu[0] = &ref->arm9;
    refCpu[1] = &ref->arm7;
    jitCpu[0] = &jit->arm9;
    jitCpu[1] = &jit->arm7;
    for (c = 0; c < 2; c++)
    {
        sh[c].trace.max = LS_MAX_CP;
        sh[c].trace.cp = (HdsJitCheckpoint *)malloc(LS_MAX_CP * sizeof(HdsJitCheckpoint));
        if (!sh[c].trace.cp)
        {
            free(sh[0].trace.cp);
            free(sh);
            return -1;
        }
        if (opt && opt->maxInsns) hds_jit_set_max_insns(jitCpu[c], opt->maxInsns);
        hds_jit_set_trace(jitCpu[c], &sh[c].trace, opt ? opt->noLinks : 0);
        refCpu[c]->jit = &sh[c];
        refCpu[c]->jitRun = shadow_run;
    }
    HDS_INFO("[lockstep] %u frames, memories every %u slices, links %s, max %u instructions per block", frames, memEvery,
             opt && opt->noLinks ? "off" : "on", opt && opt->maxInsns ? opt->maxInsns : HDS_JIT_MAX_INSNS);
    for (f = 0; f < frames && !result; f++)
    {
        int done = 0;
        while (!done && !result)
        {
            const char *d[2], *dm = 0;
            u32 where = 0;
            int dj, bad = -1;
            s64 now0 = ref->now;
            for (c = 0; c < 2; c++)
            {
                sh[c].trace.n = 0;
                sh[c].trace.overflow = 0;
                sh[c].k = 0;
            }
            dj = hds_ds_run_slice(jit);
            done = hds_ds_run_slice(ref);
            slices++;
            for (c = 0; c < 2; c++)
            {
                d[c] = cpu_diff(refCpu[c], jitCpu[c]);
                if (!sh[c].failed && sh[c].k < sh[c].trace.n)
                {
                    // the interpreter finished the slice before this checkpoint
                    sh[c].failed = 1;
                    sh[c].failK = sh[c].k;
                    sh[c].field = "position (the interpreter stopped before the end of this block)";
                    sh[c].refAt = *refCpu[c];
                }
            }
            if (!d[0] && !d[1] && !sh[0].failed && !sh[1].failed &&
                (done != dj || done || (memEvery && slices % memEvery == 0)))
                dm = mem_diff(ref, jit, &where);
            if (!dm && done != dj) dm = "frame end";
            for (c = 0; c < 2 && bad < 0; c++)
                if (sh[c].failed || d[c]) bad = (int)c;
            if (bad < 0 && !dm)
            {
                for (c = 0; c < 2; c++)
                    if (sh[c].trace.n)
                    {
                        sh[c].last = sh[c].trace.cp[sh[c].trace.n - 1];
                        sh[c].haveLast = 1;
                    }
                continue;
            }
            result = 1;
            HDS_ERROR("[lockstep] DIFFERENCE frame %u, slice %llu (time %lld -> %lld master cycles)", f, slices,
                      (long long)now0, (long long)ref->now);
            if (bad >= 0 && sh[bad].failed)
            {
                LsShadow *s = &sh[bad];
                const HdsJitCheckpoint *cp = &s->trace.cp[s->failK];
                HDS_ERROR("[lockstep] %s, dispatcher turn %u of the slice: %s differs", names[bad], s->failK, s->field);
                report_cpu("interpreter", &s->refAt);
                report_cpu("recompiler ", &cp->state);
                if (s->failK > 0)
                {
                    HDS_ERROR("  state before it (both agree):");
                    report_cpu("before     ", &s->trace.cp[s->failK - 1].state);
                    report_block("block before", &s->trace.cp[s->failK - 1], jitCpu[bad], 64);
                }
                else if (s->haveLast)
                {
                    HDS_ERROR("  state before it (end of the previous slice, both agree):");
                    report_cpu("before     ", &s->last.state);
                    report_block("block before", &s->last, jitCpu[bad], 64);
                }
                report_block("failing block", cp, jitCpu[bad], maxWords);
            }
            else if (bad >= 0)
            {
                HDS_ERROR("[lockstep] %s: %s differs at the end of the slice (no checkpoint caught it)", names[bad], d[bad]);
                report_cpu("interpreter", refCpu[bad]);
                report_cpu("recompiler ", jitCpu[bad]);
                report_cps(names[bad], &sh[bad], jitCpu[bad], maxWords);
            }
            else
            {
                HDS_ERROR("[lockstep] memory differs: %s at offset %X (CPUs agree)", dm, where);
                for (c = 0; c < 2; c++)
                {
                    report_cpu(names[c], jitCpu[c]);
                    report_cps(names[c], &sh[c], jitCpu[c], maxWords);
                }
            }
            for (c = 0; c < 2; c++)
                if ((int)c != bad) report_cpu(c ? "ARM7 (interpreter)" : "ARM9 (interpreter)", refCpu[c]);
        }
    }
    if (!result)
        HDS_INFO("[lockstep] identical: %u frames, %llu slices, ARM9 %llu instructions, ARM7 %llu", frames, slices,
                 (unsigned long long)jit->arm9.instructions, (unsigned long long)jit->arm7.instructions);
    for (c = 0; c < 2; c++)
    {
        hds_jit_set_trace(jitCpu[c], 0, 0);
        refCpu[c]->jit = 0;
        refCpu[c]->jitRun = 0;
        free(sh[c].trace.cp);
    }
    free(sh);
    return result;
}
