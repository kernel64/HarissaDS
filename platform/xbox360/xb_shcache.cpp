// HarissaDS - shader microcode cache on disk (see xb_shcache.h).
//
// File: "HDSSHC01", then records {u64 key, u32 bytes, microcode}, host order.
// Appended with a seek to the end (Harissa64 h64_xenos.cpp: "ab" /
// FILE_APPEND_DATA writes at offset 0 on the console). Read whole once; a file
// grown past CACHE_MAX by stale records (shaders changed between builds) is
// started again at the next compile.
#include "xb_shcache.h"

#include <xtl.h>
#include <xgraphics.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../core/common/hds_log.h"

#define CACHE_MAX (4u << 20)

static const char s_magic[8] = { 'H', 'D', 'S', 'S', 'H', 'C', '0', '1' };
static char s_path[128];
static u8 *s_data;        // the file's records (after the magic), read once, then those compiled in this run
static u32 s_size;
static int s_loaded;
static int s_restart;     // the next append starts a new file
static u32 s_hits, s_compiled;
static double s_ms;

void xb_shcache_set_path(const char *path)
{
    _snprintf(s_path, sizeof(s_path) - 1, "%s", path ? path : "");
    s_path[sizeof(s_path) - 1] = 0;
    free(s_data);
    s_data = NULL;
    s_size = 0;
    s_loaded = 0;
    s_restart = 0;
}

static u64 shader_key(const char *src, const char *entry, const char *profile)
{
    u64 h = 0xCBF29CE484222325ull;
    const char *parts[3];
    int k;
    parts[0] = src;
    parts[1] = entry;
    parts[2] = profile;
    for (k = 0; k < 3; k++)
    {
        const u8 *p = (const u8 *)parts[k];
        while (*p) { h ^= *p++; h *= 0x100000001B3ull; }
        h ^= 0xFF;
        h *= 0x100000001B3ull;
    }
    return h;
}

static void load(void)
{
    FILE *f;
    char magic[8];
    long n;
    s_loaded = 1;
    if (!s_path[0] || (f = fopen(s_path, "rb")) == NULL) return;
    if (fread(magic, 1, 8, f) != 8 || memcmp(magic, s_magic, 8) || fseek(f, 0, SEEK_END) || (n = ftell(f)) < 8)
    {
        fclose(f);
        s_restart = 1;
        return;
    }
    if ((u32)n > CACHE_MAX) s_restart = 1;
    n -= 8;
    s_data = (u8 *)malloc(n ? (size_t)n : 1);
    if (s_data && (fseek(f, 8, SEEK_SET) || fread(s_data, 1, (size_t)n, f) != (size_t)n))
    {
        free(s_data);
        s_data = NULL;
    }
    if (s_data) s_size = (u32)n;
    fclose(f);
}

// The cached microcode of `key` (malloc'd), or NULL.
static u8 *find(u64 key, u32 *size)
{
    u32 at = 0;
    if (!s_loaded) load();
    while (at + 12 <= s_size)
    {
        u64 k;
        u32 n;
        memcpy(&k, s_data + at, 8);
        memcpy(&n, s_data + at + 8, 4);
        at += 12;
        if (n == 0 || n > s_size - at)
        {
            s_size = at - 12;   // a damaged end: left out (remember adds after the good records)
            break;
        }
        if (k == key)
        {
            u8 *code = (u8 *)malloc(n);
            if (!code) return NULL;
            memcpy(code, s_data + at, n);
            *size = n;
            return code;
        }
        at += n;
    }
    return NULL;
}

static void append(u64 key, const void *code, u32 n)
{
    FILE *f = NULL;
    if (!s_path[0]) return;
    if (!s_restart)
    {
        f = fopen(s_path, "r+b");
        if (f)
        {
            char magic[8];
            if (fread(magic, 1, 8, f) != 8 || memcmp(magic, s_magic, 8)) { fclose(f); f = NULL; }
        }
    }
    if (!f)
    {
        f = fopen(s_path, "wb");
        if (!f) return;
        fwrite(s_magic, 1, 8, f);
        s_restart = 0;
    }
    fseek(f, 0, SEEK_END);
    fwrite(&key, 8, 1, f);
    fwrite(&n, 4, 1, f);
    fwrite(code, 1, n, f);
    fclose(f);
}

// A shader compiled in this run: found again when a renderer starts another time (the 3D resolution changed)
static void remember(u64 key, const void *code, u32 n)
{
    u8 *d = (u8 *)realloc(s_data, s_size + 12 + n);
    if (!d) return;   // (compiled again then)
    memcpy(d + s_size, &key, 8);
    memcpy(d + s_size + 8, &n, 4);
    memcpy(d + s_size + 12, code, n);
    s_data = d;
    s_size += 12 + n;
}

u8 *xb_shcache_get(const char *src, const char *entry, const char *profile, u32 *size, const char *tag)
{
    u64 key = shader_key(src, entry, profile);
    u8 *code = find(key, size);
    LPD3DXBUFFER buf = NULL, err = NULL;
    LARGE_INTEGER q0, q1, qf;
    double ms;
    if (code)
    {
        s_hits++;
        return code;
    }
    QueryPerformanceCounter(&q0);
    if (FAILED(D3DXCompileShader(src, (UINT)strlen(src), NULL, NULL, entry, profile, 0, &buf, &err, NULL)))
    {
        const char *m = err ? (const char *)err->GetBufferPointer() : "no message";
        char part[400];
        size_t at = 0, len = strlen(m);
        HDS_ERROR("[%s] %s (%s) compile failed:", tag, entry, profile);
        while (at < len && at < 4000)
        {
            _snprintf(part, sizeof(part) - 1, "%s", m + at);
            part[sizeof(part) - 1] = 0;
            HDS_ERROR("[%s]   %s", tag, part);
            at += sizeof(part) - 1;
        }
        if (err) err->Release();
        if (buf) buf->Release();
        return NULL;
    }
    QueryPerformanceCounter(&q1);
    QueryPerformanceFrequency(&qf);
    ms = (double)(q1.QuadPart - q0.QuadPart) * 1000.0 / (double)qf.QuadPart;
    s_compiled++;
    s_ms += ms;
    HDS_INFO("[%s] %s compiled in %.0f ms (%u bytes of microcode)", tag, entry, ms, (u32)buf->GetBufferSize());
    if (err) err->Release();
    *size = (u32)buf->GetBufferSize();
    code = (u8 *)malloc(*size);
    if (code)
    {
        memcpy(code, buf->GetBufferPointer(), *size);
        append(key, code, *size);
        remember(key, code, *size);
    }
    buf->Release();
    return code;
}

void xb_shcache_stats(u32 *hits, u32 *compiled, double *ms)
{
    if (hits) *hits = s_hits;
    if (compiled) *compiled = s_compiled;
    if (ms) *ms = s_ms;
}
