// HarissaDS - recompiler code generator: ARM and Thumb blocks to 64-bit
// PowerPC (register and flag conventions in hds_jit_int.h).
//
// A block is a run of guest instructions from one 16 KB code page, ending at
// a branch (or HDS_JIT_MAX_INSNS). Its code:
//   brEntry   (hot, start)  entered after a taken branch: N fetch, no interlock
//   dynEntry  (cold)        entered from the dispatcher or a boundary exit:
//                           fetch sequentiality and interlock read from memory
//   per instruction: "cycles < target" check (bc on cr0 to the exit stub of
//   that boundary), fetch + interlock + internal cycles (merged addic. when
//   static), the condition, the body; memory accesses inline for fast pages
//   with their slow path (bus callback) in the cold part.
// Exit stubs (cold) store the state the interpreter would have at that
// boundary (r15, lastFetchAddr, branched, interlock) and branch to the
// trampoline's exit (sliceCommon, see hds_jit_int.h), which stores the
// registers, flags, cycles and the instruction count.
// Indirect jumps go through the jump cache before leaving. Static branch exits and end-of-block exits are link
// sites: patched later into direct branches to the next block.
// HDS_JIT_OPT_ENTRY (entries without memory state): no dynamic entry code
// (but at an idle loop's branch). An end-of-block exit does the next
// instruction's check and fetch / interlock charges itself, then links to
// that instruction's body in the block that has it (JIT_LINK_BODY; its
// unlinked stub takes the charges back and stores the boundary state); the
// jump cache enters branch entries, whose check stores r15 / lastFetchAddr /
// branched when it exits; the dispatcher and hds_jit_slice_end charge what a
// dynamic entry read from memory in C (entry_body) and enter the body.
// HDS_JIT_OPT_STUBS (shared stubs): exit stubs are "li r4, descriptor; b"
// to the block's stub (its first pc in r5), then a shared routine stores the
// same state (gen_bstate); unlinked branch sites pass their link to
// gen_unl_br; interpreter fallbacks call one thunk (gen_fb_thunk).
// Layout: cold right after hot, each block on a cache line; with
// HDS_JIT_OPT_ARENA, hot code is generated into j->hotBuf and placed in
// 30 KB regions, hot parts packed up from the region's start, cold parts
// down from its end (blocks executed one after the other share lines).
#include "hds_jit_int.h"
#include "../common/hds_mem.h"

#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include "../common/hds_endian.h"

#define RG(n) (14u + (u32)(n))
#define RCTX 29u
#define RCYC 30u
#define RCNT 31u
#define RLAT 12u

// CR bits
#define CR_LT0 0u     // cr0.lt: cycles < target
#define CR_TMP 4u     // cr1.lt
#define CR_EQ1 6u     // cr1.eq
#define CR_N 8u
#define CR_Z 10u
#define CR_C 12u
#define CR_V 16u
#define CR_DN 28u     // cr7.lt: ARM7, this fetch is non-sequential (conditional data access before)
#define BO_T 12u
#define BO_F 4u

// Trampoline frame: 112-byte ELFv1 linkage / parameter area, scratch slots,
// saved r14-r31, CR, LR.
#define FRAME 448
#define SLOT(k) (112 + 8 * (s32)(k))
#define SAVE(r) (176 + 8 * ((s32)(r) - 14))
#define SAVE_CR 320
#define SAVE_LR 328

#define A_R(n) ((s32)offsetof(HdsArm, r) + 4 * (s32)(n))
#define A_CPSR ((s32)offsetof(HdsArm, cpsr))
#define A_CYC ((s32)offsetof(HdsArm, cycles))
#define A_INSN ((s32)offsetof(HdsArm, instructions))
#define A_LAST ((s32)offsetof(HdsArm, lastFetchAddr))
#define A_BR ((s32)offsetof(HdsArm, branched))
#define A_ILR ((s32)offsetof(HdsArm, interlockReg))
#define A_ILC ((s32)offsetof(HdsArm, interlockCycles))
#define A_IRQ ((s32)offsetof(HdsArm, irqLine))
#define A_LATCH ((s32)offsetof(HdsArm, codeCached))
#define A_RUNTGT ((s32)offsetof(HdsArm, runTarget))
#define X_CPU ((s32)offsetof(HdsJitCtx, cpu))
#define X_RD ((s32)offsetof(HdsJitCtx, rd))
#define X_WR ((s32)offsetof(HdsJitCtx, wr))
#define X_TARGET ((s32)offsetof(HdsJitCtx, target))
#define X_BIAS ((s32)offsetof(HdsJitCtx, exitBias))
#define X_KIND ((s32)offsetof(HdsJitCtx, exitKind))
#define X_VALUE ((s32)offsetof(HdsJitCtx, exitValue))
#define X_LINK ((s32)offsetof(HdsJitCtx, exitLink))
#define X_JMP ((s32)offsetof(HdsJitCtx, jmp))
#define A_PUMAP ((s32)offsetof(HdsArm, puMap))
#define A_CP15CTL ((s32)offsetof(HdsArm, cp15.control))
#define A_DATA ((s32)offsetof(HdsArm, dataCycles))
#define X_COST ((s32)offsetof(HdsJitCtx, cost))
#define X_COSTOV ((s32)offsetof(HdsJitCtx, costOv))
#define X_BLKCOST ((s32)offsetof(HdsJitCtx, blkCost))
#define X_RUNINSN ((s32)offsetof(HdsJitCtx, runInsns))
#define X_SLICEOK ((s32)offsetof(HdsJitCtx, sliceOk))
#define X_PLAST ((s32)offsetof(HdsJitCtx, profLast))
#define X_PCUR ((s32)offsetof(HdsJitCtx, profCur))
#define X_IRQIME ((s32)offsetof(HdsJitCtx, irqIme))
#define X_IRQIE ((s32)offsetof(HdsJitCtx, irqIe))
#define X_IRQIF ((s32)offsetof(HdsJitCtx, irqIf))
#define X_IRQSLOW ((s32)offsetof(HdsJitCtx, irqAckSlow))
#define X_IRQCOST ((s32)offsetof(HdsJitCtx, irqCost))
#define X_INPLACE ((s32)offsetof(HdsJitCtx, inPlace))
#define X_USER ((s32)offsetof(HdsJitCtx, user))
#define X_MATHRD ((s32)offsetof(HdsJitCtx, mathRd))
#define X_MATHCNT ((s32)offsetof(HdsJitCtx, mathCnt))
#define X_MATHEND ((s32)offsetof(HdsJitCtx, mathEnd))
#define X_MATHCOST ((s32)offsetof(HdsJitCtx, mathCost))
#define X_IOON ((s32)offsetof(HdsJitCtx, ioOn))
#define X_IOCOST ((s32)offsetof(HdsJitCtx, ioCost))
#define A_HALTED ((s32)offsetof(HdsArm, halted))
#define A_SPSR ((s32)offsetof(HdsArm, spsr))
#define A_BANK13 ((s32)offsetof(HdsArm, bankR13))
#define A_BANK14 ((s32)offsetof(HdsArm, bankR14))
#define A_BANKSPSR ((s32)offsetof(HdsArm, bankSpsr))
#define X_MODEBANK ((s32)offsetof(HdsJitCtx, modeBank))
#define X_USRSAVE ((s32)offsetof(HdsJitCtx, usrSave))
#define A_BANKUSR8 ((s32)offsetof(HdsArm, bankUsr8))

#if defined(HDS_JIT_ABI_XBOX)
#define PTR_SHIFT 2u
#else
#define PTR_SHIFT 3u
#endif

#define FN(f) ((const void *)(uintptr_t)&(f))
#define FN_PTR(p) ((const void *)(uintptr_t)(p))

void (*hds_jit_block_hook)(const HdsArm *cpu, u32 pc, int thumb, u32 guestInsns, const u32 *code, u32 hotWords,
                           const u32 *coldCode, u32 coldWords);

// ---------------------------------------------------------------------------
// Emission primitives

static void lptr(HdsPpcCode *c, u32 rt, s32 off, u32 ra)
{
#if defined(HDS_JIT_ABI_XBOX)
    ppc_lwz(c, rt, off, ra);
#else
    ppc_ld(c, rt, off, ra);
#endif
}

static void sptr(HdsPpcCode *c, u32 rs, s32 off, u32 ra)
{
#if defined(HDS_JIT_ABI_XBOX)
    ppc_stw(c, rs, off, ra);
#else
    ppc_std(c, rs, off, ra);
#endif
}

static void lptrx(HdsPpcCode *c, u32 rt, u32 ra, u32 rb)
{
#if defined(HDS_JIT_ABI_XBOX)
    ppc_lwzx(c, rt, ra, rb);
#else
    ppc_ldx(c, rt, ra, rb);
#endif
}

static void cmpptr0(HdsPpcCode *c, u32 cr, u32 r)
{
#if defined(HDS_JIT_ABI_XBOX)
    ppc_cmplwi(c, cr, r, 0);
#else
    ppc_cmpldi(c, cr, r, 0);
#endif
}

// Low 32 bits = v (the upper half is left as lis / li make it).
static void li32(HdsPpcCode *c, u32 rt, u32 v)
{
    if ((s32)v >= -32768 && (s32)v <= 32767) ppc_li(c, rt, (s32)v);
    else
    {
        ppc_lis(c, rt, (s32)(s16)(v >> 16));
        if (v & 0xFFFF) ppc_ori(c, rt, rt, v & 0xFFFF);
    }
}

static void liptr(HdsPpcCode *c, u32 rt, const void *p)
{
#if defined(HDS_JIT_ABI_XBOX)
    ppc_li32u(c, rt, (u32)(uintptr_t)p);
#else
    ppc_li64(c, rt, (u64)(uintptr_t)p);
#endif
}

// Calls a C function (arguments r3-r10; clobbers r0, r2-r12, CTR, LR, cr0/1/5-7).
static void callfn(HdsPpcCode *c, const void *fn)
{
#if defined(HDS_JIT_ABI_ELFV1)
    ppc_li64(c, 12, (u64)(uintptr_t)fn);
    ppc_ld(c, 0, 0, 12);
    ppc_ld(c, 2, 8, 12);
    ppc_mtctr(c, 0);
#else
    ppc_li32u(c, 12, (u32)(uintptr_t)fn);
    ppc_mtctr(c, 12);
#endif
    ppc_bctrl(c);
}

// HDS_JIT_OPT_DIRECTCALL: the entry of `fn` when a bl from anywhere in
// [lo, hi) reaches it (ELFv1: and it shares our TOC, r2 then needs no
// reload), else 0 (callfn). A bl is predicted (and its return through the
// link stack); a bctrl right after its mtctr is not, on in-order PowerPC.
static const u32 *direct_entry(const HdsJit *j, const void *fn, const u32 *lo, const u32 *hi)
{
    s64 e, l = (s64)(uintptr_t)lo, h = (s64)(uintptr_t)hi;
    const s64 reach = 0x1FFFFF0;
    if (!(j->opts & HDS_JIT_OPT_DIRECTCALL)) return 0;
#if defined(HDS_JIT_ABI_ELFV1)
    if (((const u64 *)fn)[1] != ((const u64 *)(const void *)&hds_jit_available)[1]) return 0;
    e = (s64)((const u64 *)fn)[0];
#else
    e = (s64)(uintptr_t)fn;
#endif
    if (e - l > reach || l - e > reach || e - h > reach || h - e > reach) return 0;
    return (const u32 *)(uintptr_t)e;
}

// callfn from the trampoline (written in place: the displacement is final).
static void call_tramp(const HdsJit *j, HdsPpcCode *c, const void *fn)
{
    const u32 *at = c->buf + c->pos, *e = direct_entry(j, fn, at, at);
    if (e) ppc_bl(c, (s32)((s64)(uintptr_t)e - (s64)(uintptr_t)at));
    else callfn(c, fn);
}

// CPSR value in `src` -> cr2 (N, Z), cr3 (C), cr4 (V).
static void flags_to_cr(HdsPpcCode *c, u32 src, u32 tmp)
{
    ppc_rlwinm(c, tmp, src, 24, 8, 8);
    ppc_rlwimi(c, tmp, src, 23, 10, 10);
    ppc_rlwimi(c, tmp, src, 22, 12, 12);
    ppc_rlwimi(c, tmp, src, 19, 16, 16);
    ppc_mtocrf(c, 0x20, tmp);
    ppc_mtocrf(c, 0x10, tmp);
    ppc_mtocrf(c, 0x08, tmp);
}

// HDS_JIT_OPT_MFOCRF for the code being generated (set by
// hds_jit_gen_trampoline and hds_jit_gen_block: one generation at a time).
static int s_mfocrf;

// dst = NZCV in bits 31-28 (others 0). Clobbers tmp.
static void cr_to_nzcv(HdsPpcCode *c, u32 dst, u32 tmp)
{
    if (s_mfocrf)
    {
        // one field per read (the multi-field mfcr is the slow form on
        // in-order PowerPC); each rlwimi takes only bits of the field just
        // read, whatever mfocrf leaves in the others
        ppc_mfocrf(c, tmp, 0x20);
        ppc_rlwinm(c, dst, tmp, 8, 0, 0);
        ppc_rlwimi(c, dst, tmp, 9, 1, 1);
        ppc_mfocrf(c, tmp, 0x10);
        ppc_rlwimi(c, dst, tmp, 10, 2, 2);
        ppc_mfocrf(c, tmp, 0x08);
        ppc_rlwimi(c, dst, tmp, 13, 3, 3);
        return;
    }
    ppc_mfcr(c, tmp);
    ppc_rlwinm(c, dst, tmp, 8, 0, 0);
    ppc_rlwimi(c, dst, tmp, 9, 1, 1);
    ppc_rlwimi(c, dst, tmp, 10, 2, 2);
    ppc_rlwimi(c, dst, tmp, 13, 3, 3);
}

// cpu->cpsr = (cpu->cpsr & 0x0FFFFFFF) | flags. cpu in `cpuReg`; clobbers t1, t2.
static void store_flags(HdsPpcCode *c, u32 cpuReg, u32 t1, u32 t2)
{
    cr_to_nzcv(c, t1, t2);
    ppc_lwz(c, t2, A_CPSR, cpuReg);
    ppc_rlwinm(c, t2, t2, 0, 4, 31);
    ppc_or(c, t2, t2, t1);
    ppc_stw(c, t2, A_CPSR, cpuReg);
}

// ---------------------------------------------------------------------------
// Trampoline

// Branch from the current position to `target` (in the trampoline: short).
static void bc_to(HdsPpcCode *c, u32 bo, u32 bi, const u32 *target)
{
    ppc_bc(c, bo, bi, (s32)((const u8 *)target - (const u8 *)(c->buf + c->pos)));
}

static int gen_jump_stubs(HdsJit *j);
static const u32 *jump_stub(const HdsJit *j, u32 kind, int thumb);

int hds_jit_gen_trampoline(HdsJit *j)
{
    HdsPpcCode cc, *c = &cc;
    u32 r, *exitReturn, *afterCall;
    int t2 = (j->opts & HDS_JIT_OPT_TRAMP2) != 0;
    s_mfocrf = (j->opts & HDS_JIT_OPT_MFOCRF) != 0;
    c->buf = j->mem;
    c->pos = 0;
    c->cap = j->memWords;
    c->overflow = 0;
    // u64 enter(ctx = r3, code = r4, target = r5): returns the instructions run.
    // TRAMP2: the target comes in a register (the caller has just stored it
    // to ctx.target: loading it back is a load-hit-store on Xenon); else it
    // is reloaded from ctx.target, as in 08e7fa2.
    j->enter = c->buf + c->pos;
#if defined(HDS_JIT_ABI_XBOX)
    ppc_stwu(c, 1, -FRAME, 1);
#else
    ppc_stdu(c, 1, -FRAME, 1);
#endif
    ppc_mflr(c, 0);
    ppc_std(c, 0, SAVE_LR, 1);
    ppc_mfcr(c, 0);
    ppc_stw(c, 0, SAVE_CR, 1);
    for (r = 14; r < 32; r++) ppc_std(c, r, SAVE(r), 1);
    ppc_mr(c, RCTX, 3);
    ppc_mtctr(c, 4);
    lptr(c, 6, X_CPU, RCTX);
    for (r = 0; r < 15; r++) ppc_lwz(c, RG(r), A_R(r), 6);
    ppc_lwz(c, 7, A_CPSR, 6);
    flags_to_cr(c, 7, 8);
    ppc_ld(c, 7, A_CYC, 6);
    if (!t2) ppc_ld(c, 5, X_TARGET, RCTX);
    ppc_subf(c, RCYC, 5, 7);
    ppc_li(c, RCNT, 0);
    ppc_li(c, RLAT, 0);
    ppc_cmpdi(c, 0, RCYC, 0);
    ppc_bctr(c);
    // exit. TRAMP2: cycles and the instruction count first, as far as
    // possible from the dispatcher's loads of them (load-hit-store); else the
    // registers and flags first, as in 08e7fa2.
    j->exitCommon = c->buf + c->pos;
    lptr(c, 5, X_CPU, RCTX);
    if (!t2)
    {
        for (r = 0; r < 15; r++) ppc_stw(c, RG(r), A_R(r), 5);
        store_flags(c, 5, 6, 7);
    }
    ppc_ld(c, 8, X_BIAS, RCTX);
    ppc_ld(c, 7, X_TARGET, RCTX);
    ppc_subf(c, RCYC, 8, RCYC);
    ppc_add(c, 6, RCYC, 7);
    ppc_std(c, 6, A_CYC, 5);
    ppc_ld(c, 6, A_INSN, 5);
    ppc_add(c, 6, 6, RCNT);
    ppc_std(c, 6, A_INSN, 5);
    ppc_li(c, 8, 0);
    ppc_std(c, 8, X_BIAS, RCTX);
    if (t2)
    {
        for (r = 0; r < 15; r++) ppc_stw(c, RG(r), A_R(r), 5);
        store_flags(c, 5, 6, 7);
    }
    // returns the instructions run (exitReturn: the state is in memory already)
    exitReturn = c->buf + c->pos;
    ppc_ld(c, 4, X_RUNINSN, RCTX);
    ppc_add(c, 3, RCNT, 4);
    ppc_li(c, 0, 0);
    ppc_std(c, 0, X_RUNINSN, RCTX);
    for (r = 14; r < 32; r++) ppc_ld(c, r, SAVE(r), 1);
    ppc_lwz(c, 0, SAVE_CR, 1);
    if (t2)
    {
        // only cr2-cr4 are non-volatile; single-field moves (the multi-field
        // mtcrf is the slow form on in-order PowerPC cores)
        ppc_mtocrf(c, 0x20, 0);
        ppc_mtocrf(c, 0x10, 0);
        ppc_mtocrf(c, 0x08, 0);
    }
    else
        ppc_mtcrf(c, 0xFF, 0);
    ppc_ld(c, 0, SAVE_LR, 1);
    ppc_mtlr(c, 0);
    ppc_addi(c, 1, 1, FRAME);
    ppc_blr(c);
    // sliceCommon: a boundary exit (cycles >= target). With no bias and
    // sliceOk, the state goes to memory as exitCommon stores it and
    // hds_jit_slice_end runs the system up to this CPU's next run, which goes
    // on from the entry it gives (state reloaded), without the trampoline's
    // return and entry; else exitCommon. Without HDS_JIT_OPT_CHAIN, boundary
    // exits go to exitCommon directly.
    j->sliceAfter = 0;
    if (!(j->opts & HDS_JIT_OPT_CHAIN))
        j->sliceCommon = j->exitCommon;
    else
    {
        j->sliceCommon = c->buf + c->pos;
        ppc_ld(c, 8, X_BIAS, RCTX);
        ppc_cmpdi(c, 1, 8, 0);
        bc_to(c, BO_F, CR_EQ1, j->exitCommon);
        ppc_lwz(c, 8, X_SLICEOK, RCTX);
        ppc_cmpwi(c, 1, 8, 0);
        bc_to(c, BO_T, CR_EQ1, j->exitCommon);
        lptr(c, 5, X_CPU, RCTX);
        ppc_ld(c, 7, X_TARGET, RCTX);
        ppc_add(c, 6, RCYC, 7);
        ppc_std(c, 6, A_CYC, 5);
        ppc_ld(c, 6, A_INSN, 5);
        ppc_add(c, 6, 6, RCNT);
        ppc_std(c, 6, A_INSN, 5);
        ppc_ld(c, 6, X_RUNINSN, RCTX);
        ppc_add(c, 6, 6, RCNT);
        ppc_std(c, 6, X_RUNINSN, RCTX);
        ppc_li(c, RCNT, 0);
        for (r = 0; r < 15; r++) ppc_stw(c, RG(r), A_R(r), 5);
        store_flags(c, 5, 6, 7);
        ppc_mr(c, 3, RCTX);
        call_tramp(j, c, FN(hds_jit_slice_end));
        afterCall = c->buf + c->pos;
        cmpptr0(c, 1, 3);
        bc_to(c, BO_T, CR_EQ1, exitReturn);
        ppc_mtctr(c, 3);
        lptr(c, 6, X_CPU, RCTX);
        for (r = 0; r < 15; r++) ppc_lwz(c, RG(r), A_R(r), 6);
        ppc_lwz(c, 7, A_CPSR, 6);
        flags_to_cr(c, 7, 8);
        ppc_ld(c, 7, A_CYC, 6);
        ppc_ld(c, 5, A_RUNTGT, 6);   // == ctx.target (just stored: not reloaded)
        ppc_subf(c, RCYC, 5, 7);
        ppc_li(c, RLAT, 0);
        ppc_cmpdi(c, 0, RCYC, 0);
        ppc_bctr(c);
        // sliceAfter (HDS_JIT_OPT_INPLACEGEN): the general hook has run in
        // place (hds_jit_slice_end_ip) and the run cannot go on there: the
        // boundary state is stored already (gen_bstate), cpu->cycles is the
        // hook's (not stored again); the count, registers and flags as
        // sliceCommon stores them, then the rest of hds_jit_slice_end
        // (hds_jit_slice_resume) and sliceCommon's own end
        j->sliceAfter = c->buf + c->pos;
        lptr(c, 5, X_CPU, RCTX);
        ppc_ld(c, 6, A_INSN, 5);
        ppc_add(c, 6, 6, RCNT);
        ppc_std(c, 6, A_INSN, 5);
        ppc_ld(c, 6, X_RUNINSN, RCTX);
        ppc_add(c, 6, 6, RCNT);
        ppc_std(c, 6, X_RUNINSN, RCTX);
        ppc_li(c, RCNT, 0);
        for (r = 0; r < 15; r++) ppc_stw(c, RG(r), A_R(r), 5);
        store_flags(c, 5, 6, 7);
        ppc_mr(c, 3, RCTX);
        call_tramp(j, c, FN(hds_jit_slice_resume));
        ppc_b(c, (s32)((const u8 *)afterCall - (const u8 *)(c->buf + c->pos)));
    }
    if (c->overflow) return -1;
    j->pos = c->pos;
    hds_jit_flush_icache(j, j->mem, c->pos * 4);
    return gen_jump_stubs(j);
}

// ---------------------------------------------------------------------------
// Generator state, labels and fixups


#define G_LABELS 2048
#define G_FIXES 4096
#define G_SITES 64

struct GLabel
{
    u8 cold, bound;
    u32 pos;
};

struct GFix
{
    u8 cold;          // where the branch is
    u8 isAbs;
    u32 pos;
    u32 label;
    const u32 *target;
};

struct GSite
{
    u32 pos;          // hot or cold position of the "b"
    u8 cold;
    u32 unlinked;     // label
    JitLink *link;
};

enum { FS_SEQ, FS_N, FS_CR7, FS_MEM };
enum { IL_NONE, IL_STATIC, IL_REG, IL_MEM };
enum { OUT_NONE, OUT_STATIC, OUT_REG };
enum { MODE_NORMAL, MODE_BR, MODE_DYN };
enum { R_CONT, R_END, R_END_COND };

struct G
{
    HdsJit *j;
    HdsArm *cpu;
    HdsPpcCode h, c;
    int arch, thumb;
    u32 isize;
    GLabel lab[G_LABELS];
    u32 nlab;
    GFix fix[G_FIXES];
    u32 nfix;
    GSite site[G_SITES];
    u32 nsite;
    int fail;
    const u8 *code;
    u32 startPc;
    u32 n;                // instructions being compiled (gen_try)
    u32 send;             // HDS_JIT_OPT_SENDLOOP: this STR's loop (send_desc; 0: none)
    int latch;            // codeCached for this block
    // the instruction being compiled
    u32 pc, op, idx;
    int conditional;
    int idleCand;
    s32 pend;
    u32 skip;
    // boundary state before it
    int fs;
    u32 prevPc;
    int il;
    u32 ilReg, ilLat;
    // what it produced
    int dataAccess;
    int out;
    u32 outReg, outLat;
    int fellBack;
    int lrValid, lrValidNext;
    u32 entryLab[HDS_JIT_MAX_INSNS];   // dynamic entry of each instruction (0xFFFFFFFF: none)
    u32 bodyLab[HDS_JIT_MAX_INSNS];    // its body, after the check and the charges (0xFFFFFFFF: no entry)
    JitEntry ent[HDS_JIT_MAX_INSNS];   // its entry's opcode, costs, mask
    u32 lrConst;
    u32 c9;               // ARM9: the instruction's fetch time (its address + 8 / + 4, see hds_arm_int.h)
    int stub;             // generating a shared jump stub (jump_cached: the jump's word in r11)
    int ovCm;             // mem_access_ov: the ARM9 overlap min(c9, 6) taken in the cost (0: none)
    int condMem, condOut; // cond_begin cleared the ARM7 data access bit / the ARM9 latency register
    int wantLat;          // the next mem_access is a word load whose latency produce_word_lat gives (ARM9)
    int latDone;          // ... and mem_access put it into r12 on both of its paths (HDS_JIT_OPT_ALIGNED)
    u32 bsLab[2];         // HDS_JIT_OPT_STUBS: this block's stubs to j->bstate[k] (0xFFFFFFFF: not used yet)
    u32 chkLab;           // HDS_JIT_OPT_INPLACE: the check after boundary_stub's stub (bound by begin; 0xFFFFFFFF: none)
    // HDS_JIT_OPT_PROF: words by part (HDS_JIT_PART_*), counted around the
    // emitters (part_push / part_pop: the innermost part gets the words)
    int partOn;
    u32 partStk[16], partSp, partHp, partCp;
    u32 partH[HDS_JIT_PART_COUNT], partC[HDS_JIT_PART_COUNT];
};

static HdsPpcCode *S(G *g, int cold) { return cold ? &g->c : &g->h; }

// HDS_JIT_OPT_PROF: the words emitted since the last change go to the part on top.
static void part_flush(G *g)
{
    u32 k = g->partSp ? g->partStk[(g->partSp > 16 ? 16 : g->partSp) - 1] : (u32)HDS_JIT_PART_BODY;
    g->partH[k] += g->h.pos - g->partHp;
    g->partC[k] += g->c.pos - g->partCp;
    g->partHp = g->h.pos;
    g->partCp = g->c.pos;
}

static void part_push(G *g, u32 k)
{
    if (!g->partOn) return;
    part_flush(g);
    if (g->partSp < 16) g->partStk[g->partSp] = k;
    g->partSp++;
}

static void part_pop(G *g)
{
    if (!g->partOn) return;
    part_flush(g);
    g->partSp--;
}

// HDS_JIT_OPT_ISEL (instruction selection, see arm_dp_isel)
static int isel_on(const G *g) { return (g->j->opts & HDS_JIT_OPT_ISEL) != 0; }

static u32 newlab(G *g)
{
    if (g->nlab >= G_LABELS)
    {
        g->fail = 1;
        return 0;
    }
    g->lab[g->nlab].bound = 0;
    return g->nlab++;
}

static void bind(G *g, int cold, u32 l)
{
    g->lab[l].cold = (u8)cold;
    g->lab[l].pos = S(g, cold)->pos;
    g->lab[l].bound = 1;
}

static void add_fix(G *g, int cold, u32 label, const u32 *target)
{
    GFix *f;
    if (g->nfix >= G_FIXES)
    {
        g->fail = 1;
        return;
    }
    f = &g->fix[g->nfix++];
    f->cold = (u8)cold;
    f->isAbs = target != 0;
    f->pos = S(g, cold)->pos;
    f->label = label;
    f->target = target;
}

// Conditional branch to a label.
static void bcl(G *g, int cold, u32 bo, u32 bi, u32 label)
{
    add_fix(g, cold, label, 0);
    ppc_put(S(g, cold), (16u << 26) | (bo << 21) | (bi << 16));
}

static void bl_(G *g, int cold, u32 label)
{
    add_fix(g, cold, label, 0);
    ppc_put(S(g, cold), 18u << 26);
}

// The same with the link bit (a call).
static void bll_(G *g, int cold, u32 label)
{
    add_fix(g, cold, label, 0);
    ppc_put(S(g, cold), (18u << 26) | 1u);
}

// HDS_JIT_OPT_INPLACE for this CPU: the shared boundary routine tries the fast
// slice end and comes back (gen_bstate), so its exit stubs are calls.
static int inplace_on(const HdsJit *j)
{
    return (j->opts & HDS_JIT_OPT_INPLACE) && (j->opts & HDS_JIT_OPT_STUBS) && (j->opts & HDS_JIT_OPT_CHAIN) &&
           !(j->opts & HDS_JIT_OPT_PROF) && j->cfg.sliceEndFast;
}

// HDS_JIT_OPT_INPLACEGEN for this CPU: when the fast hook declines, the shared
// boundary routine calls the general one in place too (hds_jit_slice_end_ip).
static int inplace_gen_on(const HdsJit *j)
{
    return inplace_on(j) && (j->opts & HDS_JIT_OPT_INPLACEGEN) && j->sliceAfter;
}

static void babs(G *g, int cold, const u32 *target)
{
    add_fix(g, cold, 0, target);
    ppc_put(S(g, cold), 18u << 26);
}

// callfn from a block (c: its hot or cold part); a direct bl (fixed up
// with the block's layout) when direct_entry allows it.
static void call_g(G *g, HdsPpcCode *c, const void *fn)
{
    // the block lands in [j->mem + j->pos, the end of this CPU's code memory)
    const u32 *e = direct_entry(g->j, fn, g->j->mem + g->j->pos, g->j->mem + g->j->memWords);
    if (!e)
    {
        callfn(c, fn);
        return;
    }
    add_fix(g, c == &g->c, 0, e);
    ppc_put(c, (18u << 26) | 1u);
}

static void flush_pend_to(G *g, int cold)
{
    if (g->pend)
    {
        ppc_addic_(S(g, cold), RCYC, RCYC, g->pend);
        g->pend = 0;
    }
}

static void flush_pend(G *g) { flush_pend_to(g, 0); }

// ---------------------------------------------------------------------------
// Compile-time probes of the bus

// Cost of fetching `addr` as the interpreter's step_one would: `seq` when the
// previous instruction (addr - size) was the last one fetched.
static u32 probe_fetch(G *g, u32 addr, int thumb, int seq, u32 lastFetch)
{
    HdsArm t = *g->cpu;
    t.cycles = 0;
    t.lastFetchAddr = lastFetch;
    t.codeCached = g->latch;
    if (thumb) t.bus.fetch16(&t, addr, seq);
    else t.bus.fetch32(&t, addr, seq);
    return (u32)t.cycles;
}

static u32 fetch_cost(G *g, int seq)
{
    return probe_fetch(g, g->pc, g->thumb, seq, seq ? g->pc - g->isize : HDS_ARM_NO_FETCH);
}

// ARM9: the fetch time the interpreter gives the current instruction (the
// word at its address + 8, Thumb + 4 when that starts a word, else 0).
static u32 code9_cost(G *g)
{
    HdsArm t = *g->cpu;
    u32 a = g->pc + (g->thumb ? 4u : 8u);
    t.codeCached = g->latch;
    if (g->thumb && (a & 2)) return 0;
    return t.bus.codeCost(&t, a, 0);
}

static int compilable(G *g, u32 addr)
{
    u32 avail = 0;
    return g->j->cfg.codeAt(g->j->cfg.user, g->cpu, addr, &avail) != 0 && avail >= 4;
}

// hds_arm_jump's refill fetch for a static target; 0 when the target is not
// in compilable memory (the jump is then left to the dispatcher).
// The codeCached a jump to `target` latches (as hds_arm_jump does).
static int target_latch(const G *g, u32 target)
{
    return g->cpu->puMap && (g->cpu->puMap[target >> 12] & HDS_PU_ICACHE);
}

static int refill_cost(G *g, u32 target, int tthumb, u32 *cost)
{
    HdsArm t = *g->cpu;
    u32 a = target & (tthumb ? ~1u : ~3u), size = tthumb ? 2u : 4u;
    if (!compilable(g, a) || !compilable(g, a + size)) return 0;
    t.cycles = 0;
    t.codeCached = target_latch(g, target);
    t.lastFetchAddr = g->pc;   // set by step_one for the branch itself
    if (tthumb) t.cpsr |= HDS_PSR_T;
    else t.cpsr &= ~HDS_PSR_T;
    if (g->arch == 5)
    {
        // hds_arm_jump's two refill fetches (Thumb: one when the target starts a word)
        *cost = t.bus.codeCost(&t, a & ~3u, 1) + (!tthumb ? t.bus.codeCost(&t, a + 4, 0) : (a & 2) ? t.bus.codeCost(&t, a + 2, 0) : 0);
        return 1;
    }
    if (tthumb) t.bus.fetch16(&t, a + size, 1);
    else t.bus.fetch32(&t, a + size, 1);
    *cost = (u32)t.cycles;
    return 1;
}

// ---------------------------------------------------------------------------
// Instruction boundaries

// Interlock read mask of the current opcode (bit r: it reads register r).
static u32 read_mask(G *g)
{
    u32 m = 0, r;
    for (r = 0; r < 16; r++)
        if (g->thumb ? hds_thumb_reads_reg(g->op, r) : hds_arm_reads_reg(g->op, r)) m |= 1u << r;
    return m;
}

// The interpreter's state at the boundary before the current instruction,
// reached without a branch (r15, lastFetchAddr, branched, interlock) to
// memory (into c; clobbers r3, r4).
static void boundary_state(G *g, HdsPpcCode *c)
{
    lptr(c, 3, X_CPU, RCTX);
    li32(c, 4, g->pc + 2 * g->isize);
    ppc_stw(c, 4, A_R(15), 3);
    switch (g->fs)
    {
    case FS_SEQ: li32(c, 4, g->prevPc); ppc_stw(c, 4, A_LAST, 3); break;
    case FS_N: ppc_li(c, 4, -1); ppc_stw(c, 4, A_LAST, 3); break;
    case FS_CR7:
        li32(c, 4, g->prevPc);
        ppc_bc(c, BO_F, CR_DN, 8);
        ppc_li(c, 4, -1);
        ppc_stw(c, 4, A_LAST, 3);
        break;
    default: break;
    }
    ppc_li(c, 4, 0);
    ppc_stw(c, 4, A_BR, 3);
    if (g->il == IL_STATIC)
    {
        ppc_li(c, 4, (s32)g->ilLat);
        ppc_stw(c, 4, A_ILC, 3);
        ppc_li(c, 4, (s32)g->ilReg);
        ppc_stw(c, 4, A_ILR, 3);
    }
    else if (g->il == IL_REG)
    {
        ppc_stw(c, RLAT, A_ILC, 3);
        ppc_li(c, 4, (s32)g->ilReg);
        ppc_stw(c, 4, A_ILR, 3);
    }
}

// HDS_JIT_OPT_STUBS: the boundary before the current instruction as a
// descriptor for the shared routine (gen_bstate): index (bits 0-5), fetch
// state (6-8: FS_SEQ, FS_N, FS_CR7, FS_MEM, 4 = after a taken branch),
// interlock (9-10: IL_NONE, IL_STATIC, IL_REG; IL_MEM stores nothing, as
// IL_NONE), its register (11-14) and static latency - 1 (15). 0 when it
// does not fit (the stub is then written out).
static int bstate_desc(const G *g, int br, s32 *d)
{
    u32 fs = br ? 4u : (u32)g->fs, il = br ? (u32)IL_NONE : (u32)g->il, v;
    if (!(g->j->opts & HDS_JIT_OPT_STUBS) || g->stub || g->idx > 63 || !g->j->bstate[0][g->thumb] || !g->j->bstate[1][g->thumb])
        return 0;
    if (il == IL_MEM) il = IL_NONE;
    if (il == IL_STATIC && g->ilLat != 1 && g->ilLat != 2) return 0;
    if (il != IL_NONE && g->ilReg > 15) return 0;
    v = g->idx | fs << 6 | il << 9 | (il != IL_NONE ? g->ilReg << 11 : 0) | (il == IL_STATIC ? (g->ilLat - 1) << 15 : 0);
    *d = (s32)(s16)v;
    return 1;
}

// HDS_JIT_OPT_STUBS: the label of this block's stub k (bound at the block's
// end, gen_try: the block's first pc in r5, then j->bstate[k][thumb]).
static u32 block_stub(G *g, int k)
{
    if (g->bsLab[k] == 0xFFFFFFFFu) g->bsLab[k] = newlab(g);
    return g->bsLab[k];
}

// Exit stub for the boundary before the current instruction.
static u32 boundary_stub_p(G *g, int mode);
static u32 boundary_stub(G *g, int mode)
{
    u32 r;
    part_push(g, HDS_JIT_PART_STUB);
    r = boundary_stub_p(g, mode);
    part_pop(g);
    return r;
}
static u32 boundary_stub_p(G *g, int mode)
{
    HdsPpcCode *c = &g->c;
    u32 l = newlab(g);
    s32 d;
    bind(g, 1, l);
    g->chkLab = 0xFFFFFFFFu;
    if (mode != MODE_DYN && bstate_desc(g, mode == MODE_BR, &d))
    {
        // the state and the count from the descriptor (gen_bstate)
        ppc_li(c, 4, d);
        if (inplace_on(g->j))
        {
            // HDS_JIT_OPT_INPLACE: called; it returns here when the next run
            // goes on in place: to this boundary's check again
            bll_(g, 1, block_stub(g, 0));
            g->chkLab = newlab(g);
            bl_(g, 1, g->chkLab);
        }
        else
            bl_(g, 1, block_stub(g, 0));
        return l;
    }
    if (mode == MODE_BR)
    {
        lptr(c, 3, X_CPU, RCTX);
        li32(c, 4, g->pc + 2 * g->isize);
        ppc_stw(c, 4, A_R(15), 3);
        ppc_li(c, 4, -1);
        ppc_stw(c, 4, A_LAST, 3);
        ppc_li(c, 4, 1);
        ppc_stw(c, 4, A_BR, 3);
    }
    else if (mode == MODE_NORMAL)
        boundary_state(g, c);
    if (g->idx) ppc_addi(c, RCNT, RCNT, (s32)g->idx);
    babs(g, 1, g->j->sliceCommon);
    return l;
}

// The check, fetch and interlock part of an instruction.
// entry: a label bound where this check starts (cold); cntAdjust: added to
// the instruction count there (an entry at instruction i starts at -i, as
// every exit adds its instruction index).
static void begin_p(G *g, int cold, int mode, u32 entry, s32 cntAdjust);
static void begin(G *g, int cold, int mode, u32 entry, s32 cntAdjust)
{
    part_push(g, (mode == MODE_DYN ? HDS_JIT_PART_STUB : HDS_JIT_PART_CHECK));
    begin_p(g, cold, mode, entry, cntAdjust);
    part_pop(g);
}
static void begin_p(G *g, int cold, int mode, u32 entry, s32 cntAdjust)
{
    HdsPpcCode *c = S(g, cold);
    u32 stub = boundary_stub(g, mode);
    if (entry != 0xFFFFFFFFu) bind(g, cold, entry);   // after the stub when both are cold
    if (cntAdjust) ppc_addi(c, RCNT, RCNT, cntAdjust);
    int fs = mode == MODE_BR ? FS_N : mode == MODE_DYN ? FS_MEM : g->fs;
    int il = g->arch != 5 ? IL_NONE : mode == MODE_BR ? IL_NONE : mode == MODE_DYN ? IL_MEM : g->il;
    u32 costS = g->arch == 5 ? 0 : fetch_cost(g, 1), costN = g->arch == 5 ? 0 : fetch_cost(g, 0);
    u32 mask;
    if (g->chkLab != 0xFFFFFFFFu) bind(g, cold, g->chkLab);   // (HDS_JIT_OPT_INPLACE: where the stub resumes)
    bcl(g, cold, BO_F, CR_LT0, stub);
    if (g->idleCand) ppc_mr(c, 11, RCYC);
    // ARM9: the fetch time is the instruction's end (g->c9, added after its body)
    if (g->arch == 5) fs = FS_SEQ;
    switch (fs)
    {
    case FS_SEQ: g->pend += (s32)costS; break;
    case FS_N: g->pend += (s32)costN; break;
    case FS_CR7:
        g->pend += (s32)costS;
        if (costN != costS)
        {
            flush_pend_to(g, cold);
            ppc_bc(c, BO_F, CR_DN, 8);
            ppc_addic_(c, RCYC, RCYC, (s32)costN - (s32)costS);
        }
        break;
    default:
        if (costN == costS) g->pend += (s32)costS;
        else
        {
            flush_pend_to(g, cold);
            lptr(c, 3, X_CPU, RCTX);
            ppc_lwz(c, 4, A_LAST, 3);
            li32(c, 5, g->pc - g->isize);
            ppc_cmpw(c, 1, 4, 5);
            ppc_li(c, 6, (s32)costN);
            ppc_bc(c, BO_F, CR_EQ1, 8);
            ppc_li(c, 6, (s32)costS);
            ppc_add_(c, RCYC, RCYC, 6);
        }
        break;
    }
    mask = read_mask(g);
    switch (il)
    {
    case IL_STATIC:
        if ((mask >> g->ilReg) & 1) g->pend += (s32)g->ilLat;
        break;
    case IL_REG:
        if ((mask >> g->ilReg) & 1)
        {
            flush_pend_to(g, cold);
            ppc_add_(c, RCYC, RCYC, RLAT);
        }
        break;
    case IL_MEM:
    {
        flush_pend_to(g, cold);
        lptr(c, 3, X_CPU, RCTX);
        ppc_lwz(c, 4, A_ILC, 3);
        u32 none = newlab(g);
        ppc_cmpwi(c, 1, 4, 0);
        bcl(g, cold, BO_T, CR_EQ1, none);
        ppc_li(c, 5, 0);
        ppc_stw(c, 5, A_ILC, 3);
        ppc_lwz(c, 6, A_ILR, 3);
        ppc_li32u(c, 7, mask);
        ppc_srw(c, 7, 7, 6);
        ppc_rlwinm(c, 7, 7, 0, 31, 31);
        ppc_cmpwi(c, 1, 7, 0);
        ppc_bc(c, BO_T, CR_EQ1, 8);
        ppc_add_(c, RCYC, RCYC, 4);
        bind(g, cold, none);
        break;
    }
    default: break;
    }
    if (mode != MODE_NORMAL) flush_pend_to(g, cold);
}

// ---------------------------------------------------------------------------
// Exits

static JitLink *new_site(G *g, int cold, u32 key, int latch, int kind)
{
    JitLink *l = hds_jit_new_links(g->j, 1);
    GSite *s;
    if (!l || g->nsite >= G_SITES)
    {
        g->fail = 1;
        return 0;
    }
    l->key = key;
    l->latch = latch;
    l->kind = kind;
    s = &g->site[g->nsite++];
    s->cold = (u8)cold;
    s->pos = S(g, cold)->pos;
    s->unlinked = newlab(g);
    s->link = l;
    bl_(g, cold, s->unlinked);
    return l;
}

// A jump to the value in vreg (JIT_EXIT_JUMP, _BX, _LOADPC) through the jump
// cache (hds_jit_int.h): on a hit, what the dispatcher would do (hds_arm_jump
// then the entry its lookup gives), else to `miss`. Clobbers r0, r3-r6,
// r8-r10, cr0, cr1 (vreg is r7, r11 or a guest register).
static void jump_cached(G *g, u32 kind, u32 vreg, u32 miss)
{
    HdsPpcCode *h = &g->h;
    int dynThumb = kind == JIT_EXIT_BX || ((kind == JIT_EXIT_LOADPC || kind == JIT_EXIT_LOADPC_M) && g->arch == 5);
    int pu = g->cpu->puMap != 0;
    int early = (g->j->opts & HDS_JIT_OPT_JUMPEARLY) != 0;
    int brEnt = (g->j->opts & HDS_JIT_OPT_ENTRY) != 0;
    lptr(h, 3, X_CPU, RCTX);
    if ((kind == JIT_EXIT_LOADPC || kind == JIT_EXIT_LOADPC_M) && g->arch == 5)
    {
        // hds_arm_load_pc: no interworking when CP15 control bit 15 is set (left to the dispatcher)
        ppc_lwz(h, 8, A_CP15CTL, 3);
        ppc_andi_(h, 8, 8, 0x8000);
        bcl(g, 0, BO_F, CR_EQ1 - 4, miss);   // bne cr0
    }
    // r5 = Thumb, r6 = the target (aligned), r4 = key
    if (dynThumb)
    {
        ppc_andi_(h, 5, vreg, 1);
        ppc_rlwinm(h, 6, vreg, 0, 0, 30);
        ppc_bc(h, BO_F, CR_EQ1 - 4, 8);      // Thumb: bit 0 only
        ppc_rlwinm(h, 6, vreg, 0, 0, 29);
        ppc_or(h, 4, 6, 5);
    }
    else
    {
        ppc_rlwinm(h, 6, vreg, 0, 0, g->thumb ? 30 : 29);
        if (g->thumb) ppc_ori(h, 4, 6, 1);
        else ppc_mr(h, 4, 6);
    }
    if (g->arch == 5 && (dynThumb || g->thumb))
    {
        // a Thumb target in the jump's own word: the dispatcher's
        ppc_rlwinm(h, 8, 6, 0, 0, 29);
        if (g->stub) ppc_cmplw(h, 1, 8, 11);   // the site's word, in r11
        else
        {
            li32(h, 9, g->pc & ~3u);
            ppc_cmplw(h, 1, 8, 9);
        }
        bcl(g, 0, BO_T, CR_EQ1, miss);
    }
    // the entry: key, then the latch the jump makes
    lptr(h, 9, X_JMP, RCTX);
    if (g->j->opts & HDS_JIT_OPT_JMPHASH)
    {
        // jit_jmp_index: ((key ^ key >> 12) >> 1) & (JIT_JMP - 1), times 16
        ppc_rlwinm(h, 10, 4, 20, 12, 31);
        ppc_xor(h, 10, 10, 4);
        ppc_rlwinm(h, 8, 10, 3, 32 - 4 - JIT_JMP_BITS, 27);
    }
    else ppc_rlwinm(h, 8, 4, 3, 32 - 4 - JIT_JMP_BITS, 27);   // ((key >> 1) & (JIT_JMP - 1)) * 16
    ppc_add(h, 9, 9, 8);
    ppc_lwz(h, 10, 0, 9);
    ppc_cmplw(h, 1, 10, 4);
    bcl(g, 0, BO_F, CR_EQ1, miss);
    if (early)
    {
        // the entry to ctr now (r4, the key, is free from here), well before
        // the bctr: on in-order PowerPC a bctr right after its mtctr is not
        // predicted (a miss after this leaves ctr changed: not live there)
#if defined(HDS_JIT_ABI_XBOX)
        ppc_lwz(h, 4, 12, 9);
#else
        ppc_ld(h, 4, 8, 9);
#endif
        ppc_mtctr(h, 4);
    }
    ppc_lwz(h, 0, 4, 9);
    if (pu)
    {
        lptr(h, 10, A_PUMAP, 3);
        ppc_rlwinm(h, 8, 6, 20, 12, 31);
        ppc_lbzx(h, 10, 10, 8);
        ppc_rlwinm(h, 10, 10, 26, 31, 31);   // HDS_PU_ICACHE (0x40)
    }
    else
        ppc_li(h, 10, 0);
    ppc_rlwinm(h, 8, 0, 16, 24, 31);
    ppc_cmplw(h, 1, 8, 10);
    bcl(g, 0, BO_F, CR_EQ1, miss);
    // hit: hds_arm_jump's state and refill. HDS_JIT_OPT_ENTRY: the entry is
    // the target block's branch entry, whose check (and its exit stub, which
    // stores r15, lastFetchAddr and branched as below) follows the refill.
    if (pu) ppc_stw(h, 10, A_LATCH, 3);
    if (dynThumb)
    {
        ppc_lwz(h, 8, A_CPSR, 3);
        ppc_rlwimi(h, 8, 5, 5, 26, 26);
        ppc_stw(h, 8, A_CPSR, 3);
    }
    if (!brEnt)
    {
        if (dynThumb)
        {
            ppc_rlwinm(h, 8, 5, 2, 0, 29);       // 4 * Thumb
            ppc_subf(h, 8, 8, 6);
            ppc_addi(h, 8, 8, 8);
        }
        else
            ppc_addi(h, 8, 6, g->thumb ? 4 : 8);
        ppc_stw(h, 8, A_R(15), 3);
        ppc_li(h, 8, -1);
        ppc_stw(h, 8, A_LAST, 3);
        ppc_li(h, 8, 1);
        ppc_stw(h, 8, A_BR, 3);
    }
    ppc_rlwinm(h, 8, 0, 0, 16, 31);
    ppc_add_(h, RCYC, RCYC, 8);
    if (kind == JIT_EXIT_LOADPC_M)
    {
        // hds_arm9_ldm_pc_done: c = the refill's last fetch (meta >> 24), d =
        // cpu->dataCycles; cycles += c + d - min(c, d, 6)
        ppc_rlwinm(h, 8, 0, 8, 24, 31);
        ppc_lwz(h, 5, A_DATA, 3);
        ppc_li(h, 4, 0);
        ppc_stw(h, 4, A_DATA, 3);
        ppc_add(h, 6, 8, 5);              // c + d (r9, the cache entry, is still needed)
        ppc_subf(h, 4, 5, 8);             // c - d
        ppc_srawi(h, 10, 4, 31);
        ppc_and(h, 4, 4, 10);
        ppc_add(h, 4, 5, 4);              // min(c, d)
        ppc_addi(h, 4, 4, -6);
        ppc_srawi(h, 10, 4, 31);
        ppc_and(h, 4, 4, 10);
        ppc_addi(h, 4, 4, 6);             // min(c, d, 6)
        ppc_subf(h, 6, 4, 6);
        ppc_add_(h, RCYC, RCYC, 6);
    }
    // target reached: leave with the jump done (the dispatcher's loop ends there too)
    if (!brEnt)
    {
        u32 out = newlab(g);
        bcl(g, 0, BO_F, CR_LT0, out);
        bind(g, 1, out);
        babs(g, 1, g->j->sliceCommon);
    }
    if (!early)
    {
#if defined(HDS_JIT_ABI_XBOX)
        ppc_lwz(h, 9, 12, 9);
#else
        ppc_ld(h, 9, 8, 9);
#endif
        ppc_mtctr(h, 9);
    }
    ppc_bctr(h);
}

// Leaves through the dispatcher, which completes the jump (kind, value in
// vreg), unless the jump cache has the target.
// ARM9 instructions that only jump (hds_arm.cpp arm9_only_jumps / thumb9_only_jumps).
static int only_jumps9(const G *g)
{
    u32 op = g->op;
    if (g->thumb) return (op & 0xF000) == 0xD000 || (op & 0xE000) == 0xE000 || (op & 0xFF00) == 0x4700;
    return (op & 0x0E000000u) == 0x0A000000u || (op & 0x0FFFFFD0u) == 0x012FFF10u || (op & 0x0F000000u) == 0x0F000000u;
}

static void exit_dyn_p(G *g, u32 kind, u32 vreg);
static void exit_dyn(G *g, u32 kind, u32 vreg)
{
    part_push(g, HDS_JIT_PART_EXIT);
    exit_dyn_p(g, kind, vreg);
    part_pop(g);
}
static void exit_dyn_p(G *g, u32 kind, u32 vreg)
{
    HdsPpcCode *h = &g->h, *c = h;
    // ARM9: an instruction that jumps without being a branch pays its fetch
    // time before the refill (an LDM / POP: after it, JIT_EXIT_LOADPC_M)
    if (g->arch == 5 && kind != JIT_EXIT_LOADPC_M && !only_jumps9(g)) g->pend += (s32)g->c9;
    flush_pend(g);
    ppc_addi(h, RCNT, RCNT, (s32)g->idx + 1);
    if (kind != JIT_EXIT_ALUPC_S && (g->j->opts & HDS_JIT_OPT_JUMPCACHE))
    {
        u32 miss = newlab(g);
        const u32 *stub = jump_stub(g->j, kind, g->thumb);
        if (stub)
        {
            // the shared copy of jump_cached (gen_jump_stubs): the value in
            // r7, the jump's word in r11; it returns on a miss
            int dynThumb = kind == JIT_EXIT_BX || ((kind == JIT_EXIT_LOADPC || kind == JIT_EXIT_LOADPC_M) && g->arch == 5);
            if (vreg != 7) ppc_mr(h, 7, vreg);
            vreg = 7;
            if (g->arch == 5 && (dynThumb || g->thumb)) li32(h, 11, g->pc & ~3u);
            add_fix(g, 0, 0, stub);
            ppc_put(h, (18u << 26) | 1u);   // bl
            bl_(g, 0, miss);
        }
        else jump_cached(g, kind, vreg, miss);
        bind(g, 1, miss);
        c = &g->c;
    }
    lptr(c, 3, X_CPU, RCTX);
    li32(c, 4, g->pc);
    ppc_stw(c, 4, A_LAST, 3);
    ppc_stw(c, vreg, X_VALUE, RCTX);
    ppc_li(c, 4, (s32)kind);
    ppc_stw(c, 4, X_KIND, RCTX);
    babs(g, c == &g->c, g->j->exitCommon);
}

// The unlinked side of a link site: tells the dispatcher which exit it was.
static void site_unlinked_p(G *g, JitLink *l, u32 label, int brState, u32 target, int tthumb);
static void site_unlinked(G *g, JitLink *l, u32 label, int brState, u32 target, int tthumb)
{
    part_push(g, HDS_JIT_PART_UNLINKED);
    site_unlinked_p(g, l, label, brState, target, tthumb);
    part_pop(g);
}
static void site_unlinked_p(G *g, JitLink *l, u32 label, int brState, u32 target, int tthumb)
{
    HdsPpcCode *c = &g->c;
    bind(g, 1, label);
    if (brState && (g->j->opts & HDS_JIT_OPT_STUBS) && g->j->unlBr)
    {
        // the state from the link's key (gen_unl_br)
        liptr(c, 4, l);
        babs(g, 1, g->j->unlBr);
        return;
    }
    if (brState)
    {
        lptr(c, 3, X_CPU, RCTX);
        li32(c, 4, target + (tthumb ? 4u : 8u));
        ppc_stw(c, 4, A_R(15), 3);
        ppc_li(c, 4, -1);
        ppc_stw(c, 4, A_LAST, 3);
        ppc_li(c, 4, 1);
        ppc_stw(c, 4, A_BR, 3);
    }
    liptr(c, 4, l);
    sptr(c, 4, X_LINK, RCTX);
    babs(g, 1, g->j->exitCommon);
}

// Taken branch to a static target (the instruction's other costs pending).
static void jump_static_p(G *g, u32 target, int tthumb);
static void jump_static(G *g, u32 target, int tthumb)
{
    part_push(g, HDS_JIT_PART_EXIT);
    jump_static_p(g, target, tthumb);
    part_pop(g);
}
static void jump_static_p(G *g, u32 target, int tthumb)
{
    HdsPpcCode *h = &g->h;
    u32 cost;
    JitLink *l;
    int latch = target_latch(g, target);
    if (!refill_cost(g, target, tthumb, &cost))
    {
        li32(h, 7, target | (tthumb ? 1u : 0u));
        exit_dyn(g, tthumb != g->thumb ? JIT_EXIT_BX : JIT_EXIT_JUMP, 7);
        return;
    }
    target &= tthumb ? ~1u : ~3u;
    g->pend += (s32)cost;
    flush_pend(g);
    if (latch != g->latch)
    {
        lptr(h, 3, X_CPU, RCTX);
        ppc_li(h, 4, latch);
        ppc_stw(h, 4, A_LATCH, 3);
    }
    if (tthumb != g->thumb)
    {
        lptr(h, 3, X_CPU, RCTX);
        ppc_lwz(h, 4, A_CPSR, 3);
        if (tthumb) ppc_ori(h, 4, 4, HDS_PSR_T);
        else ppc_rlwinm(h, 4, 4, 0, 27, 25);   // clear bit 5
        ppc_stw(h, 4, A_CPSR, 3);
    }
    if (g->idleCand && target == g->pc && tthumb == g->thumb)
    {
        // hds_arm_run's idle skip: the remaining turns up to the target at once
        u32 no = newlab(g), skip = newlab(g);
        bcl(g, 0, BO_F, CR_LT0, no);
        lptr(h, 3, X_CPU, RCTX);
        ppc_lwz(h, 4, A_IRQ, 3);
        ppc_cmpwi(h, 1, 4, 0);
        bcl(g, 0, BO_T, CR_EQ1, skip);
        ppc_lwz(h, 4, A_CPSR, 3);
        ppc_rlwinm(h, 4, 4, 0, 24, 24);
        ppc_cmpwi(h, 1, 4, 0);
        bcl(g, 0, BO_T, CR_EQ1, no);
        bind(g, 0, skip);
        ppc_subf(h, 5, 11, RCYC);       // cost of the turn
        ppc_neg(h, 6, RCYC);            // target - cycles
        ppc_add(h, 6, 6, 5);
        ppc_addi(h, 6, 6, -1);
        ppc_divd(h, 7, 6, 5);           // turns skipped
        ppc_mulld(h, 8, 7, 5);
        ppc_add(h, RCYC, RCYC, 8);
        ppc_add(h, RCNT, RCNT, 7);
        ppc_cmpdi(h, 0, RCYC, 0);
        bind(g, 0, no);
    }
    ppc_addi(h, RCNT, RCNT, (s32)g->idx + 1);
    {
        u32 lab;
        l = new_site(g, 0, target | (tthumb ? 1u : 0u), latch, 0);
        if (!l) return;
        lab = g->site[g->nsite - 1].unlinked;
        site_unlinked(g, l, lab, 1, target, tthumb);
    }
}

static int idle_candidate(const G *g);

// HDS_JIT_OPT_ENTRY: takes back what begin(MODE_NORMAL) charged for the
// current instruction (into c, right after it: cr7 and r12 unchanged).
static void undo_begin(G *g, HdsPpcCode *c)
{
    u32 costS = g->arch == 5 ? 0 : fetch_cost(g, 1), costN = g->arch == 5 ? 0 : fetch_cost(g, 0);
    u32 mask = read_mask(g);
    int fs = g->arch == 5 ? FS_SEQ : g->fs, il = g->arch != 5 ? IL_NONE : g->il;
    s32 st = 0;
    switch (fs)
    {
    case FS_SEQ: st += (s32)costS; break;
    case FS_N: st += (s32)costN; break;
    case FS_CR7:
        st += (s32)costS;
        if (costN != costS)
        {
            ppc_bc(c, BO_F, CR_DN, 8);
            ppc_addi(c, RCYC, RCYC, (s32)costS - (s32)costN);
        }
        break;
    default: break;
    }
    if (il == IL_STATIC && ((mask >> g->ilReg) & 1)) st += (s32)g->ilLat;
    if (il == IL_REG && ((mask >> g->ilReg) & 1)) ppc_subf(c, RCYC, RLAT, RCYC);
    if (st) ppc_addi(c, RCYC, RCYC, -st);
}

// HDS_JIT_OPT_ENTRY: the end of a block without a branch, as if the block
// went on: the next instruction's check (its exit stub stores the boundary
// state) and its fetch and interlock charges, then a link site to that
// instruction's body in the block that has it (JIT_LINK_BODY: linked only to
// an entry with the opcode read here, so the charges are that entry's).
// Unlinked: the charges taken back and the boundary state stored, as the
// interpreter has them there. 0 (nothing emitted) when the state is only in
// memory (an interpreted instruction before) or the next instruction cannot
// be read.
static int exit_fallthrough_body(G *g)
{
    HdsPpcCode *h = &g->h, *c = &g->c;
    const u8 *p;
    u32 avail = 0, op, lab;
    JitLink *l;
    if (g->fs == FS_MEM || g->il == IL_MEM) return 0;
    p = g->j->cfg.codeAt(g->j->cfg.user, g->cpu, g->pc, &avail);
    if (!p || avail < g->isize) return 0;
    op = g->thumb ? hds_load_le16(p) : hds_load_le32(p);
    flush_pend(g);
    g->op = op;
    g->idleCand = idle_candidate(g);
    begin(g, 0, MODE_NORMAL, 0xFFFFFFFFu, 0);
    flush_pend(g);
    ppc_addi(h, RCNT, RCNT, (s32)g->idx);   // (the site's word before: patched while linked)
    l = new_site(g, 0, g->pc | (u32)g->thumb, g->latch, JIT_LINK_BODY);
    if (!l) return 1;
    l->op = op;
    l->cnt = g->idx;
    lab = g->site[g->nsite - 1].unlinked;
    part_push(g, HDS_JIT_PART_UNLINKED);
    bind(g, 1, lab);
    undo_begin(g, c);
    {
        s32 d;
        if (bstate_desc(g, 0, &d))
        {
            // the state from the descriptor, the link in r6 (gen_bstate)
            ppc_li(c, 4, d);
            liptr(c, 6, l);
            bl_(g, 1, block_stub(g, 1));
            part_pop(g);
            return 1;
        }
    }
    boundary_state(g, c);
    liptr(c, 4, l);
    sptr(c, 4, X_LINK, RCTX);
    babs(g, 1, g->j->exitCommon);
    part_pop(g);
    return 1;
}

// End of block without a branch: boundary state, then a link site to the
// next block's dynamic entry (HDS_JIT_OPT_ENTRY: exit_fallthrough_body
// first). g->pc / idx: the next instruction.
static void exit_fallthrough_p(G *g);
static void exit_fallthrough(G *g)
{
    part_push(g, HDS_JIT_PART_EXIT);
    exit_fallthrough_p(g);
    part_pop(g);
}
static void exit_fallthrough_p(G *g)
{
    HdsPpcCode *h = &g->h;
    JitLink *l;
    if ((g->j->opts & HDS_JIT_OPT_ENTRY) && exit_fallthrough_body(g)) return;
    flush_pend(g);
    boundary_state(g, h);
    ppc_addi(h, RCNT, RCNT, (s32)g->idx);
    l = new_site(g, 0, g->pc | (u32)g->thumb, g->latch, JIT_LINK_DYN);
    if (!l) return;
    site_unlinked(g, l, g->site[g->nsite - 1].unlinked, 0, 0, 0);
}

// ---------------------------------------------------------------------------
// Interpreter fallback (one instruction; its condition checked by the helper)

static void fallback_p(G *g);
static void fallback(G *g)
{
    part_push(g, HDS_JIT_PART_FALLBACK);
    fallback_p(g);
    part_pop(g);
}
static void fallback_p(G *g)
{
    HdsPpcCode *h = &g->h;
    u32 r, out = newlab(g);
    flush_pend(g);
    if ((g->j->opts & HDS_JIT_OPT_STUBS) && !g->stub && g->j->fbThunk[g->thumb])
    {
        // the shared rest (gen_fb_thunk): the opcode in r4, r15 in r10
        ppc_li32u(h, 4, g->op);
        li32(h, 10, g->pc + 2 * g->isize);
        add_fix(g, 0, 0, g->j->fbThunk[g->thumb]);
        ppc_put(h, (18u << 26) | 1u);   // bl
        bcl(g, 0, BO_F, CR_EQ1, out);
        bind(g, 1, out);
        ppc_addi(&g->c, RCNT, RCNT, (s32)g->idx + 1);
        babs(g, 1, g->j->exitCommon);
        g->fellBack = 1;
        return;
    }
    lptr(h, 3, X_CPU, RCTX);
    li32(h, 4, g->pc + 2 * g->isize);
    ppc_stw(h, 4, A_R(15), 3);
    for (r = 0; r < 15; r++) ppc_stw(h, RG(r), A_R(r), 3);
    store_flags(h, 3, 5, 6);
    ppc_ld(h, 7, X_TARGET, RCTX);
    ppc_add(h, 7, RCYC, 7);
    ppc_ld(h, 8, X_BIAS, RCTX);
    ppc_subf(h, 7, 8, 7);
    ppc_std(h, 7, A_CYC, 3);
    ppc_li32u(h, 4, g->op);
    call_g(g, h, g->thumb ? FN(hds_jit_fallback_thumb) : FN(hds_jit_fallback_arm));
    ppc_mr(h, RLAT, 3);
    lptr(h, 3, X_CPU, RCTX);
    for (r = 0; r < 15; r++) ppc_lwz(h, RG(r), A_R(r), 3);
    ppc_lwz(h, 5, A_CPSR, 3);
    flags_to_cr(h, 5, 6);
    ppc_ld(h, 6, A_CYC, 3);
    ppc_ld(h, 7, X_TARGET, RCTX);
    ppc_subf(h, RCYC, 7, 6);
    ppc_ld(h, 7, X_BIAS, RCTX);
    ppc_add(h, RCYC, RCYC, 7);
    ppc_cmpdi(h, 0, RCYC, 0);
    ppc_cmpwi(h, 1, RLAT, 0);
    bcl(g, 0, BO_F, CR_EQ1, out);
    // leave: everything is in memory already (r15, lastFetchAddr, interlock)
    bind(g, 1, out);
    ppc_addi(&g->c, RCNT, RCNT, (s32)g->idx + 1);
    babs(g, 1, g->j->exitCommon);
    g->fellBack = 1;
}

// ---------------------------------------------------------------------------
// Memory accesses

enum { M_LD32, M_LD32R, M_LD16, M_LDS16, M_LD8, M_LDS8, M_ST32, M_ST16, M_ST8 };

static const void *mem_helper(int kind)
{
    switch (kind)
    {
    case M_LD32: return FN(hds_jit_rd32);
    case M_LD32R: return FN(hds_jit_rd32_rot);
    case M_LD16: return FN(hds_jit_rd16);
    case M_LDS16: return FN(hds_jit_rds16);
    case M_LD8: return FN(hds_jit_rd8);
    case M_LDS8: return FN(hds_jit_rds8);
    case M_ST32: return FN(hds_jit_wr32);
    case M_ST16: return FN(hds_jit_wr16);
    default: return FN(hds_jit_wr8);
    }
}

static s32 keep_slot(u32 r) { return SLOT(r == 7 ? 0 : r == 8 ? 1 : r == 10 ? 2 : 3); }

// cycles to memory before a C call (r9 = cpu after it; clobbers r10, r11).
static void sync_out(G *g, HdsPpcCode *c)
{
    lptr(c, 9, X_CPU, RCTX);
    li32(c, 10, g->pc + 2 * g->isize);
    ppc_stw(c, 10, A_R(15), 9);
    ppc_ld(c, 10, X_TARGET, RCTX);
    ppc_add(c, 10, RCYC, 10);
    ppc_ld(c, 11, X_BIAS, RCTX);
    ppc_subf(c, 10, 11, 10);
    ppc_std(c, 10, A_CYC, 9);
}

// ... and back (cr0 valid again).
static void sync_in(HdsPpcCode *c)
{
    lptr(c, 9, X_CPU, RCTX);
    ppc_ld(c, 10, A_CYC, 9);
    ppc_ld(c, 11, X_TARGET, RCTX);
    ppc_subf(c, RCYC, 11, 10);
    ppc_ld(c, 11, X_BIAS, RCTX);
    ppc_add(c, RCYC, RCYC, 11);
    ppc_cmpdi(c, 0, RCYC, 0);
}

// sync_in when register t already holds ctx.target (just stored): reading it back from memory would be a
// load-hit-store on Xenon. Leaves r11 as sync_in does; r10 is not the cycle count here (scratch either way).
static void sync_in_tgt(HdsPpcCode *c, u32 t)
{
    lptr(c, 9, X_CPU, RCTX);
    ppc_ld(c, 11, A_CYC, 9);
    ppc_subf(c, RCYC, t, 11);
    ppc_ld(c, 11, X_BIAS, RCTX);
    ppc_add(c, RCYC, RCYC, 11);
    ppc_cmpdi(c, 0, RCYC, 0);
}

static void mem_slow(G *g, HdsPpcCode *c, int kind, u32 A, u32 D, int seq, u32 keep);

// ARM9 LDR word latency into r12: 1 when the address in A is aligned, else 2.
static void word_lat(HdsPpcCode *c, u32 A)
{
    ppc_rlwinm(c, RLAT, A, 0, 30, 31);
    ppc_addi(c, RLAT, RLAT, 7);
    ppc_rlwinm(c, RLAT, RLAT, 30, 2, 31);
}

// One data access. A: address (r10 or r11); D: destination (load) or value
// (store), never r3-r6 or r9; keep: mask of r7/r8/r10/r11 still needed after.
static void mem_access_p(G *g, int kind, u32 A, u32 D, int seq, u32 keep);
static void mem_access(G *g, int kind, u32 A, u32 D, int seq, u32 keep)
{
    part_push(g, HDS_JIT_PART_MEM);
    mem_access_p(g, kind, A, D, seq, keep);
    part_pop(g);
}
static void mem_access_p(G *g, int kind, u32 A, u32 D, int seq, u32 keep)
{
    int store = kind >= M_ST32;
    int size = (kind == M_LD32 || kind == M_LD32R || kind == M_ST32) ? 4 : (kind == M_LD16 || kind == M_LDS16 || kind == M_ST16) ? 2 : 1;
    int fast = g->j->rd != 0;
    // HDS_JIT_OPT_ALIGNED: a word load's low address bits in the index (bits
    // PTR_SHIFT + 18, + 19: past the page entries, where the wide read table
    // is 0), so the fast path only sees aligned addresses: no rotation, and the
    // ARM9 latency (wantLat) is 1 there, computed from the address in the slow path
    int aligned = fast && kind == M_LD32R && (g->j->opts & HDS_JIT_OPT_ALIGNED) && g->j->rdWide;
    int lat = g->arch == 5 && g->wantLat && aligned;
    u32 slow = 0, join = 0;
    HdsPpcCode *h = &g->h, *c;
    g->wantLat = 0;
    flush_pend(g);
    if (fast)
    {
        slow = newlab(g);
        join = newlab(g);
        lptr(h, 3, store ? X_WR : X_RD, RCTX);
        if (aligned) ppc_rlwinm(h, 4, A, 32 - 14 + PTR_SHIFT, 12 - PTR_SHIFT, 31 - PTR_SHIFT);
        else ppc_rlwinm(h, 4, A, 32 - 14 + PTR_SHIFT, 14 - PTR_SHIFT, 31 - PTR_SHIFT);
        lptrx(h, 3, 3, 4);
        cmpptr0(h, 1, 3);
        bcl(g, 0, BO_T, CR_EQ1, slow);
        if (g->arch == 4 && (kind == M_LD16 || kind == M_LDS16))
        {
            ppc_rlwinm(h, 5, A, 0, 31, 31);
            ppc_cmpwi(h, 1, 5, 0);
            bcl(g, 0, BO_F, CR_EQ1, slow);   // odd: rotated / byte read, through the bus
        }
        ppc_rlwinm(h, 5, 3, 2, 28, 29);
        ppc_addi(h, 5, 5, (g->ovCm ? X_COSTOV + 16 * (g->ovCm - 1) : X_COST) + (size == 4 ? 0 : 2) + (seq ? 1 : 0));
        ppc_lbzx(h, 5, RCTX, 5);
        ppc_rldicr(h, 3, 3, 0, 61);
        ppc_rlwinm(h, 6, A, 0, 18, size == 4 ? 29 : size == 2 ? 30 : 31);
        switch (kind)
        {
        case M_LD32: case M_LD32R: ppc_lwbrx(h, D, 3, 6); break;
        case M_LD16: ppc_lhbrx(h, D, 3, 6); break;
        case M_LDS16: ppc_lhbrx(h, D, 3, 6); ppc_extsh(h, D, D); break;
        case M_LD8: ppc_lbzx(h, D, 3, 6); break;
        case M_LDS8: ppc_lbzx(h, D, 3, 6); ppc_extsb(h, D, D); break;
        case M_ST32: ppc_stwbrx(h, D, 3, 6); break;
        case M_ST16: ppc_sthbrx(h, D, 3, 6); break;
        default: ppc_stbx(h, D, 3, 6); break;
        }
        if (kind == M_LD32R && !aligned)
        {
            ppc_rlwinm(h, 6, A, 3, 27, 28);
            ppc_subfic(h, 6, 6, 32);
            ppc_rlwnm(h, D, D, 6, 0, 31);
        }
        if (lat) ppc_li(h, RLAT, 1);
        if (g->arch != 5) ppc_add_(h, RCYC, RCYC, 5);   // ARM9: the data time stays in r5
        bind(g, 1, slow);
    }
    c = fast ? &g->c : h;
    mem_slow(g, c, kind, A, D, seq, keep);
    if (lat)
    {
        word_lat(c, A);
        g->latDone = 1;   // (produce_word_lat: only the boundary state left)
    }
    if (fast)
    {
        bl_(g, 1, join);
        bind(g, 0, join);
    }
}

// The bus path of a data access, in c (mem_access's slow path).
static void mem_slow(G *g, HdsPpcCode *c, int kind, u32 A, u32 D, int seq, u32 keep)
{
    int store = kind >= M_ST32;
    u32 r;
    for (r = 7; r <= 11; r++)
        if ((keep >> r) & 1) ppc_std(c, r, keep_slot(r), 1);
    ppc_clrldi(c, 4, A, 32);
    if (store) ppc_clrldi(c, 5, D, 32);
    if (g->send && kind == M_ST32)
    {
        // HDS_JIT_OPT_SENDLOOP: the loop's next turns in C (rS, rE to
        // memory; rS, rX back: the turns change them)
        u32 rs = g->send & 15, rx = (g->send >> 4) & 15, re = (g->send >> 8) & 15;
        sync_out(g, c);
        ppc_stw(c, RG(rs), A_R(rs), 9);
        ppc_stw(c, RG(re), A_R(re), 9);
        ppc_mr(c, 3, 9);
        ppc_li(c, 6, seq ? 1 : 0);
        li32(c, 7, g->send & 0xFFFFu);
        call_g(g, c, FN(hds_jit_wr32_send));
        sync_in(c);
        ppc_lwz(c, RG(rs), A_R(rs), 9);
        ppc_lwz(c, RG(rx), A_R(rx), 9);
        ppc_lwz(c, 5, A_DATA, 9);
        ppc_li(c, 6, 0);
        ppc_stw(c, 6, A_DATA, 9);
    }
    else if (g->j->memThunk[kind][seq ? 1 : 0])
    {
        // the shared rest (gen_mem_thunk): r15 in r10
        li32(c, 10, g->pc + 2 * g->isize);
        add_fix(g, c == &g->c, 0, g->j->memThunk[kind][seq ? 1 : 0]);
        ppc_put(c, (18u << 26) | 1u);   // bl
        if (!store) ppc_mr(c, D, 3);
    }
    else
    {
        sync_out(g, c);
        ppc_mr(c, 3, 9);
        ppc_li(c, store ? 6 : 5, seq ? 1 : 0);
        call_g(g, c, mem_helper(kind));
        if (!store) ppc_mr(c, D, 3);
        sync_in(c);
        if (g->arch == 5)
        {
            // the bus added the data time to cpu->dataCycles: into r5
            ppc_lwz(c, 5, A_DATA, 9);
            ppc_li(c, 6, 0);
            ppc_stw(c, 6, A_DATA, 9);
        }
    }
    if (g->ovCm)
    {
        // the bus's data time: the overlap the fast path's table has taken
        ppc_addi(c, 5, 5, -g->ovCm);
        ppc_srawi(c, 6, 5, 31);
        ppc_andc(c, 5, 5, 6);
    }
    for (r = 7; r <= 11; r++)
        if ((keep >> r) & 1) ppc_ld(c, r, keep_slot(r), 1);
}

// ARM9: the data time in register d, overlapped with the instruction's
// fetch time g->c9 (added at its end): cycles += max(d - min(c9, 6), 0)
// (with the c9 of the end: max(c9 + d - 6, c9, d)).
static void data_overlap9(G *g, u32 d);

// A single access, then (ARM9) its data time overlapped with the fetch time:
// with HDS_JIT_OPT_COSTOV the overlap comes with the cost from the table
// (costOv, precomputed), the slow path applies it to the bus's time; else
// data_overlap9 after it. The same cycles either way.
static void mem_access_ov(G *g, int kind, u32 A, u32 D, int seq, u32 keep)
{
    if (g->arch != 5)
    {
        mem_access(g, kind, A, D, seq, keep);
        return;
    }
    if (!(g->j->opts & HDS_JIT_OPT_COSTOV))
    {
        mem_access(g, kind, A, D, seq, keep);
        data_overlap9(g, 5);
        return;
    }
    g->ovCm = g->c9 < 6 ? (int)g->c9 : 6;
    mem_access(g, kind, A, D, seq, keep);
    g->ovCm = 0;
    flush_pend(g);
    ppc_add_(&g->h, RCYC, RCYC, 5);
}

static void data_overlap9(G *g, u32 d)
{
    HdsPpcCode *h = &g->h;
    s32 cm = g->c9 < 6 ? (s32)g->c9 : 6;
    flush_pend(g);
    if (cm)
    {
        ppc_addi(h, d, d, -cm);
        ppc_srawi(h, 6, d, 31);
        ppc_andc(h, d, d, 6);
    }
    ppc_add_(h, RCYC, RCYC, d);
}

// ---------------------------------------------------------------------------
// Flags

static void set_nz(G *g, u32 r) { ppc_cmpwi(&g->h, 2, r, 0); }

// C, V and N, Z of a + b = r (32-bit; r distinct from a and b).
static void flags_add(G *g, u32 a, u32 b, u32 r)
{
    HdsPpcCode *h = &g->h;
    ppc_cmplw(h, 3, r, a);
    ppc_eqv(h, 5, a, b);
    ppc_xor(h, 6, a, r);
    ppc_and(h, 5, 5, 6);
    ppc_cmpwi(h, 4, 5, 0);
    ppc_cmpwi(h, 2, r, 0);
}

// ... of a - b = r.
static void flags_sub(G *g, u32 a, u32 b, u32 r)
{
    HdsPpcCode *h = &g->h;
    ppc_cmplw(h, 3, a, b);
    ppc_crnot(h, CR_C, CR_C);
    ppc_xor(h, 5, a, b);
    ppc_xor(h, 6, a, r);
    ppc_and(h, 5, 5, 6);
    ppc_cmpwi(h, 4, 5, 0);
    ppc_cmpwi(h, 2, r, 0);
}

// r5 = C (0 / 1)
static void get_carry(HdsPpcCode *h, u32 dst)
{
    ppc_mfocrf(h, dst, 0x10);
    ppc_rlwinm(h, dst, dst, 13, 31, 31);
}

// r11 = a + b + C with every flag when `s` (hds_arm_adc_flags). b already
// complemented by the caller for subtractions.
static void adc(G *g, u32 a, u32 b, int s)
{
    HdsPpcCode *h = &g->h;
    get_carry(h, 5);
    if (!s)
    {
        ppc_add(h, 11, a, b);
        ppc_add(h, 11, 11, 5);
        return;
    }
    ppc_clrldi(h, 3, a, 32);
    ppc_clrldi(h, 4, b, 32);
    ppc_add(h, 6, 3, 4);
    ppc_add(h, 6, 6, 5);
    ppc_eqv(h, 5, 3, 4);
    ppc_xor(h, 0, 3, 6);
    ppc_and(h, 5, 5, 0);
    ppc_cmpwi(h, 4, 5, 0);
    ppc_srdi(h, 0, 6, 32);
    ppc_neg(h, 0, 0);
    ppc_cmpwi(h, 3, 0, 0);
    ppc_cmpwi(h, 2, 6, 0);
    ppc_mr(h, 11, 6);
}

static void set_c_const(G *g, int c)
{
    if (c) ppc_creqv(&g->h, CR_C, CR_C, CR_C);
    else ppc_crxor(&g->h, CR_C, CR_C, CR_C);
}

// ---------------------------------------------------------------------------
// Shared operand helpers

// A guest register's value: its host register, or r15's constant in `tmp`.
static u32 reg_val(G *g, u32 n, u32 tmp, u32 pcValue)
{
    if (n == 15)
    {
        li32(&g->h, tmp, pcValue);
        return tmp;
    }
    return RG(n);
}

// Register shifted by an immediate (shift_imm); value in the returned register
// (d, or rm's own register), carry into C when needC. d may be rm's register
// (each form reads it before writing d) except for RRX with needC.
static u32 shift_imm_to(G *g, u32 op, int needC, u32 pcValue, u32 d)
{
    HdsPpcCode *h = &g->h;
    u32 amt = (op >> 7) & 31, m = reg_val(g, op & 15, 9, pcValue);
    switch ((op >> 5) & 3)
    {
    case 0:
        if (!amt) return m;
        if (needC)
        {
            ppc_rlwinm(h, 5, m, amt - 1, 0, 31);
            ppc_cmpwi(h, 3, 5, 0);
        }
        ppc_rlwinm(h, d, m, amt, 0, 31 - amt);
        return d;
    case 1:
        if (amt)
        {
            if (needC)
            {
                ppc_rlwinm(h, 5, m, 32 - amt, 0, 31);
                ppc_cmpwi(h, 3, 5, 0);
            }
            ppc_rlwinm(h, d, m, 32 - amt, amt, 31);
        }
        else
        {
            if (needC) ppc_cmpwi(h, 3, m, 0);
            ppc_li(h, d, 0);
        }
        return d;
    case 2:
        if (amt)
        {
            if (needC)
            {
                ppc_rlwinm(h, 5, m, 32 - amt, 0, 31);
                ppc_cmpwi(h, 3, 5, 0);
            }
            ppc_srawi(h, d, m, amt);
        }
        else
        {
            if (needC) ppc_cmpwi(h, 3, m, 0);
            ppc_srawi(h, d, m, 31);
        }
        return d;
    default:
        if (amt)
        {
            if (needC)
            {
                ppc_rlwinm(h, 5, m, 32 - amt, 0, 31);
                ppc_cmpwi(h, 3, 5, 0);
            }
            ppc_rlwinm(h, d, m, 32 - amt, 0, 31);
        }
        else
        {
            // RRX
            get_carry(h, 5);
            ppc_rlwinm(h, d, m, 31, 1, 31);
            ppc_rlwimi(h, d, 5, 31, 0, 0);
            if (needC)
            {
                ppc_rlwinm(h, 5, m, 31, 0, 31);
                ppc_cmpwi(h, 3, 5, 0);
            }
        }
        return d;
    }
}

static u32 shift_imm(G *g, u32 op, int needC, u32 pcValue) { return shift_imm_to(g, op, needC, pcValue, 7); }

// Shift of M by the amount in r6 (0-255), type 0-3, as shift_reg / the Thumb
// register shifts do; result in r7; carry into C when needC (C unchanged for
// an amount of 0).
static void shift_by_reg(G *g, u32 type, u32 M, int needC)
{
    HdsPpcCode *h = &g->h;
    if (!needC)
    {
        if (type == 3)
        {
            ppc_neg(h, 5, 6);
            ppc_rlwnm(h, 7, M, 5, 0, 31);
            return;
        }
        ppc_cmplwi(h, 1, 6, 32);
        ppc_bc(h, BO_T, CR_TMP, 8);
        ppc_li(h, 6, 32);
        if (type == 0) ppc_slw(h, 7, M, 6);
        else if (type == 1) ppc_srw(h, 7, M, 6);
        else ppc_sraw(h, 7, M, 6);
        return;
    }
    {
        u32 nz = newlab(g), done = newlab(g);
        ppc_cmpwi(h, 1, 6, 0);
        bcl(g, 0, BO_F, CR_EQ1, nz);
        ppc_mr(h, 7, M);
        bl_(g, 0, done);
        bind(g, 0, nz);
        if (type != 3)
        {
            ppc_cmplwi(h, 1, 6, 33);
            ppc_bc(h, BO_T, CR_TMP, 8);
            ppc_li(h, 6, 33);
        }
        switch (type)
        {
        case 0:
            ppc_clrldi(h, 5, M, 32);
            ppc_sld(h, 7, 5, 6);
            ppc_srdi(h, 5, 7, 1);
            ppc_cmpwi(h, 3, 5, 0);
            break;
        case 1:
            ppc_clrldi(h, 5, M, 32);
            ppc_sldi(h, 5, 5, 1);
            ppc_srd(h, 7, 5, 6);
            ppc_rlwinm(h, 5, 7, 31, 0, 31);
            ppc_cmpwi(h, 3, 5, 0);
            ppc_srdi(h, 7, 7, 1);
            break;
        case 2:
            ppc_extsw(h, 5, M);
            ppc_sldi(h, 5, 5, 1);
            ppc_srad(h, 7, 5, 6);
            ppc_rlwinm(h, 5, 7, 31, 0, 31);
            ppc_cmpwi(h, 3, 5, 0);
            ppc_sradi(h, 7, 7, 1);
            break;
        default:
            ppc_neg(h, 5, 6);
            ppc_rlwnm(h, 7, M, 5, 0, 31);
            ppc_cmpwi(h, 3, 7, 0);
            break;
        }
        bind(g, 0, done);
    }
}

// ARM7 multiplier early termination m (1..4) of the value in `rs` into r3.
static void arm7_mul_m(G *g, u32 rs, int signedForm)
{
    HdsPpcCode *h = &g->h;
    if (signedForm)
    {
        ppc_srawi(h, 4, rs, 31);
        ppc_xor(h, 4, rs, 4);
        ppc_cntlzw(h, 4, 4);
    }
    else
        ppc_cntlzw(h, 4, rs);
    ppc_rlwinm(h, 3, 4, 29, 3, 31);   // lz >> 3
    ppc_rlwinm(h, 4, 4, 27, 5, 31);   // lz >> 5
    ppc_subfic(h, 3, 3, 4);
    ppc_add(h, 3, 3, 4);
}

// Branch to `label` when ARM condition `cond` (0-13) fails.
static void branch_unless(G *g, u32 cond, u32 label)
{
    HdsPpcCode *h = &g->h;
    switch (cond)
    {
    case 0: bcl(g, 0, BO_F, CR_Z, label); break;
    case 1: bcl(g, 0, BO_T, CR_Z, label); break;
    case 2: bcl(g, 0, BO_F, CR_C, label); break;
    case 3: bcl(g, 0, BO_T, CR_C, label); break;
    case 4: bcl(g, 0, BO_F, CR_N, label); break;
    case 5: bcl(g, 0, BO_T, CR_N, label); break;
    case 6: bcl(g, 0, BO_F, CR_V, label); break;
    case 7: bcl(g, 0, BO_T, CR_V, label); break;
    case 8: ppc_crandc(h, CR_TMP, CR_C, CR_Z); bcl(g, 0, BO_F, CR_TMP, label); break;
    case 9: ppc_crandc(h, CR_TMP, CR_C, CR_Z); bcl(g, 0, BO_T, CR_TMP, label); break;
    case 10: ppc_creqv(h, CR_TMP, CR_N, CR_V); bcl(g, 0, BO_F, CR_TMP, label); break;
    case 11: ppc_creqv(h, CR_TMP, CR_N, CR_V); bcl(g, 0, BO_T, CR_TMP, label); break;
    case 12:
        ppc_creqv(h, CR_TMP, CR_N, CR_V);
        ppc_crandc(h, CR_TMP, CR_TMP, CR_Z);
        bcl(g, 0, BO_F, CR_TMP, label);
        break;
    default:
        ppc_creqv(h, CR_TMP, CR_N, CR_V);
        ppc_crandc(h, CR_TMP, CR_TMP, CR_Z);
        bcl(g, 0, BO_T, CR_TMP, label);
        break;
    }
}

// A condition. The state for the boundary after it when it fails: the ARM9
// interlock register (r12 = 0) and the ARM7 "data access before" bit (cr7.lt
// clear); with HDS_JIT_OPT_ISEL only when the instruction can set them (mem: a
// data access, out: a load's latency), else nothing reads them there.
static void cond_begin(G *g, u32 cond, int mem, int out)
{
    int all = !isel_on(g);
    flush_pend(g);
    if (g->arch == 5)
    {
        if (all || out) ppc_li(&g->h, RLAT, 0);
    }
    else if (all || mem)
        ppc_crxor(&g->h, CR_DN, CR_DN, CR_DN);
    g->condMem = all || mem;
    g->condOut = all || out;
    g->skip = newlab(g);
    g->conditional = 1;
    branch_unless(g, cond, g->skip);
}

static void cond_end(G *g)
{
    // (an instruction that sets what cond_begin did not clear: not compiled)
    if ((g->arch == 5 && g->out != OUT_NONE && !g->condOut) || (g->arch == 4 && g->dataAccess && !g->condMem)) g->fail = 1;
    flush_pend(g);
    if (g->arch == 4 && g->dataAccess) ppc_creqv(&g->h, CR_DN, CR_DN, CR_DN);
    if (g->out == OUT_STATIC) ppc_li(&g->h, RLAT, (s32)g->outLat);
    bind(g, 0, g->skip);
}

// ARM9 load latency for the next instruction.
static void produce_static(G *g, u32 reg, u32 lat)
{
    if (g->arch != 5) return;
    g->out = OUT_STATIC;
    g->outReg = reg;
    g->outLat = lat;
}

// LDR word: 1 aligned, 2 unaligned (address in A), into r12 (already there
// when mem_access computed it on both of its paths: g->latDone).
static void produce_word_lat(G *g, u32 reg, u32 A)
{
    if (g->arch != 5) return;
    if (!g->latDone) word_lat(&g->h, A);
    g->latDone = 0;
    g->out = OUT_REG;
    g->outReg = reg;
}

// LDM / STM / PUSH / POP without the S bit, base not r15 and not written back
// over a listed register, non-empty list. pcStore: added to the PC + 8 / 4
// when r15 is stored. Returns R_END when r15 was loaded.
// HDS_JIT_OPT_BLOCK: the words of the transfer, all in the 16 KB fast page of
// the first one (start address in r11), with one lookup; the data time of the
// page's class for n words from ctx.blkCost (ARM7: added; ARM9: in r8, less
// the fetch overlap cm). Any other case (no fast page, the last word in another
// page) takes `gen`, in the cold part: every word through the bus, as
// mem_access's slow path does it (the same values, cycles and code domain
// reports as the per-word path). Either way the join follows with the ARM9
// data time in r8 (overlap applied unless cm is 0).
static void block_fast_p(G *g, u32 list, int load, u32 pcStore, s32 cm);
static void block_fast(G *g, u32 list, int load, u32 pcStore, s32 cm)
{
    part_push(g, HDS_JIT_PART_BLOCK);
    block_fast_p(g, list, load, pcStore, cm);
    part_pop(g);
}
static void block_fast_p(G *g, u32 list, int load, u32 pcStore, s32 cm)
{
    HdsPpcCode *h = &g->h, *c = &g->c;
    u32 n = (u32)hds_popcount16(list), bytes = n * 4, i, k = 0, gen = newlab(g), join = newlab(g);
    u32 keep = (1u << 11) | (g->arch == 5 ? 1u << 8 : 0);
    flush_pend(g);
    lptr(h, 3, load ? X_RD : X_WR, RCTX);
    ppc_rlwinm(h, 4, 11, 32 - 14 + PTR_SHIFT, 14 - PTR_SHIFT, 31 - PTR_SHIFT);
    lptrx(h, 3, 3, 4);
    cmpptr0(h, 1, 3);
    bcl(g, 0, BO_T, CR_EQ1, gen);
    ppc_rlwinm(h, 6, 11, 0, 18, 29);   // the first word's offset in the page (aligned, as the bus does)
    ppc_cmplwi(h, 1, 6, 0x4000 - bytes);
    bcl(g, 0, BO_T, CR_TMP + 1, gen);  // the last word past the page's end
    ppc_rlwinm(h, 5, 3, 5, 25, 26);    // class * 32
    ppc_addi(h, 5, 5, X_BLKCOST + 128 * cm + 2 * ((s32)n - 1));
    ppc_lhzx(h, g->arch == 5 ? 8 : 5, RCTX, 5);
    ppc_rldicr(h, 3, 3, 0, 61);
    for (i = 0; i < 16; i++)
    {
        u32 x = 6;
        if (!(list & (1u << i))) continue;
        if (k)
        {
            ppc_addi(h, 4, 6, (s32)(4 * k));
            x = 4;
        }
        if (load) ppc_lwbrx(h, i == 15 ? 7u : RG(i), 3, x);
        else if (i == 15)
        {
            li32(h, 7, g->pc + 2 * g->isize + pcStore);
            ppc_stwbrx(h, 7, 3, x);
        }
        else
            ppc_stwbrx(h, RG(i), 3, x);
        k++;
    }
    if (g->arch != 5) ppc_add_(h, RCYC, RCYC, 5);
    // the general path
    bind(g, 1, gen);
    if (g->arch == 5) ppc_li(c, 8, 0);
    k = 0;
    for (i = 0; i < 16; i++)
    {
        u32 A = 11;
        if (!(list & (1u << i))) continue;
        if (k)
        {
            ppc_addi(c, 10, 11, (s32)(4 * k));
            A = 10;
        }
        if (load) mem_slow(g, c, M_LD32, A, i == 15 ? 7u : RG(i), k != 0, keep);
        else
        {
            u32 v = RG(i);
            if (i == 15)
            {
                li32(c, 7, g->pc + 2 * g->isize + pcStore);
                v = 7;
            }
            mem_slow(g, c, M_ST32, A, v, k != 0, keep);
        }
        if (g->arch == 5) ppc_add(c, 8, 8, 5);
        k++;
    }
    if (cm)
    {
        ppc_addi(c, 8, 8, -cm);
        ppc_srawi(c, 6, 8, 31);
        ppc_andc(c, 8, 8, 6);
    }
    bl_(g, 1, join);
    bind(g, 0, join);
}

// HDS_JIT_OPT_PSR: LDM / STM with ^ and without r15 (the user bank's registers, hds_arm_block's userBank).
// Around the transfer, in a mode with its own registers, the host registers of the listed r8 - r14 hold the
// user bank's (as hds_arm_get_banked / hds_arm_set_banked find them: r13 / r14 in bankR13 / bankR14 [USR],
// r8 - r12 in bankUsr8 in FIQ mode), the mode's own ones wait in ctx.usrSave. Cold code; r3, r4, cr1.
static void usr_bank_test(G *g, u32 cold)
{
    HdsPpcCode *h = &g->h;
    lptr(h, 3, X_CPU, RCTX);
    ppc_lwz(h, 4, A_CPSR, 3);
    ppc_rlwinm(h, 4, 4, 0, 27, 31);
    ppc_add(h, 4, RCTX, 4);
    ppc_lbz(h, 4, X_MODEBANK, 4);
    ppc_cmpwi(h, 1, 4, HDS_BANK_USR);
    bcl(g, 0, BO_F, CR_EQ1, cold);
}

static void usr_bank_swap(G *g, u32 list, int out, int load, u32 cold, u32 back)
{
    HdsPpcCode *c = &g->c;
    u32 i;
    bind(g, 1, cold);
    for (i = 13; i < 15; i++)
    {
        s32 bank = (i == 13 ? A_BANK13 : A_BANK14) + 4 * HDS_BANK_USR;
        if (!(list & (1u << i))) continue;
        if (!out)
        {
            ppc_stw(c, RG(i), X_USRSAVE + 4 * ((s32)i - 8), RCTX);
            ppc_lwz(c, RG(i), bank, 3);
        }
        else
        {
            if (load) ppc_stw(c, RG(i), bank, 3);
            ppc_lwz(c, RG(i), X_USRSAVE + 4 * ((s32)i - 8), RCTX);
        }
    }
    if (list & 0x1F00)
    {
        ppc_cmpwi(c, 1, 4, HDS_BANK_FIQ);
        bcl(g, 1, BO_F, CR_EQ1, back);
        for (i = 8; i < 13; i++)
        {
            s32 bank = A_BANKUSR8 + 4 * ((s32)i - 8);
            if (!(list & (1u << i))) continue;
            if (!out)
            {
                ppc_stw(c, RG(i), X_USRSAVE + 4 * ((s32)i - 8), RCTX);
                ppc_lwz(c, RG(i), bank, 3);
            }
            else
            {
                if (load) ppc_stw(c, RG(i), bank, 3);
                ppc_lwz(c, RG(i), X_USRSAVE + 4 * ((s32)i - 8), RCTX);
            }
        }
    }
    bl_(g, 1, back);
    bind(g, 0, back);
}

static int block_xfer(G *g, u32 rn, u32 list, int pre, int up, int wb, int load, u32 pcStore, int usr)
{
    HdsPpcCode *h = &g->h;
    u32 n = (u32)hds_popcount16(list), bytes = n * 4, i, k = 0, last = 0, keep = 1u << 11;
    s32 startOff = up ? (pre ? 4 : 0) : (pre ? -(s32)bytes : -(s32)bytes + 4);
    ppc_addi(h, 11, RG(rn), startOff);
    if (!(list & 0x7F00)) usr = 0;
    if (usr)
    {
        u32 cold = newlab(g), back = newlab(g);
        usr_bank_test(g, cold);
        usr_bank_swap(g, list, 0, load, cold, back);
    }
    if ((g->j->opts & HDS_JIT_OPT_BLOCK) && g->j->rd)
    {
        // ARM9: the overlap with the fetch time comes with the cost (none
        // when r15 is loaded: hds_arm9_ldm_pc_done applies it after the jump)
        int ov = g->arch == 5 && !(load && (list & 0x8000));
        block_fast(g, list, load, pcStore, ov ? (g->c9 < 6 ? (s32)g->c9 : 6) : 0);
        for (i = 0; i < 16; i++)
            if (list & (1u << i)) last = i;
        g->dataAccess = 1;
        if (usr)
        {
            u32 cold = newlab(g), back = newlab(g);
            usr_bank_test(g, cold);
            usr_bank_swap(g, list, 1, load, cold, back);
        }
        if (wb) ppc_addi(h, RG(rn), RG(rn), up ? (s32)bytes : -(s32)bytes);
        if (ov)
        {
            flush_pend(g);
            ppc_add_(h, RCYC, RCYC, 8);
        }
    }
    else
    {
        // one access per word
        if (g->arch == 5)
        {
            ppc_li(h, 8, 0);   // the data time (r5 of each access)
            keep |= 1u << 8;
        }
        for (i = 0; i < 16; i++)
        {
            u32 A = 11;
            if (!(list & (1u << i))) continue;
            if (k)
            {
                ppc_addi(h, 10, 11, (s32)(4 * k));
                A = 10;
            }
            if (load) mem_access(g, M_LD32, A, i == 15 ? 7u : RG(i), k != 0, keep);
            else
            {
                u32 v = RG(i);
                if (i == 15)
                {
                    li32(h, 7, g->pc + 2 * g->isize + pcStore);
                    v = 7;
                }
                mem_access(g, M_ST32, A, v, k != 0, keep);
            }
            if (g->arch == 5) ppc_add(h, 8, 8, 5);
            k++;
            last = i;
        }
        g->dataAccess = 1;
        if (usr)
        {
            u32 cold = newlab(g), back = newlab(g);
            usr_bank_test(g, cold);
            usr_bank_swap(g, list, 1, load, cold, back);
        }
        if (wb) ppc_addi(h, RG(rn), RG(rn), up ? (s32)bytes : -(s32)bytes);
        if (g->arch == 5 && !(load && (list & 0x8000))) data_overlap9(g, 8);
    }
    if (!load) return R_CONT;
    if (g->arch == 4) g->pend += 1;
    if (last != 15) produce_static(g, last, 1);
    if (list & 0x8000)
    {
        if (g->arch == 5)
        {
            // the data time for hds_arm9_ldm_pc_done (after the jump)
            lptr(h, 3, X_CPU, RCTX);
            ppc_stw(h, 8, A_DATA, 3);
            g->pend += 1;
            exit_dyn(g, JIT_EXIT_LOADPC_M, 7);
        }
        else
            exit_dyn(g, JIT_EXIT_LOADPC, 7);
        return R_END;
    }
    return R_CONT;
}

static int block_native(const G *g, u32 rn, u32 list, int sbit, int wb)
{
    // with ^: the user bank's registers (HDS_JIT_OPT_PSR), not the exception return (r15 loaded) nor r15 stored
    if (sbit && (!(g->j->opts & HDS_JIT_OPT_PSR) || (list & 0x8000))) return 0;
    return rn != 15 && list != 0 && !(wb && (list & (1u << rn)));
}

// ---------------------------------------------------------------------------
// ARM state

// ---- HDS_JIT_OPT_ISEL helpers (results straight into the guest register,
// immediate forms; the same values and flags as the general forms)

// d = a + v (32-bit), with addis / addi.
static void add_imm(G *g, u32 d, u32 a, u32 v)
{
    HdsPpcCode *h = &g->h;
    s32 lo = (s32)(s16)(v & 0xFFFF);
    u32 hi = (v - (u32)lo) >> 16;
    if (hi)
    {
        ppc_addis(h, d, a, (s32)(s16)hi);
        if (lo) ppc_addi(h, d, d, lo);
    }
    else if (lo || d != a)
        ppc_addi(h, d, a, lo);
}

// d = a | v or a ^ v, with ori / oris (xori / xoris).
static void or_imm(G *g, u32 d, u32 a, u32 v, int x)
{
    HdsPpcCode *h = &g->h;
    if (v & 0xFFFF)
    {
        if (x) ppc_xori(h, d, a, v & 0xFFFF);
        else ppc_ori(h, d, a, v & 0xFFFF);
        a = d;
    }
    if (v >> 16)
    {
        if (x) ppc_xoris(h, d, a, v >> 16);
        else ppc_oris(h, d, a, v >> 16);
        a = d;
    }
    if (a != d) ppc_mr(h, d, a);
}

// The rlwinm mask (bits mb..me, big-endian numbering, wrapping when mb > me) equal to m.
static int rlw_mask(u32 m, u32 *mbOut, u32 *meOut)
{
    u32 mb, me;
    for (mb = 0; mb < 32; mb++)
        for (me = 0; me < 32; me++)
        {
            u32 k = mb <= me ? (0xFFFFFFFFu >> mb) & (0xFFFFFFFFu << (31 - me)) : (0xFFFFFFFFu >> mb) | (0xFFFFFFFFu << (31 - me));
            if (k == m)
            {
                *mbOut = mb;
                *meOut = me;
                return 1;
            }
        }
    return 0;
}

// d = a & v (no record form: cr0 is the cycle sign).
static void and_imm(G *g, u32 d, u32 a, u32 v)
{
    HdsPpcCode *h = &g->h;
    u32 mb, me;
    if (!v) ppc_li(h, d, 0);
    else if (rlw_mask(v, &mb, &me)) ppc_rlwinm(h, d, a, 0, mb, me);
    else
    {
        li32(h, 7, v);
        ppc_and(h, d, a, 7);
    }
}

// C, V and N, Z of a - v = r, v a nonzero constant (flags_sub with b known; r distinct from a).
static void flags_sub_imm(G *g, u32 a, u32 v, u32 r)
{
    HdsPpcCode *h = &g->h;
    if (v <= 0xFFFF) ppc_cmplwi(h, 3, a, v);
    else
    {
        li32(h, 5, v);
        ppc_cmplw(h, 3, a, 5);
    }
    ppc_crnot(h, CR_C, CR_C);
    // V: the sign of (a ^ v) & (a ^ r), with v's sign known
    if (v & 0x80000000u) ppc_andc(h, 5, r, a);
    else ppc_andc(h, 5, a, r);
    ppc_cmpwi(h, 4, 5, 0);
    ppc_cmpwi(h, 2, r, 0);
}

// ... of a + v = r (flags_add with b known).
static void flags_add_imm(G *g, u32 a, u32 v, u32 r)
{
    HdsPpcCode *h = &g->h;
    ppc_cmplw(h, 3, r, a);
    // V: the sign of ~(a ^ v) & (a ^ r)
    if (v & 0x80000000u) ppc_andc(h, 5, a, r);
    else ppc_andc(h, 5, r, a);
    ppc_cmpwi(h, 4, 5, 0);
    ppc_cmpwi(h, 2, r, 0);
}

// Flags of a +- 0: C = sub, V = 0, N and Z of a.
static void flags_zero_imm(G *g, u32 a, int sub)
{
    HdsPpcCode *h = &g->h;
    set_c_const(g, sub);
    ppc_crxor(h, CR_V, CR_V, CR_V);
    ppc_cmpwi(h, 2, a, 0);
}

// SUB / CMP / ADD / CMN / RSB-free arithmetic with a constant: d = a + v (sub:
// a - v), flags when asked; returns the register holding the result (d, or
// r11 when d is a and the flags need both).
static u32 arith_imm(G *g, u32 d, u32 a, u32 v, int sub, int flags)
{
    if (!flags)
    {
        add_imm(g, d, a, sub ? 0u - v : v);
        return d;
    }
    if (!v)
    {
        flags_zero_imm(g, a, sub);
        if (d != 11 && d != a) ppc_mr(&g->h, d, a);
        return d == 11 ? a : d;
    }
    if (d == a) d = 11;
    add_imm(g, d, a, sub ? 0u - v : v);
    if (sub) flags_sub_imm(g, a, v, d);
    else flags_add_imm(g, a, v, d);
    return d;
}

// HDS_JIT_OPT_ISEL data processing: the result straight into Rd, immediate
// operands as PowerPC immediates, CMP / CMN #imm with their flags from the
// constant. Returns -1 for what it leaves to arm_dp's general form (r15 as
// Rd, ADC / SBC / RSC).
static int arm_dp_isel(G *g, u32 op)
{
    HdsPpcCode *h = &g->h;
    u32 opc = (op >> 21) & 15, rn = (op >> 16) & 15, rd = (op >> 12) & 15;
    int s = (op >> 20) & 1;
    int test = opc >= 8 && opc <= 11;
    int logical = opc == 0 || opc == 1 || opc == 8 || opc == 9 || opc >= 12;
    int flags = test || (s && rd != 15);
    int needC = flags && logical;
    u32 a = 0, b, d;
    if ((rd == 15 && !test) || (opc >= 5 && opc <= 7)) return -1;
    d = test ? 11u : RG(rd);
    if ((op & (1u << 25)) && opc != 3)
    {
        u32 rot = (op >> 7) & 30, v = hds_ror(op & 0xFF, rot);
        if (needC && rot) set_c_const(g, (int)(v >> 31));
        if (opc != 0xD && opc != 0xF) a = reg_val(g, rn, 8, g->pc + 8);
        switch (opc)
        {
        case 0xD: li32(h, d, v); break;
        case 0xF: li32(h, d, ~v); break;
        case 0x0: case 0x8: and_imm(g, d, a, v); break;
        case 0xE: and_imm(g, d, a, ~v); break;
        case 0x1: case 0x9: or_imm(g, d, a, v, 1); break;
        case 0xC: or_imm(g, d, a, v, 0); break;
        case 0x2: case 0xA: d = arith_imm(g, d, a, v, 1, flags); break;
        default: d = arith_imm(g, d, a, v, 0, flags); break;   // ADD / CMN
        }
    }
    else
    {
        if (op & (1u << 25))
        {
            li32(h, 7, hds_ror(op & 0xFF, (op >> 7) & 30));   // RSB #imm (C not needed: arithmetic)
            b = 7;
            a = reg_val(g, rn, 8, g->pc + 8);
        }
        else if (op & 0x10)
        {
            u32 M = reg_val(g, op & 15, 9, g->pc + 12), rsv = reg_val(g, (op >> 8) & 15, 10, g->pc + 8);
            ppc_rlwinm(h, 6, rsv, 0, 24, 31);
            shift_by_reg(g, (op >> 5) & 3, M, needC);
            b = 7;
            if (opc != 0xD && opc != 0xF) a = reg_val(g, rn, 8, g->pc + 12);
            g->pend += 1;
        }
        else
        {
            // MOV: the shift straight into Rd (but RRX with the carry out from Rd itself)
            int rrxC = needC && ((op >> 5) & 3) == 3 && !((op >> 7) & 31) && (op & 15) == rd;
            b = shift_imm_to(g, op, needC, g->pc + 8, opc == 0xD && !rrxC ? d : 7u);
            if (opc != 0xD && opc != 0xF) a = reg_val(g, rn, 8, g->pc + 8);
        }
        // arithmetic with flags: the result apart from both operands
        if (flags && !logical && (d == a || d == b)) d = 11;
        switch (opc)
        {
        case 0x0: case 0x8: ppc_and(h, d, a, b); break;
        case 0x1: case 0x9: ppc_xor(h, d, a, b); break;
        case 0x2: case 0xA: ppc_subf(h, d, b, a); if (flags) flags_sub(g, a, b, d); break;
        case 0x3: ppc_subf(h, d, a, b); if (flags) flags_sub(g, b, a, d); break;
        case 0x4: case 0xB: ppc_add(h, d, a, b); if (flags) flags_add(g, a, b, d); break;
        case 0xC: ppc_or(h, d, a, b); break;
        case 0xD: if (b != d) ppc_mr(h, d, b); break;
        case 0xE: ppc_andc(h, d, a, b); break;
        default: ppc_nor(h, d, b, b); break;
        }
    }
    if (flags && logical) set_nz(g, d);
    if (!test && d != RG(rd)) ppc_mr(h, RG(rd), d);
    return R_CONT;
}

static void alu_pc_s_native(G *g);
// Data processing (hds_arm_a.cpp data_processing).
static int arm_dp(G *g, u32 op)
{
    HdsPpcCode *h = &g->h;
    u32 opc = (op >> 21) & 15, rn = (op >> 16) & 15, rd = (op >> 12) & 15;
    int s = (op >> 20) & 1;
    int test = opc >= 8 && opc <= 11;
    int logical = opc == 0 || opc == 1 || opc == 8 || opc == 9 || opc >= 12;
    int flags = test || (s && rd != 15);
    int needC = flags && logical;
    u32 a, b;
    if (isel_on(g))
    {
        int r = arm_dp_isel(g, op);
        if (r >= 0) return r;
    }
    if (op & (1u << 25))
    {
        u32 rot = (op >> 7) & 30, v = hds_ror(op & 0xFF, rot);
        li32(h, 7, v);
        b = 7;
        if (needC && rot) set_c_const(g, (int)(v >> 31));
        a = reg_val(g, rn, 8, g->pc + 8);
    }
    else if (op & 0x10)
    {
        u32 M = reg_val(g, op & 15, 9, g->pc + 12), rsv = reg_val(g, (op >> 8) & 15, 10, g->pc + 8);
        ppc_rlwinm(h, 6, rsv, 0, 24, 31);
        shift_by_reg(g, (op >> 5) & 3, M, needC);
        b = 7;
        a = reg_val(g, rn, 8, g->pc + 12);
        g->pend += 1;
    }
    else
    {
        b = shift_imm(g, op, needC, g->pc + 8);
        a = reg_val(g, rn, 8, g->pc + 8);
    }
    switch (opc)
    {
    case 0x0: case 0x8: ppc_and(h, 11, a, b); break;
    case 0x1: case 0x9: ppc_xor(h, 11, a, b); break;
    case 0x2: case 0xA: ppc_subf(h, 11, b, a); if (flags) flags_sub(g, a, b, 11); break;
    case 0x3: ppc_subf(h, 11, a, b); if (flags) flags_sub(g, b, a, 11); break;
    case 0x4: case 0xB: ppc_add(h, 11, a, b); if (flags) flags_add(g, a, b, 11); break;
    case 0x5: adc(g, a, b, flags); break;
    case 0x6: ppc_nor(h, 0, b, b); adc(g, a, 0, flags); break;
    case 0x7: ppc_nor(h, 0, a, a); adc(g, b, 0, flags); break;
    case 0xC: ppc_or(h, 11, a, b); break;
    case 0xD: ppc_mr(h, 11, b); break;
    case 0xE: ppc_andc(h, 11, a, b); break;
    default: ppc_nor(h, 11, b, b); break;
    }
    if (flags && logical) set_nz(g, 11);
    if (test) return R_CONT;
    if (rd == 15)
    {
        if (s && g->arch == 4 && (g->j->opts & HDS_JIT_OPT_PSR)) alu_pc_s_native(g);
        else exit_dyn(g, s ? JIT_EXIT_ALUPC_S : JIT_EXIT_JUMP, 11);
        return R_END;
    }
    ppc_mr(h, RG(rd), 11);
    return R_CONT;
}

static int arm_multiply(G *g, u32 op)
{
    HdsPpcCode *h = &g->h;
    u32 rd = (op >> 16) & 15, rn = (op >> 12) & 15, rs = (op >> 8) & 15, rm = op & 15;
    int s = (op >> 20) & 1, acc = (op >> 21) & 1;
    u32 vs = reg_val(g, rs, 10, g->pc + 8), vm = reg_val(g, rm, 9, g->pc + 8);
    if (!(op & (1u << 23)))
    {
        if (g->arch == 4) arm7_mul_m(g, vs, 1);   // from Rs before Rd is written
        ppc_mullw(h, 11, vm, vs);
        if (acc) ppc_add(h, 11, 11, reg_val(g, rn, 8, g->pc + 8));
        ppc_mr(h, RG(rd), 11);
        if (s)
        {
            set_nz(g, 11);
            if (g->arch == 4) set_c_const(g, 0);
        }
        if (g->arch == 4)
        {
            flush_pend(g);
            ppc_add_(h, RCYC, RCYC, 3);
            g->pend += acc;
        }
        else
            g->pend += s ? 3 : 1;
        return R_CONT;
    }
    {
        int sgn = (op >> 22) & 1;
        if (g->arch == 4) arm7_mul_m(g, vs, sgn);
        if (sgn)
        {
            ppc_extsw(h, 5, vm);
            ppc_extsw(h, 6, vs);
        }
        else
        {
            ppc_clrldi(h, 5, vm, 32);
            ppc_clrldi(h, 6, vs, 32);
        }
        ppc_mulld(h, 11, 5, 6);
        if (acc)
        {
            ppc_sldi(h, 5, reg_val(g, rd, 7, g->pc + 8), 32);
            ppc_clrldi(h, 6, reg_val(g, rn, 8, g->pc + 8), 32);
            ppc_or(h, 5, 5, 6);
            ppc_add(h, 11, 11, 5);
        }
        ppc_mr(h, RG(rn), 11);
        ppc_srdi(h, RG(rd), 11, 32);
        if (s)
        {
            ppc_cmpdi(h, 2, 11, 0);
            if (g->arch == 4) set_c_const(g, 0);
        }
        if (g->arch == 4)
        {
            flush_pend(g);
            ppc_add_(h, RCYC, RCYC, 3);
            g->pend += 1 + acc;
        }
        else
            g->pend += s ? 4 : 2;
        return R_CONT;
    }
}

// HDS_JIT_OPT_PSR, ARM9: SMULxy / SMLAxy / SMULWy / SMLAWy / SMLALxy without r15 (hds_arm_a.cpp dsp_multiply):
// 16-bit halves multiplied, the accumulating forms set Q on signed overflow (the CPSR in memory holds it),
// SMLALxy takes one more cycle; the result register is late by one for the next instruction.
static int dsp_native(const G *g, u32 op)
{
    u32 rd = (op >> 16) & 15, rn = (op >> 12) & 15, rs = (op >> 8) & 15, rm = op & 15, kind = (op >> 21) & 3;
    if (!(g->j->opts & HDS_JIT_OPT_PSR) || g->arch != 5) return 0;
    if (rd == 15 || rs == 15 || rm == 15) return 0;
    if ((kind == 0 || kind == 2 || (kind == 1 && !(op & 0x20))) && rn == 15) return 0;
    return 1;
}

static int arm_dsp(G *g, u32 op)
{
    HdsPpcCode *h = &g->h, *c = &g->c;
    u32 rd = (op >> 16) & 15, rn = (op >> 12) & 15, rs = (op >> 8) & 15, rm = op & 15, kind = (op >> 21) & 3;
    u32 vs = RG(rs), vm = RG(rm);
    if (op & 0x40) ppc_srawi(h, 6, vs, 16);
    else ppc_extsh(h, 6, vs);
    if (kind == 1)
    {
        // SMULWy / SMLAWy: bits 47-16 of Rm * the half of Rs
        ppc_extsw(h, 5, vm);
        ppc_mulld(h, 11, 5, 6);
        ppc_sradi(h, 11, 11, 16);
    }
    else
    {
        if (op & 0x20) ppc_srawi(h, 5, vm, 16);
        else ppc_extsh(h, 5, vm);
        ppc_mullw(h, 11, 5, 6);
    }
    if (kind == 2)
    {
        // SMLALxy: RdHi = rd, RdLo = rn
        ppc_extsw(h, 11, 11);
        ppc_sldi(h, 5, RG(rd), 32);
        ppc_clrldi(h, 6, RG(rn), 32);
        ppc_or(h, 5, 5, 6);
        ppc_add(h, 11, 11, 5);
        ppc_mr(h, RG(rn), 11);
        ppc_srdi(h, RG(rd), 11, 32);
        g->pend += 1;
    }
    else if (kind == 0 || (kind == 1 && !(op & 0x20)))
    {
        // + Rn, Q when the sum overflows: (~(a ^ b) & (a ^ r)) bit 31
        u32 q = newlab(g), back = newlab(g);
        ppc_add(h, 7, 11, RG(rn));
        ppc_xor(h, 4, 11, RG(rn));
        ppc_xor(h, 5, 11, 7);
        ppc_andc(h, 4, 5, 4);
        ppc_cmpwi(h, 1, 4, 0);
        ppc_mr(h, RG(rd), 7);
        bcl(g, 0, BO_T, CR_TMP, q);
        bind(g, 1, q);
        lptr(c, 3, X_CPU, RCTX);
        ppc_lwz(c, 4, A_CPSR, 3);
        ppc_oris(c, 4, 4, HDS_PSR_Q >> 16);
        ppc_stw(c, 4, A_CPSR, 3);
        bl_(g, 1, back);
        bind(g, 0, back);
    }
    else
        ppc_mr(h, RG(rd), 11);
    produce_static(g, rd, 1);
    return R_CONT;
}

// HDS_JIT_OPT_LITERAL: a non-sequential LDR (rotated) / LDRB from the
// constant guest address `addr` into D, when its page is a fast one: what
// mem_access's fast path does with that page's entry, folded. The entry
// (host address, timing class) only changes in the refill of
// hds_jit_remap, which drops every block first; the costs (ctx.cost /
// costOv) are fixed at attach. So the host address, the data time (ARM9:
// overlapped with the fetch time, as mem_access_ov) and the rotation are
// constants; the value is still read when the instruction runs. Returns 0
// (nothing emitted) when the page goes through the bus.
static int literal_load_p(G *g, int byte, u32 addr, u32 D);
static int literal_load(G *g, int byte, u32 addr, u32 D)
{
    int r;
    part_push(g, HDS_JIT_PART_LITERAL);
    r = literal_load_p(g, byte, addr, D);
    part_pop(g);
    return r;
}
static int literal_load_p(G *g, int byte, u32 addr, u32 D)
{
    HdsPpcCode *h = &g->h;
    HdsJitPage e;
    s32 cost;
    u32 rot;
    if (!(g->j->opts & HDS_JIT_OPT_LITERAL) || !g->j->rd) return 0;
    e = g->j->rd[addr >> 14];
    if (!e) return 0;
    cost = (s32)g->j->ctx.cost[(u32)(e & 3) * 4 + (byte ? 2u : 0u)];
    if (g->arch == 5)
    {
        s32 cm = g->c9 < 6 ? (s32)g->c9 : 6;
        cost = cost > cm ? cost - cm : 0;
    }
    liptr(h, 3, (const u8 *)(uintptr_t)(e & ~(HdsJitPage)3) + (addr & (byte ? 0x3FFFu : 0x3FFCu)));
    if (byte) ppc_lbzx(h, D, 0, 3);
    else
    {
        ppc_lwbrx(h, D, 0, 3);
        rot = addr & 3;
        if (rot) ppc_rlwinm(h, D, D, 32 - 8 * rot, 0, 31);   // hds_ror(v, 8 * rot)
    }
    g->pend += cost;
    return 1;
}

// HDS_JIT_OPT_ISEL addressing of a single / extra transfer with Rn and Rd
// not r15: the address is Rn itself or computed once into r11 (no r10 / r11
// copies); post-indexing writes Rn back after the access (as the interpreter
// does: nothing between sees it). offReg: a register offset (pre-indexed
// without writeback only; 0: the immediate `imm`, signed). Returns -1 (nothing
// emitted) for the general form: writeback with a register offset or into Rd.
static int xfer_isel(G *g, u32 op, int load, int kind, u32 offReg, s32 imm, int wordLat)
{
    HdsPpcCode *h = &g->h;
    u32 rn = (op >> 16) & 15, rd = (op >> 12) & 15, A, base = RG(rn);
    int pre = (op >> 24) & 1, up = (op >> 23) & 1, wb = !pre || (op & (1u << 21)), late = 0;
    if (pre && !wb)
    {
        if (offReg)
        {
            if (up) ppc_add(h, 11, base, offReg);
            else ppc_subf(h, 11, offReg, base);
            A = 11;
        }
        else if (!imm && !(load && rd == rn)) A = base;   // (a load's address must outlive its destination)
        else
        {
            ppc_addi(h, 11, base, imm);
            A = 11;
        }
    }
    else if (offReg || rd == rn) return -1;
    else if (pre)
    {
        ppc_addi(h, base, base, imm);
        A = base;
    }
    else
    {
        A = base;
        late = 1;
    }
    g->dataAccess = 1;
    if (load)
    {
        g->wantLat = wordLat;
        mem_access_ov(g, kind, A, RG(rd), 0, (g->arch == 5 && wordLat && A == 11) ? (1u << 11) : 0);
        if (g->arch == 4) g->pend += 1;
        if (wordLat) produce_word_lat(g, rd, A);
        else produce_static(g, rd, 2);
    }
    else
        mem_access_ov(g, kind, A, RG(rd), 0, 0);
    if (late) ppc_addi(h, base, base, imm);
    return R_CONT;
}

// LDR / STR / LDRB / STRB (single_transfer)
static int arm_single(G *g, u32 op)
{
    HdsPpcCode *h = &g->h;
    u32 rn = (op >> 16) & 15, rd = (op >> 12) & 15;
    int load = (op >> 20) & 1, byte = (op >> 22) & 1, pre = (op >> 24) & 1, up = (op >> 23) & 1;
    int wb = (!pre || (op & (1u << 21))) && rn != 15;
    u32 base, v = 0;
    if (rn == 15 && load && rd != 15 && !(op & (1u << 25)))
    {
        // a literal (no writeback with r15 as the base, as below)
        u32 addr = g->pc + 8 + (pre ? (up ? (op & 0xFFF) : 0u - (op & 0xFFF)) : 0u);
        if (literal_load(g, byte, addr, RG(rd)))
        {
            g->dataAccess = 1;
            if (g->arch == 4) g->pend += 1;
            produce_static(g, rd, byte ? 2u : (addr & 3) ? 2u : 1u);   // produce_word_lat's value
            return R_CONT;
        }
    }
    if (isel_on(g) && rn != 15 && rd != 15)
    {
        int kind = load ? (byte ? M_LD8 : M_LD32R) : (byte ? M_ST8 : M_ST32), r = -1;
        if (!(op & (1u << 25))) r = xfer_isel(g, op, load, kind, 0, up ? (s32)(op & 0xFFF) : -(s32)(op & 0xFFF), load && !byte);
        else if (pre && !(op & (1u << 21))) r = xfer_isel(g, op, load, kind, shift_imm(g, op, 0, g->pc + 8), 0, load && !byte);
        if (r >= 0) return r;
    }
    base = reg_val(g, rn, 8, g->pc + 8);
    if (op & (1u << 25))
    {
        u32 off = shift_imm(g, op, 0, g->pc + 8);
        if (up) ppc_add(h, 10, base, off);
        else ppc_subf(h, 10, off, base);
    }
    else
        ppc_addi(h, 10, base, up ? (s32)(op & 0xFFF) : -(s32)(op & 0xFFF));
    // the address: r11
    if (pre) ppc_mr(h, 11, 10);
    else ppc_mr(h, 11, base);
    if (!load)
    {
        if (rd == 15)
        {
            li32(h, 7, g->pc + 12);
            v = 7;
        }
        else if (wb && rd == rn)
        {
            ppc_mr(h, 7, RG(rd));
            v = 7;
        }
        else
            v = RG(rd);
    }
    if (wb) ppc_mr(h, RG(rn), 10);
    g->dataAccess = 1;
    if (load)
    {
        u32 D = rd == 15 ? 7u : RG(rd);
        g->wantLat = !byte && rd != 15;
        mem_access_ov(g, byte ? M_LD8 : M_LD32R, 11, D, 0, (g->arch == 5 && !byte) ? (1u << 11) : 0);
        if (g->arch == 4) g->pend += 1;
        if (rd == 15)
        {
            if (g->arch == 5) g->pend += 1;
            exit_dyn(g, JIT_EXIT_LOADPC, 7);
            return R_END;
        }
        if (byte) produce_static(g, rd, 2);
        else produce_word_lat(g, rd, 11);
        return R_CONT;
    }
    mem_access_ov(g, byte ? M_ST8 : M_ST32, 11, v, 0, 0);
    return R_CONT;
}

// SWP / SWPB, none of the registers r15 (the interpreter's swap): the
// rotated (word) or byte read, then the write of Rm (its low byte for SWPB),
// both non-sequential; ARM9: the two data times overlapped with the fetch time
// as one (as LDM / STM); one internal cycle; Rd's result latency 1.
static int arm_swap(G *g, u32 op)
{
    HdsPpcCode *h = &g->h;
    u32 rn = (op >> 16) & 15, rd = (op >> 12) & 15, rm = op & 15;
    int byte = (op >> 22) & 1;
    // the read into r7 (a load's destination: sync_in reuses r10 / r11 after a
    // slow-path call), the value written in r10 (read before the call)
    ppc_mr(h, 11, RG(rn));                       // the address
    if (byte) ppc_rlwinm(h, 10, RG(rm), 0, 24, 31);  // the value written (before Rd changes)
    else ppc_mr(h, 10, RG(rm));
    g->dataAccess = 1;
    mem_access(g, byte ? M_LD8 : M_LD32R, 11, 7, 0, (1u << 10) | (1u << 11));
    if (g->arch == 5) ppc_mr(h, 8, 5);           // the read's data time
    mem_access(g, byte ? M_ST8 : M_ST32, 11, 10, 0, (1u << 7) | (g->arch == 5 ? 1u << 8 : 0));
    if (g->arch == 5)
    {
        ppc_add(h, 8, 8, 5);
        data_overlap9(g, 8);
    }
    ppc_mr(h, RG(rd), 7);
    g->pend += 1;                                // hds_arm_idle(cpu, 1)
    produce_static(g, rd, 1);
    return R_CONT;
}

// LDRH / STRH / LDRSB / LDRSH (extra_transfer, LDRD / STRD excepted)
static int arm_extra(G *g, u32 op)
{
    HdsPpcCode *h = &g->h;
    u32 rn = (op >> 16) & 15, rd = (op >> 12) & 15, sh = (op >> 5) & 3;
    int load = (op >> 20) & 1, pre = (op >> 24) & 1, up = (op >> 23) & 1;
    int wb = (!pre || (op & (1u << 21))) && rn != 15;
    u32 base, v = 0;
    if (isel_on(g) && rn != 15 && rd != 15)
    {
        int kind = load ? (sh == 1 ? M_LD16 : sh == 2 ? M_LDS8 : M_LDS16) : M_ST16, r = -1;
        u32 imm = ((op >> 4) & 0xF0) | (op & 15);
        if (op & (1u << 22)) r = xfer_isel(g, op, load, kind, 0, up ? (s32)imm : -(s32)imm, 0);
        else if (pre && !(op & (1u << 21)) && (op & 15) != 15) r = xfer_isel(g, op, load, kind, RG(op & 15), 0, 0);
        if (r >= 0) return r;
    }
    base = reg_val(g, rn, 8, g->pc + 8);
    if (op & (1u << 22))
    {
        u32 imm = ((op >> 4) & 0xF0) | (op & 15);
        ppc_addi(h, 10, base, up ? (s32)imm : -(s32)imm);
    }
    else
    {
        u32 off = reg_val(g, op & 15, 9, g->pc + 8);
        if (up) ppc_add(h, 10, base, off);
        else ppc_subf(h, 10, off, base);
    }
    if (pre) ppc_mr(h, 11, 10);
    else ppc_mr(h, 11, base);
    if (!load)
    {
        if (rd == 15)
        {
            li32(h, 7, g->pc + 12);
            v = 7;
        }
        else if (wb && rd == rn)
        {
            ppc_mr(h, 7, RG(rd));
            v = 7;
        }
        else
            v = RG(rd);
    }
    if (wb) ppc_mr(h, RG(rn), 10);
    g->dataAccess = 1;
    if (load)
    {
        u32 D = rd == 15 ? 7u : RG(rd);
        mem_access_ov(g, sh == 1 ? M_LD16 : sh == 2 ? M_LDS8 : M_LDS16, 11, D, 0, 0);
        if (g->arch == 4) g->pend += 1;
        if (rd == 15)
        {
            exit_dyn(g, JIT_EXIT_JUMP, 7);
            return R_END;
        }
        produce_static(g, rd, 2);
        return R_CONT;
    }
    mem_access_ov(g, M_ST16, 11, v, 0, 0);
    return R_CONT;
}

// HDS_JIT_OPT_PSR: hds_arm_set_cpsr's bank change in generated code when neither mode is FIQ (r8 - r12 stay):
// r13, r14 and the SPSR of the old mode's bank saved, the new one's loaded. r3 the CPU, r4 the old CPSR, r6 the
// new one (both kept); branches to `fiq` with nothing done when a FIQ bank is involved. Clobbers r8 - r11, cr1.
static void bank_switch(G *g, u32 fiq)
{
    HdsPpcCode *h = &g->h;
    u32 same = newlab(g), hasSpsr = newlab(g);
    ppc_rlwinm(h, 8, 4, 0, 27, 31);
    ppc_rlwinm(h, 9, 6, 0, 27, 31);
    ppc_add(h, 8, RCTX, 8);
    ppc_add(h, 9, RCTX, 9);
    ppc_lbz(h, 8, X_MODEBANK, 8);
    ppc_lbz(h, 9, X_MODEBANK, 9);
    ppc_cmpw(h, 1, 8, 9);
    bcl(g, 0, BO_T, CR_EQ1, same);             // the same bank (USR / SYS, or no mode change): only the CPSR changes
    ppc_cmpwi(h, 1, 8, HDS_BANK_FIQ);
    bcl(g, 0, BO_T, CR_EQ1, fiq);
    ppc_cmpwi(h, 1, 9, HDS_BANK_FIQ);
    bcl(g, 0, BO_T, CR_EQ1, fiq);
    ppc_rlwinm(h, 8, 8, 2, 0, 29);
    ppc_rlwinm(h, 10, 9, 2, 0, 29);
    ppc_add(h, 8, 3, 8);
    ppc_add(h, 10, 3, 10);
    ppc_lwz(h, 11, A_SPSR, 3);
    ppc_stw(h, RG(13), A_BANK13, 8);
    ppc_stw(h, RG(14), A_BANK14, 8);
    ppc_stw(h, 11, A_BANKSPSR, 8);
    ppc_lwz(h, RG(13), A_BANK13, 10);
    ppc_lwz(h, RG(14), A_BANK14, 10);
    ppc_lwz(h, 11, A_BANKSPSR, 10);
    ppc_cmpwi(h, 1, 9, HDS_BANK_USR);
    bcl(g, 0, BO_F, CR_EQ1, hasSpsr);
    ppc_li(h, 11, 0);
    bind(g, 0, hasSpsr);
    ppc_stw(h, 11, A_SPSR, 3);
    bind(g, 0, same);
}

// HDS_JIT_OPT_PSR, ARM7: SWI as hds_arm_trap_swi does it (hds_arm_enter_exception): supervisor mode with
// interrupts masked and ARM state, the old CPSR in its SPSR, the return address `lr` in its r14, a jump to the
// vector at 8. With a FIQ bank involved: the interpreter.
static void swi_native(G *g, u32 lr)
{
    HdsPpcCode *h = &g->h;
    u32 fiq = newlab(g);
    flush_pend(g);
    lptr(h, 3, X_CPU, RCTX);
    ppc_lwz(h, 4, A_CPSR, 3);
    cr_to_nzcv(h, 5, 6);                       // the live flags (stale in memory)
    ppc_rlwinm(h, 4, 4, 0, 4, 31);
    ppc_or(h, 4, 4, 5);
    ppc_rlwinm(h, 6, 4, 0, 0, 25);
    ppc_ori(h, 6, 6, HDS_MODE_SVC | HDS_PSR_I);
    bank_switch(g, fiq);
    ppc_stw(h, 6, A_CPSR, 3);
    ppc_stw(h, 4, A_SPSR, 3);
    li32(h, RG(14), lr);
    jump_static(g, 0x00000008u, 0);
    bind(g, 0, fiq);
    fallback(g);
}

// HDS_JIT_OPT_PSR, ARM7: data processing to r15 with S (the return from an exception: SUBS pc, lr, #4 /
// MOVS pc, lr), the value in r11. What the dispatcher does for JIT_EXIT_ALUPC_S (alu_pc_s) here: CPSR = SPSR
// with its bank change, then the jump in the state the new CPSR gives, as a BX to that value (the jump cache
// takes it; an interrupt now unmasked and pending stops the run at the target's check, as after MSR). In a
// mode without an SPSR or with a FIQ bank involved: the dispatcher, as before.
static void alu_pc_s_native(G *g)
{
    HdsPpcCode *h = &g->h;
    u32 slow = newlab(g), noIrq = newlab(g);
    flush_pend(g);
    ppc_mr(h, 7, 11);
    lptr(h, 3, X_CPU, RCTX);
    ppc_lwz(h, 4, A_CPSR, 3);
    ppc_rlwinm(h, 8, 4, 0, 27, 31);
    ppc_add(h, 8, RCTX, 8);
    ppc_lbz(h, 8, X_MODEBANK, 8);
    ppc_cmpwi(h, 1, 8, 0);
    bcl(g, 0, BO_T, CR_EQ1, slow);
    ppc_lwz(h, 6, A_SPSR, 3);
    bank_switch(g, slow);
    ppc_stw(h, 6, A_CPSR, 3);
    flags_to_cr(h, 6, 5);
    ppc_rlwinm(h, 8, 6, 0, 24, 24);
    ppc_cmpwi(h, 1, 8, 0);
    bcl(g, 0, BO_F, CR_EQ1, noIrq);
    ppc_lwz(h, 8, A_IRQ, 3);
    ppc_cmpwi(h, 1, 8, 0);
    bcl(g, 0, BO_T, CR_EQ1, noIrq);
    ppc_ld(h, 8, X_BIAS, RCTX);
    ppc_addis(h, 8, 8, (s32)(JIT_BIAS >> 16));
    ppc_std(h, 8, X_BIAS, RCTX);
    ppc_lis(h, 9, (s32)(JIT_BIAS >> 16));
    ppc_add_(h, RCYC, RCYC, 9);
    bind(g, 0, noIrq);
    ppc_rlwinm(h, 7, 7, 0, 0, 30);
    ppc_rlwimi(h, 7, 6, 27, 31, 31);           // bit 0: the new state
    exit_dyn(g, JIT_EXIT_BX, 7);
    bind(g, 0, slow);
    exit_dyn(g, JIT_EXIT_ALUPC_S, 7);
}

enum { K_FALLBACK, K_FALLBACK_END, K_NOP, K_DP, K_MUL, K_SINGLE, K_EXTRA, K_BLOCK, K_B, K_BX, K_BLX_REG, K_BLX_IMM, K_MRS, K_CLZ,
       K_MSR_F, K_CP15_C7, K_SWP, K_MSR_C, K_MRS_S, K_MSR_S, K_SWI, K_CP15_RD, K_CP15_HALT, K_DSP };

// MSR CPSR_f (flags byte only): the CPSR keeps its other bits, plus mode bit 4 (msr()).
static int msr_flags_only(u32 op)
{
    return !(op & (1u << 22)) && ((op >> 16) & 15) == 8;
}

// MSR CPSR with the control field (interrupt masks; a mode change goes to the
// interpreter at run time), register form not from r15
static int msr_control(const G *g, u32 op)
{
    if (!(g->j->opts & HDS_JIT_OPT_MSRC)) return 0;
    if ((op & (1u << 22)) || !(op & (1u << 16)) || (op >> 28) != 14) return 0;   // (conditional ones: the interpreter)
    return (op & (1u << 25)) || (op & 15) != 15;
}

// HDS_JIT_OPT_PSR: MSR SPSR (any fields), register form not from r15
static int msr_spsr(const G *g, u32 op)
{
    if (!(g->j->opts & HDS_JIT_OPT_PSR) || !(op & (1u << 22))) return 0;
    return (op & (1u << 25)) || (op & 15) != 15;
}

// MCR p15, 0, Rd, c7, ...: cache maintenance, not modelled (hds_cp15_write
// does nothing for it), 1 cycle; the two wait-for-interrupt forms halt.
static int cp15_c7_nop(const G *g, u32 op)
{
    u32 cm = op & 15, op2 = (op >> 5) & 7;
    if (g->arch != 5 || ((op >> 24) & 15) != 14 || !(op & 0x10) || (op & (1u << 20))) return 0;
    if (((op >> 8) & 15) != 15 || ((op >> 21) & 7) != 0 || ((op >> 16) & 15) != 7) return 0;
    return !((cm == 0 && op2 == 4) || (cm == 8 && op2 == 2));
}

// HDS_JIT_OPT_PSR: MCR p15, 0, Rd, c7, c0, 4 / c7, c8, 2 (wait for interrupt: games' idle loops, hundreds a frame)
static int cp15_c7_halt(const G *g, u32 op)
{
    u32 cm = op & 15, op2 = (op >> 5) & 7;
    if (!(g->j->opts & HDS_JIT_OPT_PSR)) return 0;
    if (g->arch != 5 || ((op >> 24) & 15) != 14 || !(op & 0x10) || (op & (1u << 20))) return 0;
    if (((op >> 8) & 15) != 15 || ((op >> 21) & 7) != 0 || ((op >> 16) & 15) != 7) return 0;
    return (cm == 0 && op2 == 4) || (cm == 8 && op2 == 2);
}

// HDS_JIT_OPT_PSR: MRC p15, 0, Rd, c1, c0, 0 (control) / c9, c1, 0 (DTCM region: the SDK's interrupt handler
// reads it at every interrupt) / c9, c1, 1 (ITCM region), Rd not r15: the register's offset in HdsArm, else -1.
static s32 cp15_read_field(const G *g, u32 op)
{
    u32 cn = (op >> 16) & 15, cm = op & 15, op2 = (op >> 5) & 7;
    if (!(g->j->opts & HDS_JIT_OPT_PSR) || g->arch != 5 || ((op >> 24) & 15) != 14 || !(op & 0x10) || !(op & (1u << 20))) return -1;
    if (((op >> 8) & 15) != 15 || ((op >> 21) & 7) != 0 || ((op >> 12) & 15) == 15) return -1;
    if (cn == 1 && cm == 0 && op2 == 0) return (s32)(offsetof(HdsArm, cp15) + offsetof(HdsCp15, control));
    if (cn == 9 && cm == 1 && op2 == 0) return (s32)(offsetof(HdsArm, cp15) + offsetof(HdsCp15, dtcmRegion));
    if (cn == 9 && cm == 1 && op2 == 1) return (s32)(offsetof(HdsArm, cp15) + offsetof(HdsCp15, itcmRegion));
    return -1;
}

// How the interpreter's decoder (hds_arm_exec_arm) would handle `op` on this CPU.
static int arm_kind(const G *g, u32 op)
{
    if ((op >> 28) == 15)
    {
        if (g->arch == 4) return K_NOP;
        if ((op & 0x0E000000u) == 0x0A000000u) return K_BLX_IMM;
        if ((op & 0x0D70F000u) == 0x0550F000u) return K_NOP;   // PLD
        return K_FALLBACK_END;
    }
    switch ((op >> 25) & 7)
    {
    case 0:
        if ((op & 0x90) == 0x90)
        {
            if (op & 0x60)
            {
                u32 sh = (op >> 5) & 3, load = (op >> 20) & 1;
                if (load || sh == 1) return K_EXTRA;
                return K_FALLBACK;   // LDRD / STRD (and their ARM7 writeback-only space)
            }
            if ((op & 0x0F800000u) == 0x00000000u || (op & 0x0F800000u) == 0x00800000u)
            {
                if ((op & 0x0FC00000u) == 0x00400000u) return K_FALLBACK_END;   // UMAAL: undefined
                if (!(op & (1u << 23)) && ((op >> 16) & 15) == 15) return K_FALLBACK;
                if ((op & (1u << 23)) && (((op >> 16) & 15) == 15 || ((op >> 12) & 15) == 15)) return K_FALLBACK;
                return K_MUL;
            }
            if ((op & 0x0FB00FF0u) == 0x01000090u && ((op >> 16) & 15) != 15 && ((op >> 12) & 15) != 15 && (op & 15) != 15)
                return K_SWP;
            return K_FALLBACK;   // SWP with r15, or undefined
        }
        if ((op & 0x01900000u) == 0x01000000u)
        {
            u32 op22 = (op >> 21) & 3;
            if (op & 0x80) return dsp_native(g, op) ? K_DSP : K_FALLBACK;   // DSP multiplies
            switch ((op >> 4) & 7)
            {
            case 0:
                if (op & (1u << 21))                                                                                    // MSR
                    return msr_flags_only(op) ? K_MSR_F : msr_control(g, op) ? K_MSR_C : msr_spsr(g, op) ? K_MSR_S : K_FALLBACK;
                if (op & (1u << 22)) return (g->j->opts & HDS_JIT_OPT_PSR) ? K_MRS_S : K_FALLBACK;   // MRS SPSR: mode dependent
                return K_MRS;
            case 1:
                if (op22 == 1) return K_BX;
                if (op22 == 3 && g->arch == 5) return K_CLZ;
                return K_FALLBACK_END;
            case 3:
                if (op22 == 1 && g->arch == 5) return K_BLX_REG;
                return K_FALLBACK_END;
            case 5:
                if (g->arch == 5) return K_FALLBACK;             // QADD / QSUB / QDADD / QDSUB
                return K_FALLBACK_END;
            default:
                return K_FALLBACK_END;                           // BKPT, undefined
            }
        }
        return K_DP;
    case 1:
        if ((op & 0x01900000u) == 0x01000000u)
            return (op & (1u << 21)) ? (msr_flags_only(op) ? K_MSR_F : msr_control(g, op) ? K_MSR_C : msr_spsr(g, op) ? K_MSR_S : K_FALLBACK)
                                     : K_FALLBACK_END;
        return K_DP;
    case 2:
        return K_SINGLE;
    case 3:
        if ((op & HDS_ARM_HLE_TRAP_MASK) == HDS_ARM_HLE_TRAP_BITS && (g->arch == 5 ? g->pc >= 0xFFFF0000u : g->pc < 0x4000u))
            return K_FALLBACK;   // built-in BIOS trap: the block goes on (an undefined one has branched: exit)
        return (op & 0x10) ? K_FALLBACK_END : K_SINGLE;
    case 4:
        return block_native(g, (op >> 16) & 15, op & 0xFFFF, (op >> 22) & 1, (op >> 21) & 1) ? K_BLOCK : K_FALLBACK;
    case 5:
        return K_B;
    default:
        if (cp15_c7_nop(g, op)) return K_CP15_C7;
        if (cp15_read_field(g, op) >= 0) return K_CP15_RD;
        if (cp15_c7_halt(g, op)) return K_CP15_HALT;
        if (((op >> 25) & 7) == 7 && (op & (1u << 24)))                                      // SWI
            return (g->arch == 4 && (op >> 28) == 14 && (g->j->opts & HDS_JIT_OPT_PSR)) ? K_SWI : K_FALLBACK_END;
        return K_FALLBACK;                                                                   // coprocessor
    }
}

// HDS_JIT_OPT_SENDLOOP: is this ARM9 STR the store of a word copy loop to
// one address (MI_CpuSend32's shape), all four instructions in this block?
//   L:      CMP   rS, rE
//   L + 4:  LDMccIA rS!, {rX}
//   L + 8:  STRcc rX, [rD]
//   L + 12: Bcc   L
// Returns rS | rX << 4 | rE << 8 | cc << 12 | 1 << 16 (0: no). The words
// are in the block, so a change to any of them drops it.
static u32 send_desc(const G *g)
{
    u32 op = g->op, cc = op >> 28, cmp, ldm, b, s, e, x, d;
    if (!(g->j->opts & HDS_JIT_OPT_SENDLOOP) || g->arch != 5 || g->thumb || g->idx < 2 || g->idx + 1 >= g->n) return 0;
    if ((op & 0x0FF00FFFu) != 0x05800000u || cc >= 14) return 0;   // STRcc rX, [rD]
    cmp = hds_load_le32(g->code + (g->idx - 2) * 4);
    ldm = hds_load_le32(g->code + (g->idx - 1) * 4);
    b = hds_load_le32(g->code + (g->idx + 1) * 4);
    if ((cmp & 0xFFF0FFF0u) != 0xE1500000u) return 0;               // CMP rS, rE
    s = (cmp >> 16) & 15;
    e = cmp & 15;
    x = (op >> 12) & 15;
    d = (op >> 16) & 15;
    if (ldm != ((cc << 28) | 0x08B00000u | (s << 16) | (1u << x))) return 0;   // LDMccIA rS!, {rX}
    if (b != ((cc << 28) | 0x0AFFFFFBu)) return 0;                  // Bcc L
    if (s == 15 || e == 15 || x == 15 || d == 15 || s == e || x == s || x == e || d == s || d == x) return 0;
    return s | (x << 4) | (e << 8) | (cc << 12) | (1u << 16);
}

static int emit_arm(G *g)
{
    HdsPpcCode *h = &g->h;
    u32 op = g->op, cond = op >> 28;
    int kind = arm_kind(g, op), r = R_CONT;
    g->send = send_desc(g);
    if (kind == K_FALLBACK || kind == K_FALLBACK_END)
    {
        fallback(g);
        if (kind == K_FALLBACK) return R_CONT;
        return cond >= 14 ? R_END : R_END_COND;   // traps when its condition passes
    }
    if (kind == K_NOP) return R_CONT;
    if (cond < 14)
    {
        int mem = kind == K_SINGLE || kind == K_EXTRA || kind == K_BLOCK || kind == K_SWP;
        cond_begin(g, cond, mem, kind == K_SWP || (mem && ((op >> 20) & 1)));
    }
    switch (kind)
    {
    case K_DP: r = arm_dp(g, op); break;
    case K_MUL: r = arm_multiply(g, op); break;
    case K_DSP: r = arm_dsp(g, op); break;
    case K_SINGLE: r = arm_single(g, op); break;
    case K_EXTRA: r = arm_extra(g, op); break;
    case K_SWP: r = arm_swap(g, op); break;
    case K_BLOCK:
        r = block_xfer(g, (op >> 16) & 15, op & 0xFFFF, (op >> 24) & 1, (op >> 23) & 1, (op >> 21) & 1, (op >> 20) & 1, 4, (op >> 22) & 1);
        break;
    case K_B:
    {
        s32 off = (s32)(op << 8) >> 6;
        if (op & (1u << 24)) li32(h, RG(14), g->pc + 4);
        jump_static(g, g->pc + 8 + (u32)off, 0);
        r = R_END;
        break;
    }
    case K_BLX_IMM:
    {
        s32 off = ((s32)(op << 8) >> 6) + (s32)((op >> 23) & 2);
        li32(h, RG(14), g->pc + 4);
        jump_static(g, g->pc + 8 + (u32)off, 1);
        r = R_END;
        break;
    }
    case K_BX:
        exit_dyn(g, JIT_EXIT_BX, reg_val(g, op & 15, 7, g->pc + 8));
        r = R_END;
        break;
    case K_BLX_REG:
        ppc_mr(h, 11, reg_val(g, op & 15, 7, g->pc + 8));
        li32(h, RG(14), g->pc + 4);
        exit_dyn(g, JIT_EXIT_BX, 11);
        r = R_END;
        break;
    case K_MRS:
    {
        u32 rd = (op >> 12) & 15;
        if (rd != 15)
        {
            lptr(h, 3, X_CPU, RCTX);
            cr_to_nzcv(h, 5, 6);
            ppc_lwz(h, 6, A_CPSR, 3);
            ppc_rlwinm(h, 6, 6, 0, 4, 31);
            ppc_or(h, RG(rd), 6, 5);
        }
        break;
    }
    case K_SWI:
        swi_native(g, g->pc + 4);
        r = R_END;
        break;
    case K_MRS_S:
    {
        // the interpreter's MRS of the SPSR: the current mode's, the CPSR in the modes without one
        u32 rd = (op >> 12) & 15, has = newlab(g);
        if (rd != 15)
        {
            lptr(h, 3, X_CPU, RCTX);
            ppc_lwz(h, 6, A_CPSR, 3);
            ppc_rlwinm(h, 8, 6, 0, 27, 31);
            ppc_add(h, 8, RCTX, 8);
            ppc_lbz(h, 8, X_MODEBANK, 8);
            ppc_cmpwi(h, 1, 8, 0);
            ppc_lwz(h, 4, A_SPSR, 3);
            bcl(g, 0, BO_F, CR_EQ1, has);
            cr_to_nzcv(h, 5, 4);                   // (the live flags: stale in memory)
            ppc_rlwinm(h, 6, 6, 0, 4, 31);
            ppc_or(h, 4, 6, 5);
            bind(g, 0, has);
            ppc_mr(h, RG(rd), 4);
        }
        break;
    }
    case K_MSR_S:
    {
        // the interpreter's msr() for the SPSR: every field written is kept, bit 4 set; nothing in the modes
        // without an SPSR
        u32 v, mask = ((op & (1u << 16)) ? 0x000000FFu : 0) | ((op & (1u << 17)) ? 0x0000FF00u : 0) |
                      ((op & (1u << 18)) ? 0x00FF0000u : 0) | ((op & (1u << 19)) ? 0xFF000000u : 0), none = newlab(g);
        if (op & (1u << 25))
        {
            li32(h, 7, hds_ror(op & 0xFF, (op >> 7) & 30));
            v = 7;
        }
        else
            v = reg_val(g, op & 15, 7, g->pc + 8);
        lptr(h, 3, X_CPU, RCTX);
        ppc_lwz(h, 6, A_CPSR, 3);
        ppc_rlwinm(h, 8, 6, 0, 27, 31);
        ppc_add(h, 8, RCTX, 8);
        ppc_lbz(h, 8, X_MODEBANK, 8);
        ppc_cmpwi(h, 1, 8, 0);
        bcl(g, 0, BO_T, CR_EQ1, none);
        ppc_lwz(h, 4, A_SPSR, 3);
        ppc_li32u(h, 5, mask);
        ppc_andc(h, 4, 4, 5);
        ppc_and(h, 8, v, 5);
        ppc_or(h, 4, 4, 8);
        ppc_ori(h, 4, 4, 0x10);
        ppc_stw(h, 4, A_SPSR, 3);
        bind(g, 0, none);
        break;
    }
    case K_MSR_C:
    {
        // the interpreter's msr() for CPSR: mask from the fields (control,
        // flags), user mode: flags only, T and bit 4 as there; when the mode
        // bits would change (banked registers), the interpreter does it all
        u32 v, mask = ((op & (1u << 16)) ? 0x000000FFu : 0) | ((op & (1u << 19)) ? 0xFF000000u : 0), slow = newlab(g), done = newlab(g),
            noIrq = newlab(g), usr = newlab(g), apply = newlab(g);
        mask &= ~HDS_PSR_T;
        if (op & (1u << 25))
        {
            li32(h, 7, hds_ror(op & 0xFF, (op >> 7) & 30));
            v = 7;
        }
        else
            v = reg_val(g, op & 15, 7, g->pc + 8);
        flush_pend(g);
        lptr(h, 3, X_CPU, RCTX);
        ppc_lwz(h, 4, A_CPSR, 3);
        cr_to_nzcv(h, 5, 6);                       // the live flags (stale in memory)
        ppc_rlwinm(h, 4, 4, 0, 4, 31);
        ppc_or(h, 4, 4, 5);
        ppc_li32u(h, 5, mask);
        ppc_rlwinm(h, 6, 4, 0, 27, 31);
        ppc_cmpwi(h, 1, 6, 0x10);
        bcl(g, 0, BO_F, CR_EQ1, usr);
        ppc_li32u(h, 5, mask & 0xFF000000u);       // user mode: the flags only
        bind(g, 0, usr);
        ppc_andc(h, 6, 4, 5);
        ppc_and(h, 8, v, 5);
        ppc_or(h, 6, 6, 8);
        ppc_ori(h, 6, 6, 0x10);
        ppc_xor(h, 8, 6, 4);
        ppc_rlwinm(h, 8, 8, 0, 27, 31);
        ppc_cmpwi(h, 1, 8, 0);
        bcl(g, 0, BO_F, CR_EQ1, slow);             // the mode changes
        bind(g, 0, apply);
        ppc_stw(h, 6, A_CPSR, 3);
        if (mask & 0xF0000000u) flags_to_cr(h, 6, 5);
        // interrupts unmasked with one pending: stop at the next instruction (as check_exit)
        ppc_rlwinm(h, 8, 6, 0, 24, 24);
        ppc_cmpwi(h, 1, 8, 0);
        bcl(g, 0, BO_F, CR_EQ1, noIrq);
        ppc_lwz(h, 8, A_IRQ, 3);
        ppc_cmpwi(h, 1, 8, 0);
        bcl(g, 0, BO_T, CR_EQ1, noIrq);
        ppc_ld(h, 8, X_BIAS, RCTX);
        ppc_addis(h, 8, 8, (s32)(JIT_BIAS >> 16));
        ppc_std(h, 8, X_BIAS, RCTX);
        ppc_lis(h, 9, (s32)(JIT_BIAS >> 16));
        ppc_add_(h, RCYC, RCYC, 9);
        bind(g, 0, noIrq);
        // the boundary after it is read from memory (fallback() below sets
        // fellBack): what the interpreter's path leaves there, the ARM7's
        // last fetch (this instruction) and no ARM9 interlock pending
        if (g->arch == 4)
        {
            li32(h, 4, g->pc);
            ppc_stw(h, 4, A_LAST, 3);
        }
        else
        {
            ppc_li(h, 4, 0);
            ppc_stw(h, 4, A_ILC, 3);
        }
        // this path's fetch time (the interpreter's path charges its own)
        if (g->arch == 5) g->pend += (s32)g->c9;
        flush_pend(g);
        bl_(g, 0, done);
        bind(g, 0, slow);
        if (g->j->opts & HDS_JIT_OPT_PSR)
        {
            // the bank change here (r4 the old CPSR, r6 the new one), then the rest as without one
            u32 fiq = newlab(g);
            bank_switch(g, fiq);
            bl_(g, 0, apply);
            bind(g, 0, fiq);
        }
        fallback(g);                               // sets fellBack: no fetch time added after
        bind(g, 0, done);
        break;
    }
    case K_MSR_F:
    {
        u32 v;
        if (op & (1u << 25))
        {
            li32(h, 7, hds_ror(op & 0xFF, (op >> 7) & 30));
            v = 7;
        }
        else
            v = reg_val(g, op & 15, 7, g->pc + 8);
        flags_to_cr(h, v, 5);
        lptr(h, 3, X_CPU, RCTX);
        ppc_lwz(h, 4, A_CPSR, 3);
        ppc_rlwimi(h, 4, v, 0, 4, 7);   // Q and bits 26-24 (NZCV live in the CR)
        ppc_ori(h, 4, 4, 0x10);
        ppc_stw(h, 4, A_CPSR, 3);
        break;
    }
    case K_CP15_C7:
        g->pend += 1;
        break;
    case K_CP15_HALT:
        // hds_cp15_write: halted, 1 cycle; then what check_exit does for a halted CPU after the interpreter's
        // path: the exit bias, so the run stops at the next instruction
        lptr(h, 3, X_CPU, RCTX);
        ppc_li(h, 4, 1);
        ppc_stw(h, 4, A_HALTED, 3);
        ppc_ld(h, 8, X_BIAS, RCTX);
        ppc_addis(h, 8, 8, (s32)(JIT_BIAS >> 16));
        ppc_std(h, 8, X_BIAS, RCTX);
        ppc_lis(h, 9, (s32)(JIT_BIAS >> 16));
        ppc_add_(h, RCYC, RCYC, 9);
        g->pend += 1;
        break;
    case K_CP15_RD:
        // the interpreter's coprocessor(): the register's value, 1 cycle
        lptr(h, 3, X_CPU, RCTX);
        ppc_lwz(h, RG((op >> 12) & 15), cp15_read_field(g, op), 3);
        g->pend += 1;
        break;
    case K_CLZ:
    {
        u32 rd = (op >> 12) & 15;
        if (rd != 15) ppc_cntlzw(h, RG(rd), reg_val(g, op & 15, 7, g->pc + 8));
        break;
    }
    default: break;
    }
    if (g->conditional)
    {
        cond_end(g);
        if (r == R_END) r = R_END_COND;
    }
    return r;
}

// ---------------------------------------------------------------------------
// Thumb state (hds_arm_t.cpp)

static int thumb_alu(G *g, u32 op)
{
    HdsPpcCode *h = &g->h;
    u32 rd = op & 7, rs = (op >> 3) & 7;
    u32 a = RG(rd), b = RG(rs);
    switch ((op >> 6) & 15)
    {
    case 0x0: ppc_and(h, a, a, b); set_nz(g, a); break;
    case 0x1: ppc_xor(h, a, a, b); set_nz(g, a); break;
    case 0x2: case 0x3: case 0x4: case 0x7:
    {
        static const u8 type[16] = { 0, 0, 0, 1, 2, 0, 0, 3 };
        ppc_rlwinm(h, 6, b, 0, 24, 31);
        shift_by_reg(g, type[(op >> 6) & 7], a, 1);
        ppc_mr(h, a, 7);
        set_nz(g, a);
        g->pend += 1;
        break;
    }
    case 0x5: adc(g, a, b, 1); ppc_mr(h, a, 11); break;
    case 0x6: ppc_nor(h, 0, b, b); adc(g, a, 0, 1); ppc_mr(h, a, 11); break;
    case 0x8: ppc_and(h, 11, a, b); set_nz(g, 11); break;
    case 0x9:
        ppc_li(h, 8, 0);
        ppc_neg(h, 11, b);
        flags_sub(g, 8, b, 11);
        ppc_mr(h, a, 11);
        break;
    case 0xA: ppc_subf(h, 11, b, a); flags_sub(g, a, b, 11); break;
    case 0xB: ppc_add(h, 11, a, b); flags_add(g, a, b, 11); break;
    case 0xC: ppc_or(h, a, a, b); set_nz(g, a); break;
    case 0xD:
        if (g->arch == 4) arm7_mul_m(g, a, 1);
        ppc_mullw(h, a, a, b);
        set_nz(g, a);
        if (g->arch == 4)
        {
            set_c_const(g, 0);
            flush_pend(g);
            ppc_add_(h, RCYC, RCYC, 3);
        }
        else
            g->pend += 3;
        break;
    case 0xE: ppc_andc(h, a, a, b); set_nz(g, a); break;
    default: ppc_nor(h, a, b, b); set_nz(g, a); break;
    }
    return R_CONT;
}

static int thumb_hireg(G *g, u32 op)
{
    HdsPpcCode *h = &g->h;
    u32 rd = (op & 7) | ((op >> 4) & 8), rs = (op >> 3) & 15;
    u32 b = reg_val(g, rs, 7, g->pc + 4);
    switch ((op >> 8) & 3)
    {
    case 0:
        if (rd == 15)
        {
            li32(h, 8, g->pc + 4);
            ppc_add(h, 11, 8, b);
            exit_dyn(g, JIT_EXIT_JUMP, 11);
            return R_END;
        }
        ppc_add(h, RG(rd), RG(rd), b);
        return R_CONT;
    case 1:
    {
        u32 a = reg_val(g, rd, 8, g->pc + 4);
        ppc_subf(h, 11, b, a);
        flags_sub(g, a, b, 11);
        return R_CONT;
    }
    case 2:
        if (rd == 15)
        {
            exit_dyn(g, JIT_EXIT_JUMP, b);
            return R_END;
        }
        ppc_mr(h, RG(rd), b);
        return R_CONT;
    default:
        if ((op & 0x80) && g->arch == 5)
        {
            ppc_mr(h, 11, b);
            li32(h, RG(14), (g->pc + 2) | 1);
            exit_dyn(g, JIT_EXIT_BX, 11);
        }
        else
            exit_dyn(g, JIT_EXIT_BX, b);
        return R_END;
    }
}

// Loads and stores with the address in r11 (thumb_load_at / thumb_store_at: in A).
static int thumb_load_at(G *g, int kind, u32 rd, int wordLat, u32 A)
{
    g->wantLat = wordLat == 1;
    mem_access_ov(g, kind, A, RG(rd), 0, (wordLat && g->arch == 5 && A == 11) ? (1u << 11) : 0);
    g->dataAccess = 1;
    if (g->arch == 4) g->pend += 1;
    if (wordLat == 1) produce_word_lat(g, rd, A);
    else if (wordLat == 2) produce_static(g, rd, 1);
    else produce_static(g, rd, 2);
    return R_CONT;
}

static int thumb_load(G *g, int kind, u32 rd, int wordLat) { return thumb_load_at(g, kind, rd, wordLat, 11); }

static int thumb_store_at(G *g, int kind, u32 rd, u32 A)
{
    mem_access_ov(g, kind, A, RG(rd), 0, 0);
    g->dataAccess = 1;
    return R_CONT;
}

static int thumb_store(G *g, int kind, u32 rd) { return thumb_store_at(g, kind, rd, 11); }

// [Rb, #off]: the address register (HDS_JIT_OPT_ISEL: Rb itself for an offset
// of 0 when a load does not overwrite it), else r11 = Rb + off.
static u32 thumb_addr(G *g, u32 rb, u32 off, int load, u32 rd)
{
    if (isel_on(g) && !off && !(load && rd == rb)) return RG(rb);
    ppc_addi(&g->h, 11, RG(rb), (s32)off);
    return 11;
}

static int emit_thumb(G *g)
{
    HdsPpcCode *h = &g->h;
    u32 op = g->op, rd = op & 7, rs = (op >> 3) & 7;
    switch (op >> 11)
    {
    case 0x00:
    {
        u32 amt = (op >> 6) & 31, v = RG(rs);
        if (amt)
        {
            ppc_rlwinm(h, 5, v, amt - 1, 0, 31);
            ppc_cmpwi(h, 3, 5, 0);
            ppc_rlwinm(h, RG(rd), v, amt, 0, 31 - amt);
        }
        else
            ppc_mr(h, RG(rd), v);
        set_nz(g, RG(rd));
        return R_CONT;
    }
    case 0x01:
    {
        u32 amt = (op >> 6) & 31, v = RG(rs);
        if (amt)
        {
            ppc_rlwinm(h, 5, v, 32 - amt, 0, 31);
            ppc_cmpwi(h, 3, 5, 0);
            ppc_rlwinm(h, RG(rd), v, 32 - amt, amt, 31);
        }
        else
        {
            ppc_cmpwi(h, 3, v, 0);
            ppc_li(h, RG(rd), 0);
        }
        set_nz(g, RG(rd));
        return R_CONT;
    }
    case 0x02:
    {
        u32 amt = (op >> 6) & 31, v = RG(rs);
        if (amt)
        {
            ppc_rlwinm(h, 5, v, 32 - amt, 0, 31);
            ppc_cmpwi(h, 3, 5, 0);
            ppc_srawi(h, RG(rd), v, amt);
        }
        else
        {
            ppc_cmpwi(h, 3, v, 0);
            ppc_srawi(h, RG(rd), v, 31);
        }
        set_nz(g, RG(rd));
        return R_CONT;
    }
    case 0x03:
    {
        u32 a = RG(rs), b;
        if (isel_on(g))
        {
            // the result straight into Rd when it is neither operand; #imm3 from the constant
            u32 d = RG(rd);
            if (op & 0x0400) d = arith_imm(g, d, a, (op >> 6) & 7, (op & 0x0200) != 0, 1);
            else
            {
                b = RG((op >> 6) & 7);
                if (d == a || d == b) d = 11;
                if (op & 0x0200)
                {
                    ppc_subf(h, d, b, a);
                    flags_sub(g, a, b, d);
                }
                else
                {
                    ppc_add(h, d, a, b);
                    flags_add(g, a, b, d);
                }
            }
            if (d != RG(rd)) ppc_mr(h, RG(rd), d);
            return R_CONT;
        }
        if (op & 0x0400)
        {
            ppc_li(h, 7, (s32)((op >> 6) & 7));
            b = 7;
        }
        else
            b = RG((op >> 6) & 7);
        if (op & 0x0200)
        {
            ppc_subf(h, 11, b, a);
            flags_sub(g, a, b, 11);
        }
        else
        {
            ppc_add(h, 11, a, b);
            flags_add(g, a, b, 11);
        }
        ppc_mr(h, RG(rd), 11);
        return R_CONT;
    }
    case 0x04:
        rd = (op >> 8) & 7;
        ppc_li(h, RG(rd), (s32)(op & 0xFF));
        set_nz(g, RG(rd));
        return R_CONT;
    case 0x05: case 0x06: case 0x07:
    {
        u32 a;
        rd = (op >> 8) & 7;
        a = RG(rd);
        if (isel_on(g))
        {
            // CMP / ADD / SUB #imm8 with the flags from the constant
            u32 d = arith_imm(g, (op >> 11) == 0x05 ? 11u : a, a, op & 0xFF, (op >> 11) != 0x06, 1);
            if ((op >> 11) != 0x05 && d != a) ppc_mr(h, a, d);
            return R_CONT;
        }
        ppc_li(h, 7, (s32)(op & 0xFF));
        if ((op >> 11) == 0x06)
        {
            ppc_add(h, 11, a, 7);
            flags_add(g, a, 7, 11);
        }
        else
        {
            ppc_subf(h, 11, 7, a);
            flags_sub(g, a, 7, 11);
        }
        if ((op >> 11) != 0x05) ppc_mr(h, RG(rd), 11);
        return R_CONT;
    }
    case 0x08:
        return (op & 0x0400) ? thumb_hireg(g, op) : thumb_alu(g, op);
    case 0x09:
    {
        u32 addr = ((g->pc + 4) & ~2u) + (op & 0xFF) * 4;
        rd = (op >> 8) & 7;
        if (literal_load(g, 0, addr, RG(rd)))
        {
            // thumb_load's state (aligned: latency 1)
            g->dataAccess = 1;
            if (g->arch == 4) g->pend += 1;
            produce_static(g, rd, 1);
            return R_CONT;
        }
        li32(h, 11, addr);
        return thumb_load(g, M_LD32R, rd, 2);
    }
    case 0x0A: case 0x0B:
        ppc_add(h, 11, RG(rs), RG((op >> 6) & 7));
        switch ((op >> 9) & 7)
        {
        case 0: return thumb_store(g, M_ST32, rd);
        case 1: return thumb_store(g, M_ST16, rd);
        case 2: return thumb_store(g, M_ST8, rd);
        case 3: return thumb_load(g, M_LDS8, rd, 0);
        case 4: return thumb_load(g, M_LD32R, rd, 1);
        case 5: return thumb_load(g, M_LD16, rd, 0);
        case 6: return thumb_load(g, M_LD8, rd, 0);
        default: return thumb_load(g, M_LDS16, rd, 0);
        }
    case 0x0C: return thumb_store_at(g, M_ST32, rd, thumb_addr(g, rs, ((op >> 6) & 31) * 4, 0, rd));
    case 0x0D: return thumb_load_at(g, M_LD32R, rd, 1, thumb_addr(g, rs, ((op >> 6) & 31) * 4, 1, rd));
    case 0x0E: return thumb_store_at(g, M_ST8, rd, thumb_addr(g, rs, (op >> 6) & 31, 0, rd));
    case 0x0F: return thumb_load_at(g, M_LD8, rd, 0, thumb_addr(g, rs, (op >> 6) & 31, 1, rd));
    case 0x10: return thumb_store_at(g, M_ST16, rd, thumb_addr(g, rs, ((op >> 6) & 31) * 2, 0, rd));
    case 0x11: return thumb_load_at(g, M_LD16, rd, 0, thumb_addr(g, rs, ((op >> 6) & 31) * 2, 1, rd));
    case 0x12: return thumb_store_at(g, M_ST32, (op >> 8) & 7, thumb_addr(g, 13, (op & 0xFF) * 4, 0, (op >> 8) & 7));
    case 0x13: return thumb_load_at(g, M_LD32R, (op >> 8) & 7, 1, thumb_addr(g, 13, (op & 0xFF) * 4, 1, (op >> 8) & 7));
    case 0x14: li32(h, RG((op >> 8) & 7), ((g->pc + 4) & ~2u) + (op & 0xFF) * 4); return R_CONT;
    case 0x15: ppc_addi(h, RG((op >> 8) & 7), RG(13), (s32)((op & 0xFF) * 4)); return R_CONT;
    case 0x16: case 0x17:
        switch ((op >> 8) & 15)
        {
        case 0x0:
            ppc_addi(h, RG(13), RG(13), (op & 0x80) ? -(s32)((op & 0x7F) * 4) : (s32)((op & 0x7F) * 4));
            return R_CONT;
        case 0x4: case 0x5:
        {
            u32 list = (op & 0xFF) | ((op & 0x100) ? 0x4000u : 0);
            if (!list) break;
            return block_xfer(g, 13, list, 1, 0, 1, 0, 2, 0);
        }
        case 0xC: case 0xD:
        {
            u32 list = (op & 0xFF) | ((op & 0x100) ? 0x8000u : 0);
            if (!list) break;
            return block_xfer(g, 13, list, 0, 1, 1, 1, 2, 0);
        }
        default: break;
        }
        fallback(g);
        return (((op >> 8) & 15) == 0x4 || ((op >> 8) & 15) == 0x5 || ((op >> 8) & 15) == 0xC || ((op >> 8) & 15) == 0xD)
                   ? R_CONT : R_END;
    case 0x18: case 0x19:
    {
        u32 rb = (op >> 8) & 7, list = op & 0xFF;
        if (!block_native(g, rb, list, 0, 1))
        {
            fallback(g);
            return R_CONT;
        }
        return block_xfer(g, rb, list, 0, 1, 1, (op >> 11) == 0x19, 2, 0);
    }
    case 0x1A: case 0x1B:
    {
        u32 cond = (op >> 8) & 15;
        int r;
        if (cond == 15 && g->arch == 4 && (g->j->opts & HDS_JIT_OPT_PSR))
        {
            swi_native(g, g->pc + 2);
            return R_END;
        }
        if (cond >= 14)
        {
            fallback(g);
            return R_END;
        }
        cond_begin(g, cond, 0, 0);
        jump_static(g, g->pc + 4 + (u32)((s32)(s8)(op & 0xFF) * 2), 1);
        r = R_END_COND;
        cond_end(g);
        return r;
    }
    case 0x1C:
        jump_static(g, g->pc + 4 + (u32)(((s32)(op << 21)) >> 20), 1);
        return R_END;
    case 0x1D:
        if (g->arch == 4 || (op & 1))
        {
            fallback(g);
            return R_END;
        }
        if (g->lrValid)
        {
            u32 target = (g->lrConst + ((op & 0x7FF) << 1)) & ~3u;
            li32(h, RG(14), (g->pc + 2) | 1);
            jump_static(g, target, 0);
        }
        else
        {
            ppc_addi(h, 11, RG(14), (s32)((op & 0x7FF) << 1));
            ppc_rlwinm(h, 11, 11, 0, 0, 29);
            li32(h, RG(14), (g->pc + 2) | 1);
            exit_dyn(g, JIT_EXIT_BX, 11);
        }
        return R_END;
    case 0x1E:
        g->lrConst = g->pc + 4 + (u32)(((s32)(op << 21)) >> 9);
        li32(h, RG(14), g->lrConst);
        g->lrValidNext = 1;
        return R_CONT;
    default:
        if (g->lrValid)
        {
            u32 target = g->lrConst + ((op & 0x7FF) << 1);
            li32(h, RG(14), (g->pc + 2) | 1);
            jump_static(g, target, 1);
        }
        else
        {
            ppc_addi(h, 11, RG(14), (s32)((op & 0x7FF) << 1));
            li32(h, RG(14), (g->pc + 2) | 1);
            exit_dyn(g, JIT_EXIT_JUMP, 11);
        }
        return R_END;
    }
}

// Self branch candidates for the idle skip (is_branch in hds_arm.cpp, with
// the target equal to the instruction itself).
static int idle_candidate(const G *g)
{
    u32 op = g->op;
    if (g->thumb)
    {
        if ((op & 0xF800) == 0xE000) return g->pc + 4 + (u32)(((s32)(op << 21)) >> 20) == g->pc;
        if ((op & 0xF000) == 0xD000 && ((op >> 8) & 15) < 14) return g->pc + 4 + (u32)((s32)(s8)(op & 0xFF) * 2) == g->pc;
        return 0;
    }
    if ((op >> 28) == 15) return 0;
    if ((op & 0x0F000000) == 0x0A000000) return g->pc + 8 + (u32)((s32)(op << 8) >> 6) == g->pc;
    return 0;
}

// ---------------------------------------------------------------------------
// Block driver

static void load_op(G *g, u32 i)
{
    g->idx = i;
    g->pc = g->startPc + i * g->isize;
    g->op = g->thumb ? hds_load_le16(g->code + i * 2) : hds_load_le32(g->code + i * 4);
    g->conditional = 0;
    g->dataAccess = 0;
    g->out = OUT_NONE;
    g->wantLat = g->latDone = 0;
    g->fellBack = 0;
    g->idleCand = idle_candidate(g);
    g->c9 = g->arch == 5 ? code9_cost(g) : 0;
    g->lrValid = g->lrValidNext;
    g->lrValidNext = 0;
}

static void next_state(G *g)
{
    if (g->fellBack)
    {
        g->fs = g->arch == 4 ? FS_MEM : FS_SEQ;
        g->il = g->arch == 5 ? IL_MEM : IL_NONE;
    }
    else
    {
        g->fs = (g->arch == 4 && g->dataAccess) ? (g->conditional ? FS_CR7 : FS_N) : FS_SEQ;
        if (g->out == OUT_NONE) g->il = IL_NONE;
        else
        {
            g->il = (g->out == OUT_REG || g->conditional) ? IL_REG : IL_STATIC;
            g->ilReg = g->outReg;
            g->ilLat = g->outLat;
        }
    }
    g->prevPc = g->pc;
}

// The entry of instruction i (the current one; its body at label `body`):
// what the dispatcher charges before entering the body (HDS_JIT_OPT_ENTRY).
static void note_entry(G *g, u32 i, u32 body)
{
    JitEntry *e = &g->ent[i];
    memset(e, 0, sizeof(*e));
    g->bodyLab[i] = body;
    e->op = g->op;
    e->costS = (u16)(g->arch == 5 ? 0 : fetch_cost(g, 1));
    e->costN = (u16)(g->arch == 5 ? 0 : fetch_cost(g, 0));
    e->mask = (u16)read_mask(g);
    e->idx = (u16)i;
}

// The branches of a compiled unit laid out at hot / cold; 0 if one is out of reach.
static int resolve_fixes(G *g, u32 *hot, u32 *cold)
{
    u32 i;
    for (i = 0; i < g->nfix; i++)
    {
        const GFix *f = &g->fix[i];
        u32 *at = (f->cold ? cold : hot) + f->pos;
        const u32 *to;
        s64 off;
        if (f->isAbs) to = f->target;
        else
        {
            const GLabel *l = &g->lab[f->label];
            if (!l->bound) return 0;
            to = (l->cold ? cold : hot) + l->pos;
        }
        off = (s64)(uintptr_t)to - (s64)(uintptr_t)at;
        if ((*at >> 26) == 16)
        {
            if (off < -32768 || off > 32767) return 0;
            *at = (*at & ~0xFFFCu) | ((u32)off & 0xFFFCu);
        }
        else
        {
            if (off < -0x2000000 || off > 0x1FFFFFC) return 0;   // (direct_entry keeps calls in reach)
            *at = (*at & ~0x03FFFFFCu) | ((u32)off & 0x03FFFFFCu);
        }
    }
    return 1;
}

static int gen_try(G *g, u32 n, JitBlock *b, JitEntry *ent)
{
    HdsJit *j = g->j;
    int entOpt;
    u32 linkFirst = j->nlinkPool, i, body0, dyn, hotWords, total, ninsns;
    int arena = (j->opts & HDS_JIT_OPT_ARENA) != 0;
    u32 *hot = arena ? j->hotBuf : j->mem + j->pos, *cold;
    int r = R_CONT;
    g->h.buf = hot;
    g->h.pos = 0;
    g->h.cap = 8192;
    g->h.overflow = 0;
    g->c.buf = j->coldBuf;
    g->c.pos = 0;
    g->c.cap = j->coldCap;
    g->c.overflow = 0;
    g->nlab = g->nfix = g->nsite = 0;
    g->fail = 0;
    g->pend = 0;
    g->lrValidNext = 0;
    g->fs = FS_MEM;
    g->il = IL_MEM;
    g->prevPc = 0;
    g->n = n;
    g->bsLab[0] = g->bsLab[1] = 0xFFFFFFFFu;
    g->partOn = (j->opts & HDS_JIT_OPT_PROF) != 0;
    g->partSp = g->partHp = g->partCp = 0;
    memset(g->partH, 0, sizeof(g->partH));
    memset(g->partC, 0, sizeof(g->partC));
    load_op(g, 0);
    // branch entry (hot), then the dynamic entry (cold) joining it
    begin(g, 0, MODE_BR, 0xFFFFFFFFu, 0);
    body0 = newlab(g);
    bind(g, 0, body0);
    if (j->opts & HDS_JIT_OPT_PROF)
    {
        // the time since the last block entry to that block, then this one
        // current (r0, r3-r5 are free here; no record forms: cr0 is live)
        HdsPpcCode *h = &g->h;
        part_push(g, HDS_JIT_PART_PROF);
        b->prof[0] = b->prof[1] = 0;
        ppc_put(h, (31u << 26) | (0u << 21) | (((268u & 31u) << 5 | (268u >> 5)) << 11) | (371u << 1));   // mftb r0
        ppc_lwz(h, 3, X_PLAST, RCTX);
        ppc_stw(h, 0, X_PLAST, RCTX);
        ppc_subf(h, 3, 3, 0);
        lptr(h, 4, X_PCUR, RCTX);
        ppc_lwz(h, 5, 0, 4);
        ppc_add(h, 5, 5, 3);
        ppc_stw(h, 5, 0, 4);
        ppc_lwz(h, 5, 4, 4);
        ppc_addi(h, 5, 5, 1);
        ppc_stw(h, 5, 4, 4);
        liptr(h, 4, b->prof);
        sptr(h, 4, X_PCUR, RCTX);
        part_pop(g);
    }
    // HDS_JIT_OPT_ENTRY: no dynamic entry code but for an idle loop's branch
    // (the dispatcher charges what it would, then enters the body)
    entOpt = (j->opts & HDS_JIT_OPT_ENTRY) != 0;
    note_entry(g, 0, body0);
    dyn = 0xFFFFFFFFu;
    if (!entOpt || g->idleCand)
    {
        dyn = newlab(g);
        begin(g, 1, MODE_DYN, dyn, 0);
        bl_(g, 1, body0);
    }
    g->entryLab[0] = dyn;
    for (i = 0; i < n; i++)
    {
        if (i)
        {
            load_op(g, i);
            begin(g, 0, MODE_NORMAL, 0xFFFFFFFFu, 0);
            g->entryLab[i] = g->bodyLab[i] = 0xFFFFFFFFu;
            if (!g->lrValid)
            {
                // an entry here (a run that stopped before this instruction
                // resumes in this block): the costs read from memory as at
                // the block's start, then the same body
                u32 body = newlab(g);
                flush_pend(g);
                bind(g, 0, body);
                note_entry(g, i, body);
                if (!entOpt || g->idleCand)
                {
                    u32 entry = newlab(g);
                    begin(g, 1, MODE_DYN, entry, -(s32)i);
                    bl_(g, 1, body);
                    g->entryLab[i] = entry;
                }
            }
        }
        r = g->thumb ? emit_thumb(g) : emit_arm(g);
        // ARM9: the fetch time at the instruction's end (both sides of a
        // condition; a taken branch has left before; the interpreter's
        // fallback charged it itself)
        if (g->arch == 5 && !g->fellBack) g->pend += (s32)g->c9;
        flush_pend(g);
        next_state(g);
        if (r != R_CONT || g->fail) break;
    }
    ninsns = i < n ? i + 1 : n;
    if (!g->fail && r != R_END)
    {
        // fell off the end (length, or a conditional branch not taken)
        g->idx = ninsns;
        g->pc = g->startPc + g->idx * g->isize;
        exit_fallthrough(g);
    }
    part_push(g, HDS_JIT_PART_STUB);
    for (i = 0; i < 2; i++)
        if (g->bsLab[i] != 0xFFFFFFFFu)
        {
            // HDS_JIT_OPT_STUBS: this block's first pc for the shared routine
            bind(g, 1, g->bsLab[i]);
            li32(&g->c, 5, g->startPc);
            babs(g, 1, j->bstate[i][g->thumb]);
        }
    part_pop(g);
    if (g->fail || g->h.overflow || g->c.overflow || (!arena && g->h.pos + g->c.pos > j->memWords - j->pos))
    {
        j->nlinkPool = linkFirst;
        return 0;
    }
    hotWords = g->h.pos;
    total = hotWords + g->c.pos;
    if (arena)
    {
        // HDS_JIT_OPT_ARENA: the hot part where the region's hot code ends,
        // the cold part below the region's cold code (gaps with a layout seed)
        u32 gh = hds_jit_layout_gap(), gc = hds_jit_layout_gap();
        if (total + gh + gc > j->coldPos - j->hotPos)
        {
            if (total + gh + gc > JIT_REGION_WORDS || j->regionEnd + JIT_REGION_WORDS > j->memWords)
            {
                // too long for a region (gen_block tries shorter), or no region left (compile starts again)
                if (total + gh + gc <= JIT_REGION_WORDS) j->arenaFull = 1;
                j->nlinkPool = linkFirst;
                return 0;
            }
            j->pos = j->hotPos = j->regionEnd;
            j->regionEnd += JIT_REGION_WORDS;
            j->coldPos = j->regionEnd;
        }
        hot = j->mem + j->hotPos + gh;
        cold = j->mem + j->coldPos - gc - g->c.pos;
        memcpy(hot, j->hotBuf, hotWords * 4);
    }
    else
        cold = hot + hotWords;   // layout: cold after hot
    memcpy(cold, g->c.buf, g->c.pos * 4);
    if (!resolve_fixes(g, hot, cold))
    {
        j->nlinkPool = linkFirst;
        return 0;
    }
    for (i = 0; i < g->nsite; i++)
    {
        GSite *s = &g->site[i];
        const GLabel *l = &g->lab[s->unlinked];
        s->link->from = b;
        s->link->site = (s->cold ? cold : hot) + s->pos;
        s->link->unlinked = (l->cold ? cold : hot) + l->pos;
    }
    b->code = hot;
    b->cold = cold;
    b->words = total;
    b->hotWords = hotWords;
    b->brEntry = hot;
    for (i = 0; i < ninsns; i++)
    {
        ent[i] = g->ent[i];
        ent[i].code = g->entryLab[i] == 0xFFFFFFFFu ? 0 : (g->lab[g->entryLab[i]].cold ? cold : hot) + g->lab[g->entryLab[i]].pos;
        ent[i].body = g->bodyLab[i] == 0xFFFFFFFFu ? 0 : (g->lab[g->bodyLab[i]].cold ? cold : hot) + g->lab[g->bodyLab[i]].pos;
    }
    b->dynEntry = ent[0].code;
    b->ninsns = ninsns;
    b->links = j->linkPool + linkFirst;
    b->nlinks = j->nlinkPool - linkFirst;
    j->stats.guestInsns += b->ninsns;
    j->stats.hostWords += hotWords;
    j->stats.coldWords += g->c.pos;
    if (g->partOn)
    {
        // HDS_JIT_OPT_PROF: this block's words by part (hds_jit_prof_blocks)
        if (!j->profParts) j->profParts = (u16 *)calloc((size_t)j->maxBlocks * 2 * HDS_JIT_PART_COUNT, sizeof(u16));
        part_flush(g);
        if (j->profParts)
        {
            u16 *pp = j->profParts + (size_t)(b - j->blocks) * 2 * HDS_JIT_PART_COUNT;
            for (i = 0; i < HDS_JIT_PART_COUNT; i++)
            {
                pp[i] = (u16)(g->partH[i] > 0xFFFF ? 0xFFFF : g->partH[i]);
                pp[HDS_JIT_PART_COUNT + i] = (u16)(g->partC[i] > 0xFFFF ? 0xFFFF : g->partC[i]);
            }
        }
    }
    if (arena)
    {
        hds_jit_flush_icache(j, hot, hotWords * 4);
        hds_jit_flush_icache(j, cold, g->c.pos * 4);
        j->hotPos = (u32)(hot - j->mem) + hotWords;
        j->coldPos = (u32)(cold - j->mem);
    }
    else
    {
        hds_jit_flush_icache(j, hot, total * 4);
        j->pos = hds_jit_align_pos(j, j->pos + total);   // blocks start on cache lines
    }
    if (hds_jit_block_hook) hds_jit_block_hook(g->cpu, g->startPc, g->thumb, b->ninsns, hot, hotWords, cold, g->c.pos);
    return 1;
}

static G *s_g;   // generator scratch (large); one compile at a time
static int gen_mem_thunks(HdsJit *j);
static int gen_shared_stubs(HdsJit *j);

// Shared jump stubs (HDS_JIT_OPT_SHAREDJUMP): jump_cached once per kind and
// instruction set after the trampoline (they depend only on the CPU and the
// options), instead of at every indirect jump. Entered with bl, the value in
// r7 and, when the kind checks it, the jump's word in r11; a hit leaves as
// jump_cached does, a miss returns (blr) to the site, which goes on to the
// dispatcher's exit as before. The same instructions run either way.
static int stub_kind(u32 kind)
{
    return kind == JIT_EXIT_JUMP ? 0 : kind == JIT_EXIT_BX ? 1 : kind == JIT_EXIT_LOADPC ? 2 : kind == JIT_EXIT_LOADPC_M ? 3 : -1;
}

static const u32 *jump_stub(const HdsJit *j, u32 kind, int thumb)
{
    int k = stub_kind(kind);
    return k < 0 ? 0 : j->jumpStub[k][thumb ? 1 : 0];
}

static int gen_jump_stubs(HdsJit *j)
{
    static const u32 kinds[4] = { JIT_EXIT_JUMP, JIT_EXIT_BX, JIT_EXIT_LOADPC, JIT_EXIT_LOADPC_M };
    G *g;
    int k, t;
    memset(j->jumpStub, 0, sizeof(j->jumpStub));
    if (!s_g)
    {
        s_g = (G *)hds_malloc(sizeof(G));
        if (s_g) memset(s_g, 0, sizeof(G));
    }
    g = s_g;
    if (!g) return 0;   // (stays without: the inline forms)
    if (gen_mem_thunks(j)) return -1;
    if (gen_shared_stubs(j)) return -1;
    if (!(j->opts & HDS_JIT_OPT_SHAREDJUMP) || !(j->opts & HDS_JIT_OPT_JUMPCACHE)) return 0;
    for (k = 0; k < 4; k++)
        for (t = 0; t < 2; t++)
        {
            u32 miss, *hot, *cold, hotWords, total;
            if (kinds[k] == JIT_EXIT_LOADPC_M && j->arch != 5) continue;
            memset(g, 0, offsetof(G, lab));
            g->j = j;
            g->cpu = j->cpu;
            g->arch = j->arch;
            g->thumb = t;
            g->isize = t ? 2u : 4u;
            g->stub = 1;
            hot = j->mem + j->pos;
            g->h.buf = hot;
            g->h.cap = j->memWords - j->pos;
            g->c.buf = j->coldBuf;
            g->c.cap = j->coldCap;
            g->nlab = g->nfix = g->nsite = 0;
            g->fail = 0;   // (a failed compile or a fresh, unzeroed scratch leaves it set)
            miss = newlab(g);
            jump_cached(g, kinds[k], 7, miss);
            bind(g, 0, miss);
            ppc_blr(&g->h);
            hotWords = g->h.pos;
            total = hotWords + g->c.pos;
            if (g->fail || g->h.overflow || g->c.overflow || total > j->memWords - j->pos) return -1;
            cold = hot + hotWords;
            memcpy(cold, g->c.buf, g->c.pos * 4);
            if (!resolve_fixes(g, hot, cold)) return -1;
            hds_jit_flush_icache(j, hot, total * 4);
            j->jumpStub[k][t] = hot;
            j->pos = hds_jit_align_pos(j, j->pos + total);
        }
    return 0;
}

// HDS_JIT_OPT_IRQREGS: at a memory thunk's start (hot stream of g), the
// interrupt registers' common accesses without the bus call (the system's
// effects, hds_jit_set_irq_regs); anything else branches to `general`, with
// the thunk's inputs (r4 address, r5 store value, r10 r15) untouched. The run
// target must still be ctx.target (as check_exit would leave it), so that
// the cycles stay relative to the same target.
static void irq_fast(G *g, int kind, int seq, u32 general)
{
    HdsPpcCode *h = &g->h;
    HdsJit *j = g->j;
    int store = kind >= M_ST32, half = kind == M_LD16 || kind == M_ST16;
    u32 done = newlab(g), lIme = newlab(g), lIe = newlab(g), lRd = newlab(g), lOk = newlab(g);
    lptr(h, 6, X_IRQIME, RCTX);
    cmpptr0(h, 1, 6);
    bcl(g, 0, BO_T, CR_EQ1, general);
    lptr(h, 9, X_CPU, RCTX);
    ppc_ld(h, 7, A_RUNTGT, 9);
    ppc_ld(h, 8, X_TARGET, RCTX);
    ppc_cmpd(h, 1, 7, 8);
    bcl(g, 0, BO_F, CR_EQ1, general);
    li32(h, 7, j->cfg.irqRegsAddr);
    ppc_subf(h, 7, 7, 4);   // r7 = address - IME
    if (!store)
    {
        ppc_cmplwi(h, 1, 7, 0);
        bcl(g, 0, BO_T, CR_EQ1, lRd);
        ppc_cmplwi(h, 1, 7, 8);
        bcl(g, 0, BO_T, CR_EQ1, lIe);
        ppc_cmplwi(h, 1, 7, 12);
        bcl(g, 0, BO_F, CR_EQ1, general);
        lptr(h, 6, X_IRQIF, RCTX);
        bl_(g, 0, lRd);
        bind(g, 0, lIe);
        lptr(h, 6, X_IRQIE, RCTX);
        bind(g, 0, lRd);
        ppc_lwz(h, 3, 0, 6);
        if (half) ppc_rlwinm(h, 3, 3, 0, 16, 31);
        bl_(g, 0, done);
    }
    else
    {
        ppc_cmplwi(h, 1, 7, 0);
        bcl(g, 0, BO_T, CR_EQ1, lIme);
        ppc_cmplwi(h, 1, 7, 12);
        bcl(g, 0, BO_F, CR_EQ1, general);
        // acknowledge: requests &= ~value (16-bit: the low half only)
        if (!half && j->cfg.irqAckClear)
        {
            lptr(h, 11, X_IRQSLOW, RCTX);
            ppc_lwz(h, 11, 0, 11);
            ppc_cmpwi(h, 1, 11, 0);
            bcl(g, 0, BO_F, CR_EQ1, general);
        }
        if (half) ppc_rlwinm(h, 12, 5, 0, 16, 31);
        else ppc_mr(h, 12, 5);
        if (!half && j->cfg.irqAckClear)
        {
            li32(h, 11, j->cfg.irqAckClear);
            ppc_or(h, 12, 12, 11);
        }
        lptr(h, 6, X_IRQIF, RCTX);
        ppc_lwz(h, 8, 0, 6);
        ppc_andc(h, 8, 8, 12);
        lptr(h, 11, X_IRQIE, RCTX);
        ppc_lwz(h, 11, 0, 11);
        ppc_and(h, 11, 11, 8);
        ppc_cmpwi(h, 1, 11, 0);
        bcl(g, 0, BO_T, CR_EQ1, lOk);
        lptr(h, 3, X_IRQIME, RCTX);
        ppc_lwz(h, 3, 0, 3);
        ppc_rlwinm(h, 3, 3, 0, 31, 31);
        ppc_cmpwi(h, 1, 3, 0);
        bcl(g, 0, BO_F, CR_EQ1, general);   // a request stays taken: the bus (exit check)
        bl_(g, 0, lOk);
        // master enable: bit 0 (the upper half ignores writes)
        bind(g, 0, lIme);
        ppc_rlwinm(h, 8, 5, 0, 31, 31);
        ppc_cmpwi(h, 1, 8, 0);
        bcl(g, 0, BO_T, CR_EQ1, lOk);
        lptr(h, 11, X_IRQIE, RCTX);
        ppc_lwz(h, 11, 0, 11);
        lptr(h, 3, X_IRQIF, RCTX);
        ppc_lwz(h, 3, 0, 3);
        ppc_and(h, 11, 11, 3);
        ppc_cmpwi(h, 1, 11, 0);
        bcl(g, 0, BO_F, CR_EQ1, general);   // enabled with a request pending: the bus (exit check)
        bind(g, 0, lOk);
        ppc_stw(h, 8, 0, 6);
        ppc_li(h, 0, 0);
        ppc_stw(h, 0, A_IRQ, 9);
    }
    bind(g, 0, done);
    // the data time, as the bus charges it
    ppc_lbz(h, 7, X_IRQCOST + (half ? 2 : 0) + (seq ? 1 : 0), RCTX);
    if (g->arch == 5)
    {
        ppc_lwz(h, 6, A_DATA, 9);
        ppc_add(h, 5, 6, 7);
        ppc_li(h, 0, 0);
        ppc_stw(h, 0, A_DATA, 9);
        ppc_cmpdi(h, 0, RCYC, 0);
    }
    else
        ppc_add_(h, RCYC, RCYC, 7);
    ppc_blr(h);
}

// HDS_JIT_OPT_MATHREGS for this thunk kind: the ARM9's maths unit registers.
static int math_on(const HdsJit *j, int kind)
{
    return (j->opts & HDS_JIT_OPT_MATHREGS) && j->arch == 5 && j->cfg.mathRegsAddr && j->cfg.mathWrite &&
           (kind == M_LD32 || kind == M_LD32R || kind == M_LD16 || kind == M_ST32 || kind == M_ST16);
}

// HDS_JIT_OPT_MATHREGS (ARM9; entered as irq_fast, the address in r4): the
// maths unit's registers (cfg.mathRegsAddr, 64 bytes; ctx.mathCnt[0] NULL:
// none). Reads (aligned words, halfwords of the two control registers) as
// hds_math_read gives them, while the run target is the one generated code
// has (as irq_fast; else the bus call's check_exit would take the new one):
// a control read first clears each unit's busy bit once the time base (the
// cycles at this access, rounded down to even: hds_bus_time * 2) has
// reached its end; the data time as the bus charges it (r5, cr0 again).
// Aligned word / halfword stores branch to `wr` (the general sequence with
// hds_jit_math_wr*). Anything else goes to `general` with r4, r5, r10 as they
// came. Clobbers r3, r6-r9, r11, cr1.
static void math_fast(G *g, int kind, int seq, u32 general, u32 wr)
{
    HdsPpcCode *h = &g->h;
    HdsJit *j = g->j;
    int store = kind >= M_ST32, half = kind == M_LD16 || kind == M_ST16, k;
    u32 done = newlab(g), cnt = newlab(g), rdc = newlab(g);
    lptr(h, 6, X_MATHCNT, RCTX);
    cmpptr0(h, 1, 6);
    bcl(g, 0, BO_T, CR_EQ1, general);
    li32(h, 7, j->cfg.mathRegsAddr);
    ppc_subf(h, 7, 7, 4);                        // r7 = the offset
    ppc_cmplwi(h, 1, 7, 0x40);
    bcl(g, 0, BO_F, CR_TMP, general);            // outside
    ppc_rlwinm(h, 8, 7, 0, half ? 31 : 30, 31);
    ppc_cmpwi(h, 1, 8, 0);
    bcl(g, 0, BO_F, CR_EQ1, general);            // unaligned
    if (store)
    {
        bl_(g, 0, wr);
        return;
    }
    lptr(h, 9, X_CPU, RCTX);
    ppc_ld(h, 8, A_RUNTGT, 9);
    ppc_ld(h, 11, X_TARGET, RCTX);
    ppc_cmpd(h, 1, 8, 11);
    bcl(g, 0, BO_F, CR_EQ1, general);
    ppc_cmplwi(h, 1, 7, 0);
    bcl(g, 0, BO_T, CR_EQ1, cnt);
    ppc_cmplwi(h, 1, 7, 0x30);
    if (half)
        bcl(g, 0, BO_F, CR_EQ1, general);        // other halfwords: the bus
    else
    {
        u32 plain = newlab(g);
        bcl(g, 0, BO_F, CR_EQ1, plain);
        bl_(g, 0, cnt);
        bind(g, 0, plain);
        // word i: *mathRd[i]
#if defined(HDS_JIT_ABI_XBOX)
        ppc_addi(h, 8, 7, X_MATHRD);
#else
        ppc_rlwinm(h, 8, 7, 1, 0, 30);
        ppc_addi(h, 8, 8, X_MATHRD);
#endif
        lptrx(h, 6, RCTX, 8);
        ppc_lwz(h, 3, 0, 6);
        bl_(g, 0, done);
    }
    bind(g, 0, cnt);
    // r8 = the time base: cycles (r30 + target - bias), bit 0 cleared
    ppc_ld(h, 8, X_TARGET, RCTX);
    ppc_add(h, 8, RCYC, 8);
    ppc_ld(h, 11, X_BIAS, RCTX);
    ppc_subf(h, 8, 11, 8);
    ppc_rldicr(h, 8, 8, 0, 62);
    for (k = 0; k < 2; k++)
    {
        u32 skip = newlab(g);
        lptr(h, 6, X_MATHCNT + (s32)(k << PTR_SHIFT), RCTX);
        ppc_lwz(h, 3, 0, 6);
        ppc_rlwinm(h, 11, 3, 0, 16, 16);         // busy (8000h)
        ppc_cmpwi(h, 1, 11, 0);
        bcl(g, 0, BO_T, CR_EQ1, skip);
        lptr(h, 11, X_MATHEND + (s32)(k << PTR_SHIFT), RCTX);
        ppc_ld(h, 11, 0, 11);
        ppc_cmpd(h, 1, 8, 11);
        bcl(g, 0, BO_T, CR_TMP, skip);           // not yet
        ppc_rlwinm(h, 3, 3, 0, 17, 15);          // busy off
        ppc_stw(h, 3, 0, 6);
        bind(g, 0, skip);
    }
    // the control register read: the divider's (offset 0) or the square root's (30h)
    ppc_cmplwi(h, 1, 7, 0);
    lptr(h, 6, X_MATHCNT, RCTX);
    bcl(g, 0, BO_T, CR_EQ1, rdc);
    lptr(h, 6, X_MATHCNT + (s32)(1 << PTR_SHIFT), RCTX);
    bind(g, 0, rdc);
    ppc_lwz(h, 3, 0, 6);
    if (half) ppc_rlwinm(h, 3, 3, 0, 16, 31);
    bind(g, 0, done);
    // the data time, as the bus charges it (irq_fast's ARM9 ending)
    ppc_lbz(h, 7, X_MATHCOST + (half ? 2 : 0) + (seq ? 1 : 0), RCTX);
    ppc_lwz(h, 6, A_DATA, 9);
    ppc_add(h, 5, 6, 7);
    ppc_li(h, 0, 0);
    ppc_stw(h, 0, A_DATA, 9);
    ppc_cmpdi(h, 0, RCYC, 0);
    ppc_blr(h);
}

// The memory thunks' general sequence: sync_out (r15 in r10), the helper fn,
// sync_in, the ARM9's data time in r5, return.
static void thunk_call(G *g, int store, const void *fn, int seq)
{
    HdsPpcCode *h = &g->h;
    ppc_mflr(h, 0);
    ppc_std(h, 0, SLOT(4), 1);
    // sync_out, r15 already in r10
    lptr(h, 9, X_CPU, RCTX);
    ppc_stw(h, 10, A_R(15), 9);
    ppc_ld(h, 10, X_TARGET, RCTX);
    ppc_add(h, 10, RCYC, 10);
    ppc_ld(h, 11, X_BIAS, RCTX);
    ppc_subf(h, 10, 11, 10);
    ppc_std(h, 10, A_CYC, 9);
    ppc_mr(h, 3, 9);
    ppc_li(h, store ? 6 : 5, seq);
    call_g(g, h, fn);
    sync_in(h);
    if (g->arch == 5)
    {
        ppc_lwz(h, 5, A_DATA, 9);
        ppc_li(h, 6, 0);
        ppc_stw(h, 6, A_DATA, 9);
    }
    ppc_ld(h, 0, SLOT(4), 1);
    ppc_mtlr(h, 0);
    ppc_blr(h);
}

// HDS_JIT_OPT_IODIRECT for this thunk kind: the I/O region through the
// system's own I/O call (HdsJitConfig.ioRead / ioWrite) instead of the bus.
static int io_on(const HdsJit *j, int kind)
{
    (void)kind;
    return (j->opts & HDS_JIT_OPT_IODIRECT) && j->cfg.ioRead && j->cfg.ioWrite;
}

// HDS_JIT_OPT_IODIRECT (entered as irq_fast, the address in r4, a store's
// value in r5, r15 in r10): a naturally aligned access to 4000000h-4FFFFFFh
// while ctx.ioOn calls the system's I/O read / write directly with what
// thunk_call's helper and the bus would do around it: the data time from
// ctx.ioCost (ARM9: dataCycles after the call, as charge9 before it gives the
// same sum; ARM7: cycles before the call, as charge7), the value's width
// mask, sign extension, then check_exit (run target, exit bias), sync_in and
// the ARM9's data time in r5. Anything else goes to `general` untouched.
static void io_fast(G *g, int kind, int seq, u32 general)
{
    HdsPpcCode *h = &g->h;
    HdsJit *j = g->j;
    int store = kind >= M_ST32;
    int size = (kind == M_LD32 || kind == M_LD32R || kind == M_ST32) ? 4 : (kind == M_LD16 || kind == M_LDS16 || kind == M_ST16) ? 2 : 1;
    s32 ci = (size == 4 ? 0 : 2) + (seq ? 1 : 0);
    u32 bias = newlab(g), nobias = newlab(g);
    ppc_lwz(h, 7, X_IOON, RCTX);
    ppc_cmpwi(h, 1, 7, 0);
    bcl(g, 0, BO_T, CR_EQ1, general);
    ppc_rlwinm(h, 7, 4, 8, 24, 31);              // address >> 24
    ppc_cmplwi(h, 1, 7, 4);
    bcl(g, 0, BO_F, CR_EQ1, general);
    if (size > 1)
    {
        ppc_rlwinm(h, 7, 4, 0, size == 4 ? 30 : 31, 31);
        ppc_cmpwi(h, 1, 7, 0);
        bcl(g, 0, BO_F, CR_EQ1, general);        // unaligned: the bus
    }
    ppc_mflr(h, 0);
    ppc_std(h, 0, SLOT(4), 1);
    // sync_out, r15 in r10 (the ARM7: its data time added first, as charge7)
    lptr(h, 9, X_CPU, RCTX);
    ppc_stw(h, 10, A_R(15), 9);
    ppc_ld(h, 10, X_TARGET, RCTX);
    ppc_add(h, 10, RCYC, 10);
    ppc_ld(h, 11, X_BIAS, RCTX);
    ppc_subf(h, 10, 11, 10);
    if (g->arch != 5)
    {
        ppc_lbz(h, 11, X_IOCOST + ci, RCTX);
        ppc_add(h, 10, 10, 11);
    }
    ppc_std(h, 10, A_CYC, 9);
    lptr(h, 3, X_USER, RCTX);
    if (store)
    {
        if (size == 2) ppc_rlwinm(h, 5, 5, 0, 16, 31);
        else if (size == 1) ppc_rlwinm(h, 5, 5, 0, 24, 31);
        ppc_li(h, 6, size);
        call_g(g, h, FN_PTR(j->cfg.ioWrite));
    }
    else
    {
        ppc_li(h, 5, size);
        call_g(g, h, FN_PTR(j->cfg.ioRead));
        if (kind == M_LDS16) ppc_extsh(h, 3, 3);
        else if (kind == M_LDS8) ppc_extsb(h, 3, 3);
    }
    // check_exit: the run target, and the exit bias when halted or an IRQ is to be taken
    lptr(h, 9, X_CPU, RCTX);
    ppc_ld(h, 10, A_RUNTGT, 9);
    ppc_std(h, 10, X_TARGET, RCTX);
    ppc_lwz(h, 11, A_HALTED, 9);
    ppc_cmpwi(h, 1, 11, 0);
    bcl(g, 0, BO_F, CR_EQ1, bias);
    ppc_lwz(h, 11, A_IRQ, 9);
    ppc_cmpwi(h, 1, 11, 0);
    bcl(g, 0, BO_T, CR_EQ1, nobias);
    ppc_lwz(h, 11, A_CPSR, 9);
    ppc_rlwinm(h, 11, 11, 0, 24, 24);            // I
    ppc_cmpwi(h, 1, 11, 0);
    bcl(g, 0, BO_F, CR_EQ1, nobias);
    bind(g, 0, bias);
    li32(h, 11, (u32)JIT_BIAS);
    ppc_std(h, 11, X_BIAS, RCTX);
    bind(g, 0, nobias);
    sync_in_tgt(h, 10);   // (r10: the run target stored above)
    if (g->arch == 5)
    {
        ppc_lwz(h, 5, A_DATA, 9);
        ppc_lbz(h, 6, X_IOCOST + ci, RCTX);
        ppc_add(h, 5, 5, 6);
        ppc_li(h, 6, 0);
        ppc_stw(h, 6, A_DATA, 9);
    }
    ppc_ld(h, 0, SLOT(4), 1);
    ppc_mtlr(h, 0);
    ppc_blr(h);
}

// Shared memory slow paths (HDS_JIT_OPT_MEMTHUNK): what mem_access's slow
// path does after its arguments, once per access kind and sequential flag:
// entered with bl (r4 the address, r5 the value of a store, r10 the r15 to
// store), the result in r3 and, on the ARM9, the data time in r5. The same
// instructions as the inline form, plus the return address kept in SLOT(4).
static int gen_mem_thunks(HdsJit *j)
{
    G *g = s_g;
    int kind, seq;
    memset(j->memThunk, 0, sizeof(j->memThunk));
    if (!(j->opts & HDS_JIT_OPT_MEMTHUNK) || !g) return 0;
    for (kind = M_LD32; kind <= M_ST8; kind++)
        for (seq = 0; seq < 2; seq++)
        {
            int store = kind >= M_ST32;
            u32 *hot, *cold, total, mwr = 0xFFFFFFFFu;
            HdsPpcCode *h = &g->h;
            memset(g, 0, offsetof(G, lab));
            g->j = j;
            g->cpu = j->cpu;
            g->arch = j->arch;
            g->isize = 4;
            g->stub = 1;
            hot = j->mem + j->pos;
            h->buf = hot;
            h->cap = j->memWords - j->pos;
            g->c.buf = j->coldBuf;
            g->c.cap = j->coldCap;
            g->nlab = g->nfix = g->nsite = 0;
            g->fail = 0;   // (a failed compile or a fresh, unzeroed scratch leaves it set)
            if ((j->opts & HDS_JIT_OPT_IRQREGS) && j->cfg.irqRegsAddr &&
                (kind == M_LD32 || kind == M_LD32R || kind == M_LD16 || kind == M_ST32 || kind == M_ST16))
            {
                u32 general = newlab(g);
                irq_fast(g, kind, seq, general);
                bind(g, 0, general);
            }
            if (math_on(j, kind))
            {
                u32 general = newlab(g);
                mwr = newlab(g);
                math_fast(g, kind, seq, general, mwr);
                bind(g, 0, general);
            }
            if (io_on(j, kind))
            {
                u32 general = newlab(g);
                io_fast(g, kind, seq, general);
                bind(g, 0, general);
            }
            thunk_call(g, store, mem_helper(kind), seq);
            if (mwr != 0xFFFFFFFFu && store)
            {
                // HDS_JIT_OPT_MATHREGS: a store to the maths unit, the bus left out
                bind(g, 0, mwr);
                thunk_call(g, store, kind == M_ST32 ? FN(hds_jit_math_wr32) : FN(hds_jit_math_wr16), seq);
            }
            total = h->pos + g->c.pos;
            if (g->fail || h->overflow || g->c.overflow || total > j->memWords - j->pos) return -1;
            cold = hot + h->pos;
            memcpy(cold, g->c.buf, g->c.pos * 4);
            if (!resolve_fixes(g, hot, cold)) return -1;
            hds_jit_flush_icache(j, hot, total * 4);
            j->memThunk[kind][seq] = hot;
            j->pos = hds_jit_align_pos(j, j->pos + total);
        }
    return 0;
}

// HDS_JIT_OPT_STUBS: the boundary state boundary_state / boundary_stub
// store, from a descriptor (bstate_desc) in r4 and the block's first pc in
// r5 (Thumb: g->thumb). unl 0: a boundary exit (the count plus the index,
// then `to`: sliceCommon, or sliceAfter after a general hook in place); 1: an
// unlinked fall-through site (the count is added already; the link in r6 to
// ctx.exitLink, then exitCommon). Clobbers r3, r6-r9, cr1; reads r12
// (IL_REG) and cr7 (FS_CR7).
static void bstate_store(G *g, int unl, const u32 *to)
{
    HdsPpcCode *h = &g->h;
    HdsJit *j = g->j;
    u32 sh = g->thumb ? 1u : 2u, isz = g->isize;
    u32 br = newlab(g), il = newlab(g), last = newlab(g), none = newlab(g), st = newlab(g), reg = newlab(g), out = newlab(g);
    lptr(h, 3, X_CPU, RCTX);
    if (!unl)
    {
        ppc_rlwinm(h, 8, 4, 0, 26, 31);
        ppc_add(h, RCNT, RCNT, 8);
    }
    ppc_rlwinm(h, 7, 4, sh, 26 - sh, 31 - sh);   // index * size
    ppc_add(h, 7, 7, 5);
    ppc_addi(h, 7, 7, (s32)(2 * isz));
    ppc_stw(h, 7, A_R(15), 3);
    ppc_rlwinm(h, 8, 4, 26, 29, 31);             // fetch state
    ppc_cmpwi(h, 1, 8, 4);
    bcl(g, 0, BO_T, CR_EQ1, br);
    ppc_li(h, 9, 0);
    ppc_stw(h, 9, A_BR, 3);
    ppc_cmpwi(h, 1, 8, FS_MEM);
    bcl(g, 0, BO_T, CR_EQ1, il);
    ppc_addi(h, 9, 7, -(s32)(3 * isz));          // the previous instruction
    ppc_cmpwi(h, 1, 8, FS_SEQ);
    bcl(g, 0, BO_T, CR_EQ1, last);
    ppc_cmpwi(h, 1, 8, FS_CR7);
    bcl(g, 0, BO_F, CR_EQ1, none);               // FS_N
    bcl(g, 0, BO_F, CR_DN, last);                // FS_CR7: sequential unless cr7.lt
    bind(g, 0, none);
    ppc_li(h, 9, -1);
    bind(g, 0, last);
    ppc_stw(h, 9, A_LAST, 3);
    bind(g, 0, il);
    ppc_rlwinm(h, 8, 4, 23, 30, 31);             // interlock
    ppc_cmpwi(h, 1, 8, IL_STATIC);
    bcl(g, 0, BO_T, CR_EQ1, st);
    ppc_cmpwi(h, 1, 8, IL_REG);
    bcl(g, 0, BO_F, CR_EQ1, out);
    ppc_stw(h, RLAT, A_ILC, 3);
    bl_(g, 0, reg);
    bind(g, 0, st);
    ppc_rlwinm(h, 9, 4, 17, 31, 31);
    ppc_addi(h, 9, 9, 1);
    ppc_stw(h, 9, A_ILC, 3);
    bind(g, 0, reg);
    ppc_rlwinm(h, 9, 4, 21, 28, 31);
    ppc_stw(h, 9, A_ILR, 3);
    bind(g, 0, out);
    if (unl)
    {
        sptr(h, 6, X_LINK, RCTX);
        babs(g, 0, j->exitCommon);
    }
    else
        babs(g, 0, to);
    // after a taken branch (a branch entry's check)
    bind(g, 0, br);
    ppc_li(h, 9, -1);
    ppc_stw(h, 9, A_LAST, 3);
    ppc_li(h, 9, 1);
    ppc_stw(h, 9, A_BR, 3);
    bl_(g, 0, out);
}

// The volatile cr7 (FS_CR7: ARM7 code) across a C call from the boundary
// routine, in SLOT(5); the ARM9 has nothing there.
static void cr7_save(G *g)
{
    if (g->arch == 5) return;
    ppc_mfcr(&g->h, 0);
    ppc_std(&g->h, 0, SLOT(5), 1);
}

static void cr7_load(G *g)
{
    if (g->arch == 5) return;
    ppc_ld(&g->h, 0, SLOT(5), 1);
    ppc_mtocrf(&g->h, 0x01, 0);
}

static void gen_bstate(G *g, int unl)
{
    HdsPpcCode *h = &g->h;
    HdsJit *j = g->j;
    u32 slow = newlab(g), general = newlab(g), after = newlab(g);
    int gen = !unl && inplace_gen_on(j);
    if (!unl && inplace_on(j))
    {
        // HDS_JIT_OPT_INPLACE (entered with bl from the exit stub, whose next
        // word branches to the boundary's check): what sliceCommon and
        // hds_jit_slice_end check first (no stop pending, chaining on, no IRQ
        // to take), cpu->cycles to memory, then sliceEndFast. A new target:
        // cycles - target again, back to the check (registers, flags, count and
        // the boundary state never leave the registers). Else the general
        // path below, with r4, r5, r12 as they came.
        u32 noIrq = newlab(g);
        ppc_ld(h, 8, X_BIAS, RCTX);
        ppc_cmpdi(h, 1, 8, 0);
        bcl(g, 0, BO_F, CR_EQ1, slow);
        ppc_lwz(h, 8, X_SLICEOK, RCTX);
        ppc_cmpwi(h, 1, 8, 0);
        bcl(g, 0, BO_T, CR_EQ1, slow);
        lptr(h, 3, X_CPU, RCTX);
        ppc_lwz(h, 8, A_IRQ, 3);
        ppc_cmpwi(h, 1, 8, 0);
        bcl(g, 0, BO_T, CR_EQ1, noIrq);
        ppc_lwz(h, 8, A_CPSR, 3);
        ppc_rlwinm(h, 8, 8, 0, 24, 24);              // I
        ppc_cmpwi(h, 1, 8, 0);
        bcl(g, 0, BO_T, CR_EQ1, slow);               // an IRQ to take: the dispatcher
        bind(g, 0, noIrq);
        ppc_mflr(h, 0);
        ppc_std(h, 0, SLOT(3), 1);
        ppc_std(h, 4, SLOT(0), 1);
        ppc_std(h, 5, SLOT(1), 1);
        ppc_std(h, RLAT, SLOT(2), 1);
        cr7_save(g);
        ppc_ld(h, 9, X_TARGET, RCTX);
        ppc_add(h, 9, RCYC, 9);
        ppc_std(h, 9, A_CYC, 3);
        lptr(h, 3, X_USER, RCTX);
        call_g(g, h, (const void *)(uintptr_t)j->cfg.sliceEndFast);
        ppc_ld(h, 4, SLOT(0), 1);
        ppc_ld(h, 5, SLOT(1), 1);
        ppc_ld(h, RLAT, SLOT(2), 1);
        cr7_load(g);
        ppc_cmpdi(h, 1, 3, 0);
        bcl(g, 0, BO_T, CR_EQ1, gen ? general : slow);
        ppc_ld(h, 9, X_TARGET, RCTX);
        ppc_std(h, 3, X_TARGET, RCTX);
        ppc_add(h, RCYC, RCYC, 9);
        ppc_subf(h, RCYC, 3, RCYC);                  // cycles - the new target
        ppc_ld(h, 8, X_INPLACE, RCTX);
        ppc_addi(h, 8, 8, 1);
        ppc_std(h, 8, X_INPLACE, RCTX);
        ppc_ld(h, 0, SLOT(3), 1);
        ppc_mtlr(h, 0);
        ppc_cmpdi(h, 0, RCYC, 0);
        ppc_blr(h);
        if (gen)
        {
            // HDS_JIT_OPT_INPLACEGEN: the general hook, still in place (only
            // cpu->cycles in memory; the hook contract in hds_jit_int.h).
            // hds_jit_slice_end_ip gives the next target (ctx.target set):
            // cycles (the hook may have moved them) - target, back to the
            // check; or 0: the boundary state stored now, then sliceAfter
            // (the count, registers and flags, not the cycles).
            bind(g, 0, general);
            ppc_mr(h, 3, RCTX);
            call_g(g, h, FN(hds_jit_slice_end_ip));
            ppc_ld(h, 4, SLOT(0), 1);
            ppc_ld(h, 5, SLOT(1), 1);
            ppc_ld(h, RLAT, SLOT(2), 1);
            cr7_load(g);
            ppc_cmpdi(h, 1, 3, 0);
            bcl(g, 0, BO_T, CR_EQ1, after);
            lptr(h, 9, X_CPU, RCTX);
            ppc_ld(h, 9, A_CYC, 9);
            ppc_subf(h, RCYC, 3, 9);                 // cycles - the new target
            ppc_ld(h, 0, SLOT(3), 1);
            ppc_mtlr(h, 0);
            ppc_cmpdi(h, 0, RCYC, 0);
            ppc_blr(h);
        }
    }
    bind(g, 0, slow);
    bstate_store(g, unl, unl ? 0 : j->sliceCommon);
    if (gen)
    {
        bind(g, 0, after);
        bstate_store(g, 0, j->sliceAfter);
    }
}

// HDS_JIT_OPT_STUBS: an unlinked taken-branch site (site_unlinked with its
// state), the JitLink in r4: r15 from its key, then ctx.exitLink, exitCommon.
static void gen_unl_br(G *g)
{
    HdsPpcCode *h = &g->h;
    lptr(h, 3, X_CPU, RCTX);
    ppc_lwz(h, 6, (s32)offsetof(JitLink, key), 4);
    ppc_rlwinm(h, 7, 6, 0, 0, 30);
    ppc_rlwinm(h, 8, 6, 2, 29, 29);              // 4 * Thumb
    ppc_subf(h, 7, 8, 7);
    ppc_addi(h, 7, 7, 8);
    ppc_stw(h, 7, A_R(15), 3);
    ppc_li(h, 9, -1);
    ppc_stw(h, 9, A_LAST, 3);
    ppc_li(h, 9, 1);
    ppc_stw(h, 9, A_BR, 3);
    sptr(h, 4, X_LINK, RCTX);
    babs(g, 0, g->j->exitCommon);
}

// HDS_JIT_OPT_STUBS: fallback()'s call, entered with bl (the opcode in r4,
// r15 in r10); returns with the state reloaded, r12 = the helper's result,
// cr0 the cycle sign, cr1 its test against 0. Return address in SLOT(4).
static void gen_fb_thunk(G *g)
{
    HdsPpcCode *h = &g->h;
    u32 r;
    ppc_mflr(h, 0);
    ppc_std(h, 0, SLOT(4), 1);
    lptr(h, 3, X_CPU, RCTX);
    ppc_stw(h, 10, A_R(15), 3);
    for (r = 0; r < 15; r++) ppc_stw(h, RG(r), A_R(r), 3);
    store_flags(h, 3, 5, 6);
    ppc_ld(h, 7, X_TARGET, RCTX);
    ppc_add(h, 7, RCYC, 7);
    ppc_ld(h, 8, X_BIAS, RCTX);
    ppc_subf(h, 7, 8, 7);
    ppc_std(h, 7, A_CYC, 3);
    call_g(g, h, g->thumb ? FN(hds_jit_fallback_thumb) : FN(hds_jit_fallback_arm));
    ppc_mr(h, RLAT, 3);
    lptr(h, 3, X_CPU, RCTX);
    for (r = 0; r < 15; r++) ppc_lwz(h, RG(r), A_R(r), 3);
    ppc_lwz(h, 5, A_CPSR, 3);
    flags_to_cr(h, 5, 6);
    ppc_ld(h, 6, A_CYC, 3);
    ppc_ld(h, 7, X_TARGET, RCTX);
    ppc_subf(h, RCYC, 7, 6);
    ppc_ld(h, 7, X_BIAS, RCTX);
    ppc_add(h, RCYC, RCYC, 7);
    ppc_cmpdi(h, 0, RCYC, 0);
    ppc_cmpwi(h, 1, RLAT, 0);
    ppc_ld(h, 0, SLOT(4), 1);
    ppc_mtlr(h, 0);
    ppc_blr(h);
}

static int gen_shared_stubs(HdsJit *j)
{
    G *g = s_g;
    int k;
    memset(j->bstate, 0, sizeof(j->bstate));
    j->unlBr = 0;
    memset(j->fbThunk, 0, sizeof(j->fbThunk));
    if (!(j->opts & HDS_JIT_OPT_STUBS) || !g) return 0;
    for (k = 0; k < 7; k++)
    {
        u32 *hot, *cold, total;
        HdsPpcCode *h = &g->h;
        int t = k & 1;
        memset(g, 0, offsetof(G, lab));
        g->j = j;
        g->cpu = j->cpu;
        g->arch = j->arch;
        g->thumb = t;
        g->isize = t ? 2u : 4u;
        g->stub = 1;
        hot = j->mem + j->pos;
        h->buf = hot;
        h->cap = j->memWords - j->pos;
        g->c.buf = j->coldBuf;
        g->c.cap = j->coldCap;
        g->nlab = g->nfix = g->nsite = 0;
        g->fail = 0;   // (a failed compile or a fresh, unzeroed scratch leaves it set)
        if (k < 4) gen_bstate(g, k >> 1);
        else if (k < 6) gen_fb_thunk(g);
        else gen_unl_br(g);
        total = h->pos + g->c.pos;
        if (g->fail || h->overflow || g->c.overflow || total > j->memWords - j->pos) return -1;
        cold = hot + h->pos;
        memcpy(cold, g->c.buf, g->c.pos * 4);
        if (!resolve_fixes(g, hot, cold)) return -1;
        hds_jit_flush_icache(j, hot, total * 4);
        if (k < 4) j->bstate[k >> 1][t] = hot;
        else if (k < 6) j->fbThunk[t] = hot;
        else j->unlBr = hot;
        j->pos = hds_jit_align_pos(j, j->pos + total);
    }
    return 0;
}

int hds_jit_gen_block(HdsJit *j, u32 pc, int thumb, int latch, JitBlock *b, JitEntry *ent)
{
    G *g;
    const u8 *code;
    u32 avail = 0, n;
    if (!j->cfg.codeAt) return 0;
    code = j->cfg.codeAt(j->cfg.user, j->cpu, pc, &avail);
    if (!code) return 0;
    if (!s_g)
    {
        s_g = (G *)hds_malloc(sizeof(G));
        if (s_g) memset(s_g, 0, sizeof(G));
    }
    g = s_g;
    if (!g) return 0;
    s_mfocrf = (j->opts & HDS_JIT_OPT_MFOCRF) != 0;
    g->j = j;
    g->cpu = j->cpu;
    g->arch = j->arch;
    g->thumb = thumb;
    g->latch = latch;
    g->stub = 0;
    g->ovCm = 0;
    g->isize = thumb ? 2u : 4u;
    g->code = code;
    g->startPc = pc;
    n = avail / g->isize;
    if (n > j->maxInsns) n = j->maxInsns;
    if (!n) return 0;
    j->arenaFull = 0;
    for (; n && !j->arenaFull; n /= 2)
        if (gen_try(g, n, b, ent))
        {
            u32 phys;
            b->physFirst = b->physEnd = 0;
            if (j->dom && (phys = hds_jit_phys(j->dom, code)) != 0xFFFFFFFFu)
            {
                b->physFirst = phys;
                b->physEnd = phys + b->ninsns * g->isize;
            }
            return 1;
        }
    return 0;
}
