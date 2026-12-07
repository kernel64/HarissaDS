// RIFF WAVE reader (core/common/hds_wav.cpp).
#include <stdlib.h>
#include <string.h>

#include "../../core/common/hds_endian.h"
#include "../../core/common/hds_test.h"
#include "../../core/common/hds_wav.h"

// A WAVE file: format tag, channels, rate, bits, then `n` bytes of data (an extra chunk before "data").
static u32 t_wav(u8 *b, u32 tag, u32 ch, u32 rate, u32 bits, const u8 *data, u32 n)
{
    u32 align = ch * bits / 8, p = 0;
    memcpy(b, "RIFF", 4);
    memcpy(b + 8, "WAVEfmt ", 8);
    hds_store_le32(b + 16, 16);
    hds_store_le16(b + 20, (u16)tag);
    hds_store_le16(b + 22, (u16)ch);
    hds_store_le32(b + 24, rate);
    hds_store_le32(b + 28, rate * align);
    hds_store_le16(b + 32, (u16)align);
    hds_store_le16(b + 34, (u16)bits);
    p = 36;
    memcpy(b + p, "LIST", 4);
    hds_store_le32(b + p + 4, 3);   // odd length: padded
    memcpy(b + p + 8, "abc", 4);
    p += 12;
    memcpy(b + p, "data", 4);
    hds_store_le32(b + p + 4, n);
    memcpy(b + p + 8, data, n);
    p += 8 + n;
    hds_store_le32(b + 4, p - 8);
    return p;
}

void test_wav(HdsTestContext *ctx)
{
    static u8 b[512];
    s16 *pcm;
    u32 n, rate, size;
    const char *why = 0;
    {
        // 16-bit stereo: channels averaged
        static const u8 d[8] = { 0x00, 0x10, 0x00, 0x30, 0x00, 0x80, 0x00, 0x80 };   // (4096, 12288), (-32768, -32768)
        size = t_wav(b, 1, 2, 22050, 16, d, 8);
        HDS_CHECK_EQ(ctx, hds_wav_decode(b, size, &pcm, &n, &rate, &why), 0);
        HDS_CHECK(ctx, n == 2 && rate == 22050 && pcm[0] == 8192 && pcm[1] == -32768);
        free(pcm);
    }
    {
        static const u8 d[3] = { 0x80, 0x00, 0xFF };   // 8-bit unsigned
        size = t_wav(b, 1, 1, 8000, 8, d, 3);
        HDS_CHECK_EQ(ctx, hds_wav_decode(b, size, &pcm, &n, &rate, &why), 0);
        HDS_CHECK(ctx, n == 3 && pcm[0] == 0 && pcm[1] == -32768 && pcm[2] == 127 * 256);
        free(pcm);
    }
    {
        static const u8 d[6] = { 0x00, 0x00, 0x80, 0xFF, 0xFF, 0x7F };   // 24-bit: -8388608, 8388607
        size = t_wav(b, 1, 1, 48000, 24, d, 6);
        HDS_CHECK_EQ(ctx, hds_wav_decode(b, size, &pcm, &n, &rate, &why), 0);
        HDS_CHECK(ctx, n == 2 && pcm[0] == -32768 && pcm[1] == 32767);
        free(pcm);
    }
    {
        u8 d[8];
        float f[2] = { 0.5f, -2.0f };   // float, clipped
        u32 u;
        memcpy(&u, &f[0], 4); hds_store_le32(d, u);
        memcpy(&u, &f[1], 4); hds_store_le32(d + 4, u);
        size = t_wav(b, 3, 1, 44100, 32, d, 8);
        HDS_CHECK_EQ(ctx, hds_wav_decode(b, size, &pcm, &n, &rate, &why), 0);
        HDS_CHECK(ctx, n == 2 && pcm[0] == 16383 && pcm[1] == -32767);
        free(pcm);
    }
    {
        static const u8 d[4] = { 0, 0, 0, 0 };
        size = t_wav(b, 2, 1, 8000, 4, d, 4);   // ADPCM: refused
        HDS_CHECK_EQ(ctx, hds_wav_decode(b, size, &pcm, &n, &rate, &why), -1);
        HDS_CHECK(ctx, why != 0 && pcm == 0);
        HDS_CHECK_EQ(ctx, hds_wav_decode(b, 10, &pcm, &n, &rate, &why), -1);
        memcpy(b, "RIFX", 4);
        HDS_CHECK_EQ(ctx, hds_wav_decode(b, size, &pcm, &n, &rate, &why), -1);
    }
}
