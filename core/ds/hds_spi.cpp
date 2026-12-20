// HarissaDS - ARM7 SPI bus: firmware flash, touchscreen controller
// (TSC2046), power management device. GBATEK "DS Serial Peripheral Interface
// Bus (SPI)", "DS Firmware Serial Flash Memory", "DS Touch Screen
// Controller (TSC)", "DS Power Management".
#include "hds_ds.h"

#include <stdlib.h>
#include <string.h>

#include "../common/hds_crc32.h"
#include "../common/hds_endian.h"

// ---------------------------------------------------------------------------
// Firmware

static u8 fw_byte(HdsDs *ds, u8 in, int first)
{
    HdsSpi *s = &ds->spi;
    if (first)
    {
        s->fwCmd = in;
        s->fwAddr = 0;
        s->fwPos = 0;
        if (in == 0x06) s->fwStatus |= 2;
        else if (in == 0x04) s->fwStatus &= ~2;
        return 0xFF;
    }
    s->fwPos++;
    switch (s->fwCmd)
    {
    case 0x05: return s->fwStatus;
    case 0x9F:
        {
            static const u8 id[3] = { 0x20, 0x40, 0x12 };
            return id[(s->fwPos - 1) % 3];
        }
    case 0x03: case 0x0B: case 0x0A: case 0x02: case 0xDB:
        if (s->fwPos <= 3)
        {
            s->fwAddr = (s->fwAddr << 8) | in;
            return 0xFF;
        }
        if (s->fwCmd == 0x0B && s->fwPos == 4) return 0xFF;   // fast read dummy byte
        {
            u32 a = s->fwAddr & (HDS_FIRMWARE_SIZE - 1);
            if (s->fwCmd == 0x03 || s->fwCmd == 0x0B)
            {
                u8 v = ds->firmware[a];
                s->fwAddr++;
                return v;
            }
            if (s->fwStatus & 2)
            {
                // page write / program (in memory only: the user's firmware file is never written)
                if (s->fwCmd == 0x0A) ds->firmware[a] = in;
                else if (s->fwCmd == 0x02) ds->firmware[a] &= in;
                ds->firmwareWritten = 1;
                ds->fwUserSel = 0;
                s->fwAddr = (s->fwAddr & ~0xFFu) | ((s->fwAddr + 1) & 0xFF);
            }
            return 0xFF;
        }
    }
    return 0xFF;
}

// ---------------------------------------------------------------------------
// Touchscreen: ADC values from the firmware's calibration points.

static const u8 *user_settings(HdsDs *ds)
{
    u32 off;
    const u8 *a, *b, *u;
    // (games sample the pen many times a frame: the choice is kept until the firmware changes)
    if (ds->fwUserSel) return ds->firmware + (ds->fwUserSel - 1);
    off = (u32)hds_load_le16(ds->firmware + 0x20) * 8;
    if (off + 0x200 > HDS_FIRMWARE_SIZE) off = HDS_FIRMWARE_SIZE - 0x200;
    a = ds->firmware + off;
    b = a + 0x100;
    // the newer valid copy (update counter at 70h, CRC16 of 00h-6Fh at 72h)
    {
        int va = hds_crc16(0xFFFF, a, 0x70) == hds_load_le16(a + 0x72);
        int vb = hds_crc16(0xFFFF, b, 0x70) == hds_load_le16(b + 0x72);
        if (va && vb) u = ((hds_load_le16(b + 0x70) - hds_load_le16(a + 0x70)) & 0x7F) == 1 ? b : a;
        else u = vb ? b : a;
    }
    ds->fwUserSel = (u32)(u - ds->firmware) + 1;
    return u;
}

// ---------------------------------------------------------------------------
// Live microphone stream (hds_ds_mic_stream): samples pushed by the front end once a frame, read
// by emulated time. The idea of a stream consumed at the emulated rate is melonDS's (Mic.cpp);
// here the position is computed at each conversion (no cost while the game does not listen).

#define MIC_BUS_HZ 33513982u

void (*hds_mic_hook)(HdsDs *ds, s64 time, u32 value);

// absolute sample index the reader is at, ARM7 bus time `now`
static u32 mic_pos(const HdsDs *ds, s64 now, u64 *remOut)
{
    s64 dt = now - ds->micT0;
    u64 num;
    if (dt < 0) dt = 0;
    num = (u64)dt * ds->micRate + ds->micRem;
    if (remOut) *remOut = num % MIC_BUS_HZ;
    return ds->micPos0 + (u32)(num / MIC_BUS_HZ);
}

int hds_ds_mic_stream(HdsDs *ds, int on, u32 rate)
{
    if (!on)
    {
        ds->micOn = 0;
        return 0;
    }
    if (!rate || rate > 192000) return -1;
    if (!ds->micRing)
    {
        ds->micRing = (s16 *)calloc(HDS_MIC_RING, sizeof(s16));
        if (!ds->micRing) return -1;
    }
    else
        memset(ds->micRing, 0, HDS_MIC_RING * sizeof(s16));
    ds->micRate = rate;
    ds->micWr = ds->micPos0 = 0;
    ds->micRem = 0;
    ds->micT0 = hds_bus_time_now(ds, 1);
    ds->micFresh = 1;
    ds->micUnderFlag = 0;
    ds->micOn = 1;
    return 0;
}

void hds_ds_mic_push(HdsDs *ds, const s16 *pcm, u32 count)
{
    s64 now;
    u32 t, pos, oldWr, i;
    u64 rem;
    if (!ds->micOn || !ds->micRing) return;
    now = hds_bus_time_now(ds, 1);
    t = ds->micRate / 30;   // the target lag: two frames (a frame's worth is read between two pushes)
    if (!t) t = 1;
    pos = mic_pos(ds, now, &rem);
    oldWr = ds->micWr;
    if (count > HDS_MIC_RING)
    {
        pcm += count - HDS_MIC_RING;
        ds->micWr += count - HDS_MIC_RING;
        count = HDS_MIC_RING;
    }
    for (i = 0; i < count; i++) ds->micRing[(ds->micWr + i) & (HDS_MIC_RING - 1)] = pcm[i];
    ds->micWr += count;
    if (ds->micFresh || now < ds->micT0 || now - ds->micT0 > (s64)(MIC_BUS_HZ / 10))
    {
        // first push, reset, state load (time went back), or no push for 100 ms
        pos = ds->micWr - t;
        rem = 0;
        ds->micFresh = 0;
    }
    else if ((s32)(pos - oldWr) >= 0)
    {
        // the reader reached the end before this push (emulation faster than the capture)
        if (ds->micUnderFlag) ds->micUnder++;
        pos = ds->micWr - (count < t ? count : t);
        rem = 0;
    }
    else if (ds->micWr - pos > 3 * t)
    {
        // more than three frames behind (slow frames): catch up
        pos = ds->micWr - t;
        rem = 0;
        ds->micSkips++;
    }
    ds->micUnderFlag = 0;
    ds->micT0 = now;
    ds->micPos0 = pos;
    ds->micRem = rem;
}

u32 hds_ds_mic_take_reads(HdsDs *ds)
{
    u32 n = ds->micReads;
    ds->micReads = 0;
    return n;
}

void hds_ds_mic_stats(const HdsDs *ds, u32 *underruns, u32 *skips)
{
    if (underruns) *underruns = ds->micUnder;
    if (skips) *skips = ds->micSkips;
}

static u16 mic_stream_value(HdsDs *ds)
{
    u32 pos = mic_pos(ds, hds_bus_time_now(ds, 1), 0);
    if ((s32)(pos - ds->micWr) >= 0)
    {
        ds->micUnderFlag = 1;   // past the newest sample: hold it
        pos = ds->micWr - 1;
    }
    else if (ds->micWr - pos > HDS_MIC_RING)
        pos = ds->micWr - HDS_MIC_RING;
    return (u16)(((s32)ds->micRing[pos & (HDS_MIC_RING - 1)] + 0x8000) >> 4);
}

static u32 mic_hash(u32 i)
{
    i ^= i >> 16;
    i *= 0x7FEB352Du;
    i ^= i >> 15;
    i *= 0x846CA68Bu;
    i ^= i >> 16;
    return i & 0xFFFF;
}

// The "blow" control's sound: breath on a microphone is turbulence, loud enough to saturate the input and weaker as
// the frequency rises. Games look for that: Mario Kart DS ignores white noise at full scale, noise with only its
// deep part, and a real blow recorded 12 dB lower. Six octaves of random levels joined by straight lines (3.9 ms
// down to 0.12 ms apart, each 3 dB under the one before), summed, amplified by 3 and clipped. A function of the
// bus time alone: nothing in save states, runs repeat exactly.
static u16 mic_blow_noise(u64 now)
{
    static const s32 weight[6] = { 256, 181, 128, 91, 64, 45 };
    s32 v = 0;
    int i;
    for (i = 0; i < 6; i++)
    {
        int shift = 17 - i;
        u32 k = (u32)(now >> shift) + ((u32)shift << 26);
        s32 frac = (s32)((now >> (shift - 8)) & 0xFF);
        s32 a = (s32)mic_hash(k) - 0x8000, b = (s32)mic_hash(k + 1) - 0x8000;
        v += (a * (256 - frac) + b * frac) / 256 * weight[i] / 256;
    }
    v *= 3;
    if (v > 32767) v = 32767;
    if (v < -32768) v = -32768;
    return (u16)((v + 0x8000) >> 4);
}

// The microphone (AUX input, channel 6), unsigned 12-bit: mid-scale when silent (as the
// reference), a blow (mic_blow_noise) or the clip while HDS_KEY_MIC is held; with the live stream
// on and the key not held, the real microphone's sound.
static u16 mic_value(HdsDs *ds)
{
    ds->micReads++;
    if (!(ds->keys & HDS_KEY_MIC)) return ds->micOn ? mic_stream_value(ds) : 0x800;
    if (ds->micClip)
    {
        // the clip (hds_ds_set_mic_clip): its sample at the time since the press, 16 -> 12 bits unsigned
        s64 t = hds_bus_time_now(ds, 1) - ds->micStart;
        u64 k = t > 0 ? (u64)t * ds->micClipRate / 33513982u : 0;
        return (u16)(((s32)ds->micClip[k % ds->micClipLen] + 0x8000) >> 4);
    }
    return mic_blow_noise((u64)hds_bus_time_now(ds, 1));
}

static u16 tsc_value(HdsDs *ds, int channel)
{
    const u8 *u = user_settings(ds);
    s32 adcX1 = hds_load_le16(u + 0x58), adcY1 = hds_load_le16(u + 0x5A);
    s32 scrX1 = u[0x5C], scrY1 = u[0x5D];
    s32 adcX2 = hds_load_le16(u + 0x5E), adcY2 = hds_load_le16(u + 0x60);
    s32 scrX2 = u[0x62], scrY2 = u[0x63];
    switch (channel)
    {
    case 1:   // Y
        if (!ds->touchDown) return 0xFFF;
        if (scrY2 == scrY1) return 0;
        return (u16)((adcY1 + (ds->touchY - scrY1) * (adcY2 - adcY1) / (scrY2 - scrY1)) & 0xFFF);
    case 5:   // X
        if (!ds->touchDown) return 0;
        if (scrX2 == scrX1) return 0;
        return (u16)((adcX1 + (ds->touchX - scrX1) * (adcX2 - adcX1) / (scrX2 - scrX1)) & 0xFFF);
    case 3: return ds->touchDown ? 0x100 : 0;      // Z1 (pressure)
    case 4: return ds->touchDown ? 0xE00 : 0xFFF;  // Z2
    case 0: return 0x2F0;                           // temperature 0
    case 7: return 0x370;                           // temperature 1
    case 6:                                         // AUX: the microphone
    {
        u16 v = mic_value(ds);
        if (hds_mic_hook) hds_mic_hook(ds, hds_bus_time_now(ds, 1), v);
        return v;
    }
    default: return 0;                              // battery
    }
}

static u8 tsc_byte(HdsDs *ds, u8 in)
{
    HdsSpi *s = &ds->spi;
    u8 out;
    // the 12-bit result comes out over the next two bytes: bits 11-5, then 4-0 << 3
    if (s->tscPos == 1) out = (u8)(s->tscValue >> 5);
    else if (s->tscPos == 2) out = (u8)((s->tscValue << 3) & 0xF8);
    else out = 0;
    if (in & 0x80)
    {
        int ch = (in >> 4) & 7;
        s->tscCmd = in;
        s->tscValue = tsc_value(ds, ch);
        if (in & 0x08) s->tscValue &= 0xFF0;   // 8-bit mode: the low bits read as zero
        s->tscPos = 1;
    }
    else if (s->tscPos)
        s->tscPos = s->tscPos == 2 ? 0 : 2;
    return out;
}

// ---------------------------------------------------------------------------
// Power management device

static u8 pm_byte(HdsDs *ds, u8 in, int first)
{
    HdsSpi *s = &ds->spi;
    if (first)
    {
        s->pmIndex = in;
        s->pmPos = 1;
        return 0;
    }
    if (s->pmPos != 1) return 0;
    s->pmPos = 2;
    {
        int reg = s->pmIndex & 7;
        if (s->pmIndex & 0x80) return s->pmReg[reg];
        if (reg == 0) s->pmReg[0] = (u8)((in & 0x7F) | (s->pmReg[0] & 0x80));
        else if (reg != 1) s->pmReg[reg] = in;
    }
    return 0;
}

// ---------------------------------------------------------------------------

void hds_spi_reset(HdsDs *ds)
{
    HdsSpi *s = &ds->spi;
    memset(s, 0, sizeof(*s));
    ds->fwUserSel = 0;
    s->pmReg[0] = 0x0D;   // backlights on, power on
    s->pmReg[1] = 0x00;   // battery OK
    s->pmReg[4] = 0x41;   // DS Lite backlight level register
    s->first = 1;
}

static void deselect(HdsDs *ds)
{
    HdsSpi *s = &ds->spi;
    s->tscPos = 0;
    s->pmPos = 0;
    if ((s->fwCmd == 0x0A || s->fwCmd == 0x02 || s->fwCmd == 0xDB) && s->fwPos) s->fwStatus &= ~2;
    s->fwPos = 0;
    s->first = 1;
}

void hds_spi_write_cnt(HdsDs *ds, u16 value)
{
    HdsSpi *s = &ds->spi;
    u16 old = s->cnt;
    s->cnt = (u16)((value & 0xCF03) | (old & 0x0080));
    if (((old >> 8) & 3) != ((value >> 8) & 3) || !(value & 0x8000)) deselect(ds);
}

void hds_spi_write_data(HdsDs *ds, u8 value)
{
    HdsSpi *s = &ds->spi;
    int dev = (s->cnt >> 8) & 3, first = s->first;
    s64 now;
    if (!(s->cnt & 0x8000)) return;
    s->first = 0;
    switch (dev)
    {
    case 0: s->data = pm_byte(ds, value, first); break;
    case 1: s->data = fw_byte(ds, value, first); break;
    case 2: s->data = tsc_byte(ds, value); break;
    default: s->data = 0; break;
    }
    if (ds->spiInstant)
    {
        // fast timing (hds_ds_set_spi_instant): the byte is through at once (never busy, no event)
        if (s->cnt & 0x4000) hds_irq_raise(ds, 1, HDS_IRQ_SPI);
        if (!(s->cnt & 0x0800)) deselect(ds);
        return;
    }
    // busy for 8 bits at the selected rate (4, 2, 1 MHz, 512 kHz)
    s->cnt |= 0x0080;
    now = hds_bus_time(ds, 1);
    hds_sched_set(ds, HDS_EV_SPI, (now + 8 * (8 << (s->cnt & 3))) * 2);
    if (!(s->cnt & 0x0800)) deselect(ds);
}

void hds_spi_event(HdsDs *ds)
{
    HdsSpi *s = &ds->spi;
    s->cnt &= ~0x0080;
    if (s->cnt & 0x4000) hds_irq_raise(ds, 1, HDS_IRQ_SPI);
}

// ---------------------------------------------------------------------------
// Default firmware (used without a dump): header, Wi-Fi area CRC and two
// user-setting copies, so that software reading it finds valid data.

void hds_firmware_default(u8 *fw)
{
    u8 *u;
    int i;
    static const char nick[] = "HarissaDS";
    memset(fw, 0xFF, HDS_FIRMWARE_SIZE);
    memset(fw, 0, 0x200);
    fw[0x08] = 'M'; fw[0x09] = 'A'; fw[0x0A] = 'C'; fw[0x0B] = 'P';
    fw[0x1D] = 0x20;                                   // DS Lite
    hds_store_le16(fw + 0x20, (HDS_FIRMWARE_SIZE - 0x200) / 8);   // user settings at 3FE00h
    hds_store_le16(fw + 0x2C, 0x0138);                 // Wi-Fi config length
    fw[0x2F] = 0x00;                                   // Wi-Fi version
    fw[0x36] = 0x00; fw[0x37] = 0x09; fw[0x38] = 0xBF; fw[0x39] = 0x12; fw[0x3A] = 0x34; fw[0x3B] = 0x56;   // MAC
    hds_store_le16(fw + 0x3C, 0x3FFE);                 // enabled channels
    hds_store_le16(fw + 0x3E, 0xFFFF);                 // "whatever flags" (GBATEK: usually FFFFh; NSMB's wireless library
                                                       // sends no client data with 0000h)
    hds_store_le16(fw + 0x2A, hds_crc16(0x0000, fw + 0x2C, 0x138));
    for (i = 0; i < 2; i++)
    {
        u = fw + HDS_FIRMWARE_SIZE - 0x200 + i * 0x100;
        memset(u, 0, 0x100);
        u[0x00] = 5;                                   // version
        u[0x02] = 0;                                   // favourite colour
        u[0x03] = 1; u[0x04] = 1;                      // birthday 1 January
        {
            int k;
            for (k = 0; nick[k]; k++) hds_store_le16(u + 0x06 + k * 2, (u16)nick[k]);
            hds_store_le16(u + 0x1A, (u16)k);
        }
        // touch calibration: (0,0) = ADC (0,0); (255,191) = ADC (FF0h,BF0h): 16 ADC units per pixel
        hds_store_le16(u + 0x58, 0x0000); hds_store_le16(u + 0x5A, 0x0000); u[0x5C] = 0; u[0x5D] = 0;
        hds_store_le16(u + 0x5E, 0x0FF0); hds_store_le16(u + 0x60, 0x0BF0); u[0x62] = 255; u[0x63] = 191;
        hds_store_le16(u + 0x64, 0x0001);              // English
        u[0x66] = 0;                                   // year 2000
        hds_store_le16(u + 0x70, (u16)i);              // update counter
        hds_store_le16(u + 0x72, hds_crc16(0xFFFF, u, 0x70));
    }
}

// Changes the user settings in both copies (GBATEK "DS Firmware User Settings"): language
// (0 Japanese, 1 English, 2 French, 3 German, 4 Italian, 5 Spanish; < 0 keeps it) in bits 0-2
// of offset 64h, nickname (ASCII, up to 10 characters; NULL or "" keeps it) at 06h with its
// length at 1Ah, then each copy's CRC (72h). Returns the number of copies changed.
int hds_firmware_set_user(u8 *fw, int language, const char *nick)
{
    u32 us = (u32)hds_load_le16(fw + 0x20) * 8;
    int i, k, n = 0;
    if (us + 0x200 > HDS_FIRMWARE_SIZE || (language < 0 && (!nick || !nick[0]))) return 0;
    for (i = 0; i < 2; i++)
    {
        u8 *u = fw + us + i * 0x100;
        if (hds_load_le16(u + 0x72) != hds_crc16(0xFFFF, u, 0x70)) continue;   // invalid copy: left alone
        if (language >= 0 && language <= 5)
            hds_store_le16(u + 0x64, (u16)((hds_load_le16(u + 0x64) & ~7u) | (u32)language));
        if (nick && nick[0])
        {
            int len = (int)strlen(nick) < 10 ? (int)strlen(nick) : 10;
            for (k = 0; k < 10; k++) hds_store_le16(u + 0x06 + k * 2, (u16)(k < len ? (u8)nick[k] : 0));
            hds_store_le16(u + 0x1A, (u16)len);
        }
        hds_store_le16(u + 0x72, hds_crc16(0xFFFF, u, 0x70));
        n++;
    }
    return n;
}

// This console's Wi-Fi address (GBATEK "DS Firmware Wifi Calibration Data": 036h, covered by the CRC at 02Ah over the
// 02Ch area). Two consoles that play together need different ones. 0: the area is not valid, left alone.
int hds_firmware_set_mac(u8 *fw, const u8 *mac)
{
    u32 n = hds_load_le16(fw + 0x2C);
    if (n < 0x10 || n > 0x1D4 || hds_load_le16(fw + 0x2A) != hds_crc16(0x0000, fw + 0x2C, n)) return 0;
    memcpy(fw + 0x36, mac, 6);
    hds_store_le16(fw + 0x2A, hds_crc16(0x0000, fw + 0x2C, n));
    return 1;
}
