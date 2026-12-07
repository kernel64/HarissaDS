// HarissaDS - built-in replacement BIOS: the SWI functions done in C++ and the
// HLE trap handler. Used only when no BIOS dumps are given
// (hds_ds_set_bios_hle); the real dumps stay the default.
//
// The BIOS images (tools/hlebios/*.s, generated into hds_hle_bios_img.cpp)
// hold the vectors, the IRQ handler, the SWI dispatcher and the functions that
// wait for interrupts or call the game's callbacks; the others end in an HLE
// trap (HDS_ARM_HLE_TRAP_*) that the interpreter hands to hds_hle_bios_trap,
// which runs the function here on the CPU's registers, with memory through the
// CPU's bus (so the access times, I/O side effects and recompiler invalidation
// are those of the real loads and stores), then returns to the image's code.
//
// Written from GBATEK ("BIOS Function Summary", "BIOS Arithmetic Functions",
// "BIOS Decompression Functions", "BIOS Memory Copy", "BIOS Misc Functions",
// "BIOS Sound Functions", "BIOS Reset Functions"). The sound tables are
// computed by tools/gen_hle_bios.py (GetSineTable / GetPitchTable from GBATEK's
// definitions, GetVolumeTable from how the SDK's channel volume uses it):
// nothing comes from a BIOS dump. (Checked against the real BIOS's SWIs with a
// test program: sine and pitch identical; volume: the last entry before each
// divider change is 1 lower there, 3 of 724.)
// GPL-2.0-only.
#include "hds_ds.h"

#include <string.h>

#include "../common/hds_log.h"

// trap services besides the SWI numbers (tools/hlebios/common.inc)
#define HLE_RESET 0x100
#define HLE_BADSWI 0x101
#define HLE_EXC 0x110

static u32 rd8(HdsArm *c, u32 a) { return c->bus.read8(c, a, 0) & 0xFF; }
static u32 rd16(HdsArm *c, u32 a) { return c->bus.read16(c, a & ~1u, 0) & 0xFFFF; }
static u32 rd32(HdsArm *c, u32 a) { return c->bus.read32(c, a & ~3u, 0); }
static void wr8(HdsArm *c, u32 a, u32 v) { c->bus.write8(c, a, v & 0xFF, 0); }
static void wr16(HdsArm *c, u32 a, u32 v) { c->bus.write16(c, a & ~1u, v & 0xFFFF, 0); }
static void wr32(HdsArm *c, u32 a, u32 v) { c->bus.write32(c, a & ~3u, v, 0); }

// Internal time of the BIOS loop around the memory accesses (the bus charges those)
static void charge(HdsArm *c, u32 n) { c->cycles += (s64)n; }

// GBATEK: the NDS7 functions refuse to read a source in the BIOS (protected)
static int arm7_bios_src(const HdsArm *c, u32 src, u32 end)
{
    return c->arch == 4 && (src < HDS_BIOS7_SIZE || end < HDS_BIOS7_SIZE);
}

static int s_logged;   // messages about unusual BIOS use (limited)

static void note(const char *what, const HdsArm *c, u32 v)
{
    if (s_logged >= 32) return;
    s_logged++;
    HDS_WARN("[hlebios] ARM%d %s %Xh (lr %08Xh)", c->arch == 5 ? 9 : 7, what, v, c->r[14]);
}

// ---- 00h SoftReset ----
static void soft_reset(HdsArm *c)
{
    u32 i, base, svc, irq, sys, ret;
    if (c->arch == 5)
    {
        base = 0x00803E00u;   // GBATEK: the NDS9 one has DTCM at 800000h hard-coded
        svc = 0x00803FC0u; irq = 0x00803FA0u; sys = 0x00803EC0u;
        ret = rd32(c, 0x027FFE24u);
        hds_cp15_write(c, 1, 0, 0, 0x00012078u);
    }
    else
    {
        base = 0x0380FE00u;
        svc = 0x0380FFDCu; irq = 0x0380FFB0u; sys = 0x0380FF00u;
        ret = rd32(c, 0x027FFE34u);
    }
    for (i = 0; i < 0x200; i += 4) wr32(c, base + i, 0);
    hds_arm_set_banked(c, HDS_BANK_SVC, 13, svc);
    hds_arm_set_banked(c, HDS_BANK_SVC, 14, 0);
    hds_arm_set_banked(c, HDS_BANK_SVC, 16, 0);
    hds_arm_set_banked(c, HDS_BANK_IRQ, 13, irq);
    hds_arm_set_banked(c, HDS_BANK_IRQ, 14, 0);
    hds_arm_set_banked(c, HDS_BANK_IRQ, 16, 0);
    hds_arm_set_cpsr(c, HDS_MODE_SYS);
    for (i = 0; i < 13; i++) c->r[i] = 0;
    c->r[13] = sys;
    c->r[14] = ret;
    charge(c, 0x200);
    hds_arm_jump(c, ret, 1);
}

// ---- 09h Div: r0 / r1 -> r0 quotient, r1 remainder, r3 |quotient| ----
static void swi_div(HdsArm *c)
{
    s32 n = (s32)c->r[0], d = (s32)c->r[1], q, r;
    if (d == 0)
    {
        // the real one loops forever; this one returns (sign, numerator)
        note("Div by zero, numerator", c, (u32)n);
        q = n < 0 ? -1 : 1;
        r = n;
    }
    else if (n == (s32)0x80000000 && d == -1) { q = n; r = 0; }
    else { q = n / d; r = n % d; }
    c->r[0] = (u32)q;
    c->r[1] = (u32)r;
    c->r[3] = q < 0 ? (u32)0 - (u32)q : (u32)q;
    charge(c, 100);   // a software division, bit by bit
}

// ---- 0Dh Sqrt: r0 = floor(sqrt(r0)) ----
static void swi_sqrt(HdsArm *c)
{
    u32 v = c->r[0], res = 0, bit = 1u << 30;
    while (bit > v) bit >>= 2;
    while (bit)
    {
        if (v >= res + bit) { v -= res + bit; res = (res >> 1) + bit; }
        else res >>= 1;
        bit >>= 2;
    }
    c->r[0] = res;
    charge(c, 80);
}

// ---- 0Bh CpuSet: r0 source, r1 destination, r2 count (bits 0-20), fill (24), 32-bit (26) ----
static void cpu_set(HdsArm *c)
{
    u32 src = c->r[0], dst = c->r[1], n = c->r[2] & 0x1FFFFF, i, v;
    int fill = (c->r[2] >> 24) & 1, wide = (c->r[2] >> 26) & 1;
    u32 unit = wide ? 4 : 2;
    if (arm7_bios_src(c, src, src + (fill ? unit : n * unit))) return;
    if (wide)
    {
        src &= ~3u;
        dst &= ~3u;
        v = rd32(c, src);
        for (i = 0; i < n; i++)
        {
            if (!fill && i) v = rd32(c, src + i * 4);
            wr32(c, dst + i * 4, v);
        }
        // as the real one leaves them (LDMIA / STMIA with writeback)
        c->r[0] = fill ? src + 4 : src + n * 4;
        c->r[1] = dst + n * 4;
    }
    else
    {
        src &= ~1u;
        dst &= ~1u;
        v = rd16(c, src);
        for (i = 0; i < n; i++)
        {
            if (!fill && i) v = rd16(c, src + i * 2);
            wr16(c, dst + i * 2, v);
        }
    }
    charge(c, 20 + n * (fill ? 2 : 4));
}

// ---- 0Ch CpuFastSet: r0 source, r1 destination, r2 word count (bits 0-20), fill (24) ----
// Blocks of 8 words (LDMIA / STMIA r2-r9), then single words. GBATEK: the NDS
// does the 8-word blocks only for the first quarter of the count.
static void cpu_fast_set(HdsArm *c)
{
    u32 src = c->r[0] & ~3u, dst = c->r[1] & ~3u, n = c->r[2] & 0x1FFFFF, i = 0, k, v, blk[8];
    int fill = (c->r[2] >> 24) & 1;
    u32 fast = (n >> 2) & ~7u;
    if (arm7_bios_src(c, src, src + (fill ? 4 : n * 4))) return;
    if (fill)
    {
        v = rd32(c, src);
        for (i = 0; i < n; i++) wr32(c, dst + i * 4, v);
        c->r[1] = dst + n * 4;
        charge(c, 20 + fast / 4 + (n - fast) * 3);
        return;
    }
    for (; i < fast; i += 8)
    {
        for (k = 0; k < 8; k++) blk[k] = rd32(c, src + (i + k) * 4);
        for (k = 0; k < 8; k++) wr32(c, dst + (i + k) * 4, blk[k]);
    }
    for (; i < n; i++) wr32(c, dst + i * 4, rd32(c, src + i * 4));
    c->r[0] = src + n * 4;
    c->r[1] = dst + n * 4;
    charge(c, 20 + fast / 2 + (n - fast) * 4);
}

// ---- 0Eh GetCRC16: r0 start value, r1 address, r2 length (bytes) -> r0, r3 = last halfword ----
static void get_crc16(HdsArm *c)
{
    u32 crc = c->r[0] & 0xFFFF, a = c->r[1] & ~1u, n = c->r[2] & ~1u, i, h = 0;
    int b, j;
    for (i = 0; i < n; i += 2)
    {
        h = rd16(c, a + i);
        for (b = 0; b < 2; b++)
        {
            crc ^= (h >> (b * 8)) & 0xFF;
            for (j = 0; j < 8; j++) crc = (crc >> 1) ^ ((crc & 1) ? 0xA001u : 0);
        }
    }
    c->r[0] = crc;
    if (n) c->r[3] = h;
    charge(c, 20 + n * 12);
}

// ---- 10h BitUnPack: r0 source, r1 destination (words), r2 -> {u16 length, u8 source width,
// u8 destination width, u32 offset (bits 0-30) + zero flag (bit 31)} ----
static void bit_unpack(HdsArm *c)
{
    u32 src = c->r[0], dst = c->r[1] & ~3u, info = c->r[2];
    u32 len = rd16(c, info), sw = rd8(c, info + 2), dw = rd8(c, info + 3), off = rd32(c, info + 4);
    u32 i, bit, out = 0, outBit = 0, mask, v;
    int zero = (off >> 31) & 1;
    off &= 0x7FFFFFFFu;
    if ((sw != 1 && sw != 2 && sw != 4 && sw != 8) ||
        (dw != 1 && dw != 2 && dw != 4 && dw != 8 && dw != 16 && dw != 32))
    {
        note("BitUnPack with widths", c, sw << 8 | dw);
        return;
    }
    if (arm7_bios_src(c, src, src + len)) return;
    mask = (1u << sw) - 1;
    for (i = 0; i < len; i++)
    {
        u32 byte = rd8(c, src + i);
        for (bit = 0; bit < 8; bit += sw)
        {
            v = (byte >> bit) & mask;
            if (v || zero) v += off;
            out |= outBit < 32 ? v << outBit : 0;
            outBit += dw;
            if (outBit >= 32)
            {
                wr32(c, dst, out);
                dst += 4;
                out = 0;
                outBit = 0;
            }
        }
    }
    c->r[0] = src + len;
    c->r[1] = dst;
    charge(c, 20 + len * (8 / sw) * 6);
}

// ---- 11h LZ77UnCompReadNormalWrite8bit ("Wram"): r0 source, r1 destination ----
static void lz77_wram(HdsArm *c)
{
    u32 src = c->r[0], dst = c->r[1], left, flags, k, units = 0;
    if (arm7_bios_src(c, src, src + 4)) return;
    left = rd32(c, src) >> 8;
    src += 4;
    while ((s32)left > 0)
    {
        flags = rd8(c, src++);
        for (k = 0; k < 8 && (s32)left > 0; k++, flags <<= 1)
        {
            if (flags & 0x80)
            {
                u32 b0 = rd8(c, src), b1 = rd8(c, src + 1);
                u32 disp = ((b0 & 15) << 8 | b1) + 1, n = (b0 >> 4) + 3;
                src += 2;
                for (; n && (s32)left > 0; n--, left--, dst++) wr8(c, dst, rd8(c, dst - disp));
                units += 2;
            }
            else
            {
                wr8(c, dst++, rd8(c, src++));
                left--;
                units++;
            }
        }
    }
    c->r[0] = src;   // the real one leaves the end addresses
    c->r[1] = dst;
    charge(c, 20 + units * 10);
}

// ---- 14h RLUnCompReadNormalWrite8bit ("Wram"): r0 source, r1 destination ----
static void rl_wram(HdsArm *c)
{
    u32 src = c->r[0], dst = c->r[1], left, f, n, v, units = 0;
    if (arm7_bios_src(c, src, src + 4)) return;
    left = rd32(c, src) >> 8;
    src += 4;
    while ((s32)left > 0)
    {
        f = rd8(c, src++);
        if (f & 0x80)
        {
            n = (f & 0x7F) + 3;
            v = rd8(c, src++);
            for (; n && (s32)left > 0; n--, left--) wr8(c, dst++, v);
        }
        else
        {
            n = (f & 0x7F) + 1;
            for (; n && (s32)left > 0; n--, left--) wr8(c, dst++, rd8(c, src++));
        }
        units += n + 2;
    }
    c->r[0] = src;
    c->r[1] = dst;
    charge(c, 20 + units * 6);
}

// ---- 16h Diff8bitUnFilterWrite8bit, 18h Diff16bitUnFilter: r0 source (header), r1 destination ----
static void diff_unfilter(HdsArm *c, int wide)
{
    u32 src = c->r[0], dst = c->r[1], n, i, v = 0;
    n = rd32(c, src) >> 8;
    src += 4;
    if (wide)
    {
        for (i = 0; i < n; i += 2)
        {
            v = (v + rd16(c, src + i)) & 0xFFFF;
            wr16(c, dst + i, v);
        }
    }
    else
    {
        for (i = 0; i < n; i++)
        {
            v = (v + rd8(c, src + i)) & 0xFF;
            wr8(c, dst + i, v);
        }
    }
    c->r[0] = src + (wide ? (n + 1) & ~1u : n);
    c->r[1] = dst + (wide ? (n + 1) & ~1u : n);
    charge(c, 20 + n * 5);
}

// ---- 1Ah GetSineTable, 1Bh GetPitchTable, 1Ch GetVolumeTable: r0 = entry r0 ----
// Tables computed by tools/gen_hle_bios.py (formulas there); the index wraps.

void hds_hle_bios_swi(HdsArm *c, u32 n)
{
    switch (n)
    {
    case 0x00: soft_reset(c); break;
    case 0x09: swi_div(c); break;
    case 0x0B: cpu_set(c); break;
    case 0x0C: cpu_fast_set(c); break;
    case 0x0D: swi_sqrt(c); break;
    case 0x0E: get_crc16(c); break;
    case 0x0F: c->r[0] = 0; charge(c, 20); break;   // IsDebugger: a retail console (4 MB)
    case 0x10: bit_unpack(c); break;
    case 0x11: lz77_wram(c); break;
    case 0x14: rl_wram(c); break;
    case 0x16: diff_unfilter(c, 0); break;
    case 0x18: diff_unfilter(c, 1); break;
    case 0x1A: c->r[0] = hds_hle_sine_table[c->r[0] & 0x3F]; charge(c, 10); break;
    case 0x1B: c->r[0] = hds_hle_pitch_table[c->r[0] % 0x300]; charge(c, 10); break;
    case 0x1C: c->r[0] = hds_hle_volume_table[c->r[0] % 0x2D4]; charge(c, 10); break;
    case 0x1D:   // GetBootProcs: firmware boot procedures, none here
        note("GetBootProcs", c, 0);
        c->r[0] = c->r[1] = c->r[2] = 0;
        break;
    default: note("SWI without a C++ body", c, n); break;
    }
}

int hds_hle_bios_trap(HdsArm *c, u32 op)
{
    const HdsDs *ds = (const HdsDs *)c->sys;
    u32 pc = c->r[15] - 8, n = (((op >> 8) & 0xFFF) << 4) | (op & 15);
    if (!ds || !ds->hleBios) return 0;
    if (c->arch == 5 ? pc < 0xFFFF0000u : pc >= HDS_BIOS7_SIZE) return 0;
    if (n < 0x20) hds_hle_bios_swi(c, n);
    else if (n == HLE_BADSWI) note("SWI with no function", c, c->r[12]);
    else if (n == HLE_RESET) note("reset vector reached from", c, c->r[15]);
    else if (n >= HLE_EXC && n < HLE_EXC + 8) note("exception, vector", c, (n - HLE_EXC) * 4);
    else note("unknown trap", c, n);
    charge(c, 1);
    return 1;
}
