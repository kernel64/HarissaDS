// Wi-Fi hardware (core/ds/hds_wifi): register file and RAM access rules,
// POWCNT2 gating, the microsecond counter with its compare interrupt
// (W_IF bit 14 -> ARM7 IF bit 24), W_RANDOM, and a save state round trip
// with the counter running (both machines then run on identically).
// Expected values from GBATEK "DS Wireless Communications".
#include <stdlib.h>
#include <string.h>

#include "../../core/common/hds_endian.h"
#include "../../core/common/hds_test.h"
#include "../../core/ds/hds_ds.h"
#include "../../core/ds/hds_state.h"

// A cartridge whose two CPUs spin (b .)
static HdsDs *wifi_machine(int reset)
{
    u32 n = 0x1000;
    u8 *r = (u8 *)calloc(1, n);
    HdsDs *ds;
    if (!r) return 0;
    memcpy(r, "WIFITEST", 8);
    memcpy(r + 0x0C, "HDSW", 4);
    hds_store_le32(r + 0x20, 0x200);
    hds_store_le32(r + 0x24, 0x02000000);
    hds_store_le32(r + 0x28, 0x02000000);
    hds_store_le32(r + 0x2C, 4);
    hds_store_le32(r + 0x30, 0x400);
    hds_store_le32(r + 0x34, 0x02380000);
    hds_store_le32(r + 0x38, 0x02380000);
    hds_store_le32(r + 0x3C, 4);
    hds_store_le32(r + 0x200, 0xEAFFFFFEu);
    hds_store_le32(r + 0x400, 0xEAFFFFFEu);
    ds = hds_ds_create();
    if (ds && hds_ds_load_rom(ds, r, n)) { hds_ds_destroy(ds); ds = 0; }
    free(r);
    if (ds && reset) hds_ds_reset(ds, 1);
    return ds;
}

static u32 rd(HdsDs *ds, u32 reg) { return hds_wifi_read(ds, 0x04800000u + reg, 2); }
static void wr(HdsDs *ds, u32 reg, u32 v) { hds_wifi_write(ds, 0x04800000u + reg, v, 2); }
static u32 us_low(HdsDs *ds) { return rd(ds, 0x0F8) | (rd(ds, 0x0FA) << 16); }

void test_wifi(HdsTestContext *ctx)
{
    HdsDs *a = wifi_machine(1), *b = wifi_machine(0);
    u8 *s1 = 0, *s2 = 0;
    u32 n1 = 0, n2 = 0, c, r1, r2;
    int f;
    if (!a || !b) { HDS_CHECK(ctx, a && b); hds_ds_destroy(a); hds_ds_destroy(b); return; }

    // POWCNT2 bit 1 clear: the ports read 0 and ignore writes
    a->powcnt2 = 0;
    hds_wifi_powcnt(a);
    HDS_CHECK_EQ(ctx, rd(a, 0x000), 0);
    wr(a, 0x012, 0x4000);
    a->powcnt2 = 2;
    hds_wifi_powcnt(a);
    HDS_CHECK_EQ(ctx, rd(a, 0x012), 0);
    HDS_CHECK_EQ(ctx, rd(a, 0x000), 0xC340);   // W_ID
    HDS_CHECK_EQ(ctx, hds_wifi_read(a, 0x04801000, 2), 0xC340);   // mirror

    // Wi-Fi RAM: 32-bit accesses are two halfwords, 8-bit writes are ignored
    hds_wifi_write(a, 0x04804000, 0x12345678u, 4);
    HDS_CHECK_EQ(ctx, hds_wifi_read(a, 0x04804002, 2), 0x1234);
    hds_wifi_write(a, 0x04804000, 0xAA, 1);
    HDS_CHECK_EQ(ctx, hds_wifi_read(a, 0x04804000, 4), 0x12345678u);
    HDS_CHECK_EQ(ctx, hds_wifi_read(a, 0x04805FFE, 2), 0);

    // W_RANDOM moves with time
    r1 = rd(a, 0x044);
    hds_ds_run_frame(a);
    r2 = rd(a, 0x044);
    HDS_CHECK(ctx, r1 <= 0x7FF && r2 <= 0x7FF && r1 != r2);

    // microsecond counter, compare at 8192 us with W_IE bit 14
    wr(a, 0x036, 0);         // W_POWER_US: oscillator on
    wr(a, 0x012, 0x4000);
    wr(a, 0x0F8, 0); wr(a, 0x0FA, 0); wr(a, 0x0FC, 0); wr(a, 0x0FE, 0);
    wr(a, 0x0F0, 0x2000); wr(a, 0x0F2, 0); wr(a, 0x0F4, 0); wr(a, 0x0F6, 0);
    wr(a, 0x0EA, 1);         // W_US_COMPARECNT
    wr(a, 0x010, 0xFFFF);    // acknowledge everything so far
    a->io7.iflags &= ~HDS_IRQ_WIFI;
    wr(a, 0x0E8, 1);         // W_US_COUNTCNT: start
    HDS_CHECK_EQ(ctx, rd(a, 0x010) & 0x4000, 0);
    hds_ds_run_frame(a);     // ~16.7 ms
    c = us_low(a);
    HDS_CHECK(ctx, c > 16000 && c < 17500);
    HDS_CHECK(ctx, rd(a, 0x010) & 0x4000);
    HDS_CHECK(ctx, a->io7.iflags & HDS_IRQ_WIFI);
    wr(a, 0x010, 0x4000);
    HDS_CHECK_EQ(ctx, rd(a, 0x010) & 0x4000, 0);
    // stopped counter keeps its value
    wr(a, 0x0E8, 0);
    c = us_low(a);
    hds_ds_run_frame(a);
    HDS_CHECK_EQ(ctx, us_low(a), c);
    wr(a, 0x0E8, 1);
    wr(a, 0x0F0, 0xFC00);    // next compare in the future (64512 us)

    // state round trip with the counter running
    HDS_CHECK_EQ(ctx, hds_state_save(a, &s1, &n1), HDS_STATE_OK);
    HDS_CHECK_EQ(ctx, hds_state_load(b, s1, n1), HDS_STATE_OK);
    HDS_CHECK_EQ(ctx, hds_state_save(b, &s2, &n2), HDS_STATE_OK);
    HDS_CHECK(ctx, n1 == n2 && s1 && s2 && !memcmp(s1, s2, n1));
    HDS_CHECK(ctx, !memcmp(&a->wifi, &b->wifi, sizeof(HdsWifi)));
    for (f = 0; f < 4; f++)
    {
        hds_ds_run_frame(a);
        hds_ds_run_frame(b);
    }
    HDS_CHECK_EQ(ctx, us_low(a), us_low(b));
    HDS_CHECK(ctx, rd(b, 0x010) & 0x4000);   // the 64512 us compare matched after the load too
    HDS_CHECK(ctx, !memcmp(&a->wifi, &b->wifi, sizeof(HdsWifi)));
    HDS_CHECK_EQ(ctx, a->arm7.cycles, b->arm7.cycles);
    free(s1);
    free(s2);
    hds_ds_destroy(a);
    hds_ds_destroy(b);
}

u32 hds_dma_cost(HdsDs *ds, int cpu, u32 addr, int size, int seq);   // hds_bus.cpp

// WIFIWAITCNT (4000206h): ignored and read as 0 with the unit off; on, the Wi-Fi regions' access times
// follow it (GBATEK "DS Memory Control - Wifi Waitstates", melonDS 1.1 UpdateWifiTimings).
void test_wifi_waitcnt(HdsTestContext *ctx)
{
    HdsDs *ds = wifi_machine(1);
    if (!ds) { HDS_CHECK(ctx, 0); return; }
    HDS_CHECK_EQ(ctx, ds->wifiwaitcnt, 0x0030);   // direct boot
    hds_io_write(ds, 1, 0x04000304, 0, 2);       // unit off
    HDS_CHECK_EQ(ctx, hds_io_read(ds, 1, 0x04000206, 2), 0);
    hds_io_write(ds, 1, 0x04000206, 0x0005, 2);
    HDS_CHECK_EQ(ctx, ds->wifiwaitcnt, 0x0030);
    HDS_CHECK_EQ(ctx, hds_dma_cost(ds, 1, 0x04800000, 2, 0), hds_dma_cost(ds, 1, 0x04000000, 2, 0));
    hds_io_write(ds, 1, 0x04000304, 2, 2);       // unit on
    HDS_CHECK_EQ(ctx, hds_io_read(ds, 1, 0x04000206, 2), 0x0030);
    // 0030h: WS0 first 10, sequential 6; WS1 first 6 (bits 3-4 = 2), sequential 4 (bit 5)
    HDS_CHECK_EQ(ctx, hds_dma_cost(ds, 1, 0x04800000, 2, 0), 10);
    HDS_CHECK_EQ(ctx, hds_dma_cost(ds, 1, 0x04804000, 2, 1), 6);
    HDS_CHECK_EQ(ctx, hds_dma_cost(ds, 1, 0x04808000, 2, 0), 6);
    HDS_CHECK_EQ(ctx, hds_dma_cost(ds, 1, 0x0480C000, 2, 1), 4);
    HDS_CHECK_EQ(ctx, hds_dma_cost(ds, 1, 0x04800000, 4, 0), 16);
    HDS_CHECK_EQ(ctx, hds_dma_cost(ds, 1, 0x04808000, 4, 1), 8);
    hds_io_write(ds, 1, 0x04000206, 0x001F, 2);   // WS0 first 18, sequential 4; WS1 first 18, sequential 10
    HDS_CHECK_EQ(ctx, hds_dma_cost(ds, 1, 0x04800000, 2, 0), 18);
    HDS_CHECK_EQ(ctx, hds_dma_cost(ds, 1, 0x04800000, 2, 1), 4);
    HDS_CHECK_EQ(ctx, hds_dma_cost(ds, 1, 0x04808000, 2, 0), 18);
    HDS_CHECK_EQ(ctx, hds_dma_cost(ds, 1, 0x04808000, 2, 1), 10);
    HDS_CHECK_EQ(ctx, hds_dma_cost(ds, 1, 0x04810000, 2, 0), hds_dma_cost(ds, 1, 0x04000000, 2, 0));   // past the regions
    hds_ds_destroy(ds);
}
