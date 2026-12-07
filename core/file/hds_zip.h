// HarissaDS - (from HarissaCube / Harissa64 V2) DS ROMs inside .zip archives.
//
// Reads the archive through a callback (the whole file need not be in
// memory): the central directory locates the first DS ROM (entries named
// .nds/.srl first, then any entry; each checked by its cartridge header), and
// its data is inflated with zlib (third_party/zlib) or copied when stored.
// No Zip64 and no encryption: DS ROMs are at most 512 MB.
#ifndef HDS_ZIP_H
#define HDS_ZIP_H

#include "../common/hds_types.h"

struct HdsZipReader
{
    void *user;
    u32 size;   // archive size in bytes
    // Reads `len` bytes at `offset`; returns the number of bytes read.
    u32 (*read)(void *user, u32 offset, void *buf, u32 len);
};

struct HdsZipEntry
{
    char name[256];
    u32 method;        // 0 stored, 8 deflate
    u32 compSize, size, crc;
    u32 localOffset;   // the local header
};

// The first entry that looks like a DS ROM. Returns 0, or -1 (not a zip,
// no ROM inside, or an unsupported entry).
int hds_zip_find_rom(const HdsZipReader *r, HdsZipEntry *e);
// The entry named `name` ("HarissaDS/default.xex"; case and slashes ignored). 0, or -1.
int hds_zip_find(const HdsZipReader *r, const char *name, HdsZipEntry *e);
// The whole entry through write (in order, 256 KB at a time; nonzero stops),
// progress after each piece (nonzero cancels); the CRC is checked. 0 or -1.
int hds_zip_extract_stream(const HdsZipReader *r, const HdsZipEntry *e, int (*write)(void *user, const u8 *p, u32 n),
                          int (*progress)(void *user, u32 done, u32 total), void *user);
// Inflates the first `len` bytes of the entry into `out` (len <= e->size).
// The CRC is checked when the whole entry is extracted. Returns 0 or -1.
int hds_zip_extract(const HdsZipReader *r, const HdsZipEntry *e, u8 *out, u32 len);

// Convenience for an archive in memory: user = an HdsZipMem.
struct HdsZipMem { const u8 *data; u32 size; };
u32 hds_zip_mem_read(void *user, u32 offset, void *buf, u32 len);

#endif
