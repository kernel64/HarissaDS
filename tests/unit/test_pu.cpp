// ARM9 protection unit map and cache timing (hds_cp15.cpp, hds_bus.cpp):
// region size / base decoding, priority of higher regions, enable bits, the
// reference's incremental updates, the fetch timing latch, bus costs.
#include "unit_tests.h"

#include <stdlib.h>
#include <string.h>

#include "../../core/arm/hds_arm.h"
#include "../../core/ds/hds_ds.h"

static u32 pu_fetch(HdsArm *cpu, u32 addr, int seq)
{
    (void)cpu;
    (void)addr;
    (void)seq;
    return 0;
}

static u32 pu_code(HdsArm *cpu, u32 addr, int branch)
{
    (void)cpu;
    (void)addr;
    (void)branch;
    return 0;
}

static void pu_cpu(HdsArm *cpu, u8 *map)
{
    memset(cpu, 0, sizeof(*cpu));
    cpu->bus.fetch32 = pu_fetch;
    cpu->bus.fetch16 = pu_fetch;
    cpu->bus.codeCost = pu_code;   // the refill fetches of hds_arm_jump
    cpu->puMap = map;
    hds_arm_reset(cpu, 5, 0);
}

static void cp15(HdsArm *c, u32 cn, u32 cm, u32 op2, u32 v) { hds_cp15_write(c, cn, cm, op2, v); }

static u8 at(const HdsArm *c, u32 addr) { return c->puMap[addr >> 12]; }

void test_arm_pu_map(HdsTestContext *ctx)
{
    u8 *map = (u8 *)calloc(1, HDS_PU_PAGES);
    HdsArm c;
    if (!map)
    {
        HDS_CHECK(ctx, 0);
        return;
    }
    pu_cpu(&c, map);
    // reset: PU and caches off
    HDS_CHECK_EQ(ctx, at(&c, 0x02000000), 0);
    HDS_CHECK(ctx, c.puMap == map);

    // PU off, caches enabled: everything cached
    cp15(&c, 1, 0, 0, c.cp15.control | 0x1004);
    HDS_CHECK_EQ(ctx, at(&c, 0x00000000), HDS_PU_DCACHE | HDS_PU_ICACHE);
    HDS_CHECK_EQ(ctx, at(&c, 0xFFFFF000), HDS_PU_DCACHE | HDS_PU_ICACHE);
    cp15(&c, 1, 0, 0, c.cp15.control & ~0x1000u);
    HDS_CHECK_EQ(ctx, at(&c, 0x04000000), HDS_PU_DCACHE);

    // regions: 0 = 4 GB background (not cacheable), 1 = main RAM 4 MB, 2 =
    // 4 KB (size field 5 < 11: clamped to 4 KB) at 0x02101000
    cp15(&c, 6, 0, 0, 0x0000003F);
    cp15(&c, 6, 1, 0, 0x0200002B);
    cp15(&c, 6, 2, 0, 0x0210100Bu);
    cp15(&c, 2, 0, 0, 0x02);   // data cacheable: region 1
    cp15(&c, 2, 0, 1, 0x06);   // code cacheable: regions 1, 2
    cp15(&c, 1, 0, 0, c.cp15.control | 0x1005);   // PU + D + I
    HDS_CHECK_EQ(ctx, at(&c, 0x01FFF000), 0);
    HDS_CHECK_EQ(ctx, at(&c, 0x02000000), HDS_PU_DCACHE | HDS_PU_ICACHE);
    HDS_CHECK_EQ(ctx, at(&c, 0x023FF000), HDS_PU_DCACHE | HDS_PU_ICACHE);
    HDS_CHECK_EQ(ctx, at(&c, 0x02400000), 0);
    // region 2 wins over region 1 on its page only (code cacheable, data not)
    HDS_CHECK_EQ(ctx, at(&c, 0x02101000), HDS_PU_ICACHE);
    HDS_CHECK_EQ(ctx, at(&c, 0x02100000), HDS_PU_DCACHE | HDS_PU_ICACHE);
    HDS_CHECK_EQ(ctx, at(&c, 0x02102000), HDS_PU_DCACHE | HDS_PU_ICACHE);

    // the reference's incremental update: changing region 1's data bit
    // rewrites region 1's pages only, over region 2's page
    cp15(&c, 2, 0, 0, 0x00);
    cp15(&c, 2, 0, 0, 0x02);
    HDS_CHECK_EQ(ctx, at(&c, 0x02101000), HDS_PU_DCACHE | HDS_PU_ICACHE);
    // a region write rebuilds everything: region 2 wins again
    cp15(&c, 6, 2, 0, c.cp15.region[2]);
    HDS_CHECK_EQ(ctx, at(&c, 0x02101000), HDS_PU_ICACHE);
    // a disabled region does not apply
    cp15(&c, 6, 2, 0, c.cp15.region[2] & ~1u);
    HDS_CHECK_EQ(ctx, at(&c, 0x02101000), HDS_PU_DCACHE | HDS_PU_ICACHE);
    // cache enable bits cleared with the PU on: the regions lose their cache bits
    cp15(&c, 1, 0, 0, c.cp15.control & ~0x1004u);
    HDS_CHECK_EQ(ctx, at(&c, 0x02000000), 0);
    cp15(&c, 1, 0, 0, c.cp15.control | 0x0004);
    HDS_CHECK_EQ(ctx, at(&c, 0x02000000), HDS_PU_DCACHE);
    // 4 GB region with base bits: aligned to 0
    cp15(&c, 6, 0, 0, 0x8000003F);
    cp15(&c, 2, 0, 0, 0x03);
    HDS_CHECK_EQ(ctx, at(&c, 0x00000000), HDS_PU_DCACHE);
    HDS_CHECK_EQ(ctx, at(&c, 0xFFFFF000), HDS_PU_DCACHE);

    // fetch timing latch: set by jumps, from the target's page; rebuilt from r15
    cp15(&c, 1, 0, 0, c.cp15.control | 0x1000);
    hds_arm_jump(&c, 0x02000100, 0);
    HDS_CHECK_EQ(ctx, c.codeCached, 1);
    hds_arm_jump(&c, 0x01000000, 0);
    HDS_CHECK_EQ(ctx, c.codeCached, 0);
    c.r[15] = 0x02000108;
    hds_cp15_pu_rebuild(&c);
    HDS_CHECK_EQ(ctx, c.codeCached, 1);
    free(map);
}

// Bus costs with the caches: main RAM data 3 (sequential 32-bit 1) instead
// of the bus timings, TCM unchanged; I-cached fetch 3 after a jump or at a
// 32-byte line, else 1. (ARM9 data time goes to dataCycles, the fetch time
// comes from codeCost.)
void test_ds_cache_timing(HdsTestContext *ctx)
{
    HdsDs *ds = hds_ds_create();
    HdsArm *c;
    s64 t;
    if (!ds)
    {
        HDS_CHECK(ctx, 0);
        return;
    }
    hds_ds_reset(ds, 0);
    c = &ds->arm9;
    t = c->dataCycles;
    c->bus.read32(c, 0x02000000, 0);
    HDS_CHECK_EQ(ctx, c->dataCycles - t, 20);   // uncached main RAM N32
    hds_cp15_write(c, 6, 1, 0, 0x0200002B);
    hds_cp15_write(c, 2, 0, 0, 0x02);
    hds_cp15_write(c, 2, 0, 1, 0x02);
    hds_cp15_write(c, 1, 0, 0, c->cp15.control | 0x1005);
    t = c->dataCycles;
    c->bus.read32(c, 0x02000000, 0);
    HDS_CHECK_EQ(ctx, c->dataCycles - t, 3);
    t = c->dataCycles;
    c->bus.read32(c, 0x02000004, 1);
    HDS_CHECK_EQ(ctx, c->dataCycles - t, 1);
    t = c->dataCycles;
    c->bus.write16(c, 0x02000000, 0, 0);
    HDS_CHECK_EQ(ctx, c->dataCycles - t, 3);
    t = c->dataCycles;
    c->bus.read32(c, 0x04000000, 0);
    HDS_CHECK_EQ(ctx, c->dataCycles - t, 8);   // I/O: no region there, uncached
    hds_arm_jump(c, 0x02000104, 0);       // cached code
    HDS_CHECK_EQ(ctx, c->bus.codeCost(c, 0x02000104, 1), 3);   // after a jump
    HDS_CHECK_EQ(ctx, c->bus.codeCost(c, 0x02000108, 0), 1);
    HDS_CHECK_EQ(ctx, c->bus.codeCost(c, 0x02000120, 0), 3);   // line start
    t = c->cycles;
    c->bus.fetch32(c, 0x02000108, 1);     // fetches only read
    HDS_CHECK_EQ(ctx, c->cycles - t, 0);
    hds_ds_destroy(ds);
}
