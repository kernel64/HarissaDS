// HarissaDS - ARM interpreter: reset, run/step loop, IRQ, exceptions,
// register banking, CPSR writes, jumps, block transfers.
//
// Written from the ARM Architecture Reference Manual (ARMv5TE), the ARM7TDMI
// and ARM946E-S TRMs and GBATEK. See hds_arm_int.h for the cycle model.
#include <string.h>

#include "hds_arm_int.h"

// Bit n set: condition passes when CPSR[31:28] == n (N=8, Z=4, C=2, V=1).
const u16 hds_arm_cond_table[16] = {
    0xF0F0, 0x0F0F, 0xCCCC, 0x3333, 0xFF00, 0x00FF, 0xAAAA, 0x5555,
    0x0C0C, 0xF3F3, 0xAA55, 0x55AA, 0x0A05, 0xF5FA, 0xFFFF, 0x0000,
};

const s8 hds_arm_mode_bank[32] = {
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    HDS_BANK_USR, HDS_BANK_FIQ, HDS_BANK_IRQ, HDS_BANK_SVC, 0, 0, 0, HDS_BANK_ABT,
    0, 0, 0, HDS_BANK_UND, 0, 0, 0, HDS_BANK_USR,
};

// ---------------------------------------------------------------------------
// Reset, banking, CPSR

void hds_arm_reset(HdsArm *cpu, int arch, int id)
{
    HdsArmBus bus = cpu->bus;
    void *sys = cpu->sys;
    u32 (*jitRun)(HdsArm *, s64) = cpu->jitRun;
    void *jit = cpu->jit;
    u8 *puMap = cpu->puMap;
    int refTiming = cpu->refTiming;
    int (*hleTrap)(HdsArm *, u32) = cpu->hleTrap;
    memset(cpu, 0, sizeof(*cpu));
    cpu->hleTrap = hleTrap;
    cpu->refTiming = refTiming;
    cpu->puMap = puMap;
    cpu->bus = bus;
    cpu->sys = sys;
    cpu->jitRun = jitRun;
    cpu->jit = jit;
    cpu->arch = arch;
    cpu->id = id;
    cpu->cpsr = HDS_MODE_SVC | HDS_PSR_I | HDS_PSR_F;
    cpu->lastFetchAddr = HDS_ARM_NO_FETCH;
    if (arch == 5)
        hds_cp15_reset(cpu);
    cpu->r[15] = (arch == 5 ? cpu->cp15.vectorBase : 0) + 8;
}

void hds_arm_set_cpsr(HdsArm *cpu, u32 value)
{
    u32 oldMode = cpu->cpsr & 0x1F, newMode = value & 0x1F;
    if (oldMode != newMode)
    {
        int ob = hds_arm_mode_bank[oldMode], nb = hds_arm_mode_bank[newMode];
        if (ob != nb)
        {
            int i;
            // save the outgoing mode's registers
            if (ob == HDS_BANK_FIQ)
            {
                for (i = 0; i < 7; i++) cpu->bankFiq[i] = cpu->r[8 + i];
                if (nb != HDS_BANK_FIQ)
                    for (i = 0; i < 5; i++) cpu->r[8 + i] = cpu->bankUsr8[i];
            }
            else if (nb == HDS_BANK_FIQ)
            {
                for (i = 0; i < 5; i++) cpu->bankUsr8[i] = cpu->r[8 + i];
            }
            cpu->bankR13[ob] = cpu->r[13];
            cpu->bankR14[ob] = cpu->r[14];
            cpu->bankSpsr[ob] = cpu->spsr;
            // load the incoming mode's registers
            if (nb == HDS_BANK_FIQ)
            {
                for (i = 0; i < 7; i++) cpu->r[8 + i] = cpu->bankFiq[i];
            }
            else
            {
                cpu->r[13] = cpu->bankR13[nb];
                cpu->r[14] = cpu->bankR14[nb];
            }
            cpu->spsr = nb == HDS_BANK_USR ? 0 : cpu->bankSpsr[nb];
        }
    }
    cpu->cpsr = value;
}

u32 hds_arm_get_banked(const HdsArm *cpu, int bank, int reg)
{
    int cur = hds_arm_mode_bank[cpu->cpsr & 0x1F];
    if (reg == 16)
        return bank == HDS_BANK_USR ? 0 : (bank == cur ? cpu->spsr : cpu->bankSpsr[bank]);
    if (reg < 8 || reg == 15)
        return cpu->r[reg];
    if (reg <= 12)
    {
        if ((bank == HDS_BANK_FIQ) == (cur == HDS_BANK_FIQ)) return cpu->r[reg];
        return bank == HDS_BANK_FIQ ? cpu->bankFiq[reg - 8] : cpu->bankUsr8[reg - 8];
    }
    if (bank == cur) return cpu->r[reg];
    if (bank == HDS_BANK_FIQ) return cpu->bankFiq[reg - 8];
    return reg == 13 ? cpu->bankR13[bank] : cpu->bankR14[bank];
}

void hds_arm_set_banked(HdsArm *cpu, int bank, int reg, u32 value)
{
    int cur = hds_arm_mode_bank[cpu->cpsr & 0x1F];
    if (reg == 16)
    {
        if (bank == HDS_BANK_USR) return;
        if (bank == cur) cpu->spsr = value;
        else cpu->bankSpsr[bank] = value;
        return;
    }
    if (reg < 8 || reg == 15) { cpu->r[reg] = value; return; }
    if (reg <= 12)
    {
        if ((bank == HDS_BANK_FIQ) == (cur == HDS_BANK_FIQ)) cpu->r[reg] = value;
        else if (bank == HDS_BANK_FIQ) cpu->bankFiq[reg - 8] = value;
        else cpu->bankUsr8[reg - 8] = value;
        return;
    }
    if (bank == cur) cpu->r[reg] = value;
    else if (bank == HDS_BANK_FIQ) cpu->bankFiq[reg - 8] = value;
    else if (reg == 13) cpu->bankR13[bank] = value;
    else cpu->bankR14[bank] = value;
}

// ---------------------------------------------------------------------------
// Jumps and exceptions

void hds_arm_jump(HdsArm *cpu, u32 addr, int interwork)
{
    // ARM9: the fetch timing of the target's region holds until the next
    // jump (the reference latches it here only)
    cpu->codeCached = cpu->puMap && (cpu->puMap[addr >> 12] & HDS_PU_ICACHE);
    if (interwork)
    {
        if (addr & 1) cpu->cpsr |= HDS_PSR_T;
        else cpu->cpsr &= ~HDS_PSR_T;
    }
    if (cpu->arch == 5)
    {
        // ARM9: the two fetches of the refill (see the cycle model); in
        // Thumb state one word holds two opcodes, so an aligned target takes
        // one fetch and an unaligned one the words at target - 2 and + 2
        if (cpu->cpsr & HDS_PSR_T)
        {
            addr &= ~1u;
            cpu->r[15] = addr + 4;
            cpu->cycles += cpu->bus.codeCost(cpu, addr & ~3u, 1);
            if (addr & 2) cpu->cycles += cpu->bus.codeCost(cpu, addr + 2, 0);
        }
        else
        {
            addr &= ~3u;
            cpu->r[15] = addr + 8;
            cpu->cycles += cpu->bus.codeCost(cpu, addr, 1);
            cpu->cycles += cpu->bus.codeCost(cpu, addr + 4, 0);
        }
    }
    else if (cpu->refTiming)
    {
        // ARM7 reference timing: the refill (N + S of the target's region)
        // is added by step7ref after the instruction's own time
        addr &= (cpu->cpsr & HDS_PSR_T) ? ~1u : ~3u;
        cpu->r[15] = addr + ((cpu->cpsr & HDS_PSR_T) ? 4 : 8);
        cpu->refCodeAddr = addr;
        cpu->refJump += (s32)(cpu->bus.codeCost(cpu, addr, 1) + cpu->bus.codeCost(cpu, addr, 0));
    }
    else if (cpu->cpsr & HDS_PSR_T)
    {
        addr &= ~1u;
        cpu->r[15] = addr + 4;
        cpu->bus.fetch16(cpu, addr + 2, 1);   // refill (see the cycle model)
    }
    else
    {
        addr &= ~3u;
        cpu->r[15] = addr + 8;
        cpu->bus.fetch32(cpu, addr + 4, 1);
    }
    cpu->lastFetchAddr = HDS_ARM_NO_FETCH;
    cpu->branched = 1;
}

void hds_arm_load_pc(HdsArm *cpu, u32 value)
{
    if (cpu->arch == 5 && !(cpu->cp15.control & (1u << 15)))
        hds_arm_jump(cpu, value, 1);
    else
        hds_arm_jump(cpu, value, 0);
}

void hds_arm_enter_exception(HdsArm *cpu, u32 vector, u32 lr)
{
    static const u8 modes[8] = { HDS_MODE_SVC, HDS_MODE_UND, HDS_MODE_SVC, HDS_MODE_ABT,
                                 HDS_MODE_ABT, HDS_MODE_SVC, HDS_MODE_IRQ, HDS_MODE_FIQ };
    u32 old = cpu->cpsr;
    u32 n = (old & ~(0x3Fu)) | modes[(vector >> 2) & 7] | HDS_PSR_I;
    if (vector == 0x00 || vector == 0x1C) n |= HDS_PSR_F;
    hds_arm_set_cpsr(cpu, n);
    cpu->spsr = old;
    cpu->r[14] = lr;
    hds_arm_jump(cpu, (cpu->arch == 5 ? cpu->cp15.vectorBase : 0) + (vector & 0x1C), 0);
}

void hds_arm_exception(HdsArm *cpu, u32 vector)
{
    u32 next = cpu->r[15] - ((cpu->cpsr & HDS_PSR_T) ? 4 : 8);
    u32 lr;
    switch (vector)
    {
    case 0x04: case 0x08: lr = next; break;
    case 0x10: lr = next + 8; break;
    default: lr = next + 4; break;
    }
    hds_arm_enter_exception(cpu, vector, lr);
}

// Raised by the executing instruction (r15 = its address + 8 / + 4).
void hds_arm_trap_undefined(HdsArm *cpu)
{
    hds_arm_enter_exception(cpu, 0x04, cpu->r[15] - ((cpu->cpsr & HDS_PSR_T) ? 2 : 4));
}

void hds_arm_trap_swi(HdsArm *cpu)
{
    hds_arm_enter_exception(cpu, 0x08, cpu->r[15] - ((cpu->cpsr & HDS_PSR_T) ? 2 : 4));
}

void hds_arm_trap_bkpt(HdsArm *cpu)
{
    // prefetch abort, LR = BKPT address + 4 in both states
    hds_arm_enter_exception(cpu, 0x0C, cpu->r[15] - ((cpu->cpsr & HDS_PSR_T) ? 0 : 4));
}

// ---------------------------------------------------------------------------
// Block transfers (LDM / STM / PUSH / POP)
//
// Base register in the list with writeback (ARM ARM: partly UNPREDICTABLE;
// hardware behaviour per arm7wrestler, rockwrestler and GBATEK):
//  - LDM, ARMv4: the loaded value wins (no writeback).
//  - LDM, ARMv5: writeback wins if the base is the only register or not the
//    last one in the list; the loaded value wins if it is the last.
//  - STM, ARMv4: stores the original base if it is the first register in
//    the list, else the written-back value.
//  - STM, ARMv5: always stores the original base.
// Empty list: ARMv4 transfers r15 and moves the base by 0x40; ARMv5 moves
// the base by 0x40 and transfers nothing (rockwrestler LDM test B).

void hds_arm_block(HdsArm *cpu, u32 rn, u32 list, int pre, int up, int sbit, int wb, int load, u32 pcStoreOffset)
{
    u32 base = cpu->r[rn];
    u32 bytes, start, newBase, addr;
    int seq = 0, i, userBank, last = -1;
    if (list == 0)
    {
        bytes = 0x40;
        if (cpu->arch == 4) list = 0x8000;
    }
    else
        bytes = (u32)hds_popcount16(list) * 4;
    if (up) { start = pre ? base + 4 : base; newBase = base + bytes; }
    else { start = pre ? base - bytes : base - bytes + 4; newBase = base - bytes; }
    // S bit: user bank transfer, except LDM with r15 (then CPSR = SPSR)
    userBank = sbit && !(load && (list & 0x8000));
    if (userBank && (hds_arm_mode_bank[cpu->cpsr & 0x1F] == HDS_BANK_USR))
        userBank = 0;
    addr = start;
    if (load)
    {
        u32 pcValue = 0;
        for (i = 0; i < 16; i++)
        {
            u32 v;
            if (!(list & (1u << i))) continue;
            v = cpu->bus.read32(cpu, addr, seq);
            seq = 1;
            addr += 4;
            last = i;
            if (i == 15) pcValue = v;
            else if (userBank) hds_arm_set_banked(cpu, HDS_BANK_USR, i, v);
            else cpu->r[i] = v;
        }
        hds_arm_data_done(cpu);
        if (wb && rn != 15)
        {
            int doWb = 1;
            if (list & (1u << rn))
            {
                if (cpu->arch == 4) doWb = 0;
                else doWb = (list == (1u << rn)) || (list & ~((2u << rn) - 1));
            }
            if (doWb) cpu->r[rn] = newBase;
        }
        if (cpu->arch == 4) hds_arm_idle(cpu, 1);
        if (last >= 0 && last != 15) hds_arm_interlock(cpu, (u32)last, 1);
        if (list & 0x8000)
        {
            if (cpu->arch == 5 && !cpu->refTiming) hds_arm_idle(cpu, 1);
            if (sbit)
            {
                if (hds_arm_has_spsr(cpu->cpsr)) hds_arm_set_cpsr(cpu, cpu->spsr);
                hds_arm_jump(cpu, pcValue, 0);
            }
            else
                hds_arm_load_pc(cpu, pcValue);
        }
    }
    else
    {
        int first = 1;
        for (i = 0; i < 16; i++)
        {
            u32 v;
            if (!(list & (1u << i))) continue;
            if (i == 15) v = cpu->r[15] + pcStoreOffset;
            else if (userBank) v = hds_arm_get_banked(cpu, HDS_BANK_USR, i);
            else if ((u32)i == rn && wb && !(cpu->arch == 4 && first)) v = cpu->arch == 4 ? newBase : base;
            else v = cpu->r[i];
            cpu->bus.write32(cpu, addr, v, seq);
            seq = 1;
            first = 0;
            addr += 4;
        }
        hds_arm_data_done(cpu);
        if (wb && rn != 15) cpu->r[rn] = newBase;
    }
}

// ---------------------------------------------------------------------------
// Run loop

// ARM9 instructions that only jump (B, BL, BLX, BX, SWI; Thumb B, Bcond,
// the second half of BL / BLX, BX, BLX, SWI): when they jump, their time is
// the refill's alone (no fetch time of their own).
static HDS_INLINE int arm9_only_jumps(u32 op)
{
    return (op & 0x0E000000u) == 0x0A000000u || (op & 0x0FFFFFD0u) == 0x012FFF10u || (op & 0x0F000000u) == 0x0F000000u;
}

static HDS_INLINE int thumb9_only_jumps(u32 op)
{
    return (op & 0xF000) == 0xD000 || (op & 0xE000) == 0xE000 || (op & 0xFF00) == 0x4700;
}

u32 hds_arm9_jump_code(HdsArm *cpu)
{
    u32 t;
    if (!(cpu->cpsr & HDS_PSR_T)) return cpu->bus.codeCost(cpu, cpu->r[15] - 4, 0);
    t = cpu->r[15] - 4;
    return (t & 2) ? cpu->bus.codeCost(cpu, t + 2, 0) : cpu->bus.codeCost(cpu, t, 1);
}

// Fetch time `code` and data time overlapped: max(code + data - 6, code, data).
static HDS_INLINE void arm9_add_cd(HdsArm *cpu, s32 c)
{
    s32 d = cpu->dataCycles, m = c < d ? c : d;
    cpu->dataCycles = 0;
    cpu->cycles += c + d - (m < 6 ? m : 6);
}

void hds_arm9_ldm_pc_done(HdsArm *cpu)
{
    arm9_add_cd(cpu, (s32)hds_arm9_jump_code(cpu));
}

// The end of an ARM9 instruction: its fetch time `code` (the word at its
// address + 8 in ARM state, + 4 in Thumb state when that starts a word, else
// 0) and its data time, overlapped (see the cycle model). An LDM / POP that
// loaded r15 counts the refill's last fetch instead (the reference does: its
// code time is read after the jump).
static HDS_INLINE void arm9_finish(HdsArm *cpu, u32 op, u32 code, int thumb)
{
    if (cpu->branched)
    {
        if (thumb ? thumb9_only_jumps(op) : arm9_only_jumps(op))
        {
            cpu->cycles += cpu->dataCycles;
            cpu->dataCycles = 0;
            return;
        }
        if (thumb ? (op & 0xFF00) == 0xBD00 : (op & 0x0E108000u) == 0x08108000u)
        {
            hds_arm9_ldm_pc_done(cpu);
            return;
        }
    }
    arm9_add_cd(cpu, (s32)code);
}

void hds_arm9_exec_arm(HdsArm *cpu, u32 op)
{
    u32 cond = op >> 28, code = cpu->bus.codeCost(cpu, cpu->r[15], 0);
    cpu->dataCycles = 0;
    if (cond == 14 || cond == 15 || hds_arm_cond(cpu->cpsr, cond)) hds_arm_exec_arm(cpu, op);
    arm9_finish(cpu, op, code, 0);
}

void hds_arm9_exec_thumb(HdsArm *cpu, u32 op)
{
    u32 code = (cpu->r[15] & 2) ? 0 : cpu->bus.codeCost(cpu, cpu->r[15], 0);
    cpu->dataCycles = 0;
    hds_arm_exec_thumb(cpu, op);
    arm9_finish(cpu, op, code, 1);
}

// ARM9 step: the opcode read without time, the interlock, then the
// instruction and its fetch / data time (arm9_finish).
static HDS_INLINE u32 step9(HdsArm *cpu)
{
    u32 op;
    cpu->branched = 0;
    if (cpu->cpsr & HDS_PSR_T)
    {
        u32 pc = cpu->r[15] - 4;
        op = cpu->bus.fetch16(cpu, pc, 1);
        cpu->lastFetchAddr = pc;
        if (cpu->interlockCycles)
        {
            if (hds_thumb_reads_reg(op, (u32)cpu->interlockReg)) cpu->cycles += cpu->interlockCycles;
            cpu->interlockCycles = 0;
        }
        hds_arm9_exec_thumb(cpu, op);
        if (!cpu->branched) cpu->r[15] += 2;
    }
    else
    {
        u32 pc = cpu->r[15] - 8;
        op = cpu->bus.fetch32(cpu, pc, 1);
        cpu->lastFetchAddr = pc;
        if (cpu->interlockCycles)
        {
            if (hds_arm_reads_reg(op, (u32)cpu->interlockReg)) cpu->cycles += cpu->interlockCycles;
            cpu->interlockCycles = 0;
        }
        hds_arm9_exec_arm(cpu, op);
        if (!cpu->branched) cpu->r[15] += 4;
    }
    cpu->instructions++;
    return op;
}

// ---- ARM7 reference timing (a diagnostic: hds_ds_set_ref_timing) ----
// The reference's ARMv4 model (melonDS 1.1 ARM.cpp ARMv4::AddCycles_*, studied,
// not copied): every instruction pays a code fetch of the region latched at
// the last jump, sequential for plain instructions (C), nonsequential plus
// its internal cycles when it has some (CI); loads (CDI) and stores (CD) pay
// the nonsequential fetch and their data time, overlapped by up to 3 cycles
// when exactly one of code and data is in main RAM, loads one more cycle
// when neither is; a jump adds N + S of its target; pure branches only that.
enum { R7_C, R7_LOAD, R7_STORE, R7_BRANCH };

static int ref7_class_arm(u32 op)
{
    if ((op & 0x0E000000u) == 0x0A000000u || (op & 0x0FFFFFF0u) == 0x012FFF10u || (op & 0x0F000000u) == 0x0F000000u)
        return R7_BRANCH;
    if ((op & 0x0C000000u) == 0x04000000u) return (op & (1u << 20)) ? R7_LOAD : R7_STORE;
    if ((op & 0x0E000000u) == 0x08000000u) return (op & (1u << 20)) ? R7_LOAD : R7_STORE;
    if ((op & 0x0FB00FF0u) == 0x01000090u) return R7_LOAD;   // SWP
    if ((op & 0x0E000090u) == 0x00000090u && (op & 0x60)) return (op & (1u << 20)) ? R7_LOAD : R7_STORE;
    return R7_C;
}

static int ref7_class_thumb(u32 op)
{
    if ((op & 0xF000) == 0xD000 || (op & 0xF800) == 0xE000 || (op & 0xF800) == 0xF800 || (op & 0xFF00) == 0x4700)
        return R7_BRANCH;
    if ((op & 0xF800) == 0x4800) return R7_LOAD;
    if ((op & 0xF000) == 0x5000) return ((op >> 9) & 7) >= 3 ? R7_LOAD : R7_STORE;
    if ((op & 0xE000) == 0x6000 || (op & 0xF000) == 0x8000 || (op & 0xF000) == 0x9000 || (op & 0xF000) == 0xC000)
        return (op & 0x0800) ? R7_LOAD : R7_STORE;
    if ((op & 0xF600) == 0xB400) return (op & 0x0800) ? R7_LOAD : R7_STORE;   // PUSH / POP
    return R7_C;
}

static HDS_INLINE s32 max3(s32 a, s32 b, s32 c)
{
    s32 m = a > b ? a : b;
    return m > c ? m : c;
}

static u32 step7ref(HdsArm *cpu)
{
    u32 op, pc;
    int thumb = (cpu->cpsr & HDS_PSR_T) != 0, cls, executed = 1;
    s64 t;
    s32 n, s, d, in;
    u32 code0 = cpu->refCodeAddr;
    cpu->branched = 0;
    t = cpu->cycles;
    pc = cpu->r[15] - (thumb ? 4 : 8);
    op = thumb ? cpu->bus.fetch16(cpu, pc, 1) : cpu->bus.fetch32(cpu, pc, 1);
    cpu->cycles = t;   // (the fetch's own time is replaced by the model)
    cpu->lastFetchAddr = pc;
    // the code times of the latched region, at its width
    n = (s32)cpu->bus.codeCost(cpu, cpu->refCodeAddr, 1);
    s = (s32)cpu->bus.codeCost(cpu, cpu->refCodeAddr, 0);
    cpu->dataCycles = 0;
    if (thumb)
    {
        hds_arm_exec_thumb(cpu, op);
        cls = ref7_class_thumb(op);
    }
    else
    {
        u32 cond = op >> 28;
        if (cond == 14 || hds_arm_cond(cpu->cpsr, cond)) hds_arm_exec_arm(cpu, op);
        else executed = 0;
        cls = ref7_class_arm(op);
    }
    if (thumb && (op & 0xF000) == 0xD000 && !cpu->branched && (op & 0x0F00) != 0x0F00) executed = 0;
    in = (s32)(cpu->cycles - t);   // the interpreter's internal cycles
    d = cpu->dataCycles;
    cpu->cycles = t;
    if (!executed) cpu->cycles += s;
    else if (cls == R7_BRANCH && cpu->branched) {}
    else if (cls == R7_LOAD || cls == R7_STORE)
    {
        int codeMain = (code0 >> 24) == 0x02;
        if (cpu->branched && (thumb ? (op & 0xFF00) == 0xBD00 : (op & 0x0E108000u) == 0x08108000u))
        {
            // an LDM / POP to r15: the reference counts it after the jump
            codeMain = (cpu->refCodeAddr >> 24) == 0x02;
            n = (s32)cpu->bus.codeCost(cpu, cpu->refCodeAddr, 1);
        }
        if (cls == R7_LOAD)
        {
            if (cpu->refDataMain) cpu->cycles += codeMain ? n + d : max3(n + 1 + d - 3, n + 1, d);
            else if (codeMain) cpu->cycles += max3(n + d + 1 - 3, n, d + 1);
            else cpu->cycles += n + d + 1;
        }
        else
        {
            if (cpu->refDataMain != codeMain) cpu->cycles += max3(n + d - 3, n, d);
            else cpu->cycles += n + d;
        }
    }
    else if (in > 0) cpu->cycles += n + in;
    else cpu->cycles += s;
    cpu->dataCycles = 0;
    cpu->cycles += cpu->refJump;
    cpu->refJump = 0;
    if (!cpu->branched) cpu->r[15] += thumb ? 2 : 4;
    cpu->instructions++;
    return op;
}

// Executes one instruction and returns its opcode (16-bit in Thumb state), or
// takes a pending IRQ and returns 0.
static HDS_INLINE u32 step_one(HdsArm *cpu)
{
    u32 executed;
    if (cpu->irqLine && !(cpu->cpsr & HDS_PSR_I))
    {
        hds_arm_exception(cpu, 0x18);
        if (cpu->refTiming && cpu->arch == 4)
        {
            cpu->cycles += cpu->refJump;
            cpu->refJump = 0;
        }
        return 0;
    }
    if (cpu->arch == 5) return step9(cpu);
    if (cpu->refTiming) return step7ref(cpu);
    cpu->branched = 0;
    if (cpu->cpsr & HDS_PSR_T)
    {
        u32 pc = cpu->r[15] - 4;
        u32 op = cpu->bus.fetch16(cpu, pc, pc == cpu->lastFetchAddr + 2);
        cpu->lastFetchAddr = pc;
        if (cpu->interlockCycles)
        {
            if (hds_thumb_reads_reg(op, (u32)cpu->interlockReg)) cpu->cycles += cpu->interlockCycles;
            cpu->interlockCycles = 0;
        }
        hds_arm_exec_thumb(cpu, op);
        if (!cpu->branched) cpu->r[15] += 2;
        executed = op;
    }
    else
    {
        u32 pc = cpu->r[15] - 8;
        u32 op = cpu->bus.fetch32(cpu, pc, pc == cpu->lastFetchAddr + 4);
        u32 cond = op >> 28;
        cpu->lastFetchAddr = pc;
        if (cpu->interlockCycles)
        {
            if (hds_arm_reads_reg(op, (u32)cpu->interlockReg)) cpu->cycles += cpu->interlockCycles;
            cpu->interlockCycles = 0;
        }
        if (cond == 14 || cond == 15 || hds_arm_cond(cpu->cpsr, cond))
            hds_arm_exec_arm(cpu, op);
        if (!cpu->branched) cpu->r[15] += 4;
        executed = op;
    }
    cpu->instructions++;
    return executed;
}

void (*hds_arm_trace_hook)(HdsArm *cpu) = 0;

// A plain branch to itself ("b ."): ARM B (not BL) or Thumb B / Bcond.
static HDS_INLINE int is_branch(const HdsArm *cpu, u32 op)
{
    if (cpu->cpsr & HDS_PSR_T) return (op & 0xF800) == 0xE000 || (op & 0xF000) == 0xD000;
    return (op & 0x0F000000) == 0x0A000000;
}

// Interpreter idle skips (statistics, hds_arm_idle_stats): [cpu id] skips, cycles skipped
static u64 s_idleSkips[2], s_idleCycles[2];

void hds_arm_idle_stats(int cpu, u64 *skips, u64 *cycles)
{
    *skips = s_idleSkips[cpu & 1];
    *cycles = s_idleCycles[cpu & 1];
}

// One turn of the run loop (the caller has checked cycles < target).
// Returns the instructions it counts (IRQ entries and skipped idle turns included).
static HDS_INLINE u32 run_one(HdsArm *cpu, s64 target)
{
    u32 pc0, op, n = 1;
    s64 c0;
    if (cpu->halted)
    {
        if (!cpu->irqLine)
        {
            cpu->cycles = target;
            return 0;
        }
        cpu->halted = 0;
    }
    pc0 = cpu->r[15];
    c0 = cpu->cycles;
    op = step_one(cpu);
    if (hds_arm_trace_hook) hds_arm_trace_hook(cpu);
    // Idle loop: a branch to itself repeats with no effect but time. Nothing
    // outside this CPU can change during this run, so the remaining
    // iterations up to `target` are added at once: same cycles, same
    // instruction count, same final state as running them.
    if (cpu->branched && cpu->r[15] == pc0 && op && cpu->cycles < target && cpu->cycles > c0 &&
        !(cpu->irqLine && !(cpu->cpsr & HDS_PSR_I)) && is_branch(cpu, op))
    {
        s64 cost = cpu->cycles - c0, k = (target - cpu->cycles + cost - 1) / cost;
        cpu->cycles += k * cost;
        cpu->instructions += (u64)k;
        n += (u32)k;
        s_idleSkips[cpu->id & 1]++;
        s_idleCycles[cpu->id & 1] += (u64)(k * cost);
    }
    return n;
}

u32 hds_arm_run(HdsArm *cpu, s64 target)
{
    u32 n = 0;
    cpu->runTarget = target;
    if (cpu->jitRun) return cpu->jitRun(cpu, target);
    while (cpu->cycles < cpu->runTarget)
        n += run_one(cpu, cpu->runTarget);
    return n;
}

u32 hds_arm_interp_one(HdsArm *cpu, s64 target)
{
    return run_one(cpu, target);
}

void hds_arm_step(HdsArm *cpu)
{
    if (cpu->halted)
    {
        if (!cpu->irqLine) return;
        cpu->halted = 0;
    }
    step_one(cpu);
}
