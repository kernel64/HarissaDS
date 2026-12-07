// RIFF WAVE reader (hds_wav.h).
#include <stdlib.h>
#include <string.h>

#include "hds_endian.h"
#include "hds_wav.h"

static s32 sample_at(const u8 *p, u32 bits, int isFloat)
{
    if (isFloat)
    {
        u32 u = hds_load_le32(p);
        float f;
        memcpy(&f, &u, 4);
        if (f > 1.0f) f = 1.0f;
        if (f < -1.0f) f = -1.0f;
        return (s32)(f * 32767.0f);
    }
    switch (bits)
    {
    case 8: return ((s32)p[0] - 128) << 8;
    case 16: return (s16)hds_load_le16(p);
    case 24: return (s32)((u32)p[0] << 8 | (u32)p[1] << 16 | (u32)p[2] << 24) >> 16;
    default: return (s32)hds_load_le32(p) >> 16;
    }
}

int hds_wav_decode(const u8 *d, u32 size, s16 **pcm, u32 *count, u32 *rate, const char **why)
{
    u32 pos = 12, fmtTag = 0, chans = 0, bits = 0, align = 0, sr = 0, dataAt = 0, dataLen = 0, n, i;
    int haveFmt = 0;
    const char *dummy;
    if (!why) why = &dummy;
    *pcm = 0;
    *count = 0;
    *rate = 0;
    if (size < 12 || memcmp(d, "RIFF", 4) || memcmp(d + 8, "WAVE", 4)) { *why = "not a RIFF WAVE file"; return -1; }
    while (pos + 8 <= size)
    {
        u32 len = hds_load_le32(d + pos + 4), body = pos + 8;
        if (len > size - body) len = size - body;   // (a truncated last chunk: what is there)
        if (!memcmp(d + pos, "fmt ", 4) && len >= 16)
        {
            fmtTag = hds_load_le16(d + body);
            chans = hds_load_le16(d + body + 2);
            sr = hds_load_le32(d + body + 4);
            align = hds_load_le16(d + body + 12);
            bits = hds_load_le16(d + body + 14);
            if (fmtTag == 0xFFFE && len >= 26) fmtTag = hds_load_le16(d + body + 24);   // WAVE_FORMAT_EXTENSIBLE: its sub-format
            haveFmt = 1;
        }
        else if (!memcmp(d + pos, "data", 4))
        {
            dataAt = body;
            dataLen = len;
            if (haveFmt) break;
        }
        pos = body + len + (len & 1);
    }
    if (!haveFmt || !dataAt) { *why = "no format or data chunk"; return -1; }
    if (!(fmtTag == 1 && (bits == 8 || bits == 16 || bits == 24 || bits == 32)) && !(fmtTag == 3 && bits == 32))
    {
        *why = "only PCM 8/16/24/32-bit or 32-bit float";
        return -1;
    }
    if (!chans || chans > 8 || !sr || sr > 384000 || align != chans * (bits / 8)) { *why = "bad format fields"; return -1; }
    n = dataLen / align;
    if (!n) { *why = "no samples"; return -1; }
    *pcm = (s16 *)malloc(n * sizeof(s16));
    if (!*pcm) { *why = "out of memory"; return -1; }
    for (i = 0; i < n; i++)
    {
        const u8 *p = d + dataAt + i * align;
        s32 sum = 0;
        u32 c;
        for (c = 0; c < chans; c++) sum += sample_at(p + c * (bits / 8), bits, fmtTag == 3);
        sum /= (s32)chans;
        (*pcm)[i] = (s16)(sum < -32768 ? -32768 : sum > 32767 ? 32767 : sum);
    }
    *count = n;
    *rate = sr;
    return 0;
}
