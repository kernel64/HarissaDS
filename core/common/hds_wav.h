// RIFF WAVE reader: PCM 8 / 16 / 24 / 32-bit or 32-bit float, any channel count and rate, to mono
// signed 16-bit (channels averaged). Used for the microphone clip (hds_ds_set_mic_clip).
#ifndef HDS_WAV_H
#define HDS_WAV_H

#include "hds_types.h"

// Decodes `size` bytes of a .wav file. On success returns 0 with *pcm (malloc'd, the caller frees),
// *count samples and *rate in Hz; otherwise -1 and *why a short reason.
int hds_wav_decode(const u8 *data, u32 size, s16 **pcm, u32 *count, u32 *rate, const char **why);

// Writer (captured microphone sound, diagnostics): the 44-byte header of a mono 16-bit PCM file of `count`
// samples into `out` (returns 44), and a whole file from host-order samples (0, -1 when it cannot be written).
u32 hds_wav_header_mono16(u8 *out, u32 count, u32 rate);
int hds_wav_write_mono16(const char *path, const s16 *pcm, u32 count, u32 rate);

#endif
