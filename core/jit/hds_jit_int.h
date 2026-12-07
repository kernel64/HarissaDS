// HarissaDS - recompiler internals shared by hds_jit.cpp (code memory,
// domains, block cache, dispatcher, helpers called by generated code) and
// the code generator (hds_jit_gen.cpp, hds_jit_arm.cpp, hds_jit_thumb.cpp).
//
// Design notes (prior art: the same author's HarissaDC ARM7 -> PPC recompiler
// and HarissaCube / Harissa64 block caches; no code from other emulators).
//
// Host registers while generated code runs:
//   r14-r28  ARM r0-r14 of the current mode, for the whole run (loaded by the
//            trampoline, stored back at its exit and around interpreter calls)
//   r29      HdsJitCtx (below)
//   r30      cycles - target (+ exitBias): the "cycles < target" check before
//            each instruction is the sign of r30, kept in cr0
//   r31      guest instructions executed since the trampoline's entry
//   r12      pending ARM9 interlock latency between two instructions (IL_REG)
//   r0, r3-r11 temporaries; volatile CR fields cr1, cr5-cr7 too
//   cr2      N (LT), Z (EQ); cr3 C (LT); cr4 V (LT) - the ARM flags, for the
//            whole run (CPSR bits 31-28 are stale in memory meanwhile)
//   cr7.lt   ARM7: the instruction before (conditional) made a data access,
//            so this fetch is non-sequential
// Guest register values are 32-bit; the upper halves of host registers are
// never relied upon (32-bit compares, rlwinm, explicit zero extension before
// C calls and 64-bit arithmetic).
//
// A helper called by generated code that needs the run to stop before the
// next instruction (halted, IRQ now pending, code or memory map changed)
// adds JIT_BIAS to exitBias: generated code adds exitBias to r30 after the
// call, so the next "cycles < target" check fails and the exit stub of that
// instruction boundary leaves with exact state; the trampoline's exit takes
// the bias out again.
//
// Staying in generated code (each trip through the trampoline and the C
// dispatcher costs about as much as a short block):
//   - static branches and fall-throughs: link sites patched into direct branches;
//   - BX / jumps to a register / loads into r15: the jump cache (JitJump);
//   - the run target reached at a boundary (the end of a scheduler slice):
//     sliceCommon stores the state, hds_jit_slice_end lets the system run
//     its part through HdsJitConfig.sliceEnd and gives the entry of this
//     CPU's next run, and the state is reloaded there, inside the same
//     trampoline frame.
// Each of these does exactly what the dispatcher would have done (same
// state in memory, same cycles, same entry), so runs stay bit-identical.
//
// Slice ends in place (HDS_JIT_OPT_INPLACE, INPLACEGEN; gen_bstate): the
// boundary exit stores only cpu->cycles and calls the hooks with the guest
// state still in host registers (r14-r28, cr2-cr4, r31, r12, the boundary
// descriptor in r4 / r5): HdsJitConfig.sliceEndFast, then, when it declines,
// hds_jit_slice_end_ip (the general hook: sliceEndSlow or sliceEnd). The hook
// contract, what may happen to this CPU while such a hook runs:
//   - stale in memory, must be neither read nor written: r0-r15, the CPSR
//     flags, instructions, lastFetchAddr, branched, interlockReg / Cycles
//     (what sliceCommon and the boundary routine would have stored). The
//     system's hooks run the other CPU and the events: they read this CPU's
//     cycles (bus time), IRQ registers and CP15 only (checked: hds_ds.cpp,
//     the list there). Checked after the hook: CPSR (whole word), r15 and
//     codeCached unchanged, exitBias 0 (else HDS_JIT_IPD_BREACH, then the
//     stored state wins: results may differ, a bug to fix in the hook);
//     hds_jit_inplace_check poisons all of it around the hook.
//   - may change, read again after the hook: cycles (a DMA or FIFO stall),
//     runTarget (the returned target), irqLine and halted (an IRQ to take or
//     a halt: the state is stored and the dispatcher takes it), dataCycles
//     (in memory: generated code reads it after its own bus calls only).
//   - code and memory map: blocks invalidated (code written by the other
//     CPU or a DMA: j->invals) or flushed / remapped (j->gen) while the block
//     is suspended in the hook: the block returned into may be stale or its
//     code reused, so the state is stored and hds_jit_slice_resume does what
//     hds_jit_slice_end does after its hook (lookup of the entry, or the
//     dispatcher). Other blocks invalidated only unlink their link sites,
//     which this block then takes as unlinked: still exact, but counted the
//     same way (conservative). Fast page tables may change (dom_unfast):
//     generated code reads them at every access.
//   - nothing that runs then may call hds_jit_set_options, hds_jit_flush or
//     hds_jit_remap on this CPU but through the paths above (counted).
// When everything holds, the next run goes on at that boundary's check, as
// the step-10 fast hook does: any compiled code from that address gives the
// same results, and the count / boundary state left in registers are what
// the next run's entry would have charged.
#ifndef HDS_JIT_INT_H
#define HDS_JIT_INT_H

#include "hds_jit.h"
#include "hds_ppc_emit.h"
#include "../arm/hds_arm_int.h"

#define JIT_BIAS 0x40000000ll

// Exit kinds the dispatcher completes in C (exitValue: the target).
enum
{
    JIT_EXIT_NONE = 0,
    JIT_EXIT_JUMP,        // hds_arm_jump(v, 0)
    JIT_EXIT_BX,          // hds_arm_jump(v, 1)
    JIT_EXIT_LOADPC,      // hds_arm_load_pc(v)
    JIT_EXIT_ALUPC_S,     // data processing to r15 with S: CPSR = SPSR, then hds_arm_jump(v, 0)
    JIT_EXIT_LOADPC_M     // ARM9 LDM / POP to r15: hds_arm_load_pc(v), then hds_arm9_ldm_pc_done
                          // (its data time in cpu->dataCycles)
};

struct JitBlock;
struct JitLink;
struct JitEntry;

// Indirect jump cache: generated code completes BX / jumps to a register /
// loads into r15 itself when the target is here, as the dispatcher would
// (hds_arm_jump's state and refill fetch, then the entry the dispatcher's
// lookup gives), instead of returning to it. Direct-mapped by
// (key >> 1) & (JIT_JMP - 1); filled by the dispatcher from the jumps it
// completes, emptied with the blocks.
#define JIT_JMP_BITS 12
#define JIT_JMP (1u << JIT_JMP_BITS)
#define JIT_JMP_EMPTY 2u      // a key no jump makes (ARM state, bit 1 set)
// The jump cache slot of a key: bits 1-12 of the target, with HDS_JIT_OPT_JMPHASH
// bits 13-24 folded in (targets 8 KB apart, which shared a slot, now rarely do;
// generated code computes the same: jump_cached).
static HDS_INLINE u32 jit_jmp_index(u32 opts, u32 key)
{
    if (opts & 0x200u) key ^= key >> 12;   // HDS_JIT_OPT_JMPHASH
    return (key >> 1) & ((1u << 12) - 1);
}
struct JitJump
{
    u32 key;              // target pc | 1 for Thumb
    u32 meta;             // ARM9 refill's last fetch time << 24 | codeCached the jump latches << 16 | refill cycles
    u64 code;             // the entry (host address)
};

// r29 in generated code. Offsets must stay below 32 KB.
struct HdsJitCtx
{
    HdsArm *cpu;
    HdsJitPage *rd;
    HdsJitPage *wr;
    s64 target;
    s64 exitBias;
    u32 exitKind;
    u32 exitValue;
    JitLink *exitLink;    // the unlinked exit taken (0: none)
    JitJump *jmp;         // JIT_JMP entries
    s64 runInsns;         // instructions of the runs chained since the trampoline's entry
    u32 sliceOk;          // boundary exits at the target go to hds_jit_slice_end
    u8 cost[16];          // [class * 4 + (16-bit ? 2 : 0) + seq]
    u8 costOv[6][16];     // ARM9: max(cost - k, 0) for k = 1..6 (HDS_JIT_OPT_COSTOV)
    // HDS_JIT_OPT_BLOCK: the data time of n words (one non-sequential, n - 1
    // sequential) in a fast page of class c, less k (ARM9 overlap with the
    // fetch time, 0..6; 0 for the ARM7), at least 0: [k][c][n - 1]
    u16 blkCost[7][4][16];
    // HDS_JIT_OPT_PROF: time base (low word) at the last block entry, and that
    // block's counters (ticks, entries), or profDummy outside generated code
    u32 profLast;
    u32 *profCur;
    u32 profDummy[2];
    // HDS_JIT_OPT_IRQREGS (hds_jit_set_irq_regs; irqIme NULL: through the bus)
    u32 *irqIme, *irqIe, *irqIf;
    const u32 *irqAckSlow;   // never NULL (irqZero when the system gave none)
    u32 irqZero;
    u8 irqCost[4];
    u64 inPlace;          // HDS_JIT_OPT_INPLACE: slice ends done in place (counted by generated code)
    void *user;           // HdsJitConfig.user (HDS_JIT_OPT_INPLACE: sliceEndFast's argument)
    s64 ipTarget;         // HDS_JIT_OPT_INPLACEGEN: the general hook's result, for hds_jit_slice_resume
    // HDS_JIT_OPT_MATHREGS (hds_jit_set_math_regs; mathCnt[0] NULL: through the bus)
    const u32 *mathRd[16];
    u32 *mathCnt[2];
    const s64 *mathEnd[2];
    u8 mathCost[4];
    // HDS_JIT_OPT_IODIRECT (hds_jit_set_io_cost; ioOn 0: through the bus)
    u32 ioOn;
    u8 ioCost[4];
    // HDS_JIT_OPT_PSR: hds_arm_mode_bank (the bank of each CPSR mode value)
    u8 modeBank[32];
    // ... and the current mode's r8 - r14 while a user bank block transfer (LDM / STM with ^) uses their host registers
    u32 usrSave[7];
};

// An exit of a block that can branch straight to another block.
struct JitLink
{
    JitBlock *from;
    u32 *site;            // the "b" patched when linked
    u32 *unlinked;        // where it branches while not linked
    u32 key;              // target pc | thumb
    int latch;            // the target's codeCached (ARM9 fetch timing latch)
    int kind;             // JIT_LINK_*: what it links to
    // JIT_LINK_BODY: the opcode at `key` whose check, fetch and interlock the
    // site's code charged (an entry with another opcode is not linked), and
    // the instruction count of the addi just before the site (patched to
    // cnt - the entry's index while linked)
    u32 op, cnt;
    JitBlock *to;
    JitLink *nextIn;      // in to->incoming
};

enum
{
    JIT_LINK_BR = 0,      // a taken branch: the block's branch entry (a block's first instruction)
    JIT_LINK_DYN,         // a fall-through with the boundary state stored: an entry's dynamic code
    JIT_LINK_BODY         // HDS_JIT_OPT_ENTRY fall-through, next instruction checked and charged: an entry's body
};

struct JitBlock
{
    u32 key;              // pc | 1 for Thumb
    int latch;            // codeCached the block was compiled for (part of the key)
    u32 *dynEntry;        // from the dispatcher or a boundary exit (state in memory; NULL: none, HDS_JIT_OPT_ENTRY)
    u32 *brEntry;       // after a taken branch (NO_FETCH, no interlock)
    u32 *code;            // its hot part (the branch entry first)
    u32 *cold;            // its cold part (code + hotWords but with HDS_JIT_OPT_ARENA)
    u32 words;            // hot + cold
    u32 hotWords;
    u32 ninsns;
    u32 physFirst, physEnd;   // domain physical bytes [physFirst, physEnd) (physEnd 0: untracked)
    JitLink *links;       // its exits (nlinks of them, in the link pool)
    u32 nlinks;
    JitLink *incoming;
    JitEntry *entries;    // its entry points (instruction boundaries), in the entry pool
    u32 nentries;
    int valid;
    u32 prof[2];          // HDS_JIT_OPT_PROF: time-base ticks, entries
    u32 profMid[2];       // ... entries from the dispatcher / slice end inside it, the instructions from there to its end
};

// An entry point of a block: every instruction boundary has one (a dynamic
// entry: fetch sequentiality and interlock read from memory), so a run that
// stops inside a block resumes there instead of compiling a new block from
// that address. The block cache maps (pc, Thumb, latch) to entries.
// HDS_JIT_OPT_ENTRY: no dynamic code (code NULL) but for an idle loop's
// branch (the idle skip measures its turn from the check); the dispatcher
// does what it did (entry_body in hds_jit.cpp: the fetch from costS / costN,
// the interlock from mask) and enters `body`, where fall-through links also
// arrive with the check and these charges made by their own code.
struct JitEntry
{
    u32 key;              // pc | 1 for Thumb
    int latch;
    int start;            // the block's first instruction
    JitBlock *b;
    u32 *code;            // the dynamic entry (NULL: none)
    u32 *body;            // the instruction after its check, fetch and interlock (hot)
    u32 op;               // its opcode
    u16 costS, costN;     // ARM7: its fetch time, sequential / not (ARM9: 0, charged at the end)
    u16 mask;             // registers it reads (ARM9 interlock)
    u16 idx;              // its index in the block
    JitEntry *hashNext;
};

#define JIT_HASH 32768
#define JIT_RECENT 16

struct HdsJit
{
    HdsJitCtx ctx;        // first: generated code's r29 points here
    HdsArm *cpu;
    HdsJitConfig cfg;
    HdsJitDomain *dom;
    HdsJitPage *rd, *wr;
    int rdWide;           // rd has 4 * HDS_JIT_PAGES entries, [HDS_JIT_PAGES, 4 * HDS_JIT_PAGES) 0 (HDS_JIT_OPT_ALIGNED)
    int arch;            // HdsJitConfig.arch (cpu->arch at attach when 0)
    u32 *mem;             // this CPU's code memory
    u32 memWords;
    u32 pos;              // next free word
    u32 firstBlockWord;
    u32 *enter;           // trampoline: enter(ctx, code)
    u32 *exitCommon;      // trampoline exit (generated code branches here)
    u32 *sliceCommon;     // boundary exits: hds_jit_slice_end when it applies, else exitCommon
    u32 *sliceAfter;      // HDS_JIT_OPT_INPLACEGEN: the boundary state stored after the hook: registers, flags,
                          // count (not cycles), then hds_jit_slice_resume as sliceCommon (NULL without CHAIN)
    u32 *jumpStub[4][2];  // shared jump cache lookups (HDS_JIT_OPT_SHAREDJUMP): JUMP, BX, LOADPC, LOADPC_M x Thumb
    u32 *memThunk[9][2];  // shared memory slow paths (HDS_JIT_OPT_MEMTHUNK): access kind x sequential
    // HDS_JIT_OPT_STUBS (hds_jit_gen.cpp gen_shared_stubs): boundary state
    // from a descriptor [boundary exit, unlinked fall-through][Thumb], the
    // unlinked branch exit, the interpreter fallback [Thumb]
    u32 *bstate[2][2];
    u32 *unlBr;
    u32 *fbThunk[2];
    u64 enterDesc[3];     // ELFv1 function descriptor of `enter`
    JitBlock *blocks;
    u32 nblocks, maxBlocks;
    JitLink *linkPool;
    u32 nlinkPool, maxLinks;
    JitEntry *entryPool;
    u32 nentryPool, maxEntries;
    JitEntry *hash[JIT_HASH];
    u32 gen;              // bumped by every flush
    u32 invals;           // bumped by every block invalidation (HDS_JIT_OPT_INPLACEGEN: code changed under a hook)
    u32 maxInsns;
    int running;
    HdsJitTrace *trace;   // lockstep checkpoints (NULL: none)
    int noLinks;
    HdsJitStats stats;
    u32 recent[JIT_RECENT];
    u32 recentPos;
    u32 opts;             // HDS_JIT_OPT_*
    int chainOn;          // hds_jit_set_chain
    JitJump *jmp;
    // a jump the dispatcher completed, for the jump cache (fillKey 0: none)
    u32 fillKey, fillMeta;
    // generator scratch: cold code and fixups (see hds_jit_gen.cpp)
    u32 *coldBuf;
    u32 coldCap;
    // HDS_JIT_OPT_ARENA: hot code generated into hotBuf, then placed in the
    // current region [pos, regionEnd): hot parts from hotPos up, cold parts
    // from coldPos down (word indices from mem); arenaFull: a block did not
    // fit and no region is left (compile flushes and tries again)
    u32 *hotBuf;
    u32 hotPos, coldPos, regionEnd;
    int arenaFull;
    // HDS_JIT_OPT_PROF: per block (index in blocks), its words by part, hot
    // then cold (2 * HDS_JIT_PART_COUNT; allocated when first needed)
    u16 *profParts;
};

// HDS_JIT_OPT_ARENA region: 30 KB (240 cache lines, not a multiple of the
// 16 KB L1I way, so successive regions' hot starts fall on other sets; every
// hot -> cold conditional branch stays under the 32 KB of bc).
#define JIT_REGION_WORDS (30u * 1024u / 4u)
#define JIT_HOTBUF_WORDS 8192u
// The empty arena from j->firstBlockWord (jit_flush, attach, option changes).
void hds_jit_arena_reset(HdsJit *j);
// HDS_JIT_OPT_ARENA with a layout seed (hds_jit_set_layout_seed): a
// pseudo-random gap of 0-63 words; 0 without a seed.
u32 hds_jit_layout_gap(void);

// ---- Runtime (hds_jit.cpp) ----
JitLink *hds_jit_new_links(HdsJit *j, u32 n);
// Domain physical offset of host byte p (0xFFFFFFFF: not in a domain memory).
u32 hds_jit_phys(HdsJitDomain *d, const u8 *p);
// Host address of domain physical byte `phys`.
const u8 *hds_jit_host(HdsJitDomain *d, u32 phys);
void hds_jit_flush_icache(HdsJit *j, void *p, u32 bytes);
#define HDS_JIT_LINE 128u   // Xenon cache line
// The first word at or after `pos` (words from j->mem) on a cache line.
u32 hds_jit_align_pos(HdsJit *j, u32 pos);

// Helpers called by generated code (C linkage not needed: called through
// their addresses). Each one checks whether the run must stop.
u32 hds_jit_rd32(HdsArm *cpu, u32 addr, u32 seq);
u32 hds_jit_rd32_rot(HdsArm *cpu, u32 addr, u32 seq);
u32 hds_jit_rd16(HdsArm *cpu, u32 addr, u32 seq);       // LDRH (ARM7 odd: rotated)
u32 hds_jit_rds16(HdsArm *cpu, u32 addr, u32 seq);      // LDRSH (ARM7 odd: LDRSB)
u32 hds_jit_rd8(HdsArm *cpu, u32 addr, u32 seq);
u32 hds_jit_rds8(HdsArm *cpu, u32 addr, u32 seq);
void hds_jit_wr32(HdsArm *cpu, u32 addr, u32 v, u32 seq);
void hds_jit_wr16(HdsArm *cpu, u32 addr, u32 v, u32 seq);
void hds_jit_wr8(HdsArm *cpu, u32 addr, u32 v, u32 seq);
// HDS_JIT_OPT_SENDLOOP: hds_jit_wr32, then the loop's next turns (desc:
// rS | rX << 4 | rE << 8 | condition << 12; rS and rE stored before, rS and
// rX reloaded after; rX = v stored here first)
void hds_jit_wr32_send(HdsArm *cpu, u32 addr, u32 v, u32 seq, u32 desc);
// HDS_JIT_OPT_MATHREGS: an aligned word / halfword store to the maths unit
// (HdsJitConfig.mathWrite), with the bus's data time (ctx.mathCost)
void hds_jit_math_wr32(HdsArm *cpu, u32 addr, u32 v, u32 seq);
void hds_jit_math_wr16(HdsArm *cpu, u32 addr, u32 v, u32 seq);
u32 hds_jit_fallback_arm(HdsArm *cpu, u32 op);           // returns 1: leave the block now
// Run target reached (state in memory): the entry the next run, started by
// HdsJitConfig.sliceEnd, goes on from, or 0 (back to the dispatcher).
const u32 *hds_jit_slice_end(HdsJitCtx *ctx);
// HDS_JIT_OPT_INPLACEGEN: the general hook called in place (only cpu->cycles
// stored; see the contract above). Returns the next run's target when it goes
// on in place (ctx.target set), or 0: generated code stores the state (not
// the cycles) and calls hds_jit_slice_resume.
s64 hds_jit_slice_end_ip(HdsJitCtx *ctx);
// ... then what hds_jit_slice_end does after its hook, with ctx.ipTarget.
const u32 *hds_jit_slice_resume(HdsJitCtx *ctx);
u32 hds_jit_fallback_thumb(HdsArm *cpu, u32 op);

// ---- Code generator (hds_jit_gen.cpp) ----
// Builds the trampoline at the start of j->mem. Returns 0 on success.
int hds_jit_gen_trampoline(HdsJit *j);
// Compiles the block at (pc, thumb) at j->mem + j->pos. Returns 0 when the
// code there cannot be compiled, else fills *b (code, entries, links, range)
// and advances j->pos.
// `latch`: the CPU's codeCached on entry (the fetch costs depend on it).
// ent[i] receives instruction i's entry (code, body, op, costs, mask, idx;
// code and body NULL: none; ent[0].code is b->dynEntry), for i < b->ninsns.
int hds_jit_gen_block(HdsJit *j, u32 pc, int thumb, int latch, JitBlock *b, JitEntry *ent);

#endif
