// HarissaDS - ARM CPU interpreter, shared by the two DS processors:
//   ARM9: ARM946E-S, ARMv5TE, 67.03 MHz, with the CP15 system control
//         coprocessor (protection unit, caches, tightly coupled memories);
//   ARM7: ARM7TDMI, ARMv4T, 33.51 MHz, no CP15.
//
// Written from the ARM Architecture Reference Manual (ARMv5TE), the ARM946E-S
// and ARM7TDMI technical reference manuals, and GBATEK ("ARM CPU Reference",
// "ARM CP15 System Control Coprocessor"). Not derived from other emulators.
//
// The CPU knows nothing about the DS memory map: every access goes through
// the HdsArmBus callbacks, which also charge the access time to cpu->cycles
// (memory timings depend on the region, the access width, and whether the
// access is sequential). The interpreter adds the internal cycles of each
// instruction itself. cycles counts this CPU's own clock.
//
// Register r15 holds the address of the current instruction + 8 (ARM) or + 4
// (Thumb) while it executes, as the program sees it.
#ifndef HDS_ARM_H
#define HDS_ARM_H

#include "../common/hds_types.h"

// CPSR mode field
#define HDS_MODE_USR 0x10
#define HDS_MODE_FIQ 0x11
#define HDS_MODE_IRQ 0x12
#define HDS_MODE_SVC 0x13
#define HDS_MODE_ABT 0x17
#define HDS_MODE_UND 0x1B
#define HDS_MODE_SYS 0x1F

// CPSR bits
#define HDS_PSR_N 0x80000000u
#define HDS_PSR_Z 0x40000000u
#define HDS_PSR_C 0x20000000u
#define HDS_PSR_V 0x10000000u
#define HDS_PSR_Q 0x08000000u
#define HDS_PSR_I 0x00000080u
#define HDS_PSR_F 0x00000040u
#define HDS_PSR_T 0x00000020u

struct HdsArm;

// Memory interface. `seq`: 1 when the access follows the previous one of the
// same kind at the next address (sequential, S cycle), 0 otherwise (N cycle).
// Reads return the value zero-extended; unaligned addresses are passed as
// is, the bus aligns them (and the CPU rotates LDR results itself).
struct HdsArmBus
{
    u32 (*read32)(HdsArm *cpu, u32 addr, int seq);
    u32 (*read16)(HdsArm *cpu, u32 addr, int seq);
    u32 (*read8)(HdsArm *cpu, u32 addr, int seq);
    void (*write32)(HdsArm *cpu, u32 addr, u32 value, int seq);
    void (*write16)(HdsArm *cpu, u32 addr, u32 value, int seq);
    void (*write8)(HdsArm *cpu, u32 addr, u32 value, int seq);
    u32 (*fetch32)(HdsArm *cpu, u32 addr, int seq);   // ARM-state instruction fetch
    u32 (*fetch16)(HdsArm *cpu, u32 addr, int seq);   // Thumb-state instruction fetch
    // ARM9 (arch 5) only, and required there: the time of the 32-bit code
    // fetch at `addr` (`branch`: the first fetch after a jump). For the ARM9
    // the fetch callbacks only read (no time), and the data callbacks add
    // their time to cpu->dataCycles instead of cpu->cycles (the interpreter
    // adds it at the end of the instruction, overlapped with the code fetch:
    // see the cycle model in hds_arm_int.h).
    u32 (*codeCost)(HdsArm *cpu, u32 addr, int branch);
    // ARM9 only: called after an MCR to CP15 changed the TCM regions, the
    // control register or the protection regions (the system remaps).
    void (*cp15Changed)(HdsArm *cpu);
};

// ARM946E-S CP15 state (ARM9 only). Registers as GBATEK / the TRM name them.
struct HdsCp15
{
    u32 control;          // c1,c0,0
    u32 cacheConfig[2];   // c2,c0,0 data / c2,c0,1 instruction cachable bits
    u32 writeBuffer;      // c3,c0,0
    u32 accessPerm[2];    // c5,c0,2 data / c5,c0,3 instruction extended permissions
    u32 region[8];        // c6,c0..c7,0 protection regions
    u32 dtcmRegion;       // c9,c1,0
    u32 itcmRegion;       // c9,c1,1
    u32 cacheLockdown[2]; // c9,c0,0 / c9,c0,1
    u32 traceProcess;     // c13,c0,1
    // Derived from the above by the CPU after each change:
    u32 dtcmBase, dtcmSize;   // size 0 = disabled (control bit 16 clear) or invalid
    u32 itcmSize;             // ITCM always at 0 (mirrored); 0 = disabled (control bit 18)
    u32 vectorBase;           // 0x00000000 or 0xFFFF0000 (control bit 13)
};

struct HdsArm
{
    u32 r[16];
    u32 cpsr;
    u32 spsr;                 // SPSR of the current mode (0 in USR/SYS)
    // Banked registers, saved here while another mode is active:
    // bankFiq: r8-r14 of FIQ; bankUsr8: r8-r12 of every non-FIQ mode;
    // bankR13/bankR14/bankSpsr indexed by HDS_BANK_* below.
    u32 bankFiq[7];
    u32 bankUsr8[5];
    u32 bankR13[6], bankR14[6], bankSpsr[6];

    int arch;                 // 4 = ARMv4T (ARM7), 5 = ARMv5TE (ARM9)
    int id;                   // 0 = ARM9, 1 = ARM7 (for the bus callbacks)
    s64 cycles;               // this CPU's clock
    int halted;               // waiting for an interrupt (ARM9: CP15 c7,c0,4; ARM7: HALTCNT)
    int irqLine;              // level of the IRQ input, set by the system (IME && (IE & IF))
    HdsArmBus bus;
    void *sys;                // the owning system (for the bus callbacks)
    HdsCp15 cp15;             // ARM9 only

    // Interpreter bookkeeping
    u32 lastFetchAddr;        // to tell sequential fetches
    u64 instructions;         // executed instructions (statistics)
    // Added by the interpreter (internal state, saved with the CPU):
    int branched;             // the current instruction wrote r15 (set by hds_arm_jump)
    s32 dataCycles;           // ARM9: data access time of the current instruction (0 between instructions)
    int interlockReg;         // ARM9: register the previous instruction is still producing
    int interlockCycles;      // ARM9: stall if the next instruction reads it (0 = none)

    // ARM9 cache timing (see hds_cp15.cpp): the instruction fetch timing of
    // the code region last jumped to, latched by hds_arm_jump: 1 when that
    // page was I-cacheable (fetches then cost 3 on a branch or a 32-byte line
    // start, else 1). Machine state (hds_cp15_pu_rebuild recomputes it from r15).
    int codeCached;
    // The target of the hds_arm_run in progress: the system may lower it
    // while the CPU runs (an event scheduled earlier than it: the CPU stops
    // there). Not machine state.
    s64 runTarget;

    // Recompiler hook (core/jit/hds_jit.h): when set, hds_arm_run hands the
    // run to it. Kept by hds_arm_reset; not machine state (not saved).
    u32 (*jitRun)(HdsArm *cpu, s64 target);
    void *jit;
    // ARM9 protection unit map, per 4 KB page (HDS_PU_*), owned by the system
    // (NULL: no cache timing, e.g. the ARM7 or a test CPU). Kept by
    // hds_arm_reset; derived from CP15 (with its update history, as the
    // reference builds it). puGen changes whenever the map does.
    u8 *puMap;
    u32 puGen;
    // "Reference timing" (hds_ds_set_ref_timing): the simplifications of the
    // reference emulator instead of the documented timings, so that runs
    // compare cycle for cycle with it. ARM9: no interlocks, no extra cycle for
    // a load into r15, long multiplies 1 cycle (3 with S), MCR 2, MRC 3.
    // ARM7: the reference's instruction timing (step7ref in hds_arm.cpp).
    // A diagnostic for the interpreter (the recompiler refuses it), off by
    // default. Kept by hds_arm_reset; not machine state.
    int refTiming;
    // ARM7 reference timing state: the code address latched at the last
    // jump (its region gives the fetch times), the jump's refill time
    // pending, and whether the last nonsequential data access was in main RAM.
    u32 refCodeAddr;
    s32 refJump;
    int refDataMain;
    // Built-in BIOS hook (hds_hle_bios.cpp), set by the system only when it
    // runs without BIOS dumps: an ARM instruction of the HLE trap pattern
    // (HDS_ARM_HLE_TRAP_*) goes to it before the undefined instruction
    // exception; it returns 1 when it handled the instruction (inside the
    // BIOS). Kept by hds_arm_reset; not machine state.
    int (*hleTrap)(HdsArm *cpu, u32 op);
};

// HLE trap pattern: cond 1110, the permanently undefined space 0111 1111 ...
// 1111 (ARM ARM "UNDEFINED"); imm12 (bits 8-19) : imm4 (bits 0-3) = the service.
#define HDS_ARM_HLE_TRAP_MASK 0xFFF000F0u
#define HDS_ARM_HLE_TRAP_BITS 0xE7F000F0u

#define HDS_PU_PAGES (1u << 20)
#define HDS_PU_DCACHE 0x10        // data accesses use the cache timing
#define HDS_PU_ICACHE 0x40        // instruction fetches use the cache timing

// Bank indexes (bankR13/bankR14/bankSpsr)
#define HDS_BANK_USR 0   // USR and SYS
#define HDS_BANK_FIQ 1
#define HDS_BANK_IRQ 2
#define HDS_BANK_SVC 3
#define HDS_BANK_ABT 4
#define HDS_BANK_UND 5

// Sets everything to the reset state: SVC mode, IRQ/FIQ disabled, ARM state,
// PC = the reset vector (ARM9: control register 0x00012078 reset value per
// the ARM946E-S TRM, vectors at 0xFFFF0000). `arch` 4 or 5. Keeps the bus and sys.
void hds_arm_reset(HdsArm *cpu, int arch, int id);

// Runs until cpu->cycles >= target (cpu->runTarget, which the system may
// lower meanwhile), or the CPU halts. An IRQ is taken
// between instructions when irqLine is set and CPSR.I is clear (a halted CPU
// wakes up when irqLine is set, even with CPSR.I set). Returns the number of
// instructions executed. A halted CPU idles: when it is (or becomes) halted
// with irqLine clear, cycles is advanced to `target` and the call returns.
// Between instructions r15 = address of the next instruction + 8 (ARM) or
// + 4 (Thumb).
u32 hds_arm_run(HdsArm *cpu, s64 target);
// Interpreter idle skips so far for CPU id 0 (ARM9) / 1 (ARM7): skips and the
// cycles they added (statistics; the recompiler's skips are not counted)
void hds_arm_idle_stats(int cpu, u64 *skips, u64 *cycles);

// Executes exactly one instruction (or takes a pending IRQ). For lockstep tests.
void hds_arm_step(HdsArm *cpu);

// Mode switch with register banking (used by exceptions, MSR, direct boot).
void hds_arm_set_cpsr(HdsArm *cpu, u32 value);

// Jumps to `addr` (bit 0 selects Thumb when `interwork`), refilling as a branch does.
void hds_arm_jump(HdsArm *cpu, u32 addr, int interwork);

// Diagnostics: when set, called by the interpreter after each instruction
// (or IRQ entry) of either CPU (hdstest --itrace9 / --itrace7). Not called
// for code the recompiler runs.
extern void (*hds_arm_trace_hook)(HdsArm *cpu);

// Raises an exception: 0x04 undefined, 0x08 SWI, 0x0C prefetch abort,
// 0x10 data abort, 0x18 IRQ, 0x1C FIQ (offset from the vector base).
// Called between instructions: LR = next instruction + 4 (IRQ, FIQ, prefetch
// abort), + 8 (data abort), or the next instruction itself (undefined, SWI).
// (The interpreter's own SWI / undefined / BKPT entries use the ARM
// conventions for the instruction that raised them.)
void hds_arm_exception(HdsArm *cpu, u32 vector);

// Reads / writes a register as seen from another mode (bank index above),
// for debuggers, save states and the direct boot setup. reg 0-15, or 16 for
// that mode's SPSR (none for HDS_BANK_USR: reads 0, writes ignored).
u32 hds_arm_get_banked(const HdsArm *cpu, int bank, int reg);
void hds_arm_set_banked(HdsArm *cpu, int bank, int reg, u32 value);

// CP15 access (ARM9): what MRC / MCR p15 do. Exposed for tests and direct boot.
u32 hds_cp15_read(HdsArm *cpu, u32 cn, u32 cm, u32 op2);
void hds_cp15_write(HdsArm *cpu, u32 cn, u32 cm, u32 op2, u32 value);
// Rebuilds the protection unit map from the CP15 registers alone (after a
// state load: the reference does the same) and latches codeCached from r15.
void hds_cp15_pu_rebuild(HdsArm *cpu);

#endif
