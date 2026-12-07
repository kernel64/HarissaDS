// HarissaDS - ARM -> 64-bit PowerPC dynamic recompiler for both DS CPUs
// (ARM9 ARMv5TE, ARM7 ARMv4T), ARM and Thumb states.
//
// Exactness first: a run through the recompiler gives the interpreter's
// results bit for bit (registers, banks, flags, cpu->cycles,
// cpu->instructions, lastFetchAddr / interlock state, bus access order and
// timing, stopping point). Generated code follows the interpreter's cycle
// model (core/arm/hds_arm_int.h) instruction by instruction: each one checks
// cycles < target before it starts, charges its fetch (costs probed from the
// bus fetch callbacks when the block is compiled), the ARM9 interlocks, its
// data accesses (inline for directly mapped RAM / TCM pages, with the bus's
// costs; through the bus callbacks elsewhere) and internal cycles in the
// interpreter's order. Rare or awkward instructions call the interpreter's
// own hds_arm_exec_arm / hds_arm_exec_thumb.
//
// The recompiler only runs where generated code can run: 64-bit PowerPC
// (Xbox 360, ABI "XBOX"; ppc64 big-endian Linux under QEMU, ABI "ELFV1").
// Elsewhere HDS_JIT_ENABLED is 0, every function compiles, hds_jit_attach
// fails and the interpreter runs.
#ifndef HDS_JIT_H
#define HDS_JIT_H

#include "../arm/hds_arm.h"

#if defined(_XBOX)
#define HDS_JIT_ABI_XBOX 1
#define HDS_JIT_ENABLED 1
#elif defined(__powerpc64__) && defined(__linux__) && (!defined(_CALL_ELF) || _CALL_ELF == 1)
#define HDS_JIT_ABI_ELFV1 1
#define HDS_JIT_ENABLED 1
#else
#define HDS_JIT_ENABLED 0
#endif

// ---- Code memory (given by the platform) ----
// `flush` makes written code visible to instruction fetch (Xbox: dcbst per
// line, sync, KeSweepIcacheRange, isync; Linux: __builtin___clear_cache).
// Each CPU attached takes its share (HdsJitConfig.codeBytes) from it.
void hds_jit_set_code_memory(void *base, u32 bytes, void (*flush)(void *p, u32 bytes));
// Debug (exactness checks): nonzero, the generated blocks are placed with
// pseudo-random gaps from this seed (other addresses, alignments, branch
// distances, constant sizes); the results must not change. 0: off (default).
void hds_jit_set_layout_seed(u32 seed);
// 1 when code memory was given and this build can run generated code.
int hds_jit_available(void);

// ---- Code domain: the memories code can run from, shared by the CPUs of a system ----
// Writes into them (by any CPU, DMA...) must be reported with hds_jit_wrote
// so that blocks compiled from the written kilobyte go.
struct HdsJitDomain;
HdsJitDomain *hds_jit_domain_create(void);
void hds_jit_domain_destroy(HdsJitDomain *d);
// A writable memory code may run from (host bytes, size a multiple of 16 KB).
void hds_jit_domain_add_memory(HdsJitDomain *d, const u8 *host, u32 size);
// A store to host byte `p` (size 1, 2 or 4, aligned). Cheap when no code is there.
void hds_jit_domain_wrote(HdsJitDomain *d, const u8 *p);
static inline void hds_jit_wrote(HdsJitDomain *d, const u8 *p)
{
    if (d) hds_jit_domain_wrote(d, p);
}
// Drops every block of every CPU of the domain (memory reloaded, reset).
void hds_jit_domain_flush(HdsJitDomain *d);

// ---- Fast memory pages ----
// Per 16 KB page of the 4 GB address space: the host address of the page's
// first byte, ORed with a timing class (0-3), or 0 for "use the bus
// callbacks". The page must map linearly to 16 KB of host memory, aligned to
// 4 bytes. Accesses there cost cost[class][N32, S32, N16, S16] (8-bit accesses
// cost as 16-bit ones) and have no other effect than the load / store.
typedef uintptr_t HdsJitPage;
#define HDS_JIT_PAGES (1u << 18)

struct HdsJitConfig
{
    HdsJitDomain *domain;
    u32 codeBytes;            // code memory for this CPU
    void *user;
    // Where code at `addr` can be compiled from: the host address of its
    // bytes, *avail = bytes readable linearly from there (to the end of the
    // 16 KB page at most). NULL: not compilable (interpreted). Must not have
    // side effects.
    const u8 *(*codeAt)(void *user, HdsArm *cpu, u32 addr, u32 *avail);
    // Fast pages (may be NULL: every data access through the callbacks):
    // fills rd[first..last] and wr[first..last].
    void (*fillPages)(void *user, HdsArm *cpu, HdsJitPage *rd, HdsJitPage *wr, u32 first, u32 last);
    u8 cost[4][4];
    // HDS_JIT_OPT_IRQREGS (0: none): the guest address of the interrupt master
    // enable register (a word; bit 0, the upper half reads 0 and ignores
    // writes); the enable register is the word at + 8, the request register
    // at + 12 (writing ones there acknowledges). Their host words come from
    // hds_jit_set_irq_regs. irqAckSlow (NULL: never): while that word is not
    // 0, word-wide acknowledges go through the bus; irqAckClear: bits a
    // word-wide acknowledge also clears (a level-triggered request whose
    // source is off while irqAckSlow is 0).
    u32 irqRegsAddr;
    const u32 *irqAckSlow;
    u32 irqAckClear;
    // The CPU's architecture (4: ARM7, 5: ARM9); 0: cpu->arch at attach. The
    // code generated for it (shared stubs and thunks, made at attach and at
    // each option change, and the blocks) follows this, not cpu->arch, which
    // is still 0 when a system attaches before its first reset.
    int arch;
    // Pages whose write entries may point into the domain's memories
    // (rechecked when code appears in a 16 KB page: stores there then take
    // the callbacks, which report them).
    u32 scanFirst, scanLast;
    // Optional (NULL: none): called when generated code reaches the run
    // target at an instruction boundary with nothing else to stop for, the
    // CPU state in memory as when hds_arm_run returns. It may run what the
    // system runs after this CPU's run and start the next one. Returns the
    // new run target (cpu->runTarget set to it, > cpu->cycles: the run goes
    // on there, in generated code when it can), 0 (nothing done:
    // hds_arm_run returns) or -1 (hds_arm_run returns; the system's own
    // bookkeeping knows the rest was done). Not called while tracing.
    s64 (*sliceEnd)(void *user, HdsArm *cpu);
    // Optional (NULL: none; HDS_JIT_OPT_INPLACE): the common case of sliceEnd,
    // called from generated code at such a boundary with only cpu->cycles
    // (and runTarget) in memory: it may only read those and the system's own
    // state. Returns the next run's target (> cpu->cycles, cpu->runTarget set
    // to it, the run goes on in place: no IRQ, halt or anything else to
    // see), or 0: nothing done (then the state is stored and sliceEnd runs).
    s64 (*sliceEndFast)(void *user);
    // Optional (NULL: sliceEnd; HDS_JIT_OPT_INPLACEGEN): sliceEnd for when
    // sliceEndFast has just declined with the same state (it need not try
    // that case again). Called from generated code with only cpu->cycles in
    // memory: the CPU's registers, flags, r15, instruction count, fetch and
    // interlock state are stale there while it runs (see the contract in
    // hds_jit_int.h). It may change cycles, irqLine, halted and runTarget.
    s64 (*sliceEndSlow)(void *user, HdsArm *cpu);
    // HDS_JIT_OPT_MATHREGS (0: none): the guest address of the maths unit's
    // 64 bytes of registers (ARM9 4000280h) and the system's write of one of
    // them (an aligned word or halfword, as its bus write gives it), called
    // instead of the bus for such stores (hds_jit_set_math_regs gives the rest).
    u32 mathRegsAddr;
    void (*mathWrite)(void *user, u32 addr, u32 v, int size);
    // HDS_JIT_OPT_IODIRECT (NULL: none): what the system's bus does for a
    // naturally aligned access to 4000000h-4FFFFFFh after its data time (the
    // I/O registers' read / write, value and size as the bus gives them),
    // called by the memory thunks instead of the bus while
    // hds_jit_set_io_cost gave that data time.
    u32 (*ioRead)(void *user, u32 addr, int size);
    void (*ioWrite)(void *user, u32 addr, u32 v, int size);
};

// Attaches a recompiler to `cpu` (after its bus and sys are set): hds_arm_run
// then runs through it. 0, or -1 (no code memory left, not a PowerPC host).
int hds_jit_attach(HdsArm *cpu, const HdsJitConfig *cfg);
void hds_jit_detach(HdsArm *cpu);
// Drops every block of this CPU.
void hds_jit_flush(HdsArm *cpu);
// The memory map changed (TCM, WRAMCNT): refills the fast pages, drops the blocks.
void hds_jit_remap(HdsArm *cpu);
// HDS_JIT_OPT_IRQREGS: the interrupt registers' host words (native u32:
// master enable, enable, requests) and the data time of a 32-bit / 16-bit
// access to them ([16-bit ? 2 : 0] + sequential), or ime NULL while those
// addresses are not plain I/O for this CPU (the accesses then go through the
// bus). Reads are answered from the words; a write of the master enable or an
// acknowledge that leaves no request taken (master && (enable & requests) ==
// 0) is done there too, with cpu->irqLine = 0, as the system's bus write would.
void hds_jit_set_irq_regs(HdsArm *cpu, u32 *ime, u32 *ie, u32 *iflags, const u8 *cost);
// HDS_JIT_OPT_MATHREGS: the maths unit's registers as the shared memory thunks
// answer them without the bus (m NULL: through the bus, e.g. while a TCM
// covers them). Word reads: word[i] is the host word read at mathRegsAddr +
// 4 * i (i 0 and 12, the control registers: busy logic below); halfword
// reads of the two control registers. A control read first clears each
// unit's busy bit (bit 15 of *cnt[k]) when the time base (cycles rounded down
// to even) has reached *end[k], as the system's read does. Aligned word and
// halfword stores go to HdsJitConfig.mathWrite. cost: as hds_jit_set_irq_regs.
struct HdsJitMathRegs
{
    const u32 *word[16];
    u32 *cnt[2];          // divider, square root control
    const s64 *end[2];    // their busy end (master cycles)
    u8 cost[4];
};
void hds_jit_set_math_regs(HdsArm *cpu, const HdsJitMathRegs *m);
// HDS_JIT_OPT_IODIRECT: the data time of an access to 4000000h-4FFFFFFh
// (indexed as hds_jit_set_irq_regs' cost) when it is the same over the whole
// region and nothing else (a TCM) answers there, else NULL: through the bus.
void hds_jit_set_io_cost(HdsArm *cpu, const u8 *cost);
// Debugging: the longest block (guest instructions, 1..HDS_JIT_MAX_INSNS).
void hds_jit_set_max_insns(HdsArm *cpu, u32 n);
#define HDS_JIT_MAX_INSNS 48

// ---- Options (host performance only: every combination gives the same results) ----
#define HDS_JIT_OPT_CHAIN 0x01u       // run target reached: HdsJitConfig.sliceEnd from generated code (slice chaining)
#define HDS_JIT_OPT_JUMPCACHE 0x02u   // BX / jumps to a register / loads into r15 through the jump cache
#define HDS_JIT_OPT_TRAMP2 0x04u      // trampoline: target in a register, cycles stored first, cr2-cr4 by field
                                      // (off: the 08e7fa2 trampoline: target reloaded, mtcrf 0xFF)
#define HDS_JIT_OPT_DIRECTCALL 0x08u  // helpers called with bl (when within 32 MB) instead of mtctr + bctrl
#define HDS_JIT_OPT_JUMPEARLY 0x10u   // jump cache hit: the entry moved to ctr before the state stores
#define HDS_JIT_OPT_MFOCRF 0x20u      // flags read with three mfocrf (cr2-cr4) instead of one mfcr
#define HDS_JIT_OPT_SHAREDJUMP 0x40u  // jump cache lookups shared per kind (after the trampoline), not inline at each jump
#define HDS_JIT_OPT_MEMTHUNK 0x80u    // memory slow paths: the C call and the cycle sync shared per access kind
#define HDS_JIT_OPT_COSTOV 0x100u     // ARM9: data / fetch time overlap taken from a precomputed cost table
#define HDS_JIT_OPT_JMPHASH 0x200u    // jump cache slots from bits 1-24 of the target (fewer collisions; jit_jmp_index)
#define HDS_JIT_OPT_PROF 0x400u       // diagnostic: per-block time (time base at each block entry), hds_jit_prof_report
#define HDS_JIT_OPT_MSRC 0x800u       // MSR CPSR with the control field compiled (mode changes: the interpreter); not yet default
#define HDS_JIT_OPT_LITERAL 0x1000u   // loads from a constant address (ARM LDR / LDRB [pc, #n], Thumb LDR [pc, #n]) in a
                                      // fast page: its host address, cost and latency fixed when compiled (the page
                                      // table entry only changes in hds_jit_remap, which drops the blocks)
#define HDS_JIT_OPT_ISEL 0x2000u      // instruction selection: data processing results straight into the guest register,
                                      // PowerPC immediate forms, CMP / CMN #imm flags from the constant, no address copies,
                                      // a condition's interlock / data access reset only where it can be read
#define HDS_JIT_OPT_BLOCK 0x4000u     // LDM / STM / PUSH / POP: one page lookup and one cost for the whole transfer when
                                      // it stays in one fast page (else every word through the bus, as a slow access)
#define HDS_JIT_OPT_ALIGNED 0x8000u   // LDR word: the address's low bits join the page index (a read table 4 times as
                                      // long, the rest empty), so the fast path is aligned only, without the rotation;
                                      // unaligned loads go through the bus (+3 page tables of memory while it is set)
#define HDS_JIT_OPT_IRQREGS 0x10000u  // interrupt master enable / enable / request registers read, and the master enable
                                      // written or requests acknowledged while nothing is pending, in the shared memory
                                      // slow path without the bus call (HdsJitConfig.irqRegsAddr; needs MEMTHUNK)
#define HDS_JIT_OPT_SENDLOOP 0x20000u // ARM9: the store of a word copy loop to the 3D FIFO / command ports (CMP rS, rE;
                                      // LDMcc rS!, {rX}; STRcc rX, [rD]; Bcc back, MI_CpuSend32's shape): its next turns
                                      // run in the store's slow path (hds_jit_wr32_send), with the interpreter's timing
#define HDS_JIT_OPT_ENTRY 0x40000u    // entries without memory state: a fall-through checks and charges the next
                                      // instruction and links to the successor's body (no dynamic entry code; the
                                      // unlinked stub takes the charge back); the jump cache enters branch entries; the
                                      // dispatcher charges fetch and interlock in C and enters the body
#define HDS_JIT_OPT_STUBS 0x80000u    // shared stubs: boundary exits as "li descriptor; b" to a per-block stub and a shared
                                      // routine that stores the boundary state, unlinked branch sites as "the link; b",
                                      // interpreter fallbacks through a shared thunk (smaller code, same state)
#define HDS_JIT_OPT_ARENA 0x100000u   // hot / cold arenas: code memory in 30 KB regions, the blocks' hot parts packed from a
                                      // region's start (no per-block alignment), their cold parts from its end
#define HDS_JIT_OPT_INPLACE 0x200000u // slice end in place (with STUBS): a boundary exit at the run target first calls
                                      // HdsJitConfig.sliceEndFast; when it starts the next run, generated code goes on at
                                      // that boundary's check, with no state stored or reloaded
#define HDS_JIT_OPT_INPLACEGEN 0x400000u // with INPLACE: when sliceEndFast declines, the general hook (sliceEndSlow, else
                                      // sliceEnd) is called in place too, the guest registers, flags, count and boundary
                                      // state still in host registers (the hook contract, hds_jit_int.h); when it starts
                                      // the next run with nothing to see (no code change, IRQ to take, ...), generated
                                      // code goes on at that boundary's check, else the state is stored then
#define HDS_JIT_OPT_MATHREGS 0x800000u // ARM9: the maths unit's registers in the shared memory thunks (needs MEMTHUNK):
                                      // reads answered there (results, parameters, control with its busy bit), aligned
                                      // word / halfword stores straight to HdsJitConfig.mathWrite instead of the bus
#define HDS_JIT_OPT_PSR 0x2000000u      // MRS / MSR of the SPSR and MSR CPSR's mode changes (banked r13 / r14 / SPSR, FIQ apart)
                                        // in generated code instead of the interpreter (exception handlers: BIOS SWI and IRQ paths)
#define HDS_JIT_OPT_IODIRECT 0x1000000u // the memory thunks call HdsJitConfig.ioRead / ioWrite for aligned I/O accesses
                                      // (4000000h-4FFFFFFh) instead of the bus (no helper, bus dispatch, region checks)
#define HDS_JIT_OPTS_DEFAULT (HDS_JIT_OPT_CHAIN | HDS_JIT_OPT_JUMPCACHE | HDS_JIT_OPT_TRAMP2)
// Sets this CPU's options (HDS_JIT_OPTS_DEFAULT at attach). A change drops
// its blocks and regenerates its trampoline. Between runs only (not from a
// callback of generated code: then nothing changes and -1 is returned).
// Returns 0 (or -1: no recompiler attached, or running).
int hds_jit_set_options(HdsArm *cpu, u32 opts);
u32 hds_jit_get_options(HdsArm *cpu);
// Slice chaining for the next runs (with HDS_JIT_OPT_CHAIN): on by default;
// cheap, no flush. The system turns it off for runs that cannot chain.
void hds_jit_set_chain(HdsArm *cpu, int on);
// With HDS_JIT_OPT_PROF: logs this CPU's `top` blocks by time since the last
// report ("[jitprof] ..." lines: guest pc, instructions, entries, share of the
// time in generated code, time-base ticks per entry and per guest
// instruction, PPC words), then clears the counts. Time is charged from one
// block entry to the next (helpers called by the block included), outside
// generated code (dispatcher, slice ends) excluded. Results are unchanged.
void hds_jit_prof_report(HdsArm *cpu, int top, const char *name);
// With HDS_JIT_OPT_PROF: every valid block's counts since the last report or
// clear (entries at its first instruction, time-base ticks) and what its code
// is made of (words by part, hot and cold), for entry-weighted pictures of
// the generated code. Returns the blocks passed to fn. Results are unchanged.
enum
{
    HDS_JIT_PART_BODY = 0,    // instruction bodies (data processing, flags, the rest)
    HDS_JIT_PART_CHECK,       // boundary checks and the fetch / interlock charges after them
    HDS_JIT_PART_MEM,         // single data accesses (hot: the fast path; cold: the bus path)
    HDS_JIT_PART_LITERAL,     // literal loads (HDS_JIT_OPT_LITERAL)
    HDS_JIT_PART_BLOCK,       // LDM / STM / PUSH / POP fast paths (hot) and general paths (cold, HDS_JIT_OPT_BLOCK)
    HDS_JIT_PART_EXIT,        // taken branches, jumps, end-of-block exits and their link sites
    HDS_JIT_PART_STUB,        // boundary exit stubs, dynamic entries, per-block stubs
    HDS_JIT_PART_UNLINKED,    // the unlinked sides of link sites
    HDS_JIT_PART_FALLBACK,    // interpreter fallbacks
    HDS_JIT_PART_PROF,        // HDS_JIT_OPT_PROF's own block entry code
    HDS_JIT_PART_COUNT
};
struct HdsJitBlockProf
{
    u32 key;                  // pc | 1 for Thumb
    int latch;
    u32 guestInsns, hotWords, coldWords;
    u32 entries, ticks;       // at its first instruction (the profiling code there)
    u32 midEntries, midInsns; // ... from the dispatcher or a slice end inside it, and the instructions from there to its end
    u16 hot[HDS_JIT_PART_COUNT], cold[HDS_JIT_PART_COUNT];
};
u32 hds_jit_prof_blocks(HdsArm *cpu, void (*fn)(void *user, const HdsJitBlockProf *p), void *user);
// With HDS_JIT_OPT_PROF: clears the blocks' counts (as hds_jit_prof_report does).
void hds_jit_prof_clear(HdsArm *cpu);

// Why a general slice end in place (HDS_JIT_OPT_INPLACEGEN) stored the state
// after the hook instead of going on in place.
enum
{
    HDS_JIT_IPD_HOOK = 0,     // the hook returned 0 or -1 (frame end, not in a frame)
    HDS_JIT_IPD_CODE,         // this CPU's blocks invalidated or flushed meanwhile (code written, map changed)
    HDS_JIT_IPD_IRQ,          // an IRQ to take (or halted, or already at the new target)
    HDS_JIT_IPD_BREACH,       // the hook broke the contract (CPSR, r15, latch or exit bias written; with
                              // hds_jit_inplace_check: any stale state written)
    HDS_JIT_IPD_COUNT
};
struct HdsJitStats
{
    u64 entries;              // dispatcher entries into generated code
    u64 runs;                 // hds_arm_run calls (scheduler slices run by this CPU)
    u64 turns;                // dispatcher loop turns
    u64 exitTarget;           // entries that ended at the run target (slice end)
    u64 exitStop;             // ... that stopped before it (IRQ pending, halt, map change, fallback)
    u64 exitUnlinked;         // ... through a link site not linked yet
    u64 exitJump[4];          // ... through an indirect jump completed in C (JUMP, BX, LOADPC, ALUPC_S)
    u64 irqs;                 // IRQ exceptions entered by the dispatcher
    u64 chained;              // runs HdsJitConfig.sliceEnd started without leaving generated code
    u64 interpreted;          // instructions run by the interpreter (not compilable there)
    u64 blocks, flushes, invalidations, links;
    u64 guestInsns;           // guest instructions compiled
    u64 hostWords;            // PowerPC words of hot code compiled
    u64 coldWords;            // ... of exit stubs and slow paths
    u64 fallbacks;            // compiled instructions that call the interpreter
    u64 sendTurns;            // HDS_JIT_OPT_SENDLOOP: copy loop turns run in hds_jit_wr32_send
    u64 bodyLinks;            // HDS_JIT_OPT_ENTRY: fall-through links made to an entry's body
    u64 bodyEntries;          // ... dispatcher and slice end entries into a body (fetch and interlock charged in C)
    u64 inPlace;              // HDS_JIT_OPT_INPLACE: slice ends done in place (HdsJitConfig.sliceEndFast)
    u64 inPlaceGen;           // HDS_JIT_OPT_INPLACEGEN: ... by the general hook (sliceEndSlow / sliceEnd)
    u64 ipDeclined[HDS_JIT_IPD_COUNT];   // ... general hook calls in place whose run did not go on there (HDS_JIT_IPD_*)
    u64 sliceFull;            // slice ends with the state stored first (sliceCommon, hds_jit_slice_end)
    u64 mathWrites;           // HDS_JIT_OPT_MATHREGS: stores to the maths unit through mathWrite (reads are not counted)
    u32 codeUsed, codeSize;   // bytes
    u64 hostBytes;            // host memory of this CPU's recompiler: fixed at attach (pools reused by flushes)
};
void hds_jit_get_stats(HdsArm *cpu, HdsJitStats *out);

// Lockstep debugging: the guest addresses of the last blocks entered (newest
// first), and a block's opcodes. Returns how many were written.
u32 hds_jit_recent_blocks(HdsArm *cpu, u32 *pcs, u32 max);
// Lockstep tracing (core/ds/hds_jit_lockstep.h): with a trace set, the
// dispatcher appends a checkpoint after every turn of its loop (a block run,
// an IRQ entry, an interpreted instruction), with the CPU state then and the
// block entered. noLinks: blocks are not linked (every block returns to the
// dispatcher, so every block gets its checkpoint); existing links are dropped.
enum { HDS_JIT_CP_BLOCK = 0, HDS_JIT_CP_IRQ, HDS_JIT_CP_INTERP };
struct HdsJitCheckpoint
{
    int kind;                 // HDS_JIT_CP_*
    u32 key;                  // block pc | 1 for Thumb (BLOCK, INTERP)
    HdsArm state;             // CPU state after it
    const u32 *code;          // BLOCK: its generated code (hot words)
    const u32 *coldCode;      // ... its cold words (right after the hot ones but with HDS_JIT_OPT_ARENA)
    u32 hotWords, coldWords, guestInsns;
};
struct HdsJitTrace
{
    HdsJitCheckpoint *cp;
    u32 max, n;
    int overflow;             // more turns than max in this run
};
void hds_jit_set_trace(HdsArm *cpu, HdsJitTrace *trace, int noLinks);

// Debugging (HDS_JIT_OPT_INPLACEGEN): when set, around each general hook
// called in place the CPU state that is stale in memory then (r0-r15, the
// flags, the instruction count, fetch and interlock state) is overwritten
// with garbage and put back after it; a hook that wrote any of it counts as a
// breach (HDS_JIT_IPD_BREACH), one that reads it gives other results.
extern int hds_jit_inplace_check;
// Debugging: called for every instruction run through the interpreter fallback.
extern void (*hds_jit_fallback_hook)(const HdsArm *cpu, u32 op, int thumb);
// Debugging: called for every block compiled: its hot part, then its cold
// part (right after the hot one but with HDS_JIT_OPT_ARENA).
extern void (*hds_jit_block_hook)(const HdsArm *cpu, u32 pc, int thumb, u32 guestInsns, const u32 *code, u32 hotWords,
                                  const u32 *coldCode, u32 coldWords);

#endif
