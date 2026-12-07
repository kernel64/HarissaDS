#include "hds_hash.h"

u64 hds_fnv1a64(u64 h, const void *data, size_t size)
{
    const u8 *p = (const u8 *)data;
    size_t i;
    for (i = 0; i < size; i++)
    {
        h ^= p[i];
        h *= 0x100000001B3ull;
    }
    return h;
}
