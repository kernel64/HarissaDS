// HarissaDS - sound unit (ARM7): 16 channels, 2 capture units, mixer.
// GBATEK "DS Sound Channels 0..15", "DS Sound Control Registers", "DS Sound
// Capture", "DS Sound Block Diagrams", "DS Sound Notes".
//
// Timing: one output sample every 1024 bus cycles (32.73 kHz). Each channel
// (and capture unit) has a timer clocked at half the bus clock, reloaded from
// its TMR value; an overflow moves the channel to its next sample. Between
// overflows the channel keeps outputting its current sample (no
// interpolation, as the hardware). The mixer follows GBATEK's integer stages:
// divider (16.4), volume (16.11), panning (16.18), strip 10 bits (16.8), sum
// (20.8), master volume (N/128/64), strip fraction, bias, clip to 0..3FFh.
#include "hds_spu.h"

#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include <string.h>

#include "../common/hds_endian.h"
#include "../common/hds_log.h"
#include "hds_state.h"
#include "../common/hds_prof.h"
#include "../jit/hds_jit.h"

#define SPU_CYCLES 1024          // bus cycles per output sample
#define SPU_BUF 8192             // stereo samples kept for the host

u32 hds_dma_read(HdsDs *ds, int cpu, u32 addr, int size);
void hds_dma_write_mem(HdsDs *ds, int cpu, u32 addr, u32 v, int size);

struct SpuChannel
{
    u32 cnt, sad, len;
    u16 tmr, pnt;
    u32 timer;          // counts up to 0x10000 (reloaded from tmr)
    s32 pos;            // sample index from the start (negative: start delay)
    s32 sample;         // current output sample, PCM16 range
    int active;
    // ADPCM
    s32 adpcmVal, adpcmIdx;
    s32 loopVal, loopIdx;
    int loopSaved;
    int firstPass;      // first pass through the sample (before any loop)
    int delay;          // start delay periods left
    // PSG / noise
    u32 noise;
    // Mixer cache (derived, not saved; refresh() after any change of the
    // fields channel_level reads): mul = (16 >> divider) * volume, so that
    // sample * mul is the 16.11 level; pl/pr the panning factors 128 - p and p;
    // lvl the level, l/r its panned 16.8 values.
    s32 mul, pl, pr;
    s32 lvl, l, r;
    // Output interpolation (hds_spu_set_interp; derived, not saved): the sample before `sample`
    s32 prev;
};

struct SpuCapture
{
    u8 cnt;
    u32 dad;
    u16 len;
    u32 timer;
    u32 pos;            // bytes written
    int active;
};

struct Spu
{
    SpuChannel ch[16];
    SpuCapture cap[2];
    u16 soundcnt, bias;
    u32 head, count;
    s32 last10[2];      // last 10-bit outputs (for tests)
    // derived, not saved
    s32 sumL, sumR;     // sum of the 16 channels' cached l / r
    int indep;          // channels_independent(), valid when !indepDirty
    u32 activeMask;     // the active channels, valid when !indepDirty
    int indepDirty;
    int fast;           // 1: cached mixer and per-format channel loops (hds_spu_set_fast)
    s16 out[SPU_BUF * 2];   // (last: the fields above keep short offsets)
};

static Spu *S(HdsDs *ds) { return (Spu *)ds->spu; }

static int s_spuInterp;   // hds_spu_set_interp: 0 off, 1 linear, 2 cosine (process-wide)

static const s16 s_adpcmTable[89] = {
    0x0007, 0x0008, 0x0009, 0x000A, 0x000B, 0x000C, 0x000D, 0x000E, 0x0010, 0x0011, 0x0013, 0x0015,
    0x0017, 0x0019, 0x001C, 0x001F, 0x0022, 0x0025, 0x0029, 0x002D, 0x0032, 0x0037, 0x003C, 0x0042,
    0x0049, 0x0050, 0x0058, 0x0061, 0x006B, 0x0076, 0x0082, 0x008F, 0x009D, 0x00AD, 0x00BE, 0x00D1,
    0x00E6, 0x00FD, 0x0117, 0x0133, 0x0151, 0x0173, 0x0198, 0x01C1, 0x01EE, 0x0220, 0x0256, 0x0292,
    0x02D4, 0x031C, 0x036C, 0x03C3, 0x0424, 0x048E, 0x0502, 0x0583, 0x0610, 0x06AB, 0x0756, 0x0812,
    0x08E0, 0x09C3, 0x0ABD, 0x0BD0, 0x0CFF, 0x0E4C, 0x0FBA, 0x114C, 0x1307, 0x14EE, 0x1706, 0x1954,
    0x1BDC, 0x1EA5, 0x21B6, 0x2515, 0x28CA, 0x2CDF, 0x315B, 0x364B, 0x3BB9, 0x41B2, 0x4844, 0x4F7E,
    0x5771, 0x602F, 0x69CE, 0x7462, 0x7FFF
};
static const s8 s_indexTable[8] = { -1, -1, -1, -1, 2, 4, 6, 8 };

// The same decoding as tables, a row of 16 per index: the signed difference
// for (index, nibble) (t/8 + t/4 if bit 0 + t/2 if bit 1 + t if bit 2,
// negative if bit 3) and the next index's row (16 x index), clamped. (The
// value is in -8000h..7FFFh, so a negative step cannot pass 7FFFh: the high
// clamp needs no test of the sign.)
static s32 s_adpcmDiff[89 * 16];
static u16 s_adpcmNext[89 * 16];
static int s_adpcmTables;

static void adpcm_tables(void)
{
    int i, d;
    if (s_adpcmTables) return;
    for (i = 0; i < 89; i++)
        for (d = 0; d < 16; d++)
        {
            s32 t = s_adpcmTable[i], diff = t / 8, x = i + s_indexTable[d & 7];
            if (d & 1) diff += t / 4;
            if (d & 2) diff += t / 2;
            if (d & 4) diff += t;
            s_adpcmDiff[i * 16 + d] = (d & 8) ? -diff : diff;
            s_adpcmNext[i * 16 + d] = (u16)((x < 0 ? 0 : x > 88 ? 88 : x) * 16);
        }
    s_adpcmTables = 1;
}

// A sample byte as the ARM7's bus reads it; main RAM (where the samples
// nearly always are) directly, as the bus maps it.
static HDS_INLINE u8 mem8(HdsDs *ds, u32 a)
{
    if ((a >> 24) == 0x02) return ds->mainRam[a & (HDS_MAIN_RAM_SIZE - 1)];
    return (u8)hds_dma_read(ds, 1, a, 1);
}

// ---------------------------------------------------------------------------
// Channels
//
// (The per-sample path is inlined into hds_spu_event: on Xenon a short call
// that saves non-volatile registers pays their reloads as load-hit-stores,
// and this path made about 40 such calls an output sample.)

static HDS_INLINE int format(const SpuChannel *c) { return (c->cnt >> 29) & 3; }

static void channel_start(SpuChannel *c, int n)
{
    int f = format(c);
    c->active = 1;
    c->timer = c->tmr;
    c->sample = 0;
    c->prev = 0;
    c->loopSaved = 0;
    c->noise = 0x7FFF;
    c->firstPass = 1;
    // start delays (GBATEK "Sound delayed Start/Restart"): PSG/noise 1, PCM 3,
    // ADPCM 3 + 8 header periods (the header nibbles -8..-1, see next_sample)
    c->delay = (f == 3 && n >= 8) ? 0 : 2;
    c->pos = f == 2 ? -9 : -1;
}

// The sample at index `pos` (>= 0) of a PCM/ADPCM channel; advances ADPCM state.
static HDS_INLINE void next_sample(HdsDs *ds, SpuChannel *c, int n)
{
    int f = format(c);
    u32 pnt = c->pnt, len = c->len & 0x3FFFFF, total;
    if (c->delay)
    {
        c->delay--;   // start delay: no sample yet
        return;
    }
    c->pos++;
    if (f == 3)
    {
        if (n >= 8 && n <= 13)
        {
            // duty cycle: eight steps, starting with the LOW part
            u32 duty = (c->cnt >> 24) & 7, step = (u32)c->pos & 7;
            c->sample = (duty != 7 && step >= 7 - duty) ? 0x7FFF : -0x7FFF;
        }
        else if (n >= 14)
        {
            if (c->noise & 1)
            {
                c->noise = (c->noise >> 1) ^ 0x6000;
                c->sample = -0x7FFF;
            }
            else
            {
                c->noise >>= 1;
                c->sample = 0x7FFF;
            }
        }
        else
            c->sample = 0;
        return;
    }
    // samples per word: PCM8 4, PCM16 2, ADPCM 8 (after a header word)
    {
        u32 per = f == 0 ? 4 : f == 1 ? 2 : 8;
        u32 hdr = f == 2 ? 1 : 0;
        u32 loopStart = (pnt > hdr ? pnt - hdr : 0) * per;   // ADPCM: PNT counts the header word
        total = (pnt + len - hdr) * per;
        if (f == 2)
        {
            // ADPCM positions count data nibbles; the header word is nibbles -8..-1.
            // A loop start inside the header (PNT = 0) decodes the header bytes as data.
            loopStart = pnt * 8;   // used as (s32)loopStart - 8 below
        }
        if (f == 2 && c->firstPass && c->pos < 0)
        {
            if (c->pos == -8)
            {
                u32 h = mem8(ds, c->sad) | (mem8(ds, c->sad + 1) << 8) | (mem8(ds, c->sad + 2) << 16);
                c->adpcmVal = (s16)(h & 0xFFFF);
                c->adpcmIdx = (h >> 16) & 0x7F;
                if (c->adpcmIdx > 88) c->adpcmIdx = 88;
                c->loopVal = c->adpcmVal;   // the state at the loop start, unless it lies further on
                c->loopIdx = c->adpcmIdx;
            }
            return;   // header periods: no new sample
        }
        if (c->pos >= (s32)total)
        {
            u32 mode = (c->cnt >> 27) & 3;
            if (mode == 1 || mode == 0)   // loop (manual repeat behaves as a loop here)
            {
                c->pos = f == 2 ? (s32)loopStart - 8 : (s32)loopStart;
                c->firstPass = 0;
                if (f == 2)
                {
                    c->adpcmVal = c->loopVal;
                    c->adpcmIdx = c->loopIdx;
                }
            }
            else
            {
                // one-shot: stop; keep the last sample with Hold, else silence
                c->active = 0;
                c->cnt &= ~0x80000000u;
                if (!(c->cnt & 0x8000)) c->sample = 0;
                return;
            }
        }
        if (f == 0)
            c->sample = (s32)(s8)mem8(ds, c->sad + (u32)c->pos) << 8;
        else if (f == 1)
        {
            u32 a = c->sad + (u32)c->pos * 2;
            c->sample = (s16)(mem8(ds, a) | (mem8(ds, a + 1) << 8));
        }
        else
        {
            s32 p = c->pos;
            if (c->firstPass && pnt >= 1 && p == (s32)loopStart - 8)
            {
                c->loopVal = c->adpcmVal;   // the state "that originally appeared" at the loop start
                c->loopIdx = c->adpcmIdx;
            }
            {
                u32 nib = (u32)(p + 8);   // nibbles from SAD (header = nibbles 0-7)
                u8 b = mem8(ds, c->sad + (nib >> 1));
                u32 d = (nib & 1) ? (b >> 4) : (b & 15);
                s32 t = s_adpcmTable[c->adpcmIdx], diff = t / 8;
                if (d & 1) diff += t / 4;
                if (d & 2) diff += t / 2;
                if (d & 4) diff += t;
                if (d & 8)
                {
                    c->adpcmVal -= diff;
                    if (c->adpcmVal < -0x7FFF) c->adpcmVal = -0x7FFF;
                }
                else
                {
                    c->adpcmVal += diff;
                    if (c->adpcmVal > 0x7FFF) c->adpcmVal = 0x7FFF;
                }
                c->adpcmIdx += s_indexTable[d & 7];
                if (c->adpcmIdx < 0) c->adpcmIdx = 0;
                if (c->adpcmIdx > 88) c->adpcmIdx = 88;
                c->sample = c->adpcmVal;
            }
        }
    }
}

// ---------------------------------------------------------------------------
// Mixing

static HDS_INLINE s32 vol7(u32 n) { return n == 127 ? 128 : (s32)n; }

// Channel value after divider and volume (16.11), before panning.
static HDS_INLINE s64 channel_level(const SpuChannel *c)
{
    static const int div[4] = { 0, 1, 2, 4 };
    s64 v;
    if (!c->active && !(c->cnt & 0x8000)) return 0;
    if (c->delay || (c->firstPass && c->pos < 0)) return 0;
    v = ((s64)c->sample << 4) >> div[(c->cnt >> 8) & 3];   // 16.4
    return v * vol7(c->cnt & 0x7F);                         // 16.11
}

// The same level from the cache's factor: the divider (0, 1, 2 or 4 bits)
// never drops a set bit of sample << 4, so ((sample << 4) >> div) * vol
// is sample * ((16 >> div) * vol), with no variable shift.
static HDS_INLINE s32 level32(const SpuChannel *c)
{
    if (!c->active && !(c->cnt & 0x8000)) return 0;
    if (c->delay || (c->firstPass && c->pos < 0)) return 0;
    return c->sample * c->mul;
}

// The factors of a channel's control register (after a write or a load).
static HDS_INLINE void channel_factors(SpuChannel *c)
{
    static const s32 mul[4] = { 16, 8, 4, 1 };
    s32 p = vol7((c->cnt >> 16) & 0x7F);
    c->mul = mul[(c->cnt >> 8) & 3] * vol7(c->cnt & 0x7F);
    c->pl = 128 - p;
    c->pr = p;
}

// Updates a channel's cached level and panned values; the change of the
// panned values goes to *sumL / *sumR (the 16-channel sums).
static HDS_INLINE void refresh(SpuChannel *c, s32 *sumL, s32 *sumR)
{
    s32 lv = level32(c);
    s32 l = (s32)(((s64)lv * c->pl) >> 10), r = (s32)(((s64)lv * c->pr) >> 10);
    *sumL += l - c->l;
    *sumR += r - c->r;
    c->lvl = lv;
    c->l = l;
    c->r = r;
}

static void refresh_all(Spu *s)
{
    int n;
    s->sumL = s->sumR = 0;
    for (n = 0; n < 16; n++)
    {
        SpuChannel *c = &s->ch[n];
        channel_factors(c);
        c->l = c->r = 0;
        c->prev = c->sample;
        refresh(c, &s->sumL, &s->sumR);
    }
    s->indepDirty = 1;
}

static HDS_INLINE s32 clip16_8(s32 v) { return v < -0x800000 ? -0x800000 : v > 0x7FFFFF ? 0x7FFFFF : v; }

static void write_capture(HdsDs *ds, SpuCapture *k, s32 v168)
{
    // v168: 16.8 value; PCM8 rounds toward zero when the fraction's MSB is set
    if (k->cnt & 0x08)
    {
        // PCM8: 16.8 / 100h = 8.16; when the fraction's MSB is set the value is
        // rounded toward zero (GBATEK "Capture Clipping/Rounding"), else truncated
        s32 i = v168 >> 16;
        if ((v168 & 0x8000) && v168 < 0) i = -((-v168) >> 16);
        hds_dma_write_mem(ds, 1, k->dad + k->pos, (u32)(i & 0xFF), 1);
        k->pos += 1;
    }
    else
    {
        s32 i = v168 >> 8;
        hds_dma_write_mem(ds, 1, k->dad + k->pos, (u32)(i & 0xFFFF), 2);
        k->pos += 2;
    }
    {
        u32 lenBytes = (u32)(k->len ? k->len : 1) * 4;
        if (k->pos >= lenBytes)
        {
            if (k->cnt & 0x04)
            {
                k->active = 0;
                k->cnt &= 0x7F;
            }
            else
                k->pos = 0;
        }
    }
}

struct SpuMix
{
    s32 mixL, mixR, ch1L, ch1R, ch3L, ch3R;
};

// The mixer state for the channels' current samples. (The sums stay in
// locals, stored once at the end: on Xenon a sum kept in memory would reload
// its own store at every channel.)
static HDS_INLINE void compute_mix(Spu *s, SpuMix *m)
{
    s32 mixL = 0, mixR = 0, ch1L = 0, ch1R = 0, ch3L = 0, ch3R = 0;
    int n;
    for (n = 0; n < 16; n++)
    {
        s64 level = channel_level(&s->ch[n]);
        s32 l, r, p;
        // ch(a) + ch(b) addition when the capture unit asks for it (bit 0 and bit 7)
        if ((n == 0 || n == 2) && (s->cap[n >> 1].cnt & 0x81) == 0x81 && s->ch[n].active)
            level += channel_level(&s->ch[n + 1]);
        if (!level) continue;
        p = vol7((s->ch[n].cnt >> 16) & 0x7F);   // panning
        l = (s32)((level * (128 - p)) >> 10);     // 16.18 -> 16.8
        r = (s32)((level * p) >> 10);
        if (n == 1) { ch1L = l; ch1R = r; if (s->soundcnt & 0x1000) continue; }
        if (n == 3) { ch3L = l; ch3R = r; if (s->soundcnt & 0x2000) continue; }
        mixL += l;
        mixR += r;
    }
    m->mixL = mixL;
    m->mixR = mixR;
    m->ch1L = ch1L;
    m->ch1R = ch1R;
    m->ch3L = ch3L;
    m->ch3R = ch3R;
}

// compute_mix from the cache: the 16-channel sums (sumL, sumR) with the
// special cases of channels 0-3 put right (ch(a) + ch(b) panned as one
// value, channels 1 and 3 left out of the mixer by SOUNDCNT bits 12-13).
// The sums are exact integers (16 x 2^24 at most): their order is free.
static HDS_INLINE void compute_mix_fast(const Spu *s, s32 sumL, s32 sumR, SpuMix *m)
{
    const SpuChannel *c = s->ch;
    s32 l0 = c[0].l, r0 = c[0].r, l2 = c[2].l, r2 = c[2].r;
    s32 mixL = sumL - c[0].l - c[2].l, mixR = sumR - c[0].r - c[2].r;
    if ((s->cap[0].cnt & 0x81) == 0x81 && c[0].active)
    {
        s64 lv = (s64)c[0].lvl + c[1].lvl;
        l0 = (s32)((lv * c[0].pl) >> 10);
        r0 = (s32)((lv * c[0].pr) >> 10);
    }
    if ((s->cap[1].cnt & 0x81) == 0x81 && c[2].active)
    {
        s64 lv = (s64)c[2].lvl + c[3].lvl;
        l2 = (s32)((lv * c[2].pl) >> 10);
        r2 = (s32)((lv * c[2].pr) >> 10);
    }
    mixL += l0 + l2;
    mixR += r0 + r2;
    if (s->soundcnt & 0x1000) { mixL -= c[1].l; mixR -= c[1].r; }
    if (s->soundcnt & 0x2000) { mixL -= c[3].l; mixR -= c[3].r; }
    m->mixL = mixL;
    m->mixR = mixR;
    m->ch1L = c[1].l;
    m->ch1R = c[1].r;
    m->ch3L = c[3].l;
    m->ch3R = c[3].r;
}

// sumL / sumR: the current 16-channel sums (the caller may keep them in
// registers; s->sumL / sumR are not read here).
static void capture_sample(HdsDs *ds, Spu *s, int n, s32 sumL, s32 sumR)
{
    SpuCapture *k = &s->cap[n];
    s32 v;
    if (s->fast)
    {
        if (k->cnt & 0x02)
        {
            const SpuChannel *a = &s->ch[n * 2], *b = &s->ch[n * 2 + 1];
            if (k->cnt & 0x01)
            {
                s32 sum = (s32)(((s64)a->lvl + b->lvl) >> 3);
                v = (s32)(((u32)sum & 0xFFFFFFu) ^ 0x800000u) - 0x800000;
            }
            else
            {
                v = a->lvl >> 3;
                if (a->sample < 0 && b->sample < 0) v = -0x800000;
            }
        }
        else
        {
            SpuMix m;
            compute_mix_fast(s, sumL, sumR, &m);
            v = clip16_8(n == 0 ? m.mixL : m.mixR);
        }
        write_capture(ds, k, v);
        return;
    }
    if (k->cnt & 0x02)
    {
        // source ch(a), before panning (16.11 -> 16.8), not clipped
        s64 a = channel_level(&s->ch[n * 2]), b = channel_level(&s->ch[n * 2 + 1]);
        if (k->cnt & 0x01)
        {
            // ch(a) + ch(b), always added here; overflow bug: the integer part wraps on 16 bits
            s32 sum = (s32)((a + b) >> 3);
            v = (s32)(((u32)sum & 0xFFFFFFu) ^ 0x800000u) - 0x800000;
        }
        else
        {
            v = (s32)(a >> 3);
            // both-negative bug
            if (s->ch[n * 2].sample < 0 && s->ch[n * 2 + 1].sample < 0) v = -0x800000;
        }
    }
    else
    {
        SpuMix m;
        compute_mix(s, &m);
        v = clip16_8(n == 0 ? m.mixL : m.mixR);
    }
    write_capture(ds, k, v);
}

// One output period (1024 bus cycles = 512 timer ticks), stepped from timer
// overflow to timer overflow: at a given tick the channels move to their new
// sample first, then the capture units sample. The speaker output is the mix
// at the end of the period (output_sample, below).
//
// The steps never pass an overflow, so every timer reaches exactly 10000h
// when it overflows and is reloaded with its TMR value: a channel's
// overflow ticks depend on its own timer only.
static void period_steps(HdsDs *ds, Spu *s)
{
    int n;
    u32 left = SPU_CYCLES / 2;
    while (left)
    {
        u32 step = left;
        for (n = 0; n < 16; n++)
            if (s->ch[n].active && 0x10000 - s->ch[n].timer < step) step = 0x10000 - s->ch[n].timer;
        for (n = 0; n < 2; n++)
            if (s->cap[n].active && 0x10000 - s->cap[n].timer < step) step = 0x10000 - s->cap[n].timer;
        if (step == 0) step = 1;
        for (n = 0; n < 16; n++)
            if (s->ch[n].active)
            {
                SpuChannel *c = &s->ch[n];
                c->timer += step;
                if (c->timer >= 0x10000)
                {
                    c->timer = c->timer - 0x10000 + c->tmr;
                    c->prev = c->sample;
                    next_sample(ds, c, n);
                    refresh(c, &s->sumL, &s->sumR);
                }
            }
        // (the sums are read from memory here: a capture write can reach the
        // sound registers on this path, which updates them)
        for (n = 0; n < 2; n++)
            if (s->cap[n].active)
            {
                SpuCapture *k = &s->cap[n];
                k->timer += step;
                if (k->timer >= 0x10000)
                {
                    k->timer = k->timer - 0x10000 + s->ch[n * 2 + 1].tmr;
                    capture_sample(ds, s, n, s->sumL, s->sumR);
                }
            }
        left -= step;
    }
    s->indepDirty = 1;   // channels may have stopped, registers changed
}

// The same period, a channel at a time between the capture units' overflows
// (same results, far fewer steps with many channels). Between two capture
// overflows nothing writes memory, so each channel's overflows (its own
// timer, its own sample reads) can run on their own up to the next capture
// tick; the channels overflowing at that tick still move before the
// capture samples, as in period_steps.
static HDS_INLINE void channel_advance(HdsDs *ds, SpuChannel *c, int n, u32 ticks)
{
    u32 t = c->timer;
    for (;;)
    {
        u32 d = 0x10000 - t;
        if (d > ticks)
        {
            c->timer = t + ticks;
            return;
        }
        ticks -= d;
        t = c->tmr;            // overflow: reloaded (the timer was exactly 10000h)
        c->timer = t;
        c->prev = c->sample;
        next_sample(ds, c, n);
        if (!c->active) return;   // stopped: no longer clocked
    }
}

static HDS_INLINE void period_channels(HdsDs *ds, Spu *s)
{
    int n;
    u32 left = SPU_CYCLES / 2;
    while (left)
    {
        u32 seg = left;
        for (n = 0; n < 2; n++)
            if (s->cap[n].active && 0x10000 - s->cap[n].timer < seg) seg = 0x10000 - s->cap[n].timer;
        for (n = 0; n < 16; n++)
            if (s->ch[n].active) channel_advance(ds, &s->ch[n], n, seg);
        for (n = 0; n < 2; n++)
            if (s->cap[n].active)
            {
                SpuCapture *k = &s->cap[n];
                k->timer += seg;
                if (k->timer >= 0x10000)
                {
                    k->timer = k->timer - 0x10000 + s->ch[n * 2 + 1].tmr;
                    capture_sample(ds, s, n, 0, 0);   // reference path: the sums are not used
                }
            }
        left -= seg;
    }
}

// period_channels applies when the order of the channels' sample reads
// cannot matter: none can reach the I/O area (where reads have effects), nor
// can a capture write there (it could change the channels' registers in the
// middle of the period); and every timer is below 10000h (always, except in
// a state built by hand).
static HDS_INLINE int io_range(u32 start, u32 end) { return start < 0x05000000u && end > 0x04000000u; }

static HDS_INLINE int channels_independent(const Spu *s)
{
    int n;
    for (n = 0; n < 2; n++)
    {
        const SpuCapture *k = &s->cap[n];
        if (!k->active) continue;
        if (k->timer > 0xFFFF || io_range(k->dad, k->dad + (u32)(k->len ? k->len : 1) * 4)) return 0;
    }
    for (n = 0; n < 16; n++)
    {
        const SpuChannel *c = &s->ch[n];
        u32 end;
        if (!c->active) continue;
        if (c->timer > 0xFFFF) return 0;
        if (format(c) == 3) continue;   // PSG / noise: no memory reads
        end = c->sad + ((u32)c->pnt + (c->len & 0x3FFFFF)) * 4 + 4;   // past the last byte it can read
        if (io_range(c->sad, end)) return 0;
    }
    return 1;
}

// ---------------------------------------------------------------------------
// Fast path (s->fast): period_channels with a channel's overflows in a
// segment run by a loop of its format, and the mixer from the cache.
//
// Inside a segment nothing observes a channel's samples (the mix is read at
// capture ticks and at the period's end, which end the segments), so a PCM
// or PSG channel only needs the sample of its last overflow there; the
// skipped reads have no effect (no I/O: channels_independent). ADPCM decodes
// every nibble (its state needs them).

// A sample byte as mem8 reads it, with main RAM's base in a register (the
// loops below keep their state in locals: the call on the other path would
// otherwise make the compiler reload it).
static HDS_INLINE u8 ram8(HdsDs *ds, const u8 *ram, u32 a)
{
    if ((a >> 24) == 0x02) return ram[a & (HDS_MAIN_RAM_SIZE - 1)];
    return (u8)hds_dma_read(ds, 1, a, 1);
}

// PCM8 / PCM16 sample at pos (>= 0), as next_sample reads it.
static HDS_INLINE s32 pcm_read(HdsDs *ds, const u8 *ram, u32 sad, int f, s32 pos)
{
    if (f == 0) return (s32)(s8)ram8(ds, ram, sad + (u32)pos) << 8;
    {
        u32 a = sad + (u32)pos * 2;
        return (s16)(ram8(ds, ram, a) | (ram8(ds, ram, a + 1) << 8));
    }
}

// The one-shot end (next_sample's): stop, keep the last sample with Hold.
// Returns the sample left.
static HDS_INLINE s32 channel_stop(SpuChannel *c, u32 cnt, s32 last)
{
    s32 smp = (cnt & 0x8000) ? last : 0;
    c->active = 0;
    c->cnt = cnt & ~0x80000000u;
    c->sample = smp;
    c->prev = smp;
    return smp;
}

// refresh() with the new level given (no reload of the fields just stored:
// on Xenon each would be a load-hit-store); sums[0..1] get the change.
static HDS_INLINE void refresh_level(SpuChannel *c, s32 lv, s32 *sums)
{
    s32 l = (s32)(((s64)lv * c->pl) >> 10), r = (s32)(((s64)lv * c->pr) >> 10);
    sums[0] += l - c->l;
    sums[1] += r - c->r;
    c->lvl = lv;
    c->l = l;
    c->r = r;
}

// The runs below: k (>= 1) overflows of a channel past its start delay,
// ADPCM header and first sample, then the cache refresh. Each returns 1 when
// the channel stopped. Past that start, the level is sample x mul in every
// case (a stopped channel without Hold outputs 0).

static HDS_INLINE int pcm_run(HdsDs *ds, SpuChannel *c, int f, u32 k, s32 *sums)
{
    const u8 *ram = ds->mainRam;
    u32 per = f == 0 ? 4 : 2, pnt = c->pnt, len = c->len & 0x3FFFFF, sad = c->sad;
    s32 total = (s32)((pnt + len) * per), pos = c->pos, smp;
    int moved = 0;
    for (;;)
    {
        s32 prev = pos;
        pos++;
        if (pos >= total)
        {
            u32 cnt = c->cnt;
            if (((cnt >> 27) & 3) <= 1)
            {
                pos = (s32)(pnt * per);
                c->firstPass = 0;
            }
            else
            {
                // the last sample read was at prev (this run) or is c->sample already
                c->pos = pos;
                smp = channel_stop(c, cnt, moved && (cnt & 0x8000) ? pcm_read(ds, ram, sad, f, prev) : c->sample);
                refresh_level(c, smp * c->mul, sums);
                return 1;
            }
        }
        if (--k == 0) break;
        moved = 1;
    }
    smp = pcm_read(ds, ram, sad, f, pos);
    // the sample before it (output interpolation): the one held, or read again after several overflows
    c->prev = !moved || !s_spuInterp ? c->sample : pcm_read(ds, ram, sad, f, pos > (s32)(pnt * per) ? pos - 1 : total - 1);
    c->pos = pos;
    c->sample = smp;
    refresh_level(c, smp * c->mul, sums);
    return 0;
}

static HDS_INLINE int adpcm_run(HdsDs *ds, SpuChannel *c, u32 k, s32 *sums)
{
    const u8 *ram = ds->mainRam;
    u32 pnt = c->pnt, len = c->len & 0x3FFFFF, sad = c->sad;
    s32 total = (s32)((pnt + len - 1) * 8), loopPos = (s32)(pnt * 8) - 8;
    s32 pos = c->pos, val = c->adpcmVal, before = c->sample;
    u32 row = (u32)c->adpcmIdx * 16;   // the index's table row
    int first = c->firstPass, moved = 0;
    do
    {
        u32 nib, d;
        u8 b;
        if (moved) before = val;   // the sample before the last one decoded (output interpolation)
        pos++;
        if (pos >= total)
        {
            u32 cnt = c->cnt;
            if (((cnt >> 27) & 3) <= 1)
            {
                pos = loopPos;
                first = 0;
                val = c->loopVal;
                row = (u32)c->loopIdx * 16;
            }
            else
            {
                s32 smp;
                c->pos = pos;
                c->firstPass = first;
                c->adpcmVal = val;
                c->adpcmIdx = (s32)(row >> 4);
                smp = channel_stop(c, cnt, moved ? val : c->sample);   // the last sample decoded
                refresh_level(c, smp * c->mul, sums);
                return 1;
            }
        }
        if (first && pnt >= 1 && pos == loopPos)
        {
            c->loopVal = val;   // the state "that originally appeared" at the loop start
            c->loopIdx = (s32)(row >> 4);
        }
        nib = (u32)(pos + 8);
        b = ram8(ds, ram, sad + (nib >> 1));
        d = (nib & 1) ? (u32)(b >> 4) : (u32)(b & 15);
        {
            // the low clamp is -7FFFh after a subtraction; after an addition
            // only the header's -8000h with a zero step can be below it, and
            // it stays (-8000h + bit 3: no branch on the nibble's sign)
            s32 lo = -0x8000 + (s32)((d >> 3) & 1);
            val += s_adpcmDiff[row + d];
            if (val > 0x7FFF) val = 0x7FFF;
            if (val < lo) val = lo;
        }
        row = s_adpcmNext[row + d];
        moved = 1;
    } while (--k);
    c->pos = pos;
    c->firstPass = first;
    c->adpcmVal = val;
    c->adpcmIdx = (s32)(row >> 4);
    c->prev = before;
    c->sample = val;
    refresh_level(c, val * c->mul, sums);
    return 0;
}

static HDS_INLINE int psg_run(SpuChannel *c, int n, u32 k, s32 *sums)
{
    s32 pos = (s32)((u32)c->pos + k), smp, before = c->sample;
    c->pos = pos;
    if (n >= 8 && n <= 13)
    {
        u32 duty = (c->cnt >> 24) & 7, step = (u32)pos & 7, step0 = (u32)(pos - 1) & 7;
        smp = (duty != 7 && step >= 7 - duty) ? 0x7FFF : -0x7FFF;
        if (k > 1) before = (duty != 7 && step0 >= 7 - duty) ? 0x7FFF : -0x7FFF;
    }
    else if (n >= 14)
    {
        u32 x = c->noise, bit = 0, last = 0, turns = k;
        do
        {
            last = bit;
            bit = x & 1;
            x = bit ? (x >> 1) ^ 0x6000 : x >> 1;
        } while (--k);
        c->noise = x;
        smp = bit ? -0x7FFF : 0x7FFF;
        if (turns > 1) before = last ? -0x7FFF : 0x7FFF;   // the sample before (output interpolation)
    }
    else
        smp = 0;
    c->prev = before;
    c->sample = smp;
    refresh_level(c, smp * c->mul, sums);
    return 0;
}

// The start delay, the ADPCM header and the first sample: next_sample, an
// overflow at a time (the runs then never meet a first-pass negative
// position, where the level is 0, even after a format change without a
// restart). Returns the overflows left for a run; 0 when none is left or
// the channel stopped (the cache refreshed, the timer set).
static HDS_NOINLINE u32 channel_first_steps(HdsDs *ds, SpuChannel *c, int n, u32 k, s32 *sums)
{
    while (c->delay || (c->firstPass && c->pos < 0))
    {
        c->prev = c->sample;
        next_sample(ds, c, n);
        if (!c->active) c->timer = c->tmr;   // stopped: the reloaded value, no longer clocked
        if (!c->active || --k == 0)
        {
            refresh(c, &sums[0], &sums[1]);
            return 0;
        }
    }
    return k;
}

// A channel's overflows in a segment (the first one `ticks` before the
// segment's end), with the format loops and the cache refresh; sums[0..1]
// get the change of its panned values. Returns 1, or 2 when the channel
// stopped. Out of line: the segment loop that calls it then keeps its few
// variables in registers (inlined, its spills were reloaded at every
// channel, load-hit-stores on Xenon), and the calls only come with work.
static HDS_NOINLINE int channel_overflows(HdsDs *ds, SpuChannel *c, int n, u32 ticks, s32 *sums)
{
    u32 tmr = c->tmr, per = 0x10000 - tmr, k = 1;
    int f, stop;
    while (ticks >= per)
    {
        ticks -= per;
        k++;
    }
    c->timer = tmr + ticks;
    if (c->delay || (c->firstPass && c->pos < 0))
    {
        k = channel_first_steps(ds, c, n, k, sums);
        if (!k) return c->active ? 1 : 2;
    }
    f = format(c);
    if (f == 2) stop = adpcm_run(ds, c, k, sums);
    else if (f == 3) stop = psg_run(c, n, k, sums);
    else stop = pcm_run(ds, c, f, k, sums);
    if (stop) c->timer = tmr;   // stopped at an overflow: the reloaded value, no longer clocked
    return 1 + stop;
}

// Only the channels of s->activeMask (valid with s->indep) are visited: the
// others' cache lines are not touched.
static HDS_INLINE void period_channels_fast(HdsDs *ds, Spu *s, s32 *sumOutL, s32 *sumOutR)
{
    int n;
    u32 left = SPU_CYCLES / 2, mask = s->activeMask, bit;
    s32 sums[2];
    int stopped = 0;
    sums[0] = s->sumL;
    sums[1] = s->sumR;
    while (left)
    {
        u32 seg = left;
        for (n = 0; n < 2; n++)
            if (s->cap[n].active && 0x10000 - s->cap[n].timer < seg) seg = 0x10000 - s->cap[n].timer;
        for (n = 0, bit = 1; n < 16; n++, bit <<= 1)
            if (mask & bit)
            {
                SpuChannel *c = &s->ch[n];
                u32 t = c->timer, d = 0x10000 - t;
                if (d > seg) c->timer = t + seg;   // no overflow in this segment
                else if (channel_overflows(ds, c, n, seg - d, sums) == 2)
                {
                    mask &= ~bit;
                    stopped = 1;
                }
            }
        for (n = 0; n < 2; n++)
            if (s->cap[n].active)
            {
                SpuCapture *k = &s->cap[n];
                k->timer += seg;
                if (k->timer >= 0x10000)
                {
                    k->timer = k->timer - 0x10000 + s->ch[n * 2 + 1].tmr;
                    capture_sample(ds, s, n, sums[0], sums[1]);
                    stopped |= !k->active;
                }
            }
        left -= seg;
    }
    s->sumL = sums[0];
    s->sumR = sums[1];
    *sumOutL = sums[0];
    *sumOutR = sums[1];
    if (stopped) s->indepDirty = 1;
}

// The speaker output of a period's mix (master volume, bias, clip) into the host buffer.
static HDS_INLINE void output_push(Spu *s, const SpuMix *pmx)
{
    s32 lv[2];
    int side;
    u32 master = vol7(s->soundcnt & 0x7F);
    for (side = 0; side < 2; side++)
    {
        u32 sel = (s->soundcnt >> (8 + side * 2)) & 3;
        s32 v = sel == 0 ? (side ? pmx->mixR : pmx->mixL) : sel == 1 ? (side ? pmx->ch1R : pmx->ch1L)
              : sel == 2 ? (side ? pmx->ch3R : pmx->ch3L) : (side ? pmx->ch1R + pmx->ch3R : pmx->ch1L + pmx->ch3L);
        s64 m = (s64)v * master;              // 20.8 x N/128/64 -> drop 8 + 13 fraction bits
        s32 o = (s32)(m >> 21);
        if (!(s->soundcnt & 0x8000)) o = 0;
        o += s->bias;
        if (o < 0) o = 0;
        if (o > 0x3FF) o = 0x3FF;
        lv[side] = o;
    }
    s->last10[0] = lv[0];
    s->last10[1] = lv[1];
    {
        u32 i = (s->head + s->count) % SPU_BUF;
        s->out[i * 2] = (s16)((lv[0] - 0x200) << 6);
        s->out[i * 2 + 1] = (s16)((lv[1] - 0x200) << 6);
        if (s->count < SPU_BUF) s->count++;
        else s->head = (s->head + 1) % SPU_BUF;
    }
}

// The fast path's indep / activeMask, recomputed after a change
static HDS_INLINE void fast_refresh(Spu *s)
{
    if (s->indepDirty)
    {
        u32 mask = 0;
        int n;
        for (n = 0; n < 16; n++)
            if (s->ch[n].active) mask |= 1u << n;
        s->activeMask = mask;
        s->indep = channels_independent(s);
        s->indepDirty = 0;
    }
}

// Output interpolation (hds_spu_set_interp): each playing channel's value at the output time moved from its
// sample towards a mix of the sample before and it, by the timer's phase in the sample's period (as melonDS's
// audio interpolation, which reaches the sample at the end of its period). Only the speaker output gets it: the
// capture units read the channels as the hardware does, so the machine's state never depends on it.
static u16 s_cosw[257];   // cosine weights, 0..32768

static HDS_NOINLINE void interp_correct(const Spu *s, SpuMix *m)
{
    int n;
    for (n = 0; n < 16; n++)
    {
        const SpuChannel *c = &s->ch[n];
        s32 d = c->prev - c->sample, corr, l, r;
        u32 per, ph, t, w;
        s64 lv;
        if (!d || !c->active || c->delay || (c->firstPass && c->pos < 0)) continue;
        per = 0x10000 - c->tmr;
        ph = c->timer - c->tmr;                     // ticks since the sample came
        if (ph >= per) continue;
        t = (u32)(((u64)ph << 8) / per);            // phase 0..255
        w = s_spuInterp == 2 ? s_cosw[t] : t << 7;  // weight of the new sample, 0..32768
        corr = (s32)(((s64)d * (s32)(32768 - w)) >> 15);   // interpolated - sample
        lv = (s64)corr * c->mul;
        l = (s32)((lv * c->pl) >> 10);
        r = (s32)((lv * c->pr) >> 10);
        if (n == 1) { m->ch1L += l; m->ch1R += r; if (s->soundcnt & 0x1000) continue; }
        if (n == 3) { m->ch3L += l; m->ch3R += r; if (s->soundcnt & 0x2000) continue; }
        m->mixL += l;
        m->mixR += r;
    }
}

void hds_spu_set_interp(int mode)
{
    int i;
    s_spuInterp = mode >= 0 && mode <= 2 ? mode : 0;
    for (i = 0; i <= 256; i++)
    {
        // (1 - cos(pi x)) / 2 by its Taylor-free form: a table built once with the C library
        double x = i / 256.0;
        s_cosw[i] = (u16)((1.0 - cos(3.14159265358979 * x)) * 16384.0 + 0.5);
    }
}

int hds_spu_get_interp(void) { return s_spuInterp; }

static HDS_INLINE void output_sample(HdsDs *ds)
{
    Spu *s = S(ds);
    SpuMix mx;
    if (s->fast)
    {
        s32 sumL, sumR;
        fast_refresh(s);
        if (s->indep) period_channels_fast(ds, s, &sumL, &sumR);
        else
        {
            period_steps(ds, s);
            sumL = s->sumL;
            sumR = s->sumR;
        }
        compute_mix_fast(s, sumL, sumR, &mx);
    }
    else
    {
        if (channels_independent(s)) period_channels(ds, s);
        else period_steps(ds, s);
        compute_mix(s, &mx);
    }
    if (s_spuInterp) interp_correct(s, &mx);
    output_push(s, &mx);
}

// ---------------------------------------------------------------------------
// Batches (fast path, hds_ds_set_spu_batch > 1): the event's periods a channel at a time.
//
// period_channels_fast makes a call per channel overflow (about 12 an output sample in a race of Mario Kart DS), and
// on Xenon each such call saves and reloads 18 registers (load-hit-stores): most of the sound's time. Here each
// channel runs through all the observation points of the event (the ends of its periods and the capture units'
// ticks, the only times its value is read) in one call, its state in locals, its level written per point; then the
// captures and the outputs are made in time order from those values. The same results: a channel's samples depend
// only on its own timer and the memory it reads, and between two observation points nothing reads its value.
// Channels whose sample memory an active capture unit writes ("dependent": the SDK plays its capture buffers on
// channels 1 and 3) still move between the points in time order, as in period_channels_fast, so that they read
// what the captures wrote before them. The PCM / PSG / ADPCM loops are period_channels_fast's (pcm_run, psg_run,
// adpcm_run) with their state in locals; channels at their start (delay, ADPCM header) or reading outside main RAM
// take the per-point path (channel_overflows).

#define SPU_MAXOBS 72   // observation points of a batch (8 periods and two capture units at the output rate: 24)

struct SpuObs
{
    s32 l, r, lvl, sample;
    int active;
};

struct SpuBatch
{
    u32 t[SPU_MAXOBS];          // the points, in timer ticks from the event's start (sorted, distinct)
    u8 end[SPU_MAXOBS];         // 1 at a period's end (an output sample)
    u32 seg[SPU_MAXOBS];        // ticks from the point before (or the event's start)
    s32 dL[SPU_MAXOBS], dR[SPU_MAXOBS];   // change of the 16-channel sums at each point (independent channels)
    SpuObs ch03[4][SPU_MAXOBS]; // channels 0-3 at each point (the capture units and the mixer read them)
};
static SpuBatch s_batch;
static int s_spuBatchPath = 1;   // hds_spu_set_batch_path (A/B checks)

void hds_spu_set_batch_path(int on) { s_spuBatchPath = on ? 1 : 0; }

// After a channel's step at point j: its level and panned values (from lvl, no reload of the fields)
static HDS_INLINE void batch_put(SpuBatch *b, int n, int j, s32 lvl, s32 l, s32 r, s32 l0, s32 r0, s32 smp, int active)
{
    b->dL[j] += l - l0;
    b->dR[j] += r - r0;
    if (n < 4)
    {
        SpuObs *o = &b->ch03[n][j];
        o->l = l;
        o->r = r;
        o->lvl = lvl;
        o->sample = smp;
        o->active = active;
    }
}

// A channel through the points by its own per-point path (channel_overflows): any state, any memory
static HDS_NOINLINE void batch_channel_generic(HdsDs *ds, SpuBatch *b, int nobs, SpuChannel *c, int n, int *stopped)
{
    s32 l0 = c->l, r0 = c->r, sums[2] = { 0, 0 };
    u32 prev = 0;
    int j;
    for (j = 0; j < nobs; j++)
    {
        u32 seg = b->t[j] - prev;
        prev = b->t[j];
        if (c->active)
        {
            u32 t = c->timer, d = 0x10000 - t;
            if (d > seg) c->timer = t + seg;
            else if (channel_overflows(ds, c, n, seg - d, sums) == 2) *stopped = 1;
        }
        batch_put(b, n, j, c->lvl, c->l, c->r, l0, r0, c->sample, c->active);
    }
}

// One function per format (fewer live values: the per-point loop keeps them in registers on Xenon). Each walks
// the points' segments (b->seg), runs the overflows of each segment as pcm_run / adpcm_run / psg_run do, and
// writes the level at each point (batch_put). Returns 1 when the channel stopped (state stored back either way).

// The overflows of a segment: k (0: none), the timer after it
static HDS_INLINE u32 batch_k(u32 *t, u32 seg, u32 tmr, u32 per)
{
    u32 d = 0x10000 - *t, ticks, k = 1;
    if (d > seg)
    {
        *t += seg;
        return 0;
    }
    ticks = seg - d;
    while (ticks >= per)
    {
        ticks -= per;
        k++;
    }
    *t = tmr + ticks;
    return k;
}

static HDS_NOINLINE int batch_adpcm(const u8 *ram, SpuBatch *b, int nobs, SpuChannel *c, int n)
{
    const u32 rmask = HDS_MAIN_RAM_SIZE - 1;
    u32 tmr = c->tmr, per = 0x10000 - tmr, t = c->timer, cnt = c->cnt, pnt = c->pnt, sad = c->sad;
    s32 total = (s32)((pnt + (c->len & 0x3FFFFF) - 1) * 8), loopPos = (s32)(pnt * 8) - 8;
    s32 l0 = c->l, r0 = c->r, lvl = c->lvl, l = l0, r = r0, smp = c->sample, pos = c->pos, val = c->adpcmVal;
    u32 row = (u32)c->adpcmIdx * 16;
    int first = c->firstPass, active = 1, j;
    for (j = 0; j < nobs; j++)
    {
        u32 k = active ? batch_k(&t, b->seg[j], tmr, per) : 0;
        if (k)
        {
            int moved = 0;
            do
            {
                u32 nib, dn;
                u8 by;
                pos++;
                if (pos >= total)
                {
                    if (((cnt >> 27) & 3) <= 1)
                    {
                        pos = loopPos;
                        first = 0;
                        val = c->loopVal;
                        row = (u32)c->loopIdx * 16;
                    }
                    else
                    {
                        smp = (cnt & 0x8000) ? (moved ? val : smp) : 0;
                        active = 0;
                        t = tmr;
                        break;
                    }
                }
                if (first && pnt >= 1 && pos == loopPos)
                {
                    c->loopVal = val;   // the state "that originally appeared" at the loop start
                    c->loopIdx = (s32)(row >> 4);
                }
                nib = (u32)(pos + 8);
                by = ram[(sad + (nib >> 1)) & rmask];
                dn = (nib & 1) ? (u32)(by >> 4) : (u32)(by & 15);
                {
                    s32 lo = -0x8000 + (s32)((dn >> 3) & 1);
                    val += s_adpcmDiff[row + dn];
                    if (val > 0x7FFF) val = 0x7FFF;
                    if (val < lo) val = lo;
                }
                row = s_adpcmNext[row + dn];
                moved = 1;
            } while (--k);
            if (active) smp = val;
            lvl = smp * c->mul;
            l = (s32)(((s64)lvl * c->pl) >> 10);
            r = (s32)(((s64)lvl * c->pr) >> 10);
        }
        batch_put(b, n, j, lvl, l, r, l0, r0, smp, active);
    }
    c->timer = t;
    c->pos = pos;
    c->firstPass = first;
    c->sample = smp;
    c->adpcmVal = val;
    c->adpcmIdx = (s32)(row >> 4);
    c->lvl = lvl;
    c->l = l;
    c->r = r;
    if (active) return 0;
    c->active = 0;
    c->cnt = cnt & ~0x80000000u;
    return 1;
}

static HDS_NOINLINE int batch_pcm(const u8 *ram, SpuBatch *b, int nobs, SpuChannel *c, int n)
{
    const u32 rmask = HDS_MAIN_RAM_SIZE - 1;
    int f = format(c), sh = f == 0 ? 0 : 1, active = 1, j;
    u32 tmr = c->tmr, per = 0x10000 - tmr, t = c->timer, cnt = c->cnt, sad = c->sad, pers = f == 0 ? 4u : 2u;
    s32 total = (s32)((c->pnt + (c->len & 0x3FFFFF)) * pers), loopPos = (s32)(c->pnt * pers);
    s32 l0 = c->l, r0 = c->r, lvl = c->lvl, l = l0, r = r0, smp = c->sample, pos = c->pos;
    for (j = 0; j < nobs; j++)
    {
        u32 k = active ? batch_k(&t, b->seg[j], tmr, per) : 0;
        if (k)
        {
            s32 prevPos = pos, rp;
            int moved = 0;
            for (;;)
            {
                prevPos = pos;
                pos++;
                if (pos >= total)
                {
                    if (((cnt >> 27) & 3) <= 1)
                    {
                        pos = loopPos;
                        c->firstPass = 0;
                    }
                    else
                    {
                        active = 0;
                        break;
                    }
                }
                if (--k == 0) break;
                moved = 1;
            }
            rp = pos;
            if (!active)
            {
                t = tmr;   // stopped at an overflow: the reloaded value, no longer clocked
                rp = moved && (cnt & 0x8000) ? prevPos : -1;   // the last sample read (Hold), else smp as it is
            }
            if (rp >= 0)
            {
                u32 a = sad + ((u32)rp << sh);
                smp = f == 0 ? (s32)(s8)ram[a & rmask] << 8 : (s32)(s16)(ram[a & rmask] | (ram[(a + 1) & rmask] << 8));
            }
            if (!active && !(cnt & 0x8000)) smp = 0;
            lvl = smp * c->mul;
            l = (s32)(((s64)lvl * c->pl) >> 10);
            r = (s32)(((s64)lvl * c->pr) >> 10);
        }
        batch_put(b, n, j, lvl, l, r, l0, r0, smp, active);
    }
    c->timer = t;
    c->pos = pos;
    c->sample = smp;
    c->lvl = lvl;
    c->l = l;
    c->r = r;
    if (active) return 0;
    c->active = 0;
    c->cnt = cnt & ~0x80000000u;
    return 1;
}

static HDS_NOINLINE int batch_psg(SpuBatch *b, int nobs, SpuChannel *c, int n)
{
    u32 tmr = c->tmr, per = 0x10000 - tmr, t = c->timer, cnt = c->cnt, noise = c->noise;
    s32 l0 = c->l, r0 = c->r, lvl = c->lvl, l = l0, r = r0, smp = c->sample, pos = c->pos;
    int j;
    for (j = 0; j < nobs; j++)
    {
        u32 k = batch_k(&t, b->seg[j], tmr, per);
        if (k)
        {
            pos = (s32)((u32)pos + k);
            if (n >= 8 && n <= 13)
            {
                u32 duty = (cnt >> 24) & 7, step = (u32)pos & 7;
                smp = (duty != 7 && step >= 7 - duty) ? 0x7FFF : -0x7FFF;
            }
            else if (n >= 14)
            {
                u32 bit;
                do
                {
                    bit = noise & 1;
                    noise = bit ? (noise >> 1) ^ 0x6000 : noise >> 1;
                } while (--k);
                smp = bit ? -0x7FFF : 0x7FFF;
            }
            else
                smp = 0;
            lvl = smp * c->mul;
            l = (s32)(((s64)lvl * c->pl) >> 10);
            r = (s32)(((s64)lvl * c->pr) >> 10);
        }
        batch_put(b, n, j, lvl, l, r, l0, r0, smp, 1);
    }
    c->timer = t;
    c->pos = pos;
    c->noise = noise;
    c->sample = smp;
    c->lvl = lvl;
    c->l = l;
    c->r = r;
    return 0;
}

// Does an active capture unit write the memory a channel can read?
static HDS_INLINE int batch_dependent(const Spu *s, const SpuChannel *c)
{
    int m;
    u32 start, end;
    if (format(c) == 3) return 0;
    start = c->sad;
    end = c->sad + ((u32)c->pnt + (c->len & 0x3FFFFF)) * 4 + 4;
    for (m = 0; m < 2; m++)
    {
        const SpuCapture *k = &s->cap[m];
        u32 ks, ke;
        if (!k->active) continue;
        ks = k->dad;
        ke = k->dad + (u32)(k->len ? k->len : 1) * 4;
        if (start < ke && ks < end) return 1;
    }
    return 0;
}

// The mixer at point j (compute_mix_fast with channels 0-3 as they were there)
static HDS_INLINE void batch_mix(const Spu *s, const SpuBatch *b, int j, s32 sumL, s32 sumR, SpuMix *m)
{
    const SpuObs *o0 = &b->ch03[0][j], *o1 = &b->ch03[1][j], *o2 = &b->ch03[2][j], *o3 = &b->ch03[3][j];
    s32 l0 = o0->l, r0 = o0->r, l2 = o2->l, r2 = o2->r;
    s32 mixL = sumL - o0->l - o2->l, mixR = sumR - o0->r - o2->r;
    if ((s->cap[0].cnt & 0x81) == 0x81 && o0->active)
    {
        s64 lv = (s64)o0->lvl + o1->lvl;
        l0 = (s32)((lv * s->ch[0].pl) >> 10);
        r0 = (s32)((lv * s->ch[0].pr) >> 10);
    }
    if ((s->cap[1].cnt & 0x81) == 0x81 && o2->active)
    {
        s64 lv = (s64)o2->lvl + o3->lvl;
        l2 = (s32)((lv * s->ch[2].pl) >> 10);
        r2 = (s32)((lv * s->ch[2].pr) >> 10);
    }
    mixL += l0 + l2;
    mixR += r0 + r2;
    if (s->soundcnt & 0x1000) { mixL -= o1->l; mixR -= o1->r; }
    if (s->soundcnt & 0x2000) { mixL -= o3->l; mixR -= o3->r; }
    m->mixL = mixL;
    m->mixR = mixR;
    m->ch1L = o1->l;
    m->ch1R = o1->r;
    m->ch3L = o3->l;
    m->ch3R = o3->r;
}

// The value a capture unit writes at point j (capture_sample's fast path)
static HDS_INLINE s32 batch_capture_value(const Spu *s, const SpuBatch *b, int j, int n, s32 sumL, s32 sumR)
{
    const SpuCapture *k = &s->cap[n];
    if (k->cnt & 0x02)
    {
        const SpuObs *a = &b->ch03[n * 2][j], *bb = &b->ch03[n * 2 + 1][j];
        if (k->cnt & 0x01)
        {
            s32 sum = (s32)(((s64)a->lvl + bb->lvl) >> 3);
            return (s32)(((u32)sum & 0xFFFFFFu) ^ 0x800000u) - 0x800000;
        }
        if (a->sample < 0 && bb->sample < 0) return -0x800000;
        return a->lvl >> 3;
    }
    {
        SpuMix m;
        batch_mix(s, b, j, sumL, sumR, &m);
        return clip16_8(n == 0 ? m.mixL : m.mixR);
    }
}

// The points of `periods` periods; 0 when there are more than SPU_MAXOBS (the caller then goes a period at a time)
static int batch_points(const Spu *s, SpuBatch *b, int periods)
{
    u32 next[2], step[2], endT = (u32)periods * (SPU_CYCLES / 2), pe = SPU_CYCLES / 2, last = 0;
    int m, nobs = 0;
    for (m = 0; m < 2; m++)
    {
        const SpuCapture *k = &s->cap[m];
        next[m] = k->active ? 0x10000 - k->timer : 0xFFFFFFFFu;
        step[m] = 0x10000 - s->ch[m * 2 + 1].tmr;
    }
    for (;;)
    {
        u32 t = pe;
        if (next[0] < t) t = next[0];
        if (next[1] < t) t = next[1];
        if (t > endT) break;
        if (nobs == SPU_MAXOBS) return 0;
        b->t[nobs] = t;
        b->seg[nobs] = t - last;
        b->end[nobs] = t == pe;
        last = t;
        nobs++;
        for (m = 0; m < 2; m++)
            if (next[m] == t) next[m] += step[m];
        if (t == pe) pe += SPU_CYCLES / 2;
    }
    return nobs;
}

// The points in time order: the dependent channels move, then the capture units sample, then the output.
// Capture writes to main RAM are stored here (write7's main RAM path: the store and the JIT's code check,
// made once per 1 KB page and capture unit in a batch: no ARM code runs before the batch ends, so later writes to
// a page already checked find no code there); elsewhere through write_capture.
static HDS_NOINLINE int batch_replay(HdsDs *ds, Spu *s, SpuBatch *b, int nobs, u32 dep)
{
    u8 *ram = ds->mainRam;
    u32 head = s->head, count = s->count, lastPage[2] = { 0xFFFFFFFFu, 0xFFFFFFFFu }, bit;
    s32 dsL = 0, dsR = 0, gs[2];
    int j, n, stopped = 0;
    for (j = 0; j < nobs; j++)
    {
        u32 seg = b->seg[j];
        s32 sumL, sumR;
        if (dep)
            for (n = 0, bit = 1; n < 16; n++, bit <<= 1)
            {
                SpuChannel *c = &s->ch[n];
                if (!(dep & bit)) continue;
                if (c->active)
                {
                    u32 t = c->timer, d = 0x10000 - t;
                    if (d > seg) c->timer = t + seg;
                    else
                    {
                        gs[0] = gs[1] = 0;
                        if (channel_overflows(ds, c, n, seg - d, gs) == 2) stopped = 1;
                        dsL += gs[0];
                        dsR += gs[1];
                    }
                }
                if (n < 4)
                {
                    SpuObs *o = &b->ch03[n][j];
                    o->l = c->l;
                    o->r = c->r;
                    o->lvl = c->lvl;
                    o->sample = c->sample;
                    o->active = c->active;
                }
            }
        sumL = b->dL[j] + dsL;
        sumR = b->dR[j] + dsR;
        for (n = 0; n < 2; n++)
        {
            SpuCapture *k = &s->cap[n];
            u32 kt;
            if (!k->active) continue;
            kt = k->timer + seg;
            if (kt < 0x10000)
            {
                k->timer = kt;
                continue;
            }
            k->timer = kt - 0x10000 + s->ch[n * 2 + 1].tmr;
            {
                s32 v = batch_capture_value(s, b, j, n, sumL, sumR);
                u32 a = k->dad + k->pos;
                if ((a >> 24) == 0x02)
                {
                    u8 *p = ram + (a & (HDS_MAIN_RAM_SIZE - 1));
                    u32 lenBytes = (u32)(k->len ? k->len : 1) * 4;
                    if (k->cnt & 0x08)
                    {
                        s32 i = v >> 16;
                        if ((v & 0x8000) && v < 0) i = -((-v) >> 16);
                        p[0] = (u8)i;
                        k->pos += 1;
                    }
                    else
                    {
                        hds_store_le16(p, (u16)(v >> 8));
                        k->pos += 2;
                    }
                    if ((a >> 10) != lastPage[n] && ds->jitDomain)
                    {
                        lastPage[n] = a >> 10;
                        hds_jit_domain_wrote(ds->jitDomain, p);
                    }
                    if (k->pos >= lenBytes)
                    {
                        if (k->cnt & 0x04)
                        {
                            k->active = 0;
                            k->cnt &= 0x7F;
                            stopped = 1;
                        }
                        else
                            k->pos = 0;
                    }
                }
                else
                {
                    write_capture(ds, k, v);
                    stopped |= !k->active;
                }
            }
        }
        if (b->end[j])
        {
            // output_push with the ring's position in locals
            SpuMix mx;
            s32 lv[2];
            int side;
            u32 master = vol7(s->soundcnt & 0x7F), i;
            batch_mix(s, b, j, sumL, sumR, &mx);
            for (side = 0; side < 2; side++)
            {
                u32 sel = (s->soundcnt >> (8 + side * 2)) & 3;
                s32 v = sel == 0 ? (side ? mx.mixR : mx.mixL) : sel == 1 ? (side ? mx.ch1R : mx.ch1L)
                      : sel == 2 ? (side ? mx.ch3R : mx.ch3L) : (side ? mx.ch1R + mx.ch3R : mx.ch1L + mx.ch3L);
                s32 o = (s32)(((s64)v * master) >> 21);
                if (!(s->soundcnt & 0x8000)) o = 0;
                o += s->bias;
                if (o < 0) o = 0;
                if (o > 0x3FF) o = 0x3FF;
                lv[side] = o;
            }
            i = (head + count) % SPU_BUF;
            s->out[i * 2] = (s16)((lv[0] - 0x200) << 6);
            s->out[i * 2 + 1] = (s16)((lv[1] - 0x200) << 6);
            if (count < SPU_BUF) count++;
            else head = (head + 1) % SPU_BUF;
            if (j == nobs - 1)
            {
                s->last10[0] = lv[0];
                s->last10[1] = lv[1];
            }
        }
    }
    s->head = head;
    s->count = count;
    s->sumL = b->dL[nobs - 1] + dsL;
    s->sumR = b->dR[nobs - 1] + dsR;
    return stopped;
}

// `periods` output samples (fast path, channels independent); 0 when the batch does not apply
static HDS_NOINLINE int batch_fast(HdsDs *ds, Spu *s, int periods)
{
    SpuBatch *b = &s_batch;
    int nobs = batch_points(s, b, periods), n, j, stopped = 0;
    u32 dep = 0, mask, bit;
    if (!nobs) return 0;
    {
        // the sums start from the current ones (each channel then adds its change)
        s32 baseL = s->sumL, baseR = s->sumR;
        for (j = 0; j < nobs; j++)
        {
            b->dL[j] = baseL;
            b->dR[j] = baseR;
        }
    }
    // channels 0-3 as they are (inactive ones keep their values through the batch)
    for (n = 0; n < 4; n++)
    {
        const SpuChannel *c = &s->ch[n];
        SpuObs o;
        o.l = c->l;
        o.r = c->r;
        o.lvl = c->lvl;
        o.sample = c->sample;
        o.active = c->active;
        for (j = 0; j < nobs; j++) b->ch03[n][j] = o;
    }
    mask = s->activeMask;
    for (n = 0, bit = 1; n < 16; n++, bit <<= 1)
    {
        SpuChannel *c = &s->ch[n];
        u32 end;
        if (!(mask & bit)) continue;
        if (batch_dependent(s, c))
        {
            dep |= bit;
            continue;
        }
        end = c->sad + ((u32)c->pnt + (c->len & 0x3FFFFF)) * 4 + 4;
        if (c->delay || (c->firstPass && c->pos < 0) || (format(c) != 3 && ((c->sad >> 24) != 0x02 || ((end - 1) >> 24) != 0x02)))
            batch_channel_generic(ds, b, nobs, c, n, &stopped);
        else if (format(c) == 2)
            stopped |= batch_adpcm(ds->mainRam, b, nobs, c, n);
        else if (format(c) == 3)
            batch_psg(b, nobs, c, n);
        else
            stopped |= batch_pcm(ds->mainRam, b, nobs, c, n);
    }
    stopped |= batch_replay(ds, s, b, nobs, dep);
    if (stopped) s->indepDirty = 1;
    return 1;
}

// ---------------------------------------------------------------------------

void hds_spu_reset(HdsDs *ds)
{
    int fast = ds->spu ? S(ds)->fast : 1;
    adpcm_tables();
    if (!ds->spu) ds->spu = calloc(1, sizeof(Spu));
    if (!ds->spu) return;
    memset(ds->spu, 0, sizeof(Spu));
    S(ds)->fast = fast;
    refresh_all(S(ds));
    hds_sched_set(ds, HDS_EV_SPU, 2 * SPU_CYCLES);
}

void hds_spu_set_fast(HdsDs *ds, int on)
{
    if (!ds->spu) ds->spu = calloc(1, sizeof(Spu));
    if (!ds->spu) return;
    adpcm_tables();
    S(ds)->fast = on ? 1 : 0;
    refresh_all(S(ds));   // the reference path does not keep the cache
}

void hds_spu_destroy(HdsDs *ds)
{
    free(ds->spu);
    ds->spu = 0;
}

void hds_spu_event(HdsDs *ds)
{
    s64 t = ds->evTime[HDS_EV_SPU];
    if (!ds->spu) { hds_sched_cancel(ds, HDS_EV_SPU); return; }
    {
        // fast timing (hds_ds_set_spu_batch): `n` output samples per event, mixed from the
        // registers as they are now (a write takes effect up to n - 1 samples early)
        int n = ds->spuBatch > 1 ? ds->spuBatch : 1, i, done = 0;
        Spu *s = S(ds);
        HDS_PROF_BEGIN(prof, HDS_PROF_SPU);
        if (s->fast && n > 1 && s_spuBatchPath && !s_spuInterp)   // (interpolation: a period at a time)
        {
            fast_refresh(s);
            if (s->indep) done = batch_fast(ds, s, n);
        }
        if (!done)
            for (i = 0; i < n; i++) output_sample(ds);
        HDS_PROF_END(prof);
        hds_sched_set(ds, HDS_EV_SPU, t + 2 * (s64)SPU_CYCLES * n);
    }
}

// Micro-benchmark: one frame of output samples (547), from the state as it is
// now, through each path (reference, fast a period at a time, fast in batches
// of 8: batch_fast), `reps` times; main RAM and the sound state are put back
// after every run (capture writes), so the machine is left unchanged.
void hds_spu_bench(HdsDs *ds, int reps)
{
    Spu *s = S(ds), *saved;
    u8 *ram;
    u64 freq = hds_prof_frequency(), best[3] = { ~0ull, ~0ull, ~0ull };
    int r, mode, n, act = 0, oldFast;
    const u32 samples = 547;
    if (!s || !hds_prof_clock() || !freq) { HDS_WARN("[benchspu] no clock"); return; }
    for (n = 0; n < 2; n++)
        if (s->cap[n].active && (s->cap[n].dad >> 24) != 0x02)
        {
            HDS_WARN("[benchspu] capture %d outside main RAM: not run", n);
            return;
        }
    saved = (Spu *)malloc(sizeof(Spu));
    ram = (u8 *)malloc(HDS_MAIN_RAM_SIZE);
    if (!saved || !ram) { free(saved); free(ram); return; }
    memcpy(saved, s, sizeof(Spu));
    memcpy(ram, ds->mainRam, HDS_MAIN_RAM_SIZE);
    oldFast = s->fast;
    for (n = 0; n < 16; n++) act += s->ch[n].active;
    if (reps < 1) reps = 1;
    for (r = 0; r < reps; r++)
        for (mode = 0; mode < 3; mode++)
        {
            u64 t0, t;
            u32 i = 0;
            memcpy(s, saved, sizeof(Spu));
            s->fast = mode ? 1 : 0;
            s->indepDirty = 1;
            refresh_all(s);
            t0 = hds_prof_clock();
            if (mode == 2)
                for (; i + 8 <= samples; i += 8)
                {
                    fast_refresh(s);
                    if (!s->indep || !batch_fast(ds, s, 8))
                    {
                        u32 q;
                        for (q = 0; q < 8; q++) output_sample(ds);
                    }
                }
            for (; i < samples; i++) output_sample(ds);
            t = hds_prof_clock() - t0;
            if (t < best[mode]) best[mode] = t;
            memcpy(ds->mainRam, ram, HDS_MAIN_RAM_SIZE);
        }
    memcpy(s, saved, sizeof(Spu));
    s->fast = oldFast;
    s->indepDirty = 1;
    refresh_all(s);
    HDS_INFO("[benchspu] %d channels active, captures %d%d, %u samples, best of %d: reference %.3f ms, fast %.3f ms, batch %.3f ms "
             "(%.1f / %.1f / %.1f ns a sample)", act, s->cap[0].active, s->cap[1].active, samples, reps,
             best[0] * 1000.0 / (double)freq, best[1] * 1000.0 / (double)freq, best[2] * 1000.0 / (double)freq,
             best[0] * 1e9 / (double)freq / samples, best[1] * 1e9 / (double)freq / samples, best[2] * 1e9 / (double)freq / samples);
    free(saved);
    free(ram);
}

// Diagnostic: the fast path's cache against a recomputation from the
// channels' state (see hds_spu.h).
static int check_field(int *bad, const Spu *s, const void *field, const char *what, int n, s32 got, s32 want)
{
    if (got == want) return 0;
    if (*bad < 8)
        HDS_WARN("[spucheck] %s (channel %d, offset %u in the sound state): cached %08x, expected %08x",
                 what, n, (unsigned)((const u8 *)field - (const u8 *)s), (u32)got, (u32)want);
    (*bad)++;
    return 1;
}

int hds_spu_check(HdsDs *ds)
{
    Spu *s = S(ds);
    s32 sumL = 0, sumR = 0;
    u32 mask = 0;
    int n, bad = 0;
    if (!s || !s->fast) return 0;
    for (n = 0; n < 16; n++)
    {
        const SpuChannel *c = &s->ch[n];
        SpuChannel e = *c;
        channel_factors(&e);
        e.lvl = level32(&e);
        e.l = (s32)(((s64)e.lvl * e.pl) >> 10);
        e.r = (s32)(((s64)e.lvl * e.pr) >> 10);
        check_field(&bad, s, &c->mul, "mul", n, c->mul, e.mul);
        check_field(&bad, s, &c->pl, "pl", n, c->pl, e.pl);
        check_field(&bad, s, &c->pr, "pr", n, c->pr, e.pr);
        check_field(&bad, s, &c->lvl, "lvl", n, c->lvl, e.lvl);
        check_field(&bad, s, &c->l, "l", n, c->l, e.l);
        check_field(&bad, s, &c->r, "r", n, c->r, e.r);
        sumL += e.l;
        sumR += e.r;
        if (c->active) mask |= 1u << n;
    }
    check_field(&bad, s, &s->sumL, "sumL", -1, s->sumL, sumL);
    check_field(&bad, s, &s->sumR, "sumR", -1, s->sumR, sumR);
    if (!s->indepDirty)
    {
        check_field(&bad, s, &s->activeMask, "activeMask", -1, (s32)s->activeMask, (s32)mask);
        check_field(&bad, s, &s->indep, "indep", -1, s->indep, channels_independent(s));
    }
    if (bad) refresh_all(s);   // back in step (the run is no longer exact)
    return bad;
}

u32 hds_spu_take(HdsDs *ds, s16 *out, u32 max)
{
    Spu *s = S(ds);
    u32 n = 0;
    if (!s) return 0;
    while (n < max && s->count)
    {
        out[n * 2] = s->out[s->head * 2];
        out[n * 2 + 1] = s->out[s->head * 2 + 1];
        s->head = (s->head + 1) % SPU_BUF;
        s->count--;
        n++;
    }
    return n;
}

// ---------------------------------------------------------------------------
// Registers

static u32 reg_read32(Spu *s, u32 off)
{
    if (off < 0x100)
    {
        const SpuChannel *c = &s->ch[off >> 4];
        if ((off & 15) == 0) return c->cnt & 0xFF7F837Fu;
        return 0;   // SAD, TMR, PNT, LEN are write-only
    }
    switch (off)
    {
    case 0x100: return s->soundcnt & 0xBF7F;
    case 0x104: return s->bias & 0x3FF;
    case 0x108: return s->cap[0].cnt | ((u32)s->cap[1].cnt << 8);
    case 0x110: return s->cap[0].dad;
    case 0x118: return s->cap[1].dad;
    }
    return 0;
}

static void write_channel(HdsDs *ds, int n, u32 r, u32 v, u32 mask)
{
    SpuChannel *c = &S(ds)->ch[n];
    switch (r & ~3u)
    {
    case 0x0:
        {
            u32 old = c->cnt;
            c->cnt = (c->cnt & ~mask) | (v & mask & 0xFF7F837Fu);
            if (!(old & 0x80000000u) && (c->cnt & 0x80000000u)) channel_start(c, n);
            else if (!(c->cnt & 0x80000000u)) c->active = 0;
            channel_factors(c);
            refresh(c, &S(ds)->sumL, &S(ds)->sumR);
        }
        break;
    case 0x4: c->sad = ((c->sad & ~mask) | (v & mask)) & 0x07FFFFFCu; break;
    case 0x8:
        {
            u32 w = ((u32)c->tmr | ((u32)c->pnt << 16));
            w = (w & ~mask) | (v & mask);
            c->tmr = (u16)w;
            c->pnt = (u16)(w >> 16);
        }
        break;
    case 0xC: c->len = ((c->len & ~mask) | (v & mask)) & 0x3FFFFF; break;
    }
}

void hds_spu_io_write(HdsDs *ds, u32 addr, u32 value, int size)
{
    Spu *s = S(ds);
    u32 off = (addr & 0xFFF) - 0x400, sh = (off & 3) * 8;
    u32 mask = (size == 4 ? 0xFFFFFFFFu : size == 2 ? 0xFFFFu : 0xFFu) << sh, v = value << sh;
    u32 word = off & ~3u;
    if (!s) return;
    s->indepDirty = 1;   // channels_independent() reads these registers
    if (off < 0x100) { write_channel(ds, (int)(off >> 4), off & 15, v, mask); return; }
    switch (word)
    {
    case 0x100: s->soundcnt = (u16)((s->soundcnt & ~mask) | (v & mask & 0xBF7F)); break;
    case 0x104: s->bias = (u16)((s->bias & ~mask) | (v & mask & 0x3FF)); break;
    case 0x108:
        {
            int k;
            for (k = 0; k < 2; k++)
            {
                u32 m = (mask >> (k * 8)) & 0xFF;
                u8 old = s->cap[k].cnt;
                if (!m) continue;
                s->cap[k].cnt = (u8)((old & ~m) | ((v >> (k * 8)) & m & 0x8F));
                if (!(old & 0x80) && (s->cap[k].cnt & 0x80))
                {
                    s->cap[k].active = 1;
                    s->cap[k].pos = 0;
                    s->cap[k].timer = s->ch[k * 2 + 1].tmr;
                }
                else if (!(s->cap[k].cnt & 0x80))
                    s->cap[k].active = 0;
            }
        }
        break;
    case 0x110: s->cap[0].dad = ((s->cap[0].dad & ~mask) | (v & mask)) & 0x07FFFFFCu; break;
    case 0x114: s->cap[0].len = (u16)((s->cap[0].len & ~mask) | (v & mask)); break;
    case 0x118: s->cap[1].dad = ((s->cap[1].dad & ~mask) | (v & mask)) & 0x07FFFFFCu; break;
    case 0x11C: s->cap[1].len = (u16)((s->cap[1].len & ~mask) | (v & mask)); break;
    }
}

u32 hds_spu_io_read(HdsDs *ds, u32 addr, int size)
{
    Spu *s = S(ds);
    u32 off = (addr & 0xFFF) - 0x400, v;
    if (!s) return 0;
    v = reg_read32(s, off & ~3u);
    if (size == 4) return v;
    if (size == 2) return (v >> ((off & 2) * 8)) & 0xFFFF;
    return (v >> ((off & 3) * 8)) & 0xFF;
}

// ---------------------------------------------------------------------------
// Save state: channels, capture units, control registers, and the output
// samples the host has not taken yet (saved in order; the ring restarts at 0).

void hds_spu_state(HdsStateIO *io, HdsDs *ds)
{
    Spu *s = S(ds);
    u32 n, i;
    int k;
    hds_sio_marker(io, "SPU ");
    for (k = 0; k < 16; k++)
    {
        SpuChannel *c = &s->ch[k];
        hds_sio_u32(io, &c->cnt);
        hds_sio_u32(io, &c->sad);
        hds_sio_u32(io, &c->len);
        hds_sio_u16(io, &c->tmr);
        hds_sio_u16(io, &c->pnt);
        hds_sio_u32(io, &c->timer);
        hds_sio_s32(io, &c->pos);
        hds_sio_s32(io, &c->sample);
        hds_sio_int(io, &c->active);
        hds_sio_s32(io, &c->adpcmVal);
        {
            int idx = (int)c->adpcmIdx, lidx = (int)c->loopIdx;
            hds_sio_range(io, &idx, 0, 88);
            if (hds_sio_loading(io)) c->adpcmIdx = idx;
            hds_sio_s32(io, &c->loopVal);
            hds_sio_range(io, &lidx, 0, 88);
            if (hds_sio_loading(io)) c->loopIdx = lidx;
        }
        hds_sio_int(io, &c->loopSaved);
        hds_sio_int(io, &c->firstPass);
        hds_sio_int(io, &c->delay);
        hds_sio_u32(io, &c->noise);
    }
    for (k = 0; k < 2; k++)
    {
        SpuCapture *c = &s->cap[k];
        hds_sio_u8(io, &c->cnt);
        hds_sio_u32(io, &c->dad);
        hds_sio_u16(io, &c->len);
        hds_sio_u32(io, &c->timer);
        hds_sio_u32(io, &c->pos);
        hds_sio_int(io, &c->active);
    }
    hds_sio_u16(io, &s->soundcnt);
    hds_sio_u16(io, &s->bias);
    hds_sio_s32s(io, s->last10, 2);
    n = s->count;
    hds_sio_count(io, &n, SPU_BUF);
    for (i = 0; i < n; i++)
    {
        u32 at = io->mode == HDS_SIO_SAVE ? (s->head + i) % SPU_BUF : i;
        hds_sio_s16(io, &s->out[at * 2]);
        hds_sio_s16(io, &s->out[at * 2 + 1]);
    }
    if (hds_sio_loading(io))
    {
        s->head = 0;
        s->count = n;
        refresh_all(s);
    }
}
