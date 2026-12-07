// HarissaDS - (from HarissaCube / Harissa64 V2) checksums.
//
// hds_crc32: CRC-32 (IEEE 802.3, the zlib polynomial): ROM identification.
// hds_crc16: the CRC-16 the DS uses (polynomial 0xA001 reflected, i.e. the
// "CRC-16/MODBUS" family with a caller-given start value): cartridge header
// (0x15E, start 0xFFFF), Nintendo logo (0x15C, start 0xFFFF), secure area
// (0x6C), firmware user settings and Wi-Fi blocks (GBATEK, "BIOS CRC16").
#ifndef HDS_CRC32_H
#define HDS_CRC32_H

#include "hds_types.h"

u32 hds_crc32(u32 crc, const u8 *data, size_t size);
u16 hds_crc16(u16 start, const u8 *data, size_t size);

#endif
