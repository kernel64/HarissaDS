// HarissaDS - (from HarissaCube / Harissa64 V2) PowerPC instruction encoder for the ARM recompiler.
//
// 64-bit PowerPC (Xenon, and ppc64 big-endian Linux under QEMU for tests).
// Encodings from the PowerPC ISA (Book I); each function appends one 32-bit
// instruction word. Checked against GNU as in tests/unit/test_ppc_emit.cpp.
#ifndef HDS_PPC_EMIT_H
#define HDS_PPC_EMIT_H

#include "../common/hds_types.h"

struct HdsPpcCode
{
    u32 *buf;
    u32 pos;   // in words
    u32 cap;
    int overflow;
};

static inline void ppc_put(HdsPpcCode *c, u32 w)
{
    if (c->pos < c->cap) c->buf[c->pos++] = w;
    else c->overflow = 1;
}

// ---- Instruction forms ----
static inline u32 ppc_d(u32 op, u32 rt, u32 ra, u32 imm) { return (op << 26) | (rt << 21) | (ra << 16) | (imm & 0xFFFF); }
static inline u32 ppc_ds(u32 op, u32 rt, u32 ra, s32 ds, u32 xo) { return (op << 26) | (rt << 21) | (ra << 16) | ((u32)ds & 0xFFFC) | xo; }
static inline u32 ppc_x(u32 rt, u32 ra, u32 rb, u32 xo, u32 rc) { return (31u << 26) | (rt << 21) | (ra << 16) | (rb << 11) | (xo << 1) | rc; }
static inline u32 ppc_md(u32 rs, u32 ra, u32 sh, u32 mb, u32 xo)
{
    return (30u << 26) | (rs << 21) | (ra << 16) | ((sh & 31) << 11) | ((((mb & 31) << 1) | (mb >> 5)) << 5) | (xo << 2) | (((sh >> 5) & 1) << 1);
}

// ---- Integer arithmetic and logic ----
static inline void ppc_addi(HdsPpcCode *c, u32 rt, u32 ra, s32 imm) { ppc_put(c, ppc_d(14, rt, ra, (u32)imm)); }
static inline void ppc_addis(HdsPpcCode *c, u32 rt, u32 ra, s32 imm) { ppc_put(c, ppc_d(15, rt, ra, (u32)imm)); }
static inline void ppc_li(HdsPpcCode *c, u32 rt, s32 imm) { ppc_addi(c, rt, 0, imm); }
static inline void ppc_lis(HdsPpcCode *c, u32 rt, s32 imm) { ppc_addis(c, rt, 0, imm); }
static inline void ppc_ori(HdsPpcCode *c, u32 ra, u32 rs, u32 imm) { ppc_put(c, ppc_d(24, rs, ra, imm)); }
static inline void ppc_oris(HdsPpcCode *c, u32 ra, u32 rs, u32 imm) { ppc_put(c, ppc_d(25, rs, ra, imm)); }
static inline void ppc_xori(HdsPpcCode *c, u32 ra, u32 rs, u32 imm) { ppc_put(c, ppc_d(26, rs, ra, imm)); }
static inline void ppc_xoris(HdsPpcCode *c, u32 ra, u32 rs, u32 imm) { ppc_put(c, ppc_d(27, rs, ra, imm)); }
static inline void ppc_andi_(HdsPpcCode *c, u32 ra, u32 rs, u32 imm) { ppc_put(c, ppc_d(28, rs, ra, imm)); }
static inline void ppc_andis_(HdsPpcCode *c, u32 ra, u32 rs, u32 imm) { ppc_put(c, ppc_d(29, rs, ra, imm)); }
static inline void ppc_mulli(HdsPpcCode *c, u32 rt, u32 ra, s32 imm) { ppc_put(c, ppc_d(7, rt, ra, (u32)imm)); }
static inline void ppc_subfic(HdsPpcCode *c, u32 rt, u32 ra, s32 imm) { ppc_put(c, ppc_d(8, rt, ra, (u32)imm)); }

static inline void ppc_add(HdsPpcCode *c, u32 rt, u32 ra, u32 rb) { ppc_put(c, ppc_x(rt, ra, rb, 266, 0)); }
static inline void ppc_subf(HdsPpcCode *c, u32 rt, u32 ra, u32 rb) { ppc_put(c, ppc_x(rt, ra, rb, 40, 0)); }   // rt = rb - ra
static inline void ppc_neg(HdsPpcCode *c, u32 rt, u32 ra) { ppc_put(c, ppc_x(rt, ra, 0, 104, 0)); }
static inline void ppc_mullw(HdsPpcCode *c, u32 rt, u32 ra, u32 rb) { ppc_put(c, ppc_x(rt, ra, rb, 235, 0)); }
static inline void ppc_mulhw(HdsPpcCode *c, u32 rt, u32 ra, u32 rb) { ppc_put(c, ppc_x(rt, ra, rb, 75, 0)); }
static inline void ppc_mulhwu(HdsPpcCode *c, u32 rt, u32 ra, u32 rb) { ppc_put(c, ppc_x(rt, ra, rb, 11, 0)); }
static inline void ppc_mulld(HdsPpcCode *c, u32 rt, u32 ra, u32 rb) { ppc_put(c, ppc_x(rt, ra, rb, 233, 0)); }
static inline void ppc_mulhd(HdsPpcCode *c, u32 rt, u32 ra, u32 rb) { ppc_put(c, ppc_x(rt, ra, rb, 73, 0)); }
static inline void ppc_mulhdu(HdsPpcCode *c, u32 rt, u32 ra, u32 rb) { ppc_put(c, ppc_x(rt, ra, rb, 9, 0)); }
static inline void ppc_divw(HdsPpcCode *c, u32 rt, u32 ra, u32 rb) { ppc_put(c, ppc_x(rt, ra, rb, 491, 0)); }
static inline void ppc_divwu(HdsPpcCode *c, u32 rt, u32 ra, u32 rb) { ppc_put(c, ppc_x(rt, ra, rb, 459, 0)); }
static inline void ppc_divd(HdsPpcCode *c, u32 rt, u32 ra, u32 rb) { ppc_put(c, ppc_x(rt, ra, rb, 489, 0)); }
static inline void ppc_divdu(HdsPpcCode *c, u32 rt, u32 ra, u32 rb) { ppc_put(c, ppc_x(rt, ra, rb, 457, 0)); }

static inline void ppc_and(HdsPpcCode *c, u32 ra, u32 rs, u32 rb) { ppc_put(c, ppc_x(rs, ra, rb, 28, 0)); }
static inline void ppc_and_(HdsPpcCode *c, u32 ra, u32 rs, u32 rb) { ppc_put(c, ppc_x(rs, ra, rb, 28, 1)); }   // and.
static inline void ppc_andc(HdsPpcCode *c, u32 ra, u32 rs, u32 rb) { ppc_put(c, ppc_x(rs, ra, rb, 60, 0)); }
static inline void ppc_or(HdsPpcCode *c, u32 ra, u32 rs, u32 rb) { ppc_put(c, ppc_x(rs, ra, rb, 444, 0)); }
static inline void ppc_mr(HdsPpcCode *c, u32 ra, u32 rs) { ppc_or(c, ra, rs, rs); }
static inline void ppc_xor(HdsPpcCode *c, u32 ra, u32 rs, u32 rb) { ppc_put(c, ppc_x(rs, ra, rb, 316, 0)); }
static inline void ppc_nor(HdsPpcCode *c, u32 ra, u32 rs, u32 rb) { ppc_put(c, ppc_x(rs, ra, rb, 124, 0)); }
static inline void ppc_extsb(HdsPpcCode *c, u32 ra, u32 rs) { ppc_put(c, ppc_x(rs, ra, 0, 954, 0)); }
static inline void ppc_extsh(HdsPpcCode *c, u32 ra, u32 rs) { ppc_put(c, ppc_x(rs, ra, 0, 922, 0)); }
static inline void ppc_extsw(HdsPpcCode *c, u32 ra, u32 rs) { ppc_put(c, ppc_x(rs, ra, 0, 986, 0)); }

// ---- Shifts and rotates ----
static inline void ppc_slw(HdsPpcCode *c, u32 ra, u32 rs, u32 rb) { ppc_put(c, ppc_x(rs, ra, rb, 24, 0)); }
static inline void ppc_srw(HdsPpcCode *c, u32 ra, u32 rs, u32 rb) { ppc_put(c, ppc_x(rs, ra, rb, 536, 0)); }
static inline void ppc_sraw(HdsPpcCode *c, u32 ra, u32 rs, u32 rb) { ppc_put(c, ppc_x(rs, ra, rb, 792, 0)); }
static inline void ppc_srawi(HdsPpcCode *c, u32 ra, u32 rs, u32 sh) { ppc_put(c, ppc_x(rs, ra, sh & 31, 824, 0)); }
static inline void ppc_sld(HdsPpcCode *c, u32 ra, u32 rs, u32 rb) { ppc_put(c, ppc_x(rs, ra, rb, 27, 0)); }
static inline void ppc_srd(HdsPpcCode *c, u32 ra, u32 rs, u32 rb) { ppc_put(c, ppc_x(rs, ra, rb, 539, 0)); }
static inline void ppc_srad(HdsPpcCode *c, u32 ra, u32 rs, u32 rb) { ppc_put(c, ppc_x(rs, ra, rb, 794, 0)); }
static inline void ppc_sradi(HdsPpcCode *c, u32 ra, u32 rs, u32 sh)
{
    ppc_put(c, (31u << 26) | (rs << 21) | (ra << 16) | ((sh & 31) << 11) | (413u << 2) | (((sh >> 5) & 1) << 1));
}
static inline void ppc_rlwinm(HdsPpcCode *c, u32 ra, u32 rs, u32 sh, u32 mb, u32 me)
{
    ppc_put(c, (21u << 26) | (rs << 21) | (ra << 16) | (sh << 11) | (mb << 6) | (me << 1));
}
static inline void ppc_rlwimi(HdsPpcCode *c, u32 ra, u32 rs, u32 sh, u32 mb, u32 me)
{
    ppc_put(c, (20u << 26) | (rs << 21) | (ra << 16) | (sh << 11) | (mb << 6) | (me << 1));
}
static inline void ppc_rldicl(HdsPpcCode *c, u32 ra, u32 rs, u32 sh, u32 mb) { ppc_put(c, ppc_md(rs, ra, sh, mb, 0)); }
static inline void ppc_rldicr(HdsPpcCode *c, u32 ra, u32 rs, u32 sh, u32 me) { ppc_put(c, ppc_md(rs, ra, sh, me, 1)); }
static inline void ppc_rldimi(HdsPpcCode *c, u32 ra, u32 rs, u32 sh, u32 mb) { ppc_put(c, ppc_md(rs, ra, sh, mb, 3)); }
static inline void ppc_sldi(HdsPpcCode *c, u32 ra, u32 rs, u32 n) { ppc_rldicr(c, ra, rs, n, 63 - n); }
static inline void ppc_srdi(HdsPpcCode *c, u32 ra, u32 rs, u32 n) { ppc_rldicl(c, ra, rs, 64 - n, n); }
static inline void ppc_clrldi(HdsPpcCode *c, u32 ra, u32 rs, u32 n) { ppc_rldicl(c, ra, rs, 0, n); }

// ---- Compares (CR field `cr`) ----
static inline void ppc_cmpw(HdsPpcCode *c, u32 cr, u32 ra, u32 rb) { ppc_put(c, ppc_x(cr << 2, ra, rb, 0, 0)); }
static inline void ppc_cmpd(HdsPpcCode *c, u32 cr, u32 ra, u32 rb) { ppc_put(c, ppc_x((cr << 2) | 1, ra, rb, 0, 0)); }
static inline void ppc_cmplw(HdsPpcCode *c, u32 cr, u32 ra, u32 rb) { ppc_put(c, ppc_x(cr << 2, ra, rb, 32, 0)); }
static inline void ppc_cmpld(HdsPpcCode *c, u32 cr, u32 ra, u32 rb) { ppc_put(c, ppc_x((cr << 2) | 1, ra, rb, 32, 0)); }
static inline void ppc_cmpwi(HdsPpcCode *c, u32 cr, u32 ra, s32 imm) { ppc_put(c, ppc_d(11, cr << 2, ra, (u32)imm)); }
static inline void ppc_cmpdi(HdsPpcCode *c, u32 cr, u32 ra, s32 imm) { ppc_put(c, ppc_d(11, (cr << 2) | 1, ra, (u32)imm)); }
static inline void ppc_cmplwi(HdsPpcCode *c, u32 cr, u32 ra, u32 imm) { ppc_put(c, ppc_d(10, cr << 2, ra, imm)); }
static inline void ppc_cmpldi(HdsPpcCode *c, u32 cr, u32 ra, u32 imm) { ppc_put(c, ppc_d(10, (cr << 2) | 1, ra, imm)); }

// ---- Loads and stores ----
static inline void ppc_lbz(HdsPpcCode *c, u32 rt, s32 d, u32 ra) { ppc_put(c, ppc_d(34, rt, ra, (u32)d)); }
static inline void ppc_lhz(HdsPpcCode *c, u32 rt, s32 d, u32 ra) { ppc_put(c, ppc_d(40, rt, ra, (u32)d)); }
static inline void ppc_lha(HdsPpcCode *c, u32 rt, s32 d, u32 ra) { ppc_put(c, ppc_d(42, rt, ra, (u32)d)); }
static inline void ppc_lwz(HdsPpcCode *c, u32 rt, s32 d, u32 ra) { ppc_put(c, ppc_d(32, rt, ra, (u32)d)); }
static inline void ppc_lwa(HdsPpcCode *c, u32 rt, s32 d, u32 ra) { ppc_put(c, ppc_ds(58, rt, ra, d, 2)); }
static inline void ppc_ld(HdsPpcCode *c, u32 rt, s32 d, u32 ra) { ppc_put(c, ppc_ds(58, rt, ra, d, 0)); }
static inline void ppc_stb(HdsPpcCode *c, u32 rs, s32 d, u32 ra) { ppc_put(c, ppc_d(38, rs, ra, (u32)d)); }
static inline void ppc_sth(HdsPpcCode *c, u32 rs, s32 d, u32 ra) { ppc_put(c, ppc_d(44, rs, ra, (u32)d)); }
static inline void ppc_stw(HdsPpcCode *c, u32 rs, s32 d, u32 ra) { ppc_put(c, ppc_d(36, rs, ra, (u32)d)); }
static inline void ppc_stwu(HdsPpcCode *c, u32 rs, s32 d, u32 ra) { ppc_put(c, ppc_d(37, rs, ra, (u32)d)); }
static inline void ppc_std(HdsPpcCode *c, u32 rs, s32 d, u32 ra) { ppc_put(c, ppc_ds(62, rs, ra, d, 0)); }
static inline void ppc_stdu(HdsPpcCode *c, u32 rs, s32 d, u32 ra) { ppc_put(c, ppc_ds(62, rs, ra, d, 1)); }
static inline void ppc_lbzx(HdsPpcCode *c, u32 rt, u32 ra, u32 rb) { ppc_put(c, ppc_x(rt, ra, rb, 87, 0)); }
static inline void ppc_lhzx(HdsPpcCode *c, u32 rt, u32 ra, u32 rb) { ppc_put(c, ppc_x(rt, ra, rb, 279, 0)); }
static inline void ppc_lhax(HdsPpcCode *c, u32 rt, u32 ra, u32 rb) { ppc_put(c, ppc_x(rt, ra, rb, 343, 0)); }
static inline void ppc_lwzx(HdsPpcCode *c, u32 rt, u32 ra, u32 rb) { ppc_put(c, ppc_x(rt, ra, rb, 23, 0)); }
static inline void ppc_lwax(HdsPpcCode *c, u32 rt, u32 ra, u32 rb) { ppc_put(c, ppc_x(rt, ra, rb, 341, 0)); }
static inline void ppc_ldx(HdsPpcCode *c, u32 rt, u32 ra, u32 rb) { ppc_put(c, ppc_x(rt, ra, rb, 21, 0)); }
static inline void ppc_stbx(HdsPpcCode *c, u32 rs, u32 ra, u32 rb) { ppc_put(c, ppc_x(rs, ra, rb, 215, 0)); }
static inline void ppc_sthx(HdsPpcCode *c, u32 rs, u32 ra, u32 rb) { ppc_put(c, ppc_x(rs, ra, rb, 407, 0)); }
static inline void ppc_stwx(HdsPpcCode *c, u32 rs, u32 ra, u32 rb) { ppc_put(c, ppc_x(rs, ra, rb, 151, 0)); }
static inline void ppc_stdx(HdsPpcCode *c, u32 rs, u32 ra, u32 rb) { ppc_put(c, ppc_x(rs, ra, rb, 149, 0)); }

// ---- Floating point ----
static inline u32 ppc_a(u32 op, u32 frt, u32 fra, u32 frb, u32 frc, u32 xo) { return (op << 26) | (frt << 21) | (fra << 16) | (frb << 11) | (frc << 6) | (xo << 1); }
static inline void ppc_lfs(HdsPpcCode *c, u32 frt, s32 d, u32 ra) { ppc_put(c, ppc_d(48, frt, ra, (u32)d)); }
static inline void ppc_lfd(HdsPpcCode *c, u32 frt, s32 d, u32 ra) { ppc_put(c, ppc_d(50, frt, ra, (u32)d)); }
static inline void ppc_stfs(HdsPpcCode *c, u32 frs, s32 d, u32 ra) { ppc_put(c, ppc_d(52, frs, ra, (u32)d)); }
static inline void ppc_stfd(HdsPpcCode *c, u32 frs, s32 d, u32 ra) { ppc_put(c, ppc_d(54, frs, ra, (u32)d)); }
static inline void ppc_stfiwx(HdsPpcCode *c, u32 frs, u32 ra, u32 rb) { ppc_put(c, ppc_x(frs, ra, rb, 983, 0)); }
static inline void ppc_lfsx(HdsPpcCode *c, u32 frt, u32 ra, u32 rb) { ppc_put(c, ppc_x(frt, ra, rb, 535, 0)); }
static inline void ppc_lfdx(HdsPpcCode *c, u32 frt, u32 ra, u32 rb) { ppc_put(c, ppc_x(frt, ra, rb, 599, 0)); }
static inline void ppc_stfsx(HdsPpcCode *c, u32 frs, u32 ra, u32 rb) { ppc_put(c, ppc_x(frs, ra, rb, 663, 0)); }
static inline void ppc_stfdx(HdsPpcCode *c, u32 frs, u32 ra, u32 rb) { ppc_put(c, ppc_x(frs, ra, rb, 727, 0)); }
static inline void ppc_fadds(HdsPpcCode *c, u32 t, u32 a, u32 b) { ppc_put(c, ppc_a(59, t, a, b, 0, 21)); }
static inline void ppc_fsubs(HdsPpcCode *c, u32 t, u32 a, u32 b) { ppc_put(c, ppc_a(59, t, a, b, 0, 20)); }
static inline void ppc_fmuls(HdsPpcCode *c, u32 t, u32 a, u32 b) { ppc_put(c, ppc_a(59, t, a, 0, b, 25)); }
static inline void ppc_fdivs(HdsPpcCode *c, u32 t, u32 a, u32 b) { ppc_put(c, ppc_a(59, t, a, b, 0, 18)); }
static inline void ppc_fadd(HdsPpcCode *c, u32 t, u32 a, u32 b) { ppc_put(c, ppc_a(63, t, a, b, 0, 21)); }
static inline void ppc_fsub(HdsPpcCode *c, u32 t, u32 a, u32 b) { ppc_put(c, ppc_a(63, t, a, b, 0, 20)); }
static inline void ppc_fmul(HdsPpcCode *c, u32 t, u32 a, u32 b) { ppc_put(c, ppc_a(63, t, a, 0, b, 25)); }
static inline void ppc_fdiv(HdsPpcCode *c, u32 t, u32 a, u32 b) { ppc_put(c, ppc_a(63, t, a, b, 0, 18)); }
static inline void ppc_frsp(HdsPpcCode *c, u32 t, u32 b) { ppc_put(c, ppc_a(63, t, 0, b, 0, 12)); }
static inline void ppc_fctiw(HdsPpcCode *c, u32 t, u32 b) { ppc_put(c, ppc_a(63, t, 0, b, 0, 14)); }
static inline void ppc_fctiwz(HdsPpcCode *c, u32 t, u32 b) { ppc_put(c, ppc_a(63, t, 0, b, 0, 15)); }
static inline void ppc_fcfid(HdsPpcCode *c, u32 t, u32 b) { ppc_put(c, (63u << 26) | (t << 21) | (b << 11) | (846u << 1)); }
static inline void ppc_fneg(HdsPpcCode *c, u32 t, u32 b) { ppc_put(c, (63u << 26) | (t << 21) | (b << 11) | (40u << 1)); }
static inline void ppc_fabs(HdsPpcCode *c, u32 t, u32 b) { ppc_put(c, (63u << 26) | (t << 21) | (b << 11) | (264u << 1)); }
static inline void ppc_fnabs(HdsPpcCode *c, u32 t, u32 b) { ppc_put(c, (63u << 26) | (t << 21) | (b << 11) | (136u << 1)); }
static inline void ppc_fmr(HdsPpcCode *c, u32 t, u32 b) { ppc_put(c, (63u << 26) | (t << 21) | (b << 11) | (72u << 1)); }
static inline void ppc_fcmpu(HdsPpcCode *c, u32 cr, u32 a, u32 b) { ppc_put(c, (63u << 26) | (cr << 23) | (a << 16) | (b << 11)); }
static inline void ppc_mffs(HdsPpcCode *c, u32 t) { ppc_put(c, (63u << 26) | (t << 21) | (583u << 1)); }

// ---- Special registers and branches ----
static inline u32 ppc_spr(u32 spr) { return ((spr & 31) << 16) | ((spr >> 5) << 11); }
static inline void ppc_mflr(HdsPpcCode *c, u32 rt) { ppc_put(c, (31u << 26) | (rt << 21) | ppc_spr(8) | (339u << 1)); }
static inline void ppc_mtlr(HdsPpcCode *c, u32 rs) { ppc_put(c, (31u << 26) | (rs << 21) | ppc_spr(8) | (467u << 1)); }
static inline void ppc_mtctr(HdsPpcCode *c, u32 rs) { ppc_put(c, (31u << 26) | (rs << 21) | ppc_spr(9) | (467u << 1)); }
static inline void ppc_blr(HdsPpcCode *c) { ppc_put(c, 0x4E800020u); }
static inline void ppc_dcbt(HdsPpcCode *c, u32 ra, u32 rb) { ppc_put(c, (31u << 26) | (ra << 16) | (rb << 11) | (278u << 1)); }
static inline void ppc_bctr(HdsPpcCode *c) { ppc_put(c, 0x4E800420u); }
static inline void ppc_mfcr(HdsPpcCode *c, u32 rt) { ppc_put(c, 0x7C000026u | (rt << 21)); }
static inline void ppc_mtcrf(HdsPpcCode *c, u32 fxm, u32 rs) { ppc_put(c, 0x7C000120u | (rs << 21) | ((fxm & 0xFF) << 12)); }
static inline void ppc_bctrl(HdsPpcCode *c) { ppc_put(c, 0x4E800421u); }
static inline void ppc_nop(HdsPpcCode *c) { ppc_put(c, 0x60000000u); }

// Conditions on a CR field: BO 12 = branch if the bit is set, 4 = if clear.
enum { PPC_LT = 0, PPC_GT = 1, PPC_EQ = 2, PPC_UN = 3 };   // UN: unordered after fcmpu
// Conditional branch to be patched: returns the word index.
static inline u32 ppc_bc_fwd(HdsPpcCode *c, u32 bo, u32 cr, u32 bit)
{
    u32 at = c->pos;
    ppc_put(c, (16u << 26) | (bo << 21) | ((cr * 4 + bit) << 16));
    return at;
}
static inline u32 ppc_b_fwd(HdsPpcCode *c)
{
    u32 at = c->pos;
    ppc_put(c, 18u << 26);
    return at;
}
// Points the branch at word `at` to the current position.
// A target out of the branch's reach (bc: +-32 KB) sets c->overflow.
static inline void ppc_patch_here(HdsPpcCode *c, u32 at)
{
    s32 off = (s32)(c->pos - at) * 4;
    if (at >= c->cap) return;
    if ((c->buf[at] >> 26) == 16)
    {
        if (off < -32768 || off > 32767) c->overflow = 1;
        c->buf[at] = (c->buf[at] & ~0xFFFCu) | ((u32)off & 0xFFFCu);
    }
    else
        c->buf[at] = (c->buf[at] & ~0x03FFFFFCu) | ((u32)off & 0x03FFFFFCu);
}

// ---- Added for the ARM recompiler ----
static inline void ppc_addic(HdsPpcCode *c, u32 rt, u32 ra, s32 imm) { ppc_put(c, ppc_d(12, rt, ra, (u32)imm)); }
static inline void ppc_addic_(HdsPpcCode *c, u32 rt, u32 ra, s32 imm) { ppc_put(c, ppc_d(13, rt, ra, (u32)imm)); }   // addic.
static inline void ppc_add_(HdsPpcCode *c, u32 rt, u32 ra, u32 rb) { ppc_put(c, ppc_x(rt, ra, rb, 266, 1)); }       // add.
static inline void ppc_eqv(HdsPpcCode *c, u32 ra, u32 rs, u32 rb) { ppc_put(c, ppc_x(rs, ra, rb, 284, 0)); }
static inline void ppc_orc(HdsPpcCode *c, u32 ra, u32 rs, u32 rb) { ppc_put(c, ppc_x(rs, ra, rb, 412, 0)); }
static inline void ppc_cntlzw(HdsPpcCode *c, u32 ra, u32 rs) { ppc_put(c, ppc_x(rs, ra, 0, 26, 0)); }
static inline void ppc_rlwnm(HdsPpcCode *c, u32 ra, u32 rs, u32 rb, u32 mb, u32 me)
{
    ppc_put(c, (23u << 26) | (rs << 21) | (ra << 16) | (rb << 11) | (mb << 6) | (me << 1));
}
static inline void ppc_lwbrx(HdsPpcCode *c, u32 rt, u32 ra, u32 rb) { ppc_put(c, ppc_x(rt, ra, rb, 534, 0)); }
static inline void ppc_lhbrx(HdsPpcCode *c, u32 rt, u32 ra, u32 rb) { ppc_put(c, ppc_x(rt, ra, rb, 790, 0)); }
static inline void ppc_stwbrx(HdsPpcCode *c, u32 rs, u32 ra, u32 rb) { ppc_put(c, ppc_x(rs, ra, rb, 662, 0)); }
static inline void ppc_sthbrx(HdsPpcCode *c, u32 rs, u32 ra, u32 rb) { ppc_put(c, ppc_x(rs, ra, rb, 918, 0)); }
// Condition register logic on CR bits (0-31: field * 4 + PPC_LT/GT/EQ/UN).
static inline u32 ppc_xl(u32 bt, u32 ba, u32 bb, u32 xo) { return (19u << 26) | (bt << 21) | (ba << 16) | (bb << 11) | (xo << 1); }
static inline void ppc_crand(HdsPpcCode *c, u32 bt, u32 ba, u32 bb) { ppc_put(c, ppc_xl(bt, ba, bb, 257)); }
static inline void ppc_crandc(HdsPpcCode *c, u32 bt, u32 ba, u32 bb) { ppc_put(c, ppc_xl(bt, ba, bb, 129)); }
static inline void ppc_creqv(HdsPpcCode *c, u32 bt, u32 ba, u32 bb) { ppc_put(c, ppc_xl(bt, ba, bb, 289)); }
static inline void ppc_cror(HdsPpcCode *c, u32 bt, u32 ba, u32 bb) { ppc_put(c, ppc_xl(bt, ba, bb, 449)); }
static inline void ppc_crxor(HdsPpcCode *c, u32 bt, u32 ba, u32 bb) { ppc_put(c, ppc_xl(bt, ba, bb, 193)); }
static inline void ppc_crnor(HdsPpcCode *c, u32 bt, u32 ba, u32 bb) { ppc_put(c, ppc_xl(bt, ba, bb, 33)); }
static inline void ppc_crnot(HdsPpcCode *c, u32 bt, u32 ba) { ppc_crnor(c, bt, ba, ba); }
// One CR field to / from a GPR (fxm: 0x80 >> field).
static inline void ppc_mtocrf(HdsPpcCode *c, u32 fxm, u32 rs) { ppc_put(c, 0x7C100120u | (rs << 21) | ((fxm & 0xFF) << 12)); }
static inline void ppc_mfocrf(HdsPpcCode *c, u32 rt, u32 fxm) { ppc_put(c, 0x7C100026u | (rt << 21) | ((fxm & 0xFF) << 12)); }
// Branches with a known byte offset from this instruction.
static inline void ppc_b(HdsPpcCode *c, s32 off) { ppc_put(c, (18u << 26) | ((u32)off & 0x03FFFFFCu)); }
static inline void ppc_bl(HdsPpcCode *c, s32 off) { ppc_put(c, (18u << 26) | ((u32)off & 0x03FFFFFCu) | 1u); }
static inline void ppc_bc(HdsPpcCode *c, u32 bo, u32 bi, s32 off) { ppc_put(c, (16u << 26) | (bo << 21) | (bi << 16) | ((u32)off & 0xFFFCu)); }
static inline void ppc_isync(HdsPpcCode *c) { ppc_put(c, 0x4C00012Cu); }

// Loads any 64-bit constant (5 instructions at most).
void ppc_li64(HdsPpcCode *c, u32 rt, u64 v);
// Loads a 32-bit value zero-extended (lis/ori, then clears the upper half when needed).
void ppc_li32u(HdsPpcCode *c, u32 rt, u32 v);

#endif
