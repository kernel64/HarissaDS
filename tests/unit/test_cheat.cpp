// Action Replay DS engine (core/cheat/hds_ards.cpp), semantics from GBATEK.
#include <stdlib.h>
#include <string.h>

#include "../../core/cheat/hds_ards.h"
#include "../../core/common/hds_endian.h"
#include "../../core/common/hds_test.h"
#include "../../core/ds/hds_ds.h"

static u32 w32(HdsDs *ds, u32 a) { return hds_load_le32(ds->mainRam + (a & (HDS_MAIN_RAM_SIZE - 1))); }

void test_cheat_ards(HdsTestContext *ctx)
{
    HdsDs *ds = hds_ds_create();
    HdsArdsList *l = (HdsArdsList *)calloc(1, sizeof(HdsArdsList));
    if (!ds || !l) { HDS_CHECK(ctx, 0); free(l); hds_ds_destroy(ds); return; }
    hds_vram_remap(ds);
    // hds_ds_create leaves main RAM as allocated (the reset clears it): zero
    // on the host, the heap's old contents on the console
    memset(ds->mainRam, 0, HDS_MAIN_RAM_SIZE);
    hds_store_le32(ds->mainRam + 0x200, 5);
    hds_store_le32(ds->mainRam + 0x500, 0x02000600);
    HDS_CHECK_EQ(ctx, hds_ards_parse(l,
        "Infinite things\n"
        "ABCD-12345678\n"
        "02000100 12345678\n"
        "52000200 00000005\n"       // IF word[2000200] == 5
        "12000102 0000BEEF\n"       //   half[2000102] = BEEF
        "D0000000 00000000\n"
        "52000200 00000006\n"       // IF word == 6: false
        "22000104 000000AA\n"       //   skipped
        "D0000000 00000000\n"
        "D5000000 00000001\n"       // datareg = 1
        "D3000000 02000300\n"       // offset = 2000300
        "C0000000 00000003\n"       // FOR 4 passes
        "D6000000 00000000\n"       //   word[offset] = datareg, offset += 4
        "D4000000 00000001\n"       //   datareg++
        "D2000000 00000000\n"       // NEXT, flush
        "E2000400 00000006\n"       // 6 parameter bytes to 2000400
        "44332211 00006655\n"
        "B2000500 00000000\n"       // offset = word[2000500]
        "00000010 AABBCCDD\n"       // word[offset + 10] = AABBCCDD
        "D2000000 00000000\n"), 18);
    hds_ards_run(ds, l);
    HDS_CHECK_EQ(ctx, w32(ds, 0x02000100), 0xBEEF5678u);   // the halfword write landed on bytes 2-3
    HDS_CHECK_EQ(ctx, ds->mainRam[0x104], 0);              // the false IF skipped it
    HDS_CHECK_EQ(ctx, w32(ds, 0x02000300), 1);
    HDS_CHECK_EQ(ctx, w32(ds, 0x02000304), 2);
    HDS_CHECK_EQ(ctx, w32(ds, 0x0200030C), 4);
    HDS_CHECK_EQ(ctx, w32(ds, 0x02000310), 0);              // exactly 4 passes
    HDS_CHECK_EQ(ctx, w32(ds, 0x02000400), 0x44332211u);
    HDS_CHECK_EQ(ctx, hds_load_le16(ds->mainRam + 0x404), 0x6655);
    HDS_CHECK_EQ(ctx, ds->mainRam[0x406], 0);
    HDS_CHECK_EQ(ctx, w32(ds, 0x02000610), 0xAABBCCDDu);
    free(l);
    hds_ds_destroy(ds);
}
