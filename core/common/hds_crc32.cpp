#include "hds_crc32.h"

// Bitwise reference implementation (reflected polynomial 0xEDB88320). Only
// used on small buffers at ROM load, so no table.
u32 hds_crc32(u32 crc, const u8 *data, size_t size)
{
    size_t i;
    int bit;
    crc = ~crc;
    for (i = 0; i < size; i++)
    {
        crc ^= data[i];
        for (bit = 0; bit < 8; bit++)
            crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
    }
    return ~crc;
}

// Reflected polynomial 0xA001 (x^16 + x^15 + x^2 + 1), no final xor: the DS
// BIOS GetCRC16 function. Bitwise, small buffers only.
u16 hds_crc16(u16 start, const u8 *data, size_t size)
{
    u32 crc = start;
    size_t i;
    int bit;
    for (i = 0; i < size; i++)
    {
        crc ^= data[i];
        for (bit = 0; bit < 8; bit++)
            crc = (crc >> 1) ^ (0xA001u & (0u - (crc & 1u)));
    }
    return (u16)crc;
}
