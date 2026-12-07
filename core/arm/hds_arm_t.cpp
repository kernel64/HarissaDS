// HarissaDS - ARM interpreter: Thumb-state instructions (ARMv4T and ARMv5TE).
//
// Formats numbered as in GBATEK "THUMB Instruction Set" (1-19); semantics
// from the ARM Architecture Reference Manual, chapter A7. r15 reads the
// instruction address + 4; PC-relative loads and ADD Rd, PC use it with
// bit 1 cleared.
#include "hds_arm_int.h"

static HDS_INLINE u32 thumb_ldr(HdsArm *cpu, u32 addr)
{
    u32 v = hds_ror(cpu->bus.read32(cpu, addr, 0), (addr & 3) * 8);
    hds_arm_data_done(cpu);
    if (cpu->arch == 4) hds_arm_idle(cpu, 1);
    return v;
}

static HDS_INLINE void thumb_loaded(HdsArm *cpu, u32 rd, u32 v, int lat)
{
    cpu->r[rd] = v;
    hds_arm_interlock(cpu, rd, lat);
}

// Format 4: ALU operations
static void thumb_alu(HdsArm *cpu, u32 op)
{
    u32 rd = op & 7, rs = (op >> 3) & 7;
    u32 a = cpu->r[rd], b = cpu->r[rs], r, c = hds_arm_carry(cpu);
    switch ((op >> 6) & 15)
    {
    case 0x0: r = a & b; hds_arm_set_nz(cpu, r); cpu->r[rd] = r; return;
    case 0x1: r = a ^ b; hds_arm_set_nz(cpu, r); cpu->r[rd] = r; return;
    case 0x2:   // LSL by register
        b &= 0xFF;
        if (b == 0) r = a;
        else if (b < 32) { c = (a >> (32 - b)) & 1; r = a << b; }
        else { c = b == 32 ? (a & 1) : 0; r = 0; }
        hds_arm_set_nzc(cpu, r, c);
        cpu->r[rd] = r;
        hds_arm_idle(cpu, 1);
        return;
    case 0x3:   // LSR
        b &= 0xFF;
        if (b == 0) r = a;
        else if (b < 32) { c = (a >> (b - 1)) & 1; r = a >> b; }
        else { c = b == 32 ? (a >> 31) : 0; r = 0; }
        hds_arm_set_nzc(cpu, r, c);
        cpu->r[rd] = r;
        hds_arm_idle(cpu, 1);
        return;
    case 0x4:   // ASR
        b &= 0xFF;
        if (b == 0) r = a;
        else if (b < 32) { c = (a >> (b - 1)) & 1; r = (u32)((s32)a >> b); }
        else { c = a >> 31; r = (u32)((s32)a >> 31); }
        hds_arm_set_nzc(cpu, r, c);
        cpu->r[rd] = r;
        hds_arm_idle(cpu, 1);
        return;
    case 0x5: cpu->r[rd] = hds_arm_adc_flags(cpu, a, b, c); return;
    case 0x6: cpu->r[rd] = hds_arm_adc_flags(cpu, a, ~b, c); return;
    case 0x7:   // ROR
        b &= 0xFF;
        if (b == 0) r = a;
        else
        {
            b &= 31;
            if (b == 0) { c = a >> 31; r = a; }
            else { c = (a >> (b - 1)) & 1; r = hds_ror(a, b); }
        }
        hds_arm_set_nzc(cpu, r, c);
        cpu->r[rd] = r;
        hds_arm_idle(cpu, 1);
        return;
    case 0x8: hds_arm_set_nz(cpu, a & b); return;
    case 0x9: cpu->r[rd] = hds_arm_adc_flags(cpu, 0, ~b, 1); return;   // NEG
    case 0xA: hds_arm_adc_flags(cpu, a, ~b, 1); return;
    case 0xB: hds_arm_adc_flags(cpu, a, b, 0); return;
    case 0xC: r = a | b; hds_arm_set_nz(cpu, r); cpu->r[rd] = r; return;
    case 0xD:   // MUL Rd = Rs * Rd (ARMv4: C cleared, see hds_arm_a.cpp mul_flags)
        r = a * b;
        hds_arm_set_nz(cpu, r);
        if (cpu->arch == 4) cpu->cpsr &= ~HDS_PSR_C;
        cpu->r[rd] = r;
        if (cpu->arch == 4) hds_arm_idle(cpu, hds_arm7_mul_m(a, 1));
        else hds_arm_idle(cpu, 3);
        return;
    case 0xE: r = a & ~b; hds_arm_set_nz(cpu, r); cpu->r[rd] = r; return;
    default:  r = ~b; hds_arm_set_nz(cpu, r); cpu->r[rd] = r; return;
    }
}

// Format 5: hi register operations / BX / BLX
static void thumb_hireg(HdsArm *cpu, u32 op)
{
    u32 rd = (op & 7) | ((op >> 4) & 8), rs = (op >> 3) & 15;
    u32 b = cpu->r[rs];
    switch ((op >> 8) & 3)
    {
    case 0:
        if (rd == 15) hds_arm_jump(cpu, cpu->r[15] + b, 0);
        else cpu->r[rd] += b;
        return;
    case 1:
        hds_arm_adc_flags(cpu, cpu->r[rd], ~b, 1);
        return;
    case 2:
        if (rd == 15) hds_arm_jump(cpu, b, 0);
        else cpu->r[rd] = b;
        return;
    default:
        if ((op & 0x80) && cpu->arch == 5)   // BLX register
            cpu->r[14] = (cpu->r[15] - 2) | 1;
        hds_arm_jump(cpu, b, 1);
        return;
    }
}

// Formats 7 and 8: register offset loads / stores
static void thumb_reg_offset(HdsArm *cpu, u32 op)
{
    u32 rd = op & 7;
    u32 addr = cpu->r[(op >> 3) & 7] + cpu->r[(op >> 6) & 7];
    u32 v;
    switch ((op >> 9) & 7)
    {
    case 0: cpu->bus.write32(cpu, addr, cpu->r[rd], 0); hds_arm_data_done(cpu); return;           // STR
    case 1: cpu->bus.write16(cpu, addr, cpu->r[rd] & 0xFFFF, 0); hds_arm_data_done(cpu); return;  // STRH
    case 2: cpu->bus.write8(cpu, addr, cpu->r[rd] & 0xFF, 0); hds_arm_data_done(cpu); return;     // STRB
    case 3: v = (u32)(s32)(s8)cpu->bus.read8(cpu, addr, 0); break;                                // LDRSB
    case 4: thumb_loaded(cpu, rd, thumb_ldr(cpu, addr), (addr & 3) ? 2 : 1); return;              // LDR
    case 5:   // LDRH
        v = cpu->bus.read16(cpu, addr, 0);
        if (cpu->arch == 4 && (addr & 1)) v = hds_ror(v, 8);
        break;
    case 6: v = cpu->bus.read8(cpu, addr, 0); break;                                              // LDRB
    default:  // LDRSH (ARM7 odd address: LDRSB)
        if (cpu->arch == 4 && (addr & 1)) v = (u32)(s32)(s8)cpu->bus.read8(cpu, addr, 0);
        else v = (u32)(s32)(s16)cpu->bus.read16(cpu, addr, 0);
        break;
    }
    hds_arm_data_done(cpu);
    if (cpu->arch == 4) hds_arm_idle(cpu, 1);
    thumb_loaded(cpu, rd, v, 2);
}

void hds_arm_exec_thumb(HdsArm *cpu, u32 op)
{
    u32 rd = op & 7, rs = (op >> 3) & 7;
    switch (op >> 11)
    {
    case 0x00:   // LSL #imm
    {
        u32 amt = (op >> 6) & 31, v = cpu->r[rs];
        if (amt) hds_arm_set_nzc(cpu, v << amt, (v >> (32 - amt)) & 1);
        else hds_arm_set_nz(cpu, v);
        cpu->r[rd] = amt ? v << amt : v;
        return;
    }
    case 0x01:   // LSR #imm (#0 = #32)
    {
        u32 amt = (op >> 6) & 31, v = cpu->r[rs];
        u32 r = amt ? v >> amt : 0, c = amt ? (v >> (amt - 1)) & 1 : v >> 31;
        hds_arm_set_nzc(cpu, r, c);
        cpu->r[rd] = r;
        return;
    }
    case 0x02:   // ASR #imm (#0 = #32)
    {
        u32 amt = (op >> 6) & 31, v = cpu->r[rs];
        u32 r = (u32)((s32)v >> (amt ? amt : 31)), c = amt ? (v >> (amt - 1)) & 1 : v >> 31;
        hds_arm_set_nzc(cpu, r, c);
        cpu->r[rd] = r;
        return;
    }
    case 0x03:   // ADD / SUB register or 3-bit immediate
    {
        u32 b = (op & 0x0400) ? (op >> 6) & 7 : cpu->r[(op >> 6) & 7];
        if (op & 0x0200) cpu->r[rd] = hds_arm_adc_flags(cpu, cpu->r[rs], ~b, 1);
        else cpu->r[rd] = hds_arm_adc_flags(cpu, cpu->r[rs], b, 0);
        return;
    }
    case 0x04: rd = (op >> 8) & 7; cpu->r[rd] = op & 0xFF; hds_arm_set_nz(cpu, op & 0xFF); return;   // MOV
    case 0x05: hds_arm_adc_flags(cpu, cpu->r[(op >> 8) & 7], ~(op & 0xFF), 1); return;                 // CMP
    case 0x06: rd = (op >> 8) & 7; cpu->r[rd] = hds_arm_adc_flags(cpu, cpu->r[rd], op & 0xFF, 0); return;
    case 0x07: rd = (op >> 8) & 7; cpu->r[rd] = hds_arm_adc_flags(cpu, cpu->r[rd], ~(op & 0xFF), 1); return;
    case 0x08:
        if (op & 0x0400) thumb_hireg(cpu, op);
        else thumb_alu(cpu, op);
        return;
    case 0x09:   // LDR Rd, [PC, #imm]
        rd = (op >> 8) & 7;
        thumb_loaded(cpu, rd, thumb_ldr(cpu, (cpu->r[15] & ~2u) + (op & 0xFF) * 4), 1);
        return;
    case 0x0A: case 0x0B:
        thumb_reg_offset(cpu, op);
        return;
    case 0x0C:   // STR [Rb, #imm*4]
        cpu->bus.write32(cpu, cpu->r[rs] + ((op >> 6) & 31) * 4, cpu->r[rd], 0);
        hds_arm_data_done(cpu);
        return;
    case 0x0D:
    {
        u32 addr = cpu->r[rs] + ((op >> 6) & 31) * 4;
        thumb_loaded(cpu, rd, thumb_ldr(cpu, addr), (addr & 3) ? 2 : 1);
        return;
    }
    case 0x0E:   // STRB
        cpu->bus.write8(cpu, cpu->r[rs] + ((op >> 6) & 31), cpu->r[rd] & 0xFF, 0);
        hds_arm_data_done(cpu);
        return;
    case 0x0F:   // LDRB
    {
        u32 v = cpu->bus.read8(cpu, cpu->r[rs] + ((op >> 6) & 31), 0);
        hds_arm_data_done(cpu);
        if (cpu->arch == 4) hds_arm_idle(cpu, 1);
        thumb_loaded(cpu, rd, v, 2);
        return;
    }
    case 0x10:   // STRH [Rb, #imm*2]
        cpu->bus.write16(cpu, cpu->r[rs] + ((op >> 6) & 31) * 2, cpu->r[rd] & 0xFFFF, 0);
        hds_arm_data_done(cpu);
        return;
    case 0x11:   // LDRH
    {
        u32 addr = cpu->r[rs] + ((op >> 6) & 31) * 2;
        u32 v = cpu->bus.read16(cpu, addr, 0);
        if (cpu->arch == 4 && (addr & 1)) v = hds_ror(v, 8);
        hds_arm_data_done(cpu);
        if (cpu->arch == 4) hds_arm_idle(cpu, 1);
        thumb_loaded(cpu, rd, v, 2);
        return;
    }
    case 0x12:   // STR Rd, [SP, #imm]
        cpu->bus.write32(cpu, cpu->r[13] + (op & 0xFF) * 4, cpu->r[(op >> 8) & 7], 0);
        hds_arm_data_done(cpu);
        return;
    case 0x13:
    {
        u32 addr = cpu->r[13] + (op & 0xFF) * 4;
        rd = (op >> 8) & 7;
        thumb_loaded(cpu, rd, thumb_ldr(cpu, addr), (addr & 3) ? 2 : 1);
        return;
    }
    case 0x14: cpu->r[(op >> 8) & 7] = (cpu->r[15] & ~2u) + (op & 0xFF) * 4; return;   // ADD Rd, PC
    case 0x15: cpu->r[(op >> 8) & 7] = cpu->r[13] + (op & 0xFF) * 4; return;           // ADD Rd, SP
    case 0x16: case 0x17:
        switch ((op >> 8) & 15)
        {
        case 0x0:   // ADD SP, #+-imm
            if (op & 0x80) cpu->r[13] -= (op & 0x7F) * 4;
            else cpu->r[13] += (op & 0x7F) * 4;
            return;
        case 0x4: case 0x5:   // PUSH {list, LR}
            hds_arm_block(cpu, 13, (op & 0xFF) | ((op & 0x100) ? 0x4000 : 0), 1, 0, 0, 1, 0, 2);
            return;
        case 0xC: case 0xD:   // POP {list, PC}
            hds_arm_block(cpu, 13, (op & 0xFF) | ((op & 0x100) ? 0x8000 : 0), 0, 1, 0, 1, 1, 2);
            return;
        case 0xE:
            if (cpu->arch == 5) { hds_arm_trap_bkpt(cpu); return; }
            break;
        }
        hds_arm_trap_undefined(cpu);
        return;
    case 0x18:   // STMIA Rb!, {list}
        hds_arm_block(cpu, (op >> 8) & 7, op & 0xFF, 0, 1, 0, 1, 0, 2);
        return;
    case 0x19:   // LDMIA Rb!, {list}
        hds_arm_block(cpu, (op >> 8) & 7, op & 0xFF, 0, 1, 0, 1, 1, 2);
        return;
    case 0x1A: case 0x1B:
    {
        u32 cond = (op >> 8) & 15;
        if (cond == 15) { hds_arm_trap_swi(cpu); return; }
        if (cond == 14) { hds_arm_trap_undefined(cpu); return; }
        if (hds_arm_cond(cpu->cpsr, cond))
            hds_arm_jump(cpu, cpu->r[15] + (u32)((s32)(s8)(op & 0xFF) * 2), 0);
        return;
    }
    case 0x1C:   // B
        hds_arm_jump(cpu, cpu->r[15] + (u32)(((s32)(op << 21)) >> 20), 0);
        return;
    case 0x1D:   // BLX suffix (ARMv5): to ARM state
    {
        u32 target;
        if (cpu->arch == 4 || (op & 1)) { hds_arm_trap_undefined(cpu); return; }
        target = (cpu->r[14] + ((op & 0x7FF) << 1)) & ~3u;
        cpu->r[14] = (cpu->r[15] - 2) | 1;
        hds_arm_jump(cpu, target, 1);
        return;
    }
    case 0x1E:   // BL / BLX prefix: LR = PC + (offset << 12)
        cpu->r[14] = cpu->r[15] + (u32)(((s32)(op << 21)) >> 9);
        return;
    default:     // BL suffix
    {
        u32 target = cpu->r[14] + ((op & 0x7FF) << 1);
        cpu->r[14] = (cpu->r[15] - 2) | 1;
        hds_arm_jump(cpu, target, 0);
        return;
    }
    }
}
