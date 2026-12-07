// The cartridge header parser (core/cart/hds_header.cpp), on a synthetic
// header (no Nintendo data: the logo area is left zero, its CRC field set).
#include <string.h>

#include "../../core/cart/hds_header.h"
#include "../../core/common/hds_crc32.h"
#include "../../core/common/hds_endian.h"
#include "../../core/common/hds_test.h"

void test_header(HdsTestContext *ctx)
{
    static u8 rom[HDS_HEADER_SIZE];
    HdsCartHeader h;
    memset(rom, 0, sizeof(rom));
    memcpy(rom, "HARISSATEST", 11);
    memcpy(rom + 0x0C, "HDST", 4);
    memcpy(rom + 0x10, "01", 2);
    rom[0x14] = 7;                                 // 16 MB chip
    hds_store_le32(rom + 0x020, 0x4000);           // ARM9 binary
    hds_store_le32(rom + 0x024, 0x02000800);
    hds_store_le32(rom + 0x028, 0x02000000);
    hds_store_le32(rom + 0x02C, 0x1234);
    hds_store_le32(rom + 0x030, 0x8000);           // ARM7 binary
    hds_store_le32(rom + 0x034, 0x037F8000);
    hds_store_le32(rom + 0x038, 0x037F8000);
    hds_store_le32(rom + 0x03C, 0x400);
    hds_store_le16(rom + 0x15C, HDS_LOGO_CRC);
    hds_store_le16(rom + 0x15E, hds_crc16(0xFFFF, rom, 0x15E));

    HDS_CHECK_EQ(ctx, hds_header_parse(&h, rom, sizeof(rom)), 0);
    HDS_CHECK(ctx, !strcmp(h.title, "HARISSATEST"));
    HDS_CHECK(ctx, !strcmp(h.gameCode, "HDST"));
    HDS_CHECK(ctx, !strcmp(h.makerCode, "01"));
    HDS_CHECK_EQ(ctx, h.capacity, 7);
    HDS_CHECK_EQ(ctx, h.arm9.romOffset, 0x4000);
    HDS_CHECK_EQ(ctx, h.arm9.entry, 0x02000800);
    HDS_CHECK_EQ(ctx, h.arm9.size, 0x1234);
    HDS_CHECK_EQ(ctx, h.arm7.ramAddress, 0x037F8000);
    HDS_CHECK_EQ(ctx, h.logoCrc, HDS_LOGO_CRC);
    HDS_CHECK(ctx, hds_header_valid(&h));
    HDS_CHECK(ctx, hds_header_logo_ok(&h));

    // Another logo CRC with a matching header CRC (as in rockwrestler): valid, no BIOS boot.
    hds_store_le16(rom + 0x15C, 0x9E1A);
    hds_store_le16(rom + 0x15E, hds_crc16(0xFFFF, rom, 0x15E));
    HDS_CHECK_EQ(ctx, hds_header_parse(&h, rom, sizeof(rom)), 0);
    HDS_CHECK(ctx, hds_header_valid(&h));
    HDS_CHECK(ctx, !hds_header_logo_ok(&h));

    rom[0x20] ^= 1;                                // corrupt: header CRC no longer matches
    HDS_CHECK_EQ(ctx, hds_header_parse(&h, rom, sizeof(rom)), 0);
    HDS_CHECK(ctx, !hds_header_valid(&h));
    HDS_CHECK_EQ(ctx, hds_header_parse(&h, rom, 0x100), -1);   // truncated
}
