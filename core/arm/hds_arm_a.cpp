// HarissaDS - ARM interpreter: ARM-state instructions (ARMv4T and ARMv5TE).
//
// Decoding follows the ARM Architecture Reference Manual (ARMv5TE), section
// A3 "ARM instruction set encoding", and GBATEK "ARM Opcodes". The condition
// has been checked by the caller (hds_arm.cpp), except cond = 1111, which is
// "never" on ARMv4 and the unconditional space on ARMv5.
//
// ARMv5-only opcodes on the ARM7 (arm7wrestler, written against hardware):
// CLZ, QADD/QSUB/QDADD/QDSUB, BLX, BKPT and MRC/MCR p15 raise the undefined
// instruction exception; LDRD/STRD and SMLAxy/SMULxy/SMLAWy/SMULWy/SMLALxy do
// not trap and change no register (LDRD/STRD still write the base back).
#include "hds_arm_int.h"

static u32 cp15_mrc_value(HdsArm *cpu, u32 op1, u32 cn, u32 cm, u32 op2);

// ---------------------------------------------------------------------------
// Shifter operands

// Register shifted by an immediate (data processing). *c: carry in / out.
static HDS_INLINE u32 shift_imm(const HdsArm *cpu, u32 op, u32 *c)
{
    u32 rm = cpu->r[op & 15];
    u32 amt = (op >> 7) & 31;
    switch ((op >> 5) & 3)
    {
    case 0:   // LSL
        if (amt) { *c = (rm >> (32 - amt)) & 1; rm <<= amt; }
        return rm;
    case 1:   // LSR (#0 means #32)
        if (amt) { *c = (rm >> (amt - 1)) & 1; return rm >> amt; }
        *c = rm >> 31;
        return 0;
    case 2:   // ASR (#0 means #32)
        if (amt) { *c = (rm >> (amt - 1)) & 1; return (u32)((s32)rm >> amt); }
        *c = rm >> 31;
        return (u32)((s32)rm >> 31);
    default:  // ROR (#0 means RRX)
        if (amt) { *c = (rm >> (amt - 1)) & 1; return hds_ror(rm, amt); }
        {
            u32 cin = *c;
            *c = rm & 1;
            return (rm >> 1) | (cin << 31);
        }
    }
}

// Register shifted by a register (bottom byte of Rs). r15 reads PC + 12.
static HDS_INLINE u32 shift_reg(const HdsArm *cpu, u32 op, u32 *c)
{
    u32 rmi = op & 15;
    u32 rm = rmi == 15 ? cpu->r[15] + 4 : cpu->r[rmi];
    u32 amt = cpu->r[(op >> 8) & 15] & 0xFF;
    if (amt == 0) return rm;
    switch ((op >> 5) & 3)
    {
    case 0:
        if (amt < 32) { *c = (rm >> (32 - amt)) & 1; return rm << amt; }
        *c = amt == 32 ? (rm & 1) : 0;
        return 0;
    case 1:
        if (amt < 32) { *c = (rm >> (amt - 1)) & 1; return rm >> amt; }
        *c = amt == 32 ? (rm >> 31) : 0;
        return 0;
    case 2:
        if (amt < 32) { *c = (rm >> (amt - 1)) & 1; return (u32)((s32)rm >> amt); }
        *c = rm >> 31;
        return (u32)((s32)rm >> 31);
    default:
        amt &= 31;
        if (amt == 0) { *c = rm >> 31; return rm; }
        *c = (rm >> (amt - 1)) & 1;
        return hds_ror(rm, amt);
    }
}

// Scaled register offset of LDR/STR (no carry out).
static HDS_INLINE u32 shift_offset(const HdsArm *cpu, u32 op)
{
    u32 c = hds_arm_carry(cpu);
    return shift_imm(cpu, op, &c);
}

// ---------------------------------------------------------------------------
// Data processing

static void write_alu_pc(HdsArm *cpu, u32 value, int s)
{
    if (s && hds_arm_has_spsr(cpu->cpsr))
        hds_arm_set_cpsr(cpu, cpu->spsr);   // return from exception (may enter Thumb)
    hds_arm_jump(cpu, value, 0);
}

static void data_processing(HdsArm *cpu, u32 op)
{
    u32 c = hds_arm_carry(cpu);
    u32 rn = (op >> 16) & 15, rd = (op >> 12) & 15;
    u32 a, b, r;
    int s = (op >> 20) & 1;
    if (op & (1u << 25))
    {
        u32 rot = (op >> 7) & 30;
        b = hds_ror(op & 0xFF, rot);
        if (rot) c = b >> 31;
        a = cpu->r[rn];
    }
    else if (op & 0x10)
    {
        b = shift_reg(cpu, op, &c);
        a = rn == 15 ? cpu->r[15] + 4 : cpu->r[rn];
        hds_arm_idle(cpu, 1);
    }
    else
    {
        b = shift_imm(cpu, op, &c);
        a = cpu->r[rn];
    }
    // flags are set below only when S is set and Rd is not r15
    if (rd == 15) s = s ? 2 : 0;
    switch ((op >> 21) & 15)
    {
    case 0x0: r = a & b; if (s == 1) hds_arm_set_nzc(cpu, r, c); break;
    case 0x1: r = a ^ b; if (s == 1) hds_arm_set_nzc(cpu, r, c); break;
    case 0x2:
        if (s == 1) r = hds_arm_adc_flags(cpu, a, ~b, 1); else r = a - b;
        break;
    case 0x3:
        if (s == 1) r = hds_arm_adc_flags(cpu, b, ~a, 1); else r = b - a;
        break;
    case 0x4:
        if (s == 1) r = hds_arm_adc_flags(cpu, a, b, 0); else r = a + b;
        break;
    case 0x5:
        if (s == 1) r = hds_arm_adc_flags(cpu, a, b, hds_arm_carry(cpu)); else r = a + b + hds_arm_carry(cpu);
        break;
    case 0x6:
        if (s == 1) r = hds_arm_adc_flags(cpu, a, ~b, hds_arm_carry(cpu)); else r = a - b - 1 + hds_arm_carry(cpu);
        break;
    case 0x7:
        if (s == 1) r = hds_arm_adc_flags(cpu, b, ~a, hds_arm_carry(cpu)); else r = b - a - 1 + hds_arm_carry(cpu);
        break;
    case 0x8: hds_arm_set_nzc(cpu, a & b, c); return;
    case 0x9: hds_arm_set_nzc(cpu, a ^ b, c); return;
    case 0xA: hds_arm_adc_flags(cpu, a, ~b, 1); return;
    case 0xB: hds_arm_adc_flags(cpu, a, b, 0); return;
    case 0xC: r = a | b; if (s == 1) hds_arm_set_nzc(cpu, r, c); break;
    case 0xD: r = b; if (s == 1) hds_arm_set_nzc(cpu, r, c); break;
    case 0xE: r = a & ~b; if (s == 1) hds_arm_set_nzc(cpu, r, c); break;
    default:  r = ~b; if (s == 1) hds_arm_set_nzc(cpu, r, c); break;
    }
    if (rd == 15) write_alu_pc(cpu, r, s);
    else cpu->r[rd] = r;
}

// ---------------------------------------------------------------------------
// PSR transfers

static void msr(HdsArm *cpu, u32 op, u32 value)
{
    // Field mask: c = bits 7-0, x = 15-8, s = 23-16, f = 31-24. Mode bit 4
    // reads as 1 on ARMv4/v5 (no 26-bit modes). The ARM ARM calls writing
    // the unallocated bits UNPREDICTABLE; as the oracle does, the whole flags
    // byte is writable and the SPSR keeps every bit written, while the CPSR
    // keeps its unallocated bits 23-8 at 0.
    u32 mask = 0;
    if (op & (1u << 16)) mask |= 0x000000FFu;
    if (op & (1u << 17)) mask |= 0x0000FF00u;
    if (op & (1u << 18)) mask |= 0x00FF0000u;
    if (op & (1u << 19)) mask |= 0xFF000000u;
    if (op & (1u << 22))
    {
        if (hds_arm_has_spsr(cpu->cpsr))
            cpu->spsr = (cpu->spsr & ~mask) | (value & mask) | 0x10;
        return;
    }
    mask &= 0xFF0000FFu;
    if ((cpu->cpsr & 0x1F) == HDS_MODE_USR) mask &= 0xFF000000u;   // user mode: flags only
    mask &= ~HDS_PSR_T;   // T is not writable by MSR
    hds_arm_set_cpsr(cpu, (cpu->cpsr & ~mask) | (value & mask) | 0x10);
}

// ---------------------------------------------------------------------------
// Multiplies

// N and Z of a multiply. C: unchanged on ARMv5; "destroyed" on ARMv4
// (GBATEK). The ARM7TDMI's real value comes from its Booth multiplier
// internals, not modelled: it is cleared, as the oracle does.
static HDS_INLINE void mul_flags(HdsArm *cpu, u32 hi, int nonzero)
{
    u32 keep = cpu->arch == 4 ? 0x1FFFFFFFu : 0x3FFFFFFFu;
    cpu->cpsr = (cpu->cpsr & keep) | (hi & HDS_PSR_N) | (nonzero ? 0 : HDS_PSR_Z);
}

static void multiply(HdsArm *cpu, u32 op)
{
    u32 rd = (op >> 16) & 15, rn = (op >> 12) & 15, rs = (op >> 8) & 15, rm = op & 15;
    u32 vs = cpu->r[rs];
    int s = (op >> 20) & 1, acc = (op >> 21) & 1;
    if (!(op & (1u << 23)))
    {
        // MUL / MLA
        u32 r = cpu->r[rm] * vs;
        if (acc) r += cpu->r[rn];
        cpu->r[rd] = r;
        if (s) mul_flags(cpu, r, r);
        if (cpu->arch == 4) hds_arm_idle(cpu, hds_arm7_mul_m(vs, 1) + acc);
        else hds_arm_idle(cpu, s ? 3 : 1);
    }
    else
    {
        // UMULL / UMLAL / SMULL / SMLAL: RdHi = rd, RdLo = rn
        int sgn = (op >> 22) & 1;
        u64 r;
        if (sgn) r = (u64)((s64)(s32)cpu->r[rm] * (s64)(s32)vs);
        else r = (u64)cpu->r[rm] * vs;
        if (acc) r += ((u64)cpu->r[rd] << 32) | cpu->r[rn];
        cpu->r[rn] = (u32)r;
        cpu->r[rd] = (u32)(r >> 32);
        if (s) mul_flags(cpu, (u32)(r >> 32), r != 0);
        if (cpu->arch == 4) hds_arm_idle(cpu, hds_arm7_mul_m(vs, sgn) + 1 + acc);
        else hds_arm_idle(cpu, (s ? 4 : 2) - (cpu->refTiming ? 1 : 0));
    }
}

static HDS_INLINE u32 sat_add(HdsArm *cpu, u32 a, u32 b)
{
    u32 r = a + b;
    if ((~(a ^ b) & (a ^ r)) >> 31)
    {
        cpu->cpsr |= HDS_PSR_Q;
        return (r >> 31) ? 0x7FFFFFFFu : 0x80000000u;
    }
    return r;
}

static HDS_INLINE u32 sat_sub(HdsArm *cpu, u32 a, u32 b)
{
    u32 r = a - b;
    if (((a ^ b) & (a ^ r)) >> 31)
    {
        cpu->cpsr |= HDS_PSR_Q;
        return (r >> 31) ? 0x7FFFFFFFu : 0x80000000u;
    }
    return r;
}

// Wrapping add that sets Q on signed overflow (SMLAxy / SMLAWy).
static HDS_INLINE u32 sat_add_q_only(HdsArm *cpu, u32 a, u32 b)
{
    u32 r = a + b;
    if ((~(a ^ b) & (a ^ r)) >> 31) cpu->cpsr |= HDS_PSR_Q;
    return r;
}

// SMLAxy / SMLAWy / SMULWy / SMLALxy / SMULxy (ARMv5TE; no-ops on the ARM7)
static void dsp_multiply(HdsArm *cpu, u32 op)
{
    u32 rd = (op >> 16) & 15, rn = (op >> 12) & 15, rs = (op >> 8) & 15, rm = op & 15;
    u32 vm = cpu->r[rm], vs = cpu->r[rs];
    s32 hs = (s16)((op & 0x40) ? (vs >> 16) : vs);
    s32 hm = (s16)((op & 0x20) ? (vm >> 16) : vm);
    if (cpu->arch == 4) return;
    switch ((op >> 21) & 3)
    {
    case 0:   // SMLAxy
        cpu->r[rd] = sat_add_q_only(cpu, (u32)(hm * hs), cpu->r[rn]);
        break;
    case 1:
    {
        u32 p = (u32)(((s64)(s32)vm * hs) >> 16);
        if (op & 0x20) cpu->r[rd] = p;                              // SMULWy
        else cpu->r[rd] = sat_add_q_only(cpu, p, cpu->r[rn]);       // SMLAWy
        break;
    }
    case 2:   // SMLALxy: RdHi = rd, RdLo = rn
    {
        u64 acc = ((u64)cpu->r[rd] << 32) | cpu->r[rn];
        acc += (u64)(s64)(hm * hs);
        cpu->r[rn] = (u32)acc;
        cpu->r[rd] = (u32)(acc >> 32);
        hds_arm_idle(cpu, 1);
        break;
    }
    default:  // SMULxy
        cpu->r[rd] = (u32)(hm * hs);
        break;
    }
    hds_arm_interlock(cpu, rd, 1);
}

// ---------------------------------------------------------------------------
// Miscellaneous instructions: bits 27-23 = 00010, bit 20 = 0, bit 7/4 not
// both set (MRS, MSR register, BX, BLX, CLZ, Q*, BKPT, DSP multiplies)

static void misc(HdsArm *cpu, u32 op)
{
    u32 rd = (op >> 12) & 15, rm = op & 15;
    u32 op22 = (op >> 21) & 3;
    if (op & 0x80)
    {
        dsp_multiply(cpu, op);
        return;
    }
    switch ((op >> 4) & 7)
    {
    case 0:
        if (op & (1u << 21))
            msr(cpu, op, cpu->r[rm]);
        else
        {
            // MRS; reading the SPSR in USR/SYS returns the CPSR
            u32 v = ((op & (1u << 22)) && hds_arm_has_spsr(cpu->cpsr)) ? cpu->spsr : cpu->cpsr;
            if (rd != 15) cpu->r[rd] = v;
        }
        return;
    case 1:
        if (op22 == 1) { hds_arm_jump(cpu, cpu->r[rm], 1); return; }   // BX
        if (op22 == 3 && cpu->arch == 5)                               // CLZ
        {
            if (rd != 15) cpu->r[rd] = hds_clz32(cpu->r[rm]);
            return;
        }
        break;
    case 3:
        if (op22 == 1 && cpu->arch == 5)                               // BLX register
        {
            u32 target = cpu->r[rm];
            cpu->r[14] = cpu->r[15] - 4;
            hds_arm_jump(cpu, target, 1);
            return;
        }
        break;
    case 5:
        if (cpu->arch == 5)                                            // QADD QSUB QDADD QDSUB
        {
            u32 a = cpu->r[rm], b = cpu->r[(op >> 16) & 15], r;
            if (op22 & 2) b = sat_add(cpu, b, b);
            r = (op22 & 1) ? sat_sub(cpu, a, b) : sat_add(cpu, a, b);
            if (rd != 15) cpu->r[rd] = r;
            hds_arm_interlock(cpu, rd, 1);
            return;
        }
        break;
    case 7:
        if (op22 == 1 && cpu->arch == 5) { hds_arm_trap_bkpt(cpu); return; }
        break;
    }
    hds_arm_trap_undefined(cpu);
}

// ---------------------------------------------------------------------------
// Loads and stores

// Single data transfer: LDR, STR, LDRB, STRB (and the T forms: no MMU here,
// user-mode permissions are not modelled).
static void single_transfer(HdsArm *cpu, u32 op)
{
    u32 rn = (op >> 16) & 15, rd = (op >> 12) & 15;
    u32 off = (op & (1u << 25)) ? shift_offset(cpu, op) : (op & 0xFFF);
    u32 base = cpu->r[rn];
    u32 addr = (op & (1u << 23)) ? base + off : base - off;
    u32 ea = (op & (1u << 24)) ? addr : base;
    int wb = !(op & (1u << 24)) || (op & (1u << 21));
    if (op & (1u << 20))
    {
        u32 v;
        int lat;
        if (op & (1u << 22)) { v = cpu->bus.read8(cpu, ea, 0); lat = 2; }
        else { v = hds_ror(cpu->bus.read32(cpu, ea, 0), (ea & 3) * 8); lat = (ea & 3) ? 2 : 1; }
        hds_arm_data_done(cpu);
        if (cpu->arch == 4) hds_arm_idle(cpu, 1);
        if (wb && rn != 15) cpu->r[rn] = addr;   // the loaded value wins when Rd == Rn
        if (rd == 15)
        {
            if (cpu->arch == 5 && !cpu->refTiming) hds_arm_idle(cpu, 1);
            hds_arm_load_pc(cpu, v);
        }
        else
        {
            cpu->r[rd] = v;
            hds_arm_interlock(cpu, rd, lat);
        }
    }
    else
    {
        u32 v = rd == 15 ? cpu->r[15] + 4 : cpu->r[rd];   // STR r15 stores PC + 12
        if (op & (1u << 22)) cpu->bus.write8(cpu, ea, v & 0xFF, 0);
        else cpu->bus.write32(cpu, ea, v, 0);
        hds_arm_data_done(cpu);
        if (wb && rn != 15) cpu->r[rn] = addr;
    }
}

// Halfword, signed and doubleword transfers.
static void extra_transfer(HdsArm *cpu, u32 op)
{
    u32 rn = (op >> 16) & 15, rd = (op >> 12) & 15;
    u32 off = (op & (1u << 22)) ? (((op >> 4) & 0xF0) | (op & 15)) : cpu->r[op & 15];
    u32 base = cpu->r[rn];
    u32 addr = (op & (1u << 23)) ? base + off : base - off;
    u32 ea = (op & (1u << 24)) ? addr : base;
    int wb = !(op & (1u << 24)) || (op & (1u << 21));
    u32 sh = (op >> 5) & 3;
    if (op & (1u << 20))
    {
        u32 v;
        if (sh == 1)          // LDRH (ARM7, odd address: the halfword rotated by 8)
        {
            v = cpu->bus.read16(cpu, ea, 0);
            if (cpu->arch == 4 && (ea & 1)) v = hds_ror(v, 8);
        }
        else if (sh == 2)     // LDRSB
            v = (u32)(s32)(s8)cpu->bus.read8(cpu, ea, 0);
        else if (cpu->arch == 4 && (ea & 1))   // LDRSH odd on the ARM7: LDRSB
            v = (u32)(s32)(s8)cpu->bus.read8(cpu, ea, 0);
        else                  // LDRSH (ARM9: forced alignment)
            v = (u32)(s32)(s16)cpu->bus.read16(cpu, ea, 0);
        hds_arm_data_done(cpu);
        if (cpu->arch == 4) hds_arm_idle(cpu, 1);
        if (wb && rn != 15) cpu->r[rn] = addr;
        if (rd == 15) hds_arm_jump(cpu, v, 0);
        else
        {
            cpu->r[rd] = v;
            hds_arm_interlock(cpu, rd, 2);
        }
        return;
    }
    if (sh == 1)              // STRH
    {
        u32 v = rd == 15 ? cpu->r[15] + 4 : cpu->r[rd];
        cpu->bus.write16(cpu, ea, v & 0xFFFF, 0);
        hds_arm_data_done(cpu);
        if (wb && rn != 15) cpu->r[rn] = addr;
        return;
    }
    if (cpu->arch == 4)       // LDRD / STRD space on the ARM7: base writeback only
    {
        if (wb && rn != 15) cpu->r[rn] = addr;
        return;
    }
    if (sh == 2)              // LDRD
    {
        u32 lo = cpu->bus.read32(cpu, ea, 0);
        u32 hi = cpu->bus.read32(cpu, ea + 4, 1);
        hds_arm_data_done(cpu);
        if (wb && rn != 15) cpu->r[rn] = addr;
        cpu->r[rd & 14] = lo;
        if ((rd | 1) == 15) hds_arm_load_pc(cpu, hi);
        else
        {
            cpu->r[rd | 1] = hi;
            hds_arm_interlock(cpu, rd | 1, 1);
        }
    }
    else                      // STRD
    {
        u32 lo = cpu->r[rd & 14];
        u32 hi = (rd | 1) == 15 ? cpu->r[15] + 4 : cpu->r[rd | 1];
        cpu->bus.write32(cpu, ea, lo, 0);
        cpu->bus.write32(cpu, ea + 4, hi, 1);
        hds_arm_data_done(cpu);
        if (wb && rn != 15) cpu->r[rn] = addr;
    }
}

// SWP / SWPB: rotated read, unrotated write.
static void swap(HdsArm *cpu, u32 op)
{
    u32 rn = (op >> 16) & 15, rd = (op >> 12) & 15, rm = op & 15;
    u32 addr = cpu->r[rn], src = cpu->r[rm], v;
    if (op & (1u << 22))
    {
        v = cpu->bus.read8(cpu, addr, 0);
        cpu->bus.write8(cpu, addr, src & 0xFF, 0);
    }
    else
    {
        v = hds_ror(cpu->bus.read32(cpu, addr, 0), (addr & 3) * 8);
        cpu->bus.write32(cpu, addr, src, 0);
    }
    hds_arm_data_done(cpu);
    hds_arm_idle(cpu, 1);
    if (rd != 15)
    {
        cpu->r[rd] = v;
        hds_arm_interlock(cpu, rd, 1);
    }
}

// ---------------------------------------------------------------------------
// Coprocessors. ARM9: only CP15 through MRC/MCR (CDP/LDC/STC p15 and every
// other coprocessor are undefined). ARM7: no CP15 (undefined); CP14 exists
// as a dummy that never traps: MRC p14 returns the prefetched opcode at
// [$+8], MCR/CDP/LDC/STC p14 do nothing (GBATEK "ARM CP14 ICEbreaker").

static void coprocessor(HdsArm *cpu, u32 op)
{
    u32 cp = (op >> 8) & 15;
    int isRegTransfer = ((op >> 24) & 15) == 14 && (op & 0x10);
    if (cpu->arch == 5)
    {
        if (cp == 15 && isRegTransfer)
        {
            u32 rd = (op >> 12) & 15;
            u32 op1 = (op >> 21) & 7, cn = (op >> 16) & 15, cm = op & 15, op2 = (op >> 5) & 7;
            if (op & (1u << 20))
            {
                u32 v = cp15_mrc_value(cpu, op1, cn, cm, op2);
                if (rd == 15) cpu->cpsr = (cpu->cpsr & 0x0FFFFFFFu) | (v & 0xF0000000u);
                else cpu->r[rd] = v;
            }
            else if (op1 == 0 || cn == 15)
                hds_cp15_write(cpu, cn, cm, op2, rd == 15 ? cpu->r[15] + 4 : cpu->r[rd]);
            hds_arm_idle(cpu, cpu->refTiming ? ((op & (1u << 20)) ? 3 : 2) : 1);
            return;
        }
        hds_arm_trap_undefined(cpu);
        return;
    }
    if (cp != 14)
    {
        hds_arm_trap_undefined(cpu);
        return;
    }
    if (isRegTransfer && (op & (1u << 20)))
    {
        // the opcode prefetched at $+8: already fetched by the pipeline, no extra time
        s64 c = cpu->cycles;
        u32 v = cpu->bus.fetch32(cpu, cpu->r[15], 1);
        u32 rd = (op >> 12) & 15;
        cpu->cycles = c;
        if (rd == 15) cpu->cpsr = (cpu->cpsr & 0x0FFFFFFFu) | (v & 0xF0000000u);
        else cpu->r[rd] = v;
        hds_arm_idle(cpu, 2);
    }
    else if (isRegTransfer)
        hds_arm_idle(cpu, 1);
}

static u32 cp15_mrc_value(HdsArm *cpu, u32 op1, u32 cn, u32 cm, u32 op2)
{
    if (op1 != 0 && cn != 15) return 0;
    return hds_cp15_read(cpu, cn, cm, op2);
}

// ---------------------------------------------------------------------------
// cond = 1111

static void unconditional(HdsArm *cpu, u32 op)
{
    if (cpu->arch == 4) return;   // ARMv4: "never"
    if ((op & 0x0E000000u) == 0x0A000000u)
    {
        // BLX immediate: to Thumb, H (bit 24) adds a halfword
        s32 off = ((s32)(op << 8) >> 6) + (s32)((op >> 23) & 2);
        cpu->r[14] = cpu->r[15] - 4;
        hds_arm_jump(cpu, (cpu->r[15] + (u32)off) | 1, 1);
        return;
    }
    if ((op & 0x0D70F000u) == 0x0550F000u)
        return;                   // PLD: a cache hint, no effect here
    hds_arm_trap_undefined(cpu);
}

// ---------------------------------------------------------------------------
// Decoder

void hds_arm_exec_arm(HdsArm *cpu, u32 op)
{
    if ((op >> 28) == 15)
    {
        unconditional(cpu, op);
        return;
    }
    switch ((op >> 25) & 7)
    {
    case 0:
        if ((op & 0x90) == 0x90)
        {
            if (op & 0x60)
                extra_transfer(cpu, op);
            else if ((op & 0x0F800000u) == 0x00000000u || (op & 0x0F800000u) == 0x00800000u)
            {
                if ((op & 0x0FC00000u) == 0x00400000u) hds_arm_trap_undefined(cpu);   // UMAAL (ARMv6)
                else multiply(cpu, op);
            }
            else if ((op & 0x0FB00FF0u) == 0x01000090u)
                swap(cpu, op);
            else
                hds_arm_trap_undefined(cpu);
            return;
        }
        if ((op & 0x01900000u) == 0x01000000u)
        {
            misc(cpu, op);
            return;
        }
        data_processing(cpu, op);
        return;
    case 1:
        if ((op & 0x01900000u) == 0x01000000u)
        {
            if (op & (1u << 21))
                msr(cpu, op, hds_ror(op & 0xFF, (op >> 7) & 30));
            else
                hds_arm_trap_undefined(cpu);
            return;
        }
        data_processing(cpu, op);
        return;
    case 2:
        single_transfer(cpu, op);
        return;
    case 3:
        if (op & 0x10)
        {
            if ((op & HDS_ARM_HLE_TRAP_MASK) == HDS_ARM_HLE_TRAP_BITS && cpu->hleTrap && cpu->hleTrap(cpu, op)) return;
            hds_arm_trap_undefined(cpu);
        }
        else single_transfer(cpu, op);
        return;
    case 4:
        hds_arm_block(cpu, (op >> 16) & 15, op & 0xFFFF, (op >> 24) & 1, (op >> 23) & 1, (op >> 22) & 1,
                      (op >> 21) & 1, (op >> 20) & 1, 4);
        return;
    case 5:
    {
        s32 off = (s32)(op << 8) >> 6;
        if (op & (1u << 24)) cpu->r[14] = cpu->r[15] - 4;
        hds_arm_jump(cpu, cpu->r[15] + (u32)off, 0);
        return;
    }
    case 6:
        coprocessor(cpu, op);
        return;
    default:
        if (op & (1u << 24)) hds_arm_trap_swi(cpu);
        else coprocessor(cpu, op);
        return;
    }
}
