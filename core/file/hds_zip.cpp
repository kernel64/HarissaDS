// HarissaDS - (from HarissaCube / Harissa64 V2) ROMs inside .zip archives (see hds_zip.h).
// Zip layout from PKWARE's APPNOTE.TXT (end of central directory, central
// directory and local headers); inflate is zlib's (third_party/zlib).
#include "hds_zip.h"

#include <stdlib.h>
#include <ctype.h>
#include <string.h>

#include "../../third_party/zlib/zlib.h"
#include "../common/hds_crc32.h"

static u32 le16(const u8 *p) { return (u32)p[0] | ((u32)p[1] << 8); }
static u32 le32(const u8 *p) { return (u32)p[0] | ((u32)p[1] << 8) | ((u32)p[2] << 16) | ((u32)p[3] << 24); }

u32 hds_zip_mem_read(void *user, u32 offset, void *buf, u32 len)
{
    const HdsZipMem *m = (const HdsZipMem *)user;
    if (offset >= m->size) return 0;
    if (len > m->size - offset) len = m->size - offset;
    memcpy(buf, m->data + offset, len);
    return len;
}

// A DS cartridge header (GBATEK, "DS Cartridge Header"): the logo CRC field
// at 0x15C is 0xCF56, or the header CRC at 0x15E matches bytes 0-0x15D
// (some homebrew carries another logo CRC).
#define HDS_ZIP_HEAD 0x160
static int is_rom_header(const u8 *p)
{
    return le16(p + 0x15C) == 0xCF56 || le16(p + 0x15E) == hds_crc16(0xFFFF, p, 0x15E);
}

static int has_rom_extension(const char *name)
{
    const char *dot = strrchr(name, '.');
    static const char *exts[] = { ".nds", ".srl" };
    unsigned i;
    if (!dot) return 0;
    for (i = 0; i < sizeof(exts) / sizeof(exts[0]); i++)
    {
        const char *a = dot, *b = exts[i];
        while (*a && *b && (*a | 0x20) == (*b | 0x20)) { a++; b++; }
        if (!*a && !*b) return 1;
    }
    return 0;
}

static voidpf zalloc_fn(voidpf, uInt items, uInt size) { return malloc((size_t)items * size); }
static void zfree_fn(voidpf, voidpf p) { free(p); }

int hds_zip_extract(const HdsZipReader *r, const HdsZipEntry *e, u8 *out, u32 len)
{
    u8 lh[30];
    u32 data;
    if (len > e->size) return -1;
    if (r->read(r->user, e->localOffset, lh, 30) != 30 || le32(lh) != 0x04034B50u) return -1;
    data = e->localOffset + 30 + le16(lh + 26) + le16(lh + 28);
    if (e->method == 0)
    {
        if (r->read(r->user, data, out, len) != len) return -1;
    }
    else if (e->method == 8)
    {
        // Streamed: compressed data read in chunks, inflated until `len` bytes are out.
        const u32 chunk = 256 * 1024;
        u8 *in = (u8 *)malloc(chunk);
        z_stream z;
        u32 inPos = 0;
        int ret = Z_OK;
        if (!in) return -1;
        memset(&z, 0, sizeof(z));
        z.zalloc = zalloc_fn;
        z.zfree = zfree_fn;
        if (inflateInit2(&z, -MAX_WBITS) != Z_OK) { free(in); return -1; }   // raw deflate
        z.next_out = out;
        z.avail_out = len;
        while (z.avail_out > 0 && ret != Z_STREAM_END)
        {
            if (z.avail_in == 0)
            {
                u32 n = e->compSize - inPos < chunk ? e->compSize - inPos : chunk;
                if (n == 0 || r->read(r->user, data + inPos, in, n) != n) break;
                inPos += n;
                z.next_in = in;
                z.avail_in = n;
            }
            ret = inflate(&z, Z_NO_FLUSH);
            if (ret != Z_OK && ret != Z_STREAM_END) break;
        }
        inflateEnd(&z);
        free(in);
        if (z.avail_out != 0) return -1;
    }
    else
        return -1;
    if (len == e->size && crc32(0L, out, len) != e->crc) return -1;
    return 0;
}

int hds_zip_extract_stream(const HdsZipReader *r, const HdsZipEntry *e, int (*write)(void *user, const u8 *p, u32 n),
                          int (*progress)(void *user, u32 done, u32 total), void *user)
{
    const u32 chunk = 256 * 1024;
    u8 lh[30], *in, *out;
    u32 data, inPos = 0, done = 0, crc = 0;
    int ok = 0;
    if (r->read(r->user, e->localOffset, lh, 30) != 30 || le32(lh) != 0x04034B50u) return -1;
    if (e->method != 0 && e->method != 8) return -1;
    data = e->localOffset + 30 + le16(lh + 26) + le16(lh + 28);
    in = (u8 *)malloc(chunk);
    out = (u8 *)malloc(chunk);
    if (!in || !out)
    {
        free(in);
        free(out);
        return -1;
    }
    if (e->method == 0)
    {
        while (done < e->size)
        {
            u32 n = e->size - done < chunk ? e->size - done : chunk;
            if (r->read(r->user, data + done, out, n) != n || write(user, out, n)) break;
            crc = crc32(crc, out, n);
            done += n;
            if (progress && progress(user, done, e->size)) break;
        }
        ok = done == e->size;
    }
    else
    {
        z_stream z;
        int ret = Z_OK;
        memset(&z, 0, sizeof(z));
        z.zalloc = zalloc_fn;
        z.zfree = zfree_fn;
        if (inflateInit2(&z, -MAX_WBITS) == Z_OK)
        {
            while (ret != Z_STREAM_END)
            {
                u32 n;
                if (z.avail_in == 0)
                {
                    u32 k = e->compSize - inPos < chunk ? e->compSize - inPos : chunk;
                    if (k == 0 || r->read(r->user, data + inPos, in, k) != k) break;
                    inPos += k;
                    z.next_in = in;
                    z.avail_in = k;
                }
                z.next_out = out;
                z.avail_out = chunk;
                ret = inflate(&z, Z_NO_FLUSH);
                if (ret != Z_OK && ret != Z_STREAM_END) break;
                n = chunk - z.avail_out;
                if (n && write(user, out, n)) break;
                crc = crc32(crc, out, n);
                done += n;
                if (progress && progress(user, done, e->size)) break;
            }
            ok = ret == Z_STREAM_END && done == e->size;
            inflateEnd(&z);
        }
    }
    free(in);
    free(out);
    return ok && crc == e->crc ? 0 : -1;
}

// Walks the central directory: accept(r, entry, pass, arg) for each entry of
// each pass (0 .. passes - 1); the first accepted one goes to *e. 0 or -1.
static int zip_scan(const HdsZipReader *r, HdsZipEntry *e, int passes,
                    int (*accept)(const HdsZipReader *r, const HdsZipEntry *c, u32 flags, u32 pass, const void *arg), const void *arg)
{
    u8 *tail, *cd;
    u32 tailLen = r->size < 65557 ? r->size : 65557, tailOff = r->size - tailLen, i, eocd = 0, found = 0;
    u32 count, cdSize, cdOff, pos, pass;
    if (r->size < 22) return -1;
    tail = (u8 *)malloc(tailLen);
    if (!tail) return -1;
    if (r->read(r->user, tailOff, tail, tailLen) != tailLen) { free(tail); return -1; }
    for (i = tailLen - 22 + 1; i-- > 0;)
        if (le32(tail + i) == 0x06054B50u) { eocd = i; found = 1; break; }
    if (!found) { free(tail); return -1; }
    count = le16(tail + eocd + 10);
    cdSize = le32(tail + eocd + 12);
    cdOff = le32(tail + eocd + 16);
    free(tail);
    if (cdOff > r->size || cdSize > r->size - cdOff || cdSize > 16u * 1024 * 1024) return -1;
    cd = (u8 *)malloc(cdSize ? cdSize : 1);
    if (!cd) return -1;
    if (r->read(r->user, cdOff, cd, cdSize) != cdSize) { free(cd); return -1; }
    for (pass = 0; pass < (u32)passes; pass++)
    {
        pos = 0;
        for (i = 0; i < count && pos + 46 <= cdSize && le32(cd + pos) == 0x02014B50u; i++)
        {
            u32 nameLen = le16(cd + pos + 28), extraLen = le16(cd + pos + 30), commentLen = le16(cd + pos + 32);
            u32 flags = le16(cd + pos + 8);
            HdsZipEntry c;
            if (pos + 46 + nameLen > cdSize) break;
            memset(&c, 0, sizeof(c));
            memcpy(c.name, cd + pos + 46, nameLen < sizeof(c.name) - 1 ? nameLen : sizeof(c.name) - 1);
            c.method = le16(cd + pos + 10);
            c.crc = le32(cd + pos + 16);
            c.compSize = le32(cd + pos + 20);
            c.size = le32(cd + pos + 24);
            c.localOffset = le32(cd + pos + 42);
            pos += 46 + nameLen + extraLen + commentLen;
            if ((flags & 1) || (c.method != 0 && c.method != 8)) continue;   // encrypted, unsupported
            if (accept(r, &c, flags, pass, arg))
            {
                *e = c;
                free(cd);
                return 0;
            }
        }
    }
    free(cd);
    return -1;
}

// Pass 0: entries named like ROMs; pass 1: any entry. Each candidate's header
// must be a DS cartridge header.
static int accept_rom(const HdsZipReader *r, const HdsZipEntry *c, u32 flags, u32 pass, const void *arg)
{
    u8 head[HDS_ZIP_HEAD];
    (void)flags;
    (void)arg;
    if (c->size < 0x200) return 0;   // too small
    if (pass == 0 && !has_rom_extension(c->name)) return 0;
    return hds_zip_extract(r, c, head, HDS_ZIP_HEAD) == 0 && is_rom_header(head);
}

int hds_zip_find_rom(const HdsZipReader *r, HdsZipEntry *e)
{
    return zip_scan(r, e, 2, accept_rom, 0);
}

// The name compared without case, '/' and '\\' alike.
static int accept_name(const HdsZipReader *r, const HdsZipEntry *c, u32 flags, u32 pass, const void *arg)
{
    const char *a = c->name, *b = (const char *)arg;
    (void)r;
    (void)flags;
    (void)pass;
    for (; *a && *b; a++, b++)
    {
        char x = *a == '\\' ? '/' : (char)tolower((unsigned char)*a), y = *b == '\\' ? '/' : (char)tolower((unsigned char)*b);
        if (x != y) return 0;
    }
    return !*a && !*b;
}

int hds_zip_find(const HdsZipReader *r, const char *name, HdsZipEntry *e)
{
    return zip_scan(r, e, 1, accept_name, name);
}
