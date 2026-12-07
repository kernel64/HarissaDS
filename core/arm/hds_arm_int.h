// HarissaDS - ARM interpreter internals shared by hds_arm.cpp (control,
// exceptions, banking), hds_arm_a.cpp (ARM state), hds_arm_t.cpp (Thumb
// state) and hds_cp15.cpp. Not part of the public interface.
//
// Program counter convention: while an instruction executes, r[15] = its
// address + 8 (ARM) or + 4 (Thumb). Between instructions r[15] = the next
// instruction's address + 8 / + 4. An instruction that writes r15 calls
// hds_arm_jump, which sets cpu->branched so the step loop does not advance
// r15 after it.
//
// ---------------------------------------------------------------------------
// Cycle model (the one place where the interpreter adds time)
//
// cpu->cycles counts the CPU's own clock. The bus callbacks charge every
// memory access (instruction fetches and data accesses) according to the
// region, width and the `seq` flag. The interpreter adds:
//
//  1. ARM7: each instruction fetches itself (1 access); a taken branch /
//     write to r15 / exception entry (hds_arm_jump) charges one more
//     sequential fetch (target + 1 instruction) and makes the next fetch
//     non-sequential, so a branch costs its own fetch + 1N + 1S, the
//     ARM7TDMI's "2S+1N". Approximation: the refill fetches are target+size
//     (charged by the jump) then target (by the next instruction) instead of
//     target then target+size; the counts are the same. Prefetched
//     instructions are not kept, so a store over an already-prefetched
//     instruction takes effect at once (the hardware would still run the old one).
//  2. ARM7 (ARMv4T, von Neumann bus): after any data access the next
//     instruction fetch is non-sequential (that is how STR = 2N, LDR =
//     1S+1N+1I arise). Internal cycles (I, and C for coprocessor transfers):
//       data processing with a register-specified shift  +1I
//       MUL m, MLA m+1, MULL m+1, MLAL m+2 (m = 1..4 by the multiplier's
//         significant bytes: all-zero or all-one for signed forms, all-zero
//         for UMULL/UMLAL)
//       LDR/LDRB/LDRH/LDRSB/LDRSH/LDM/POP/SWP          +1I
//       MRC +1I+1C, MCR +1C
//  3. ARM9 (ARM946E-S, Harvard), fetch and data time, the reference's
//     convention (melonDS 1.1 ARM.cpp / ARM.h ARMv5::Execute, JumpTo,
//     AddCycles_C / _CD / _CDI, studied, not copied; GBATEK "DS Memory
//     Timings" describes the same code/data overlap):
//       - an instruction at X pays the fetch of the word at X + 8 (Thumb:
//         X + 4 when that starts a word, else nothing: two opcodes per
//         word), at its end (bus.codeCost; the fetch callbacks only read);
//       - a jump (hds_arm_jump, exceptions too) pays its two refill
//         fetches: target (as after a branch) and target + 4 (Thumb: the
//         target's word, plus target + 2 when the target is not aligned);
//         instructions that only jump (B, BL, BLX, BX, SWI and the Thumb
//         ones) pay nothing else; an LDM / POP loading r15 pays the refill's
//         last fetch instead of X + 8 (as the reference counts it);
//       - data accesses add their time to cpu->dataCycles (so I/O sees the
//         time before the instruction, as in the reference), added at the
//         end overlapped with the fetch: max(code + data - 6, code, data)
//         (GBATEK: data in DTCM / data cache "can take NULL cycles");
//       - the reset vector's refill is charged at reset.
//     Single issue; extra issue cycles (ARM946E-S TRM):
//       register-specified shift +1; MUL/MLA +1 (MULS/MLAS +3);
//       UMULL/SMULL/UMLAL/SMLAL +2 (S forms +4); SMLALxy +1; SWP +1;
//       MRC/MCR +1; a load into r15 +1 (plus the refill)
//     and result latencies (interlocks) charged when the next instruction
//     reads the register: LDR word aligned 1, LDRB/LDRH/LDRSB/LDRSH/unaligned
//     LDR 2, last register of LDM/POP 1, QADD/QSUB/QDADD/QDSUB and the
//     SMULxy/SMLAxy/SMULWy/SMLAWy family 1. The reference has neither the
//     interlocks nor some of these issue cycles: HdsArm.refTiming selects
//     its values (a diagnostic, hds_ds_set_ref_timing).
//     Approximation: "reads the register" is decided from the register
//     fields of the next opcode (Rn, Rm unless immediate, Rs for register
//     shifts and multiplies; Thumb: the 3-bit register fields), not from a
//     full operand decode.
//  4. ARM9 caches: timing only, as the reference models them (no cache
//     contents, hits or line fills): where the protection unit map says the
//     I-cache applies (latched in codeCached at each jump) a fetch costs 3
//     after a jump or at a 32-byte line start, else 1; where the D-cache
//     applies a data access costs 3, a sequential 32-bit one 1 (hds_cp15.cpp
//     builds the map, hds_bus.cpp charges it).
//  Not modelled yet: write buffer, coprocessor busy-wait, aborts.
// ---------------------------------------------------------------------------
#ifndef HDS_ARM_INT_H
#define HDS_ARM_INT_H

#include "hds_arm.h"

#define HDS_ARM_NO_FETCH 0xFFFFFFFFu   // lastFetchAddr value forcing an N fetch

extern const u16 hds_arm_cond_table[16];

static HDS_INLINE int hds_arm_cond(u32 cpsr, u32 cond)
{
    return (hds_arm_cond_table[cond] >> (cpsr >> 28)) & 1;
}

static HDS_INLINE u32 hds_ror(u32 v, u32 n)
{
    n &= 31;
    return n ? (v >> n) | (v << (32 - n)) : v;
}

static HDS_INLINE int hds_popcount16(u32 v)
{
    v = v - ((v >> 1) & 0x5555);
    v = (v & 0x3333) + ((v >> 2) & 0x3333);
    v = (v + (v >> 4)) & 0x0F0F;
    return (int)((v + (v >> 8)) & 0x1F);
}

static HDS_INLINE u32 hds_clz32(u32 v)
{
    u32 n = 0;
    if (!v) return 32;
    if (!(v & 0xFFFF0000u)) { n += 16; v <<= 16; }
    if (!(v & 0xFF000000u)) { n += 8; v <<= 8; }
    if (!(v & 0xF0000000u)) { n += 4; v <<= 4; }
    if (!(v & 0xC0000000u)) { n += 2; v <<= 2; }
    if (!(v & 0x80000000u)) n += 1;
    return n;
}

// ---- Flags ----
static HDS_INLINE void hds_arm_set_nz(HdsArm *cpu, u32 r)
{
    cpu->cpsr = (cpu->cpsr & 0x3FFFFFFFu) | (r & HDS_PSR_N) | (r ? 0 : HDS_PSR_Z);
}

static HDS_INLINE void hds_arm_set_nzc(HdsArm *cpu, u32 r, u32 c)
{
    cpu->cpsr = (cpu->cpsr & 0x1FFFFFFFu) | (r & HDS_PSR_N) | (r ? 0 : HDS_PSR_Z) | (c << 29);
}

// a + b + cin with NZCV; subtraction is a + ~b + cin (cin = 1: SUB, C: SBC).
static HDS_INLINE u32 hds_arm_adc_flags(HdsArm *cpu, u32 a, u32 b, u32 cin)
{
    u64 w = (u64)a + b + cin;
    u32 r = (u32)w;
    u32 v = ((~(a ^ b)) & (a ^ r)) >> 31;
    cpu->cpsr = (cpu->cpsr & 0x0FFFFFFFu) | (r & HDS_PSR_N) | (r ? 0 : HDS_PSR_Z) | ((u32)(w >> 32) << 29) | (v << 28);
    return r;
}

static HDS_INLINE u32 hds_arm_carry(const HdsArm *cpu) { return (cpu->cpsr >> 29) & 1; }

// ---- Modes ----
// Bank index of a mode (invalid modes bank like USR, without an SPSR).
extern const s8 hds_arm_mode_bank[32];
static HDS_INLINE int hds_arm_has_spsr(u32 cpsr)
{
    u32 m = cpsr & 0x1F;
    return m != HDS_MODE_USR && m != HDS_MODE_SYS && hds_arm_mode_bank[m] != 0;
}

// ---- Data accesses (ARM7: the next fetch becomes non-sequential) ----
static HDS_INLINE void hds_arm_data_done(HdsArm *cpu)
{
    if (cpu->arch == 4) cpu->lastFetchAddr = HDS_ARM_NO_FETCH;
}

// ---- Cycle helpers ----
static HDS_INLINE void hds_arm_idle(HdsArm *cpu, int n) { cpu->cycles += n; }

// ARM9 result latency for the next instruction (see the model above).
static HDS_INLINE void hds_arm_interlock(HdsArm *cpu, u32 reg, int n)
{
    if (cpu->arch == 5 && !cpu->refTiming) { cpu->interlockReg = (int)reg; cpu->interlockCycles = n; }
}

// ARM7TDMI multiplier early termination: m = 1..4.
static HDS_INLINE int hds_arm7_mul_m(u32 rs, int signedForm)
{
    if (signedForm && (rs & 0x80000000u)) rs = ~rs;
    if (!(rs & 0xFFFFFF00u)) return 1;
    if (!(rs & 0xFFFF0000u)) return 2;
    if (!(rs & 0xFF000000u)) return 3;
    return 4;
}

// ---- Shared operations ----
// Undefined instruction / SWI / BKPT taken by the executing instruction.
void hds_arm_trap_undefined(HdsArm *cpu);
void hds_arm_trap_swi(HdsArm *cpu);
void hds_arm_trap_bkpt(HdsArm *cpu);
void hds_arm_enter_exception(HdsArm *cpu, u32 vector, u32 lr);

// r15 loaded from memory (LDR, LDM, POP): ARMv5 interworking on bit 0,
// unless CP15 control bit 15 (pre-ARMv5 mode) is set.
void hds_arm_load_pc(HdsArm *cpu, u32 value);

// Block transfer shared by ARM LDM/STM and Thumb PUSH/POP/LDMIA/STMIA.
// `pcStoreOffset`: added to r15 when r15 is stored (ARM: +4 = PC+12).
void hds_arm_block(HdsArm *cpu, u32 rn, u32 list, int pre, int up, int sbit, int wb, int load, u32 pcStoreOffset);

void hds_arm_exec_arm(HdsArm *cpu, u32 op);
void hds_arm_exec_thumb(HdsArm *cpu, u32 op);
// ARM9: one instruction (r15 = its address + 8 / + 4, condition checked here
// for ARM) with its fetch and data time (the interlock left to the caller).
void hds_arm9_exec_arm(HdsArm *cpu, u32 op);
void hds_arm9_exec_thumb(HdsArm *cpu, u32 op);
// ARM9, right after a jump: the time of the refill's last fetch (target + 4;
// Thumb: the target's word when aligned, else target + 2).
u32 hds_arm9_jump_code(HdsArm *cpu);
// ARM9, after an LDM / POP loaded r15 (the jump done): that fetch time and
// cpu->dataCycles, overlapped (as arm9_finish).
void hds_arm9_ldm_pc_done(HdsArm *cpu);

// One turn of hds_arm_run's loop, with its idle-branch skip (the caller has
// checked cycles < target). Returns the instructions it counts. Used by the
// recompiler where it does not translate.
u32 hds_arm_interp_one(HdsArm *cpu, s64 target);

// ARM9 interlocks: does `op` read register `reg`? (approximate, see the cycle model)
static HDS_INLINE int hds_arm_reads_reg(u32 op, u32 reg)
{
    u32 cls = (op >> 25) & 7;
    if (cls == 5 || cls == 7) return 0;          // branches, SWI / coprocessor
    if (((op >> 16) & 15) == reg) return 1;      // Rn (Rd of multiplies: close enough)
    if (cls == 1 || cls == 2 || cls == 4) return 0;   // immediate operand / offset, LDM/STM
    if ((op & 15) == reg) return 1;              // Rm
    if ((op & 0x10) && ((op >> 8) & 15) == reg) return 1;   // Rs
    return 0;
}

static HDS_INLINE int hds_thumb_reads_reg(u32 op, u32 reg)
{
    u32 top = op >> 11;
    if (top >= 0x1A) return 0;                   // branches, SWI, LDMIA/STMIA handled below
    if (top == 0x08 && (op & 0x0400))            // hi register operations
        return ((op >> 3) & 15) == reg || ((op & 7) | ((op >> 4) & 8)) == reg;
    if (reg == 13) return top == 0x12 || top == 0x13 || top == 0x15 || top == 0x16 || top == 0x17;
    if (reg >= 8) return 0;
    return (op & 7) == reg || ((op >> 3) & 7) == reg || ((op >> 6) & 7) == reg;
}

void hds_cp15_reset(HdsArm *cpu);

#endif
