// HarissaDS - FNV-1a 64-bit hash (offset basis 0xCBF29CE484222325, prime
// 0x100000001B3). Used for the per-frame traces: the reference oracle
// (mdsoracle --hash fnv) computes the same, so traces compare line by line.
#ifndef HDS_HASH_H
#define HDS_HASH_H

#include "hds_types.h"

#define HDS_FNV_BASIS 0xCBF29CE484222325ull

// Continues a hash: start with HDS_FNV_BASIS.
u64 hds_fnv1a64(u64 h, const void *data, size_t size);

#endif
