// HDS_JIT_OPT_MATHREGS on the whole machine: an ARM9 program that drives the
// maths unit (word and halfword stores to the parameters and controls in every
// mode, zero denominators, results and controls read right after a start,
// while busy, at and after the end, busy polling loops, reads the thunks leave
// to the bus: bytes, other halfwords, LDM) runs on two systems, one
// interpreted and one recompiled; after every frame (or slice) both must
// agree: ARM9 state and counts, the maths unit with its busy ends, and a log
// of every value read, written to main RAM. Exact and math-instant timing,
// frames chained (slice ends in place) or one slice at a time, and a DTCM
// over the registers (then the bus path). Skipped where the recompiler cannot
// run.
#include "unit_tests.h"

#include <stdlib.h>
#include <string.h>

#include "../../core/common/hds_endian.h"
#include "../../core/common/hds_log.h"
#include "../../core/ds/hds_ds.h"
#include "../../core/jit/hds_jit.h"

#define TM_CODE 0x02000000u
#define TM_LOG 0x02100000u
#define TM_LOGBYTES 0x40000u

static u32 tm_rand(u32 *s)
{
    *s ^= *s << 13;
    *s ^= *s >> 17;
    *s ^= *s << 5;
    return *s;
}

// rd = v with MOV / ORR of its bytes
static u32 tm_mov32(u32 *code, u32 n, u32 rd, u32 v)
{
    u32 k;
    for (k = 0; k < 4; k++)
    {
        u32 b = (v >> (8 * k)) & 0xFF, rot = ((32 - 8 * k) % 32) / 2;
        code[n++] = (k ? 0xE3800000u | (rd << 16) : 0xE3A00000u) | (rd << 12) | (rot << 8) | b;
    }
    return n;
}

// r11 = 4000280h, r10 the log (at `log`, wrapped by `wrap`: a BIC r10, r10,
// #bit), r0-r3 values (r0 a congruential sequence), r12 = 0. Also used by
// test_jit's maths model runs.
u32 hds_test_math_program(u32 *code, u32 seed, u32 nops, u32 log, u32 wrap)
{
    static const u32 wordOff[6] = { 0x10, 0x14, 0x18, 0x1C, 0x38, 0x3C };
    u32 n = 0, loop, i;
    n = tm_mov32(code, n, 11, 0x04000280u);
    n = tm_mov32(code, n, 10, log);
    n = tm_mov32(code, n, 4, 1103515245u);
    n = tm_mov32(code, n, 5, 12345u);
    n = tm_mov32(code, n, 0, seed | 1);
    code[n++] = 0xE3A0C000u;   // mov r12, #0
    loop = n;
    for (i = 0; i < nops; i++)
    {
        u32 r = tm_rand(&seed), rt = r & 3, k = (r >> 2) % 16, off;
        if (((r >> 8) & 7) == 0) rt = 12;   // a zero (denominators)
        switch (k)
        {
        case 0: case 1: case 2:   // a parameter word
            code[n++] = 0xE5800000u | (11u << 16) | (rt << 12) | wordOff[(r >> 12) % 6];
            break;
        case 3:   // DIVCNT / SQRTCNT halfword (any mode)
            code[n++] = 0xE1C000B0u | (11u << 16) | (rt << 12) | (((r >> 12) & 1) ? 0x300u : 0);
            break;
        case 4:   // a control or parameter as a word, or a parameter halfword
            off = (r >> 12) & 1 ? ((r >> 13) & 1 ? 0x30u : 0u) : 0x10u + 2 * ((r >> 14) & 7);
            if ((r >> 12) & 1) code[n++] = 0xE5800000u | (11u << 16) | (rt << 12) | off;
            else code[n++] = 0xE1C000B0u | (11u << 16) | (rt << 12) | ((off >> 4) << 8) | (off & 15);
            break;
        case 5: case 6: case 7: case 8:   // a word read (any of the 16), logged
            code[n++] = 0xE5900000u | (11u << 16) | (6u << 12) | (((r >> 12) & 15) * 4);
            code[n++] = 0xE48A6004u;   // str r6, [r10], #4
            break;
        case 9: case 10:   // a control halfword read, logged
            code[n++] = 0xE1D000B0u | (11u << 16) | (6u << 12) | (((r >> 12) & 1) ? 0x300u : 0);
            code[n++] = 0xE48A6004u;
            break;
        case 11:   // through the bus: another halfword, a byte, a byte store, LDM of the results
            off = ((r >> 12) & 31) * 2;
            switch ((r >> 17) & 3)
            {
            case 0: code[n++] = 0xE1D000B0u | (11u << 16) | (6u << 12) | ((off >> 4) << 8) | (off & 15); break;
            case 1: code[n++] = 0xE5D00000u | (11u << 16) | (6u << 12) | (off + ((r >> 22) & 1)); break;
            case 2: code[n++] = 0xE5C00000u | (11u << 16) | (rt << 12) | (off & 0x3E); break;
            default:
                code[n++] = 0xE28B9020u;   // add r9, r11, #20h
                code[n++] = 0xE89900C0u;   // ldmia r9, {r6, r7}
                code[n++] = 0xE48A7004u;   // str r7, [r10], #4
                break;
            }
            code[n++] = 0xE48A6004u;
            break;
        case 12:   // wait while the divider or the square root is busy
            code[n++] = 0xE1D070B0u | (11u << 16) | (((r >> 12) & 1) ? 0x300u : 0);   // ldrh r7, [r11, #0 / 30h]
            code[n++] = 0xE3170902u;   // tst r7, #8000h
            code[n++] = 0x1AFFFFFCu;   // bne back
            code[n++] = 0xE48A7004u;
            break;
        default:   // a delay of 1-24 instructions
        {
            u32 d = 1 + (r >> 12) % 24, q;
            for (q = 0; q < d; q++) code[n++] = 0xE2866001u;   // add r6, r6, #1
            break;
        }
        }
    }
    code[n++] = 0xE0205490u;   // mla r0, r0, r4, r5 (r0 = r0 * r4 + r5)
    code[n++] = 0xE0201000u | (13u << 7) | (3u << 5);   // eor r1, r0, r0, ror #13
    code[n++] = 0xE20020FFu;   // and r2, r0, #FFh
    code[n++] = 0xE1A03A20u;   // mov r3, r0, lsr #20
    code[n++] = wrap;   // the log wraps
    code[n] = 0xEA000000u | ((loop - n - 2) & 0xFFFFFF);   // b loop
    return n + 1;
}

static void tm_setup(HdsDs *ds, const u32 *code, u32 n, int instant, int dtcm)
{
    u32 i;
    hds_ds_reset(ds, 0);
    hds_ds_set_math_instant(ds, instant);
    for (i = 0; i < n; i++) hds_store_le32(ds->mainRam + i * 4, code[i]);
    ds->arm7.halted = 1;   // (no interrupt enabled: it stays so)
    if (dtcm)
    {
        // DTCM at 4000000h (16 KB) over the registers: plain memory there, the bus path
        hds_cp15_write(&ds->arm9, 9, 1, 0, 0x0400000A);
        hds_cp15_write(&ds->arm9, 1, 0, 0, ds->arm9.cp15.control | 0x10000);
    }
    hds_arm_jump(&ds->arm9, TM_CODE, 0);
}

static int tm_same(const HdsDs *a, const HdsDs *b)
{
    const HdsArm *x = &a->arm9, *y = &b->arm9;
    return !memcmp(x->r, y->r, sizeof(x->r)) && x->cpsr == y->cpsr && x->cycles == y->cycles &&
           x->instructions == y->instructions && a->divCnt == b->divCnt && a->sqrtCnt == b->sqrtCnt &&
           a->divNumer == b->divNumer && a->divDenom == b->divDenom && a->divResult == b->divResult &&
           a->divRem == b->divRem && a->sqrtParam == b->sqrtParam && a->sqrtResult == b->sqrtResult &&
           a->evTime[HDS_EV_DIV] == b->evTime[HDS_EV_DIV] && a->evTime[HDS_EV_SQRT] == b->evTime[HDS_EV_SQRT] &&
           a->now == b->now && !memcmp(a->mainRam + (TM_LOG - TM_CODE), b->mainRam + (TM_LOG - TM_CODE), TM_LOGBYTES) &&
           !memcmp(a->dtcm, b->dtcm, sizeof(a->dtcm));
}

static u64 s_tmWrites;   // stores the recompiled CPU sent to mathWrite

// One program on both systems for `frames` frames (slices: one slice at a time
// until each frame ends). Returns 1 when they agree after every step.
static int tm_run(HdsTestContext *ctx, HdsDs *ref, HdsDs *jit, u32 mask, u32 seed, u32 nops, int frames, int slices,
                  int instant, int dtcm)
{
    static u32 code[8192];
    u32 n = hds_test_math_program(code, seed, nops, TM_LOG, 0xE3CAA701u);   // bic r10, r10, #40000h
    int f, ok = 1;
    HdsJitStats st;
    u64 w0;
    hds_ds_jit_set_options(jit, mask);
    hds_jit_get_stats(&jit->arm9, &st);
    w0 = st.mathWrites;   // (the counts since attach)
    tm_setup(ref, code, n, instant, dtcm);
    tm_setup(jit, code, n, instant, dtcm);
    hds_ds_jit_flush(jit);
    for (f = 0; f < frames && ok; f++)
    {
        if (!slices)
        {
            hds_ds_run_frame(ref);
            hds_ds_run_frame(jit);
            ok = tm_same(ref, jit);
        }
        else
        {
            int dr = 0, dj = 0;
            while (ok && !dr)
            {
                dr = hds_ds_run_slice(ref);
                dj = hds_ds_run_slice(jit);
                ok = dr == dj && tm_same(ref, jit);
            }
        }
    }
    if (!ok)
        HDS_WARN("jit math differs (seed %u, mask %X, %s%s%s, frame %d): pc %08X/%08X cycles %lld/%lld insns %llu/%llu "
                 "divcnt %X/%X sqrtcnt %X/%X", seed, mask, slices ? "slices" : "frames", instant ? ", instant" : "",
                 dtcm ? ", dtcm" : "", f, ref->arm9.r[15], jit->arm9.r[15], (long long)ref->arm9.cycles,
                 (long long)jit->arm9.cycles, (unsigned long long)ref->arm9.instructions,
                 (unsigned long long)jit->arm9.instructions, ref->divCnt, jit->divCnt, ref->sqrtCnt, jit->sqrtCnt);
    HDS_CHECK(ctx, ok);
    hds_jit_get_stats(&jit->arm9, &st);
    s_tmWrites += st.mathWrites - w0;
    return ok;
}

void test_jit_math(HdsTestContext *ctx)
{
    HdsDs *ref, *jit;
    u32 seed = 2026, k, base = HDS_DS_JIT_DEFAULT & ~HDS_DS_JIT_MATHREGS;   // (the bit off first, whatever the default)
    if (!hds_jit_available())
    {
        HDS_CHECK(ctx, 1);
        return;
    }
    ref = hds_ds_create();
    jit = hds_ds_create();
    if (!ref || !jit || hds_ds_jit_enable(jit, 2u << 20, 0))
    {
        // (no code memory left for a second machine, e.g. the console player's: skipped)
        HDS_CHECK(ctx, ref != 0 && jit != 0);
        HDS_WARN("jit math: no recompiler for a test machine, skipped");
        hds_ds_destroy(ref);
        hds_ds_destroy(jit);
        return;
    }
    // the bit off (the bus everywhere), then on
    s_tmWrites = 0;
    tm_run(ctx, ref, jit, base, 7, 120, 2, 0, 0, 0);
    HDS_CHECK(ctx, s_tmWrites == 0);
    for (k = 0; k < 10; k++)
    {
        u32 s = tm_rand(&seed), mask = base | HDS_DS_JIT_MATHREGS;
        if (!tm_run(ctx, ref, jit, mask, s, 40 + s % 200, 2, (int)(k % 3 == 2), (int)(k & 1), 0)) break;
    }
    HDS_CHECK(ctx, s_tmWrites > 0);
    // without the slice end in place / chaining, and with a DTCM over the registers
    tm_run(ctx, ref, jit, (base & ~(HDS_DS_JIT_INPLACE | HDS_DS_JIT_INPLACEGEN)) | HDS_DS_JIT_MATHREGS, 99, 150, 2, 0, 0, 0);
    s_tmWrites = 0;
    tm_run(ctx, ref, jit, base | HDS_DS_JIT_MATHREGS, 1234, 150, 2, 0, 0, 1);
    HDS_CHECK(ctx, s_tmWrites == 0);
    hds_ds_destroy(ref);
    hds_ds_destroy(jit);
}
