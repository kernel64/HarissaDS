// HarissaDS - (from HarissaCube / Harissa64 V2) endian-aware memory access.
//
// The DS (ARM946E-S and ARM7TDMI) is little-endian. Guest memory (main RAM,
// WRAM, VRAM, palettes, OAM, the TCMs, the cartridge ROM...) is stored in the
// core as plain byte arrays in DS byte order, so a guest byte address is a
// host byte offset on every target and a memory dump is byte-identical to
// the hardware's (and to the reference emulator's). All multi-byte guest
// accesses go through the hds_*_le helpers below; no raw casts of guest
// memory pointers anywhere else. On the big-endian hosts (Xbox 360, ppc64
// under QEMU) they compile to byte-reversed loads and stores (lhbrx/lwbrx,
// sthbrx/stwbrx).
//
// The hds_*_be helpers are for host-side files that are big-endian by
// format (save states, PNG).
//
// Two implementations of each:
//  - the reference one (hds_ref_*) assembles bytes one by one and is correct
//    on any host;
//  - the fast one uses a native access plus a byte swap where needed.
// Unit tests check that both agree.
#ifndef HDS_ENDIAN_H
#define HDS_ENDIAN_H

#include <string.h>
#include "hds_types.h"

// ---- Byte swaps ----
static HDS_INLINE u16 hds_bswap16(u16 v) { return (u16)((v >> 8) | (v << 8)); }
static HDS_INLINE u32 hds_bswap32(u32 v)
{
    return (v >> 24) | ((v >> 8) & 0x0000FF00u) | ((v << 8) & 0x00FF0000u) | (v << 24);
}
static HDS_INLINE u64 hds_bswap64(u64 v)
{
    return ((u64)hds_bswap32((u32)v) << 32) | hds_bswap32((u32)(v >> 32));
}

// ---- Reference implementation (byte by byte) ----
static HDS_INLINE u16 hds_ref_load_le16(const u8 *p) { return (u16)(p[0] | (p[1] << 8)); }
static HDS_INLINE u32 hds_ref_load_le32(const u8 *p)
{
    return (u32)p[0] | ((u32)p[1] << 8) | ((u32)p[2] << 16) | ((u32)p[3] << 24);
}
static HDS_INLINE u64 hds_ref_load_le64(const u8 *p)
{
    return (u64)hds_ref_load_le32(p) | ((u64)hds_ref_load_le32(p + 4) << 32);
}
static HDS_INLINE void hds_ref_store_le16(u8 *p, u16 v) { p[0] = (u8)v; p[1] = (u8)(v >> 8); }
static HDS_INLINE void hds_ref_store_le32(u8 *p, u32 v)
{
    p[0] = (u8)v; p[1] = (u8)(v >> 8); p[2] = (u8)(v >> 16); p[3] = (u8)(v >> 24);
}
static HDS_INLINE void hds_ref_store_le64(u8 *p, u64 v)
{
    hds_ref_store_le32(p, (u32)v);
    hds_ref_store_le32(p + 4, (u32)(v >> 32));
}

static HDS_INLINE u16 hds_ref_load_be16(const u8 *p) { return (u16)((p[0] << 8) | p[1]); }
static HDS_INLINE u32 hds_ref_load_be32(const u8 *p)
{
    return ((u32)p[0] << 24) | ((u32)p[1] << 16) | ((u32)p[2] << 8) | (u32)p[3];
}
static HDS_INLINE u64 hds_ref_load_be64(const u8 *p)
{
    return ((u64)hds_ref_load_be32(p) << 32) | hds_ref_load_be32(p + 4);
}
static HDS_INLINE void hds_ref_store_be16(u8 *p, u16 v) { p[0] = (u8)(v >> 8); p[1] = (u8)v; }
static HDS_INLINE void hds_ref_store_be32(u8 *p, u32 v)
{
    p[0] = (u8)(v >> 24); p[1] = (u8)(v >> 16); p[2] = (u8)(v >> 8); p[3] = (u8)v;
}
static HDS_INLINE void hds_ref_store_be64(u8 *p, u64 v)
{
    hds_ref_store_be32(p, (u32)(v >> 32));
    hds_ref_store_be32(p + 4, (u32)v);
}

// ---- Fast implementation ----
// memcpy of a constant size compiles to a single load/store on every
// compiler we use, and is legal for unaligned addresses.
#if HDS_HOST_BIG_ENDIAN
#define HDS_LE_SWAP16(v) hds_bswap16(v)
#define HDS_LE_SWAP32(v) hds_bswap32(v)
#define HDS_LE_SWAP64(v) hds_bswap64(v)
#define HDS_BE_SWAP16(v) (v)
#define HDS_BE_SWAP32(v) (v)
#define HDS_BE_SWAP64(v) (v)
#else
#define HDS_LE_SWAP16(v) (v)
#define HDS_LE_SWAP32(v) (v)
#define HDS_LE_SWAP64(v) (v)
#define HDS_BE_SWAP16(v) hds_bswap16(v)
#define HDS_BE_SWAP32(v) hds_bswap32(v)
#define HDS_BE_SWAP64(v) hds_bswap64(v)
#endif

static HDS_INLINE u16 hds_load_le16(const u8 *p) { u16 v; memcpy(&v, p, 2); return HDS_LE_SWAP16(v); }
static HDS_INLINE u32 hds_load_le32(const u8 *p) { u32 v; memcpy(&v, p, 4); return HDS_LE_SWAP32(v); }
static HDS_INLINE u64 hds_load_le64(const u8 *p) { u64 v; memcpy(&v, p, 8); return HDS_LE_SWAP64(v); }
static HDS_INLINE void hds_store_le16(u8 *p, u16 v) { v = HDS_LE_SWAP16(v); memcpy(p, &v, 2); }
static HDS_INLINE void hds_store_le32(u8 *p, u32 v) { v = HDS_LE_SWAP32(v); memcpy(p, &v, 4); }
static HDS_INLINE void hds_store_le64(u8 *p, u64 v) { v = HDS_LE_SWAP64(v); memcpy(p, &v, 8); }

static HDS_INLINE u16 hds_load_be16(const u8 *p) { u16 v; memcpy(&v, p, 2); return HDS_BE_SWAP16(v); }
static HDS_INLINE u32 hds_load_be32(const u8 *p) { u32 v; memcpy(&v, p, 4); return HDS_BE_SWAP32(v); }
static HDS_INLINE u64 hds_load_be64(const u8 *p) { u64 v; memcpy(&v, p, 8); return HDS_BE_SWAP64(v); }
static HDS_INLINE void hds_store_be16(u8 *p, u16 v) { v = HDS_BE_SWAP16(v); memcpy(p, &v, 2); }
static HDS_INLINE void hds_store_be32(u8 *p, u32 v) { v = HDS_BE_SWAP32(v); memcpy(p, &v, 4); }
static HDS_INLINE void hds_store_be64(u8 *p, u64 v) { v = HDS_BE_SWAP64(v); memcpy(p, &v, 8); }

#endif
