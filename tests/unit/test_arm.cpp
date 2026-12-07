// HarissaDS - unit tests for the ARM interpreter (core/arm), on a tiny flat
// bus: 1 MB of memory mirrored over the whole address space, 1 cycle per
// access. Encodings checked with arm-none-eabi-as.
#include <string.h>

#include "../../core/arm/hds_arm.h"
#include "../../core/common/hds_endian.h"
#include "../../core/common/hds_test.h"

#define TMEM_SIZE 0x100000u
#define TCODE 0x1000u     // test code
#define TDATA 0x8000u     // test data

static u8 s_tmem[TMEM_SIZE];
static int s_tchanged;

// 1 cycle per access (ARM9: data time into dataCycles, fetches through t_code)
static void t_tick(HdsArm *c) { if (c->arch == 5) c->dataCycles++; else c->cycles++; }
static u32 t_r32(HdsArm *c, u32 a, int seq) { t_tick(c); return hds_load_le32(s_tmem + ((a & ~3u) & (TMEM_SIZE - 1))); }
static u32 t_r16(HdsArm *c, u32 a, int seq) { t_tick(c); return hds_load_le16(s_tmem + ((a & ~1u) & (TMEM_SIZE - 1))); }
static u32 t_r8(HdsArm *c, u32 a, int seq) { t_tick(c); return s_tmem[a & (TMEM_SIZE - 1)]; }
static void t_w32(HdsArm *c, u32 a, u32 v, int seq) { t_tick(c); hds_store_le32(s_tmem + ((a & ~3u) & (TMEM_SIZE - 1)), v); }
static void t_w16(HdsArm *c, u32 a, u32 v, int seq) { t_tick(c); hds_store_le16(s_tmem + ((a & ~1u) & (TMEM_SIZE - 1)), (u16)v); }
static void t_w8(HdsArm *c, u32 a, u32 v, int seq) { t_tick(c); s_tmem[a & (TMEM_SIZE - 1)] = (u8)v; }
static u32 t_f32(HdsArm *c, u32 a, int seq) { if (c->arch != 5) c->cycles++; return hds_load_le32(s_tmem + ((a & ~3u) & (TMEM_SIZE - 1))); }
static u32 t_f16(HdsArm *c, u32 a, int seq) { if (c->arch != 5) c->cycles++; return hds_load_le16(s_tmem + ((a & ~1u) & (TMEM_SIZE - 1))); }
static u32 t_code(HdsArm *c, u32 a, int branch) { (void)c; (void)a; (void)branch; return 1; }
static void t_cp15(HdsArm *c) { s_tchanged++; }

static u32 t_peek32(u32 a) { return hds_load_le32(s_tmem + (a & (TMEM_SIZE - 1))); }
static void t_poke32(u32 a, u32 v) { hds_store_le32(s_tmem + (a & (TMEM_SIZE - 1)), v); }
static void t_poke16(u32 a, u32 v) { hds_store_le16(s_tmem + (a & (TMEM_SIZE - 1)), (u16)v); }

// A CPU in SYS mode, IRQ/FIQ off, registers cleared, ready to run at `pc`.
static void t_cpu(HdsArm *cpu, int arch)
{
    memset(cpu, 0, sizeof(*cpu));
    memset(s_tmem, 0, sizeof(s_tmem));
    cpu->bus.read32 = t_r32;
    cpu->bus.read16 = t_r16;
    cpu->bus.read8 = t_r8;
    cpu->bus.write32 = t_w32;
    cpu->bus.write16 = t_w16;
    cpu->bus.write8 = t_w8;
    cpu->bus.fetch32 = t_f32;
    cpu->bus.fetch16 = t_f16;
    cpu->bus.codeCost = t_code;
    cpu->bus.cp15Changed = t_cp15;
    hds_arm_reset(cpu, arch, arch == 5 ? 0 : 1);
    hds_arm_set_cpsr(cpu, HDS_MODE_SYS | HDS_PSR_I | HDS_PSR_F);
    s_tchanged = 0;
}

// Places ARM opcodes at TCODE and jumps there.
static void t_arm(HdsArm *cpu, const u32 *ops, int n)
{
    int i;
    for (i = 0; i < n; i++) t_poke32(TCODE + 4 * i, ops[i]);
    hds_arm_jump(cpu, TCODE, 0);
}

static void t_thumb(HdsArm *cpu, const u16 *ops, int n)
{
    int i;
    for (i = 0; i < n; i++) t_poke16(TCODE + 2 * i, ops[i]);
    hds_arm_jump(cpu, TCODE | 1, 1);
}

static void t_steps(HdsArm *cpu, int n)
{
    while (n-- > 0) hds_arm_step(cpu);
}

// Runs one ARM opcode with r1, r2 and the NZCV flags given; returns r0.
static u32 t_one(HdsArm *cpu, int arch, u32 op, u32 r1, u32 r2, u32 flags)
{
    t_cpu(cpu, arch);
    cpu->r[1] = r1;
    cpu->r[2] = r2;
    cpu->cpsr |= flags;
    t_arm(cpu, &op, 1);
    hds_arm_step(cpu);
    return cpu->r[0];
}

#define NZCV(cpu) ((cpu).cpsr >> 28)

void test_arm_alu_flags(HdsTestContext *ctx)
{
    HdsArm c;
    // ADDS: signed overflow, unsigned carry, zero
    HDS_CHECK_EQ(ctx, t_one(&c, 5, 0xE0910002, 0x7FFFFFFF, 1, 0), 0x80000000u);
    HDS_CHECK_EQ(ctx, NZCV(c), 0x9);   // N V
    HDS_CHECK_EQ(ctx, t_one(&c, 5, 0xE0910002, 0xFFFFFFFF, 1, 0), 0);
    HDS_CHECK_EQ(ctx, NZCV(c), 0x6);   // Z C
    // SUBS: borrow clears C; 0x80000000 - 1 overflows
    HDS_CHECK_EQ(ctx, t_one(&c, 5, 0xE0510002, 0, 1, 0), 0xFFFFFFFFu);
    HDS_CHECK_EQ(ctx, NZCV(c), 0x8);
    HDS_CHECK_EQ(ctx, t_one(&c, 5, 0xE0510002, 0x80000000, 1, 0), 0x7FFFFFFFu);
    HDS_CHECK_EQ(ctx, NZCV(c), 0x3);   // C V
    HDS_CHECK_EQ(ctx, t_one(&c, 5, 0xE0510002, 5, 5, 0), 0);
    HDS_CHECK_EQ(ctx, NZCV(c), 0x6);
    // ADCS with carry in: 0xFFFFFFFF + 0 + 1
    HDS_CHECK_EQ(ctx, t_one(&c, 5, 0xE0B10002, 0xFFFFFFFF, 0, HDS_PSR_C), 0);
    HDS_CHECK_EQ(ctx, NZCV(c), 0x6);
    // ADCS: 0x7FFFFFFF + 0 + 1 overflows
    HDS_CHECK_EQ(ctx, t_one(&c, 5, 0xE0B10002, 0x7FFFFFFF, 0, HDS_PSR_C), 0x80000000u);
    HDS_CHECK_EQ(ctx, NZCV(c), 0x9);
    // SBCS without carry: 5 - 5 - 1 = -1, borrow
    HDS_CHECK_EQ(ctx, t_one(&c, 5, 0xE0D10002, 5, 5, 0), 0xFFFFFFFFu);
    HDS_CHECK_EQ(ctx, NZCV(c), 0x8);
    // SBCS with carry: 0 - 0xFFFFFFFF - 0 = 1, borrow
    HDS_CHECK_EQ(ctx, t_one(&c, 5, 0xE0D10002, 0, 0xFFFFFFFF, HDS_PSR_C), 1);
    HDS_CHECK_EQ(ctx, NZCV(c), 0x0);
    // RSCS: r2 - r1 - !C: 3 - 1 - 1 = 1 (no borrow); 0 - 0 - 1 = -1 (borrow)
    HDS_CHECK_EQ(ctx, t_one(&c, 5, 0xE0F10002, 1, 3, 0), 1);
    HDS_CHECK_EQ(ctx, NZCV(c), 0x2);
    HDS_CHECK_EQ(ctx, t_one(&c, 4, 0xE0F10002, 0, 0, 0), 0xFFFFFFFFu);
    HDS_CHECK_EQ(ctx, NZCV(c), 0x8);
    // RSCS: 0x80000000 - 1 - 0 with carry in: overflow
    HDS_CHECK_EQ(ctx, t_one(&c, 5, 0xE0F10002, 1, 0x80000000, HDS_PSR_C), 0x7FFFFFFFu);
    HDS_CHECK_EQ(ctx, NZCV(c), 0x3);
}

void test_arm_shifter_carry(HdsTestContext *ctx)
{
    HdsArm c;
    // LSL by register: 32 -> 0, C = bit 0; 33 -> 0, C = 0; 0 -> unchanged, C kept
    HDS_CHECK_EQ(ctx, t_one(&c, 5, 0xE1B00211, 1, 32, 0), 0);
    HDS_CHECK_EQ(ctx, NZCV(c), 0x6);
    HDS_CHECK_EQ(ctx, t_one(&c, 5, 0xE1B00211, 1, 33, HDS_PSR_C), 0);
    HDS_CHECK_EQ(ctx, NZCV(c), 0x4);
    HDS_CHECK_EQ(ctx, t_one(&c, 5, 0xE1B00211, 0x80000000, 256, HDS_PSR_C), 0x80000000u);   // Rs bits 8+ ignored
    HDS_CHECK_EQ(ctx, NZCV(c), 0xA);
    // LSR by register 32: C = bit 31; ASR by 200: sign fill
    HDS_CHECK_EQ(ctx, t_one(&c, 5, 0xE1B00231, 0x80000000, 32, 0), 0);
    HDS_CHECK_EQ(ctx, NZCV(c), 0x6);
    HDS_CHECK_EQ(ctx, t_one(&c, 5, 0xE1B00251, 0x80000000, 200, 0), 0xFFFFFFFFu);
    HDS_CHECK_EQ(ctx, NZCV(c), 0xA);
    // ROR by register 32: value unchanged, C = bit 31; ROR 36 = ROR 4
    HDS_CHECK_EQ(ctx, t_one(&c, 5, 0xE1B00271, 0x80000001, 32, 0), 0x80000001u);
    HDS_CHECK_EQ(ctx, NZCV(c), 0xA);
    HDS_CHECK_EQ(ctx, t_one(&c, 5, 0xE1B00271, 0x0000001F, 36, 0), 0xF0000001u);
    HDS_CHECK_EQ(ctx, NZCV(c), 0xA);
    // Immediate forms: ASR #32, LSR #32, RRX
    HDS_CHECK_EQ(ctx, t_one(&c, 5, 0xE1B00041, 0x80000000, 0, 0), 0xFFFFFFFFu);
    HDS_CHECK_EQ(ctx, NZCV(c), 0xA);
    HDS_CHECK_EQ(ctx, t_one(&c, 5, 0xE1B00021, 0x80000000, 0, 0), 0);
    HDS_CHECK_EQ(ctx, NZCV(c), 0x6);
    HDS_CHECK_EQ(ctx, t_one(&c, 5, 0xE1B00061, 1, 0, HDS_PSR_C), 0x80000000u);
    HDS_CHECK_EQ(ctx, NZCV(c), 0xA);
    // Rotated immediate: C = bit 31 when the rotation is not 0
    HDS_CHECK_EQ(ctx, t_one(&c, 5, 0xE3B00102, 0, 0, 0), 0x80000000u);
    HDS_CHECK_EQ(ctx, NZCV(c), 0xA);
    // r15 as an operand: PC + 8, PC + 12 with a register-specified shift
    HDS_CHECK_EQ(ctx, t_one(&c, 5, 0xE08F0001, 0, 0, 0), TCODE + 8);
    HDS_CHECK_EQ(ctx, t_one(&c, 4, 0xE08F0211, 0, 0, 0), TCODE + 12);
}

void test_arm_load_align(HdsTestContext *ctx)
{
    HdsArm c;
    u32 op;
    // LDR from addr+1: word rotated right by 8 (both CPUs)
    t_cpu(&c, 5);
    t_poke32(TDATA, 0x11223344);
    c.r[1] = TDATA + 1;
    op = 0xE5910000;
    t_arm(&c, &op, 1);
    hds_arm_step(&c);
    HDS_CHECK_EQ(ctx, c.r[0], 0x44112233u);
    // LDRH odd: ARM9 forced alignment, ARM7 rotated by 8
    {
        int arch;
        for (arch = 4; arch <= 5; arch++)
        {
            t_cpu(&c, arch);
            t_poke32(TDATA, 0x8899AABB);
            c.r[1] = TDATA + 1;
            op = 0xE1D100B0;   // ldrh r0, [r1]
            t_arm(&c, &op, 1);
            hds_arm_step(&c);
            HDS_CHECK_EQ(ctx, c.r[0], arch == 5 ? 0x0000AABBu : 0xBB0000AAu);
            t_cpu(&c, arch);
            t_poke32(TDATA, 0x8899AABB);
            c.r[1] = TDATA + 1;
            op = 0xE1D100F0;   // ldrsh r0, [r1]: ARM9 aligned halfword, ARM7 the byte
            t_arm(&c, &op, 1);
            hds_arm_step(&c);
            HDS_CHECK_EQ(ctx, c.r[0], arch == 5 ? 0xFFFFAABBu : 0xFFFFFFAAu);
        }
    }
    // STR of r15 stores PC + 12; STM of r15 too
    t_cpu(&c, 5);
    c.r[0] = TDATA;
    {
        static const u32 ops[] = { 0xE580F000, 0xE2800010, 0xE8808002 };   // str pc,[r0]; add r0,#16; stmia r0,{r1,pc}
        t_arm(&c, ops, 3);
        t_steps(&c, 3);
        HDS_CHECK_EQ(ctx, t_peek32(TDATA), TCODE + 12);
        HDS_CHECK_EQ(ctx, t_peek32(TDATA + 20), TCODE + 8 + 12);
    }
}

void test_arm_block_transfer(HdsTestContext *ctx)
{
    HdsArm c;
    u32 op;
    int arch;
    // STMIA r0!, {r1-r3}
    t_cpu(&c, 5);
    c.r[0] = TDATA; c.r[1] = 1; c.r[2] = 2; c.r[3] = 3;
    op = 0xE8A0000E;
    t_arm(&c, &op, 1);
    hds_arm_step(&c);
    HDS_CHECK_EQ(ctx, c.r[0], TDATA + 12);
    HDS_CHECK_EQ(ctx, t_peek32(TDATA + 8), 3);
    for (arch = 4; arch <= 5; arch++)
    {
        // LDMIA r0!, {r0, r1}: base first (not last): ARMv4 loaded value, ARMv5 written back
        t_cpu(&c, arch);
        t_poke32(TDATA, 0xAAAA0000); t_poke32(TDATA + 4, 0xBBBB0000);
        c.r[0] = TDATA;
        op = 0xE8B00003;
        t_arm(&c, &op, 1);
        hds_arm_step(&c);
        HDS_CHECK_EQ(ctx, c.r[0], arch == 4 ? 0xAAAA0000u : TDATA + 8);
        HDS_CHECK_EQ(ctx, c.r[1], 0xBBBB0000u);
        // LDMIA r1!, {r0, r1}: base last: the loaded value on both
        t_cpu(&c, arch);
        t_poke32(TDATA, 0xAAAA0000); t_poke32(TDATA + 4, 0xBBBB0000);
        c.r[1] = TDATA;
        op = 0xE8B10003;
        t_arm(&c, &op, 1);
        hds_arm_step(&c);
        HDS_CHECK_EQ(ctx, c.r[1], 0xBBBB0000u);
        // LDMIA r0!, {r0}: only register: ARMv4 loaded, ARMv5 written back
        t_cpu(&c, arch);
        t_poke32(TDATA, 0xAAAA0000);
        c.r[0] = TDATA;
        op = 0xE8B00001;
        t_arm(&c, &op, 1);
        hds_arm_step(&c);
        HDS_CHECK_EQ(ctx, c.r[0], arch == 4 ? 0xAAAA0000u : TDATA + 4);
        // STMIA r1!, {r0, r1}: base not first: ARMv4 stores the new base, ARMv5 the old one
        t_cpu(&c, arch);
        c.r[1] = TDATA;
        op = 0xE8A10003;
        t_arm(&c, &op, 1);
        hds_arm_step(&c);
        HDS_CHECK_EQ(ctx, t_peek32(TDATA + 4), arch == 4 ? TDATA + 8 : TDATA);
        HDS_CHECK_EQ(ctx, c.r[1], TDATA + 8);
        // Empty list (LDMIA r2!, {}): base += 0x40; ARMv4 also loads r15
        t_cpu(&c, arch);
        t_poke32(TDATA, 0x00002000);
        c.r[2] = TDATA;
        op = 0xE8B20000;
        t_arm(&c, &op, 1);
        hds_arm_step(&c);
        HDS_CHECK_EQ(ctx, c.r[2], TDATA + 0x40);
        HDS_CHECK_EQ(ctx, c.r[15], arch == 4 ? 0x2000u + 8 : TCODE + 4 + 8);
    }
    // LDMIA with ^ in IRQ mode loads the user r14 and writes back the IRQ r13
    t_cpu(&c, 5);
    hds_arm_set_cpsr(&c, HDS_MODE_IRQ | HDS_PSR_I | HDS_PSR_F);
    c.r[13] = TDATA;
    c.r[14] = 0x1111;
    t_poke32(TDATA, 0xC0FFEE);
    op = 0xE8FD4000;   // ldmia sp!, {lr}^
    t_arm(&c, &op, 1);
    hds_arm_step(&c);
    HDS_CHECK_EQ(ctx, c.r[14], 0x1111);
    HDS_CHECK_EQ(ctx, c.r[13], TDATA + 4);
    HDS_CHECK_EQ(ctx, hds_arm_get_banked(&c, HDS_BANK_USR, 14), 0xC0FFEEu);
}

void test_arm_thumb_bl(HdsTestContext *ctx)
{
    HdsArm c;
    static const u16 ops[] = { 0xF000, 0xF87E };   // bl .+0x100 (from TCODE)
    t_cpu(&c, 4);
    t_thumb(&c, ops, 2);
    t_steps(&c, 2);
    HDS_CHECK_EQ(ctx, c.r[14], (TCODE + 4) | 1);
    HDS_CHECK_EQ(ctx, c.r[15] - 4, TCODE + 0x100);
    HDS_CHECK(ctx, (c.cpsr & HDS_PSR_T) != 0);
    // ARMv5 BLX suffix: to ARM state, target word-aligned
    {
        static const u16 blx[] = { 0xF000, 0xE8FE };   // blx .+0x200
        t_cpu(&c, 5);
        t_thumb(&c, blx, 2);
        t_steps(&c, 2);
        HDS_CHECK_EQ(ctx, c.r[14], (TCODE + 4) | 1);
        HDS_CHECK_EQ(ctx, c.r[15] - 8, (TCODE + 0x200) & ~3u);
        HDS_CHECK(ctx, (c.cpsr & HDS_PSR_T) == 0);
        // ... and undefined on the ARMv4 ARM7
        t_cpu(&c, 4);
        t_thumb(&c, blx, 2);
        t_steps(&c, 2);
        HDS_CHECK_EQ(ctx, c.cpsr & 0x1F, HDS_MODE_UND);
        HDS_CHECK_EQ(ctx, c.r[14], TCODE + 4);
    }
}

void test_arm_blx(HdsTestContext *ctx)
{
    HdsArm c;
    u32 op;
    // BLX immediate (ARM -> Thumb, H = 1): target TCODE + 8 + 8 + 2
    t_cpu(&c, 5);
    op = 0xFB000002;
    t_arm(&c, &op, 1);
    hds_arm_step(&c);
    HDS_CHECK_EQ(ctx, c.r[14], TCODE + 4);
    HDS_CHECK(ctx, (c.cpsr & HDS_PSR_T) != 0);
    HDS_CHECK_EQ(ctx, c.r[15] - 4, TCODE + 18);
    // BLX r3 to ARM code, BX to Thumb
    t_cpu(&c, 5);
    c.r[3] = 0x3000;
    op = 0xE12FFF33;
    t_arm(&c, &op, 1);
    hds_arm_step(&c);
    HDS_CHECK_EQ(ctx, c.r[14], TCODE + 4);
    HDS_CHECK_EQ(ctx, c.r[15] - 8, 0x3000);
    // on the ARM7 BLX immediate (cond = 1111) never executes
    t_cpu(&c, 4);
    op = 0xFB000002;
    t_arm(&c, &op, 1);
    hds_arm_step(&c);
    HDS_CHECK_EQ(ctx, c.r[15] - 8, TCODE + 4);
    // ARMv5 LDR pc interworks, ARMv4 does not
    {
        int arch;
        for (arch = 4; arch <= 5; arch++)
        {
            t_cpu(&c, arch);
            t_poke32(TDATA, 0x4001);
            c.r[1] = TDATA;
            op = 0xE591F000;   // ldr pc, [r1]
            t_arm(&c, &op, 1);
            hds_arm_step(&c);
            HDS_CHECK_EQ(ctx, (c.cpsr & HDS_PSR_T) != 0, arch == 5);
            HDS_CHECK_EQ(ctx, c.r[15], arch == 5 ? 0x4000u + 4 : 0x4000u + 8);
        }
    }
}

void test_arm_swi(HdsTestContext *ctx)
{
    HdsArm c;
    static const u32 ops[] = { 0xEF000012 };
    // ARM9: vectors at 0xFFFF0000 after reset (control bit 13)
    t_cpu(&c, 5);
    c.cpsr |= HDS_PSR_C;
    c.cpsr &= ~HDS_PSR_I;
    t_arm(&c, ops, 1);
    hds_arm_step(&c);
    HDS_CHECK_EQ(ctx, c.cpsr & 0x3F, HDS_MODE_SVC);
    HDS_CHECK(ctx, (c.cpsr & HDS_PSR_I) != 0);
    HDS_CHECK_EQ(ctx, c.r[14], TCODE + 4);
    HDS_CHECK_EQ(ctx, c.spsr, HDS_MODE_SYS | HDS_PSR_F | HDS_PSR_C);
    HDS_CHECK_EQ(ctx, c.r[15] - 8, 0xFFFF0008u);
    // return with MOVS pc, lr: back to SYS at TCODE + 4
    t_poke32(0xFFFF0008u, 0xE1B0F00E);
    hds_arm_step(&c);
    HDS_CHECK_EQ(ctx, c.cpsr, HDS_MODE_SYS | HDS_PSR_F | HDS_PSR_C);
    HDS_CHECK_EQ(ctx, c.r[15] - 8, TCODE + 4);
    // Thumb SWI on the ARM7 (vectors at 0): LR = next instruction, ARM state
    {
        static const u16 t[] = { 0xDF05 };
        t_cpu(&c, 4);
        t_thumb(&c, t, 1);
        hds_arm_step(&c);
        HDS_CHECK_EQ(ctx, c.r[14], TCODE + 2);
        HDS_CHECK_EQ(ctx, c.r[15] - 8, 0x08u);
        HDS_CHECK(ctx, (c.cpsr & HDS_PSR_T) == 0);
        HDS_CHECK(ctx, (c.spsr & HDS_PSR_T) != 0);
    }
}

void test_arm_irq(HdsTestContext *ctx)
{
    HdsArm c;
    static const u32 ops[] = { 0xE1A00000, 0xE1A00000 };   // nop; nop
    t_cpu(&c, 4);
    t_arm(&c, ops, 2);
    hds_arm_step(&c);
    c.irqLine = 1;            // masked: nothing happens
    hds_arm_step(&c);
    HDS_CHECK_EQ(ctx, c.cpsr & 0x1F, HDS_MODE_SYS);
    c.cpsr &= ~HDS_PSR_I;     // unmasked: taken before the next instruction
    hds_arm_step(&c);
    HDS_CHECK_EQ(ctx, c.cpsr & 0x1F, HDS_MODE_IRQ);
    HDS_CHECK_EQ(ctx, c.r[14], TCODE + 8 + 4);   // next instruction + 4
    HDS_CHECK_EQ(ctx, c.r[15] - 8, 0x18u);
    // halted: idles to the target; wakes on irqLine even with I set
    t_cpu(&c, 4);
    t_arm(&c, ops, 2);
    c.halted = 1;
    c.cycles = 0;
    HDS_CHECK_EQ(ctx, hds_arm_run(&c, 100), 0);
    HDS_CHECK_EQ(ctx, c.cycles, 100);
    c.irqLine = 1;
    HDS_CHECK(ctx, hds_arm_run(&c, 102) > 0);
    HDS_CHECK_EQ(ctx, c.halted, 0);
    HDS_CHECK_EQ(ctx, c.cpsr & 0x1F, HDS_MODE_SYS);   // I set: no IRQ, runs on
}

void test_arm_banking(HdsTestContext *ctx)
{
    HdsArm c;
    static const u32 ops[] = {
        0xE321F0D2,   // msr cpsr_c, #0xD2 (IRQ)
        0xE1A0D001,   // mov sp, r1
        0xE321F0D1,   // FIQ
        0xE1A08002,   // mov r8, r2
        0xE1A0D002,   // mov sp, r2
        0xE321F0DF,   // SYS
    };
    t_cpu(&c, 5);
    c.r[1] = 0x1234; c.r[2] = 0x5678; c.r[8] = 0x88; c.r[13] = 0xD0;
    t_arm(&c, ops, 6);
    t_steps(&c, 6);
    HDS_CHECK_EQ(ctx, c.cpsr & 0x1F, HDS_MODE_SYS);
    HDS_CHECK_EQ(ctx, c.r[8], 0x88);
    HDS_CHECK_EQ(ctx, c.r[13], 0xD0);
    HDS_CHECK_EQ(ctx, hds_arm_get_banked(&c, HDS_BANK_IRQ, 13), 0x1234);
    HDS_CHECK_EQ(ctx, hds_arm_get_banked(&c, HDS_BANK_FIQ, 8), 0x5678);
    HDS_CHECK_EQ(ctx, hds_arm_get_banked(&c, HDS_BANK_FIQ, 13), 0x5678);
    HDS_CHECK_EQ(ctx, hds_arm_get_banked(&c, HDS_BANK_USR, 8), 0x88);
    // user mode cannot change the control bits; MSR never changes T
    {
        static const u32 u[] = { 0xE321F010, 0xE321F0D3, 0xE329F0F3 };   // to USR; try SVC; cpsr_fc #0xF3
        t_cpu(&c, 5);
        t_arm(&c, u, 3);
        t_steps(&c, 2);
        HDS_CHECK_EQ(ctx, c.cpsr & 0xFF, HDS_MODE_USR);
        t_cpu(&c, 5);
        t_arm(&c, u + 2, 1);
        hds_arm_step(&c);
        HDS_CHECK_EQ(ctx, c.cpsr & 0xFF, 0xD3);   // T (bit 5) not set
    }
}

void test_arm_dsp(HdsTestContext *ctx)
{
    HdsArm c;
    // QADD saturates and sets Q
    HDS_CHECK_EQ(ctx, t_one(&c, 5, 0xE1020051, 0x70000000, 0x70000000, 0), 0x7FFFFFFFu);
    HDS_CHECK(ctx, (c.cpsr & HDS_PSR_Q) != 0);
    HDS_CHECK_EQ(ctx, t_one(&c, 5, 0xE1020051, 1, 2, 0), 3);
    HDS_CHECK(ctx, (c.cpsr & HDS_PSR_Q) == 0);
    // QDSUB r0, r1, r2: r1 - sat(2 * r2); the doubling saturates
    HDS_CHECK_EQ(ctx, t_one(&c, 5, 0xE1620051, 0, 0x40000000, 0), 0x80000001u);
    HDS_CHECK(ctx, (c.cpsr & HDS_PSR_Q) != 0);
    // SMLABB overflow of the accumulation sets Q, the result wraps
    t_cpu(&c, 5);
    c.r[1] = 0x7FFF; c.r[2] = 0x7FFF; c.r[3] = 0x7FFFFFFF;
    {
        u32 op = 0xE1003281;
        t_arm(&c, &op, 1);
        hds_arm_step(&c);
    }
    HDS_CHECK_EQ(ctx, c.r[0], 0x7FFFFFFFu + 0x3FFF0001u);
    HDS_CHECK(ctx, (c.cpsr & HDS_PSR_Q) != 0);
    // SMULWB: (r1 * r2.lo) >> 16
    HDS_CHECK_EQ(ctx, t_one(&c, 5, 0xE12002A1, 0x00020000, 0xFFFF8000, 0), 0xFFFF0000u);
    // on the ARM7 the DSP multiplies change nothing
    HDS_CHECK_EQ(ctx, t_one(&c, 4, 0xE12002A1, 0x00020000, 0xFFFF8000, 0), 0);
    // CLZ
    HDS_CHECK_EQ(ctx, t_one(&c, 5, 0xE16F0F11, 0, 0, 0), 32);
    HDS_CHECK_EQ(ctx, t_one(&c, 5, 0xE16F0F11, 0x00010000, 0, 0), 15);
    HDS_CHECK_EQ(ctx, t_one(&c, 5, 0xE16F0F11, 0x80000000, 0, 0), 0);
    // ... undefined on the ARM7 (vector 0x04, LR = next instruction)
    t_one(&c, 4, 0xE16F0F11, 1, 0, 0);
    HDS_CHECK_EQ(ctx, c.cpsr & 0x1F, HDS_MODE_UND);
    HDS_CHECK_EQ(ctx, c.r[14], TCODE + 4);
    HDS_CHECK_EQ(ctx, c.r[15] - 8, 0x04u);
    // MULS: ARMv5 keeps C, ARMv4 (as the oracle) clears it
    t_one(&c, 5, 0xE0100291, 3, 5, HDS_PSR_C);
    HDS_CHECK_EQ(ctx, NZCV(c), 0x2);
    t_one(&c, 4, 0xE0100291, 3, 5, HDS_PSR_C);
    HDS_CHECK_EQ(ctx, NZCV(c), 0x0);
}

void test_arm_arm7_coproc(HdsTestContext *ctx)
{
    HdsArm c;
    u32 ops[2];
    // MRC p14 returns the prefetched opcode at $+8; MRC p15 is undefined
    t_cpu(&c, 4);
    ops[0] = 0xEE100E10; ops[1] = 0xE1A00000;
    t_poke32(TCODE + 8, 0xCAFEBABE);
    t_arm(&c, ops, 2);
    hds_arm_step(&c);
    HDS_CHECK_EQ(ctx, c.r[0], 0xCAFEBABEu);
    t_one(&c, 4, 0xEE100F10, 0, 0, 0);
    HDS_CHECK_EQ(ctx, c.cpsr & 0x1F, HDS_MODE_UND);
    // LDRD r2, [r0], #8 on the ARM7: no transfer, base written back
    t_cpu(&c, 4);
    c.r[0] = TDATA;
    c.r[2] = 7;
    t_poke32(TDATA, 0x11);
    ops[0] = 0xE0C020D8;
    t_arm(&c, ops, 1);
    hds_arm_step(&c);
    HDS_CHECK_EQ(ctx, c.r[2], 7);
    HDS_CHECK_EQ(ctx, c.r[0], TDATA + 8);
    // ... a real LDRD on the ARM9
    t_cpu(&c, 5);
    c.r[0] = TDATA;
    t_poke32(TDATA, 0x11); t_poke32(TDATA + 4, 0x22);
    t_arm(&c, ops, 1);
    hds_arm_step(&c);
    HDS_CHECK_EQ(ctx, c.r[2], 0x11);
    HDS_CHECK_EQ(ctx, c.r[3], 0x22);
    HDS_CHECK_EQ(ctx, c.r[0], TDATA + 8);
}

void test_arm_cp15(HdsTestContext *ctx)
{
    HdsArm c;
    t_cpu(&c, 5);
    HDS_CHECK_EQ(ctx, hds_cp15_read(&c, 0, 0, 0), 0x41059461u);
    HDS_CHECK_EQ(ctx, hds_cp15_read(&c, 0, 0, 1), 0x0F0D2112u);
    HDS_CHECK_EQ(ctx, hds_cp15_read(&c, 0, 0, 2), 0x00140180u);
    HDS_CHECK_EQ(ctx, hds_cp15_read(&c, 1, 0, 0), 0x00012078u);
    HDS_CHECK_EQ(ctx, c.cp15.vectorBase, 0xFFFF0000u);
    // control: only bits 0, 2, 7, 12-19 writable, 3-6 always set
    hds_cp15_write(&c, 1, 0, 0, 0xFFFFFFFFu);
    HDS_CHECK_EQ(ctx, hds_cp15_read(&c, 1, 0, 0), 0x000FF0FDu);
    hds_cp15_write(&c, 1, 0, 0, 0);
    HDS_CHECK_EQ(ctx, hds_cp15_read(&c, 1, 0, 0), 0x78u);
    HDS_CHECK_EQ(ctx, c.cp15.vectorBase, 0);
    HDS_CHECK_EQ(ctx, c.cp15.dtcmSize, 0);
    // DTCM at 0x0080000A: base 0x00800000, 16 KB (N = 5); ITCM 32 MB (N = 16)
    hds_cp15_write(&c, 9, 1, 0, 0x0080000Au);
    hds_cp15_write(&c, 9, 1, 1, 0x00000020u);
    HDS_CHECK_EQ(ctx, c.cp15.dtcmSize, 0);   // still disabled
    hds_cp15_write(&c, 1, 0, 0, (1u << 16) | (1u << 18) | (1u << 13));
    HDS_CHECK_EQ(ctx, c.cp15.dtcmBase, 0x00800000u);
    HDS_CHECK_EQ(ctx, c.cp15.dtcmSize, 0x4000u);
    HDS_CHECK_EQ(ctx, c.cp15.itcmSize, 0x02000000u);
    HDS_CHECK_EQ(ctx, c.cp15.vectorBase, 0xFFFF0000u);
    // a misaligned DTCM base is rounded down to the size
    hds_cp15_write(&c, 9, 1, 0, 0x0080300Au);
    HDS_CHECK_EQ(ctx, c.cp15.dtcmBase, 0x00800000u);
    HDS_CHECK_EQ(ctx, hds_cp15_read(&c, 9, 1, 0), 0x0080300Au);
    HDS_CHECK(ctx, s_tchanged >= 4);
    // protection regions (unified), access permission views
    hds_cp15_write(&c, 6, 3, 1, 0x0200002Bu);
    HDS_CHECK_EQ(ctx, hds_cp15_read(&c, 6, 3, 0), 0x0200002Bu);
    hds_cp15_write(&c, 5, 0, 2, 0x00006031u);
    HDS_CHECK_EQ(ctx, hds_cp15_read(&c, 5, 0, 0), 0x0000008Du);
    // through MCR / MRC, and wait for interrupt
    {
        static const u32 ops[] = { 0xEE100F10, 0xEE070F90, 0xE1A00000 };   // mrc c0; mcr c7,c0,4; nop
        t_arm(&c, ops, 3);
        hds_arm_step(&c);
        HDS_CHECK_EQ(ctx, c.r[0], 0x41059461u);
        hds_arm_step(&c);
        HDS_CHECK_EQ(ctx, c.halted, 1);
        hds_arm_step(&c);   // halted: does nothing
        HDS_CHECK_EQ(ctx, c.r[15] - 8, TCODE + 8);
    }
}

void test_arm_thumb_misc(HdsTestContext *ctx)
{
    HdsArm c;
    // add r0, pc, #8 (PC with bit 1 clear); ldr r0, [pc, #4]
    static const u16 a[] = { 0x46C0, 0xA002 };   // nop; add r0, pc, #8 at TCODE + 2
    static const u16 b[] = { 0x4801, 0x46C0, 0x46C0, 0x46C0 };
    t_cpu(&c, 5);
    t_thumb(&c, a, 2);
    t_steps(&c, 2);
    HDS_CHECK_EQ(ctx, c.r[0], ((TCODE + 2 + 4) & ~2u) + 8);
    t_cpu(&c, 5);
    t_poke32(TCODE + 8, 0x600DF00D);
    t_thumb(&c, b, 4);
    hds_arm_step(&c);
    HDS_CHECK_EQ(ctx, c.r[0], 0x600DF00Du);
    // pop {r0, pc}: ARMv5 interworks on bit 0, ARMv4 stays in Thumb
    {
        static const u16 p[] = { 0xBD01 };
        int arch;
        for (arch = 4; arch <= 5; arch++)
        {
            t_cpu(&c, arch);
            c.r[13] = TDATA;
            t_poke32(TDATA, 5);
            t_poke32(TDATA + 4, 0x3000);
            t_thumb(&c, p, 1);
            hds_arm_step(&c);
            HDS_CHECK_EQ(ctx, c.r[0], 5);
            HDS_CHECK_EQ(ctx, c.r[13], TDATA + 8);
            HDS_CHECK_EQ(ctx, (c.cpsr & HDS_PSR_T) != 0, arch == 4);
        }
    }
}
