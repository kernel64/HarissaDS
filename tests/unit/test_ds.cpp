// System pieces of core/ds that run without a CPU: maths unit, VRAM bank
// mapping, IPC FIFO, RTC serial protocol. Expected values from GBATEK.
#include <stdlib.h>
#include <string.h>

#include "../../core/common/hds_crc32.h"
#include "../../core/common/hds_endian.h"
#include "../../core/common/hds_test.h"
#include "../../core/ds/hds_ds.h"

u32 hds_vram_read9(HdsDs *ds, u32 addr, int size);

static void div_set(HdsDs *ds, u32 mode, u64 num, u64 den)
{
    hds_math_write(ds, 0x04000290, (u32)num, 4);
    hds_math_write(ds, 0x04000294, (u32)(num >> 32), 4);
    hds_math_write(ds, 0x04000298, (u32)den, 4);
    hds_math_write(ds, 0x0400029C, (u32)(den >> 32), 4);
    hds_math_write(ds, 0x04000280, mode, 4);
}

static u64 rd64(HdsDs *ds, u32 a) { return hds_math_read(ds, a, 4) | ((u64)hds_math_read(ds, a + 4, 4) << 32); }

void test_ds_math(HdsTestContext *ctx)
{
    HdsDs *ds = hds_ds_create();
    if (!ds) { HDS_CHECK(ctx, ds != 0); return; }
    div_set(ds, 0, (u64)(s64)-7, 2);
    HDS_CHECK_EQ(ctx, rd64(ds, 0x040002A0), (u64)(s64)-3);
    HDS_CHECK_EQ(ctx, rd64(ds, 0x040002A8), (u64)(s64)-1);
    HDS_CHECK_EQ(ctx, hds_math_read(ds, 0x04000280, 4) & 0x4000, 0);
    // 32-bit DIV0: result -1 with the upper half inverted, remainder = numerator, flag set
    div_set(ds, 0, 5, 0);
    HDS_CHECK_EQ(ctx, rd64(ds, 0x040002A0), 0x00000000FFFFFFFFull);
    HDS_CHECK_EQ(ctx, rd64(ds, 0x040002A8), 5);
    HDS_CHECK(ctx, hds_math_read(ds, 0x04000280, 4) & 0x4000);
    div_set(ds, 0, (u64)(s64)-5, 0);
    HDS_CHECK_EQ(ctx, rd64(ds, 0x040002A0), 0xFFFFFFFF00000001ull);
    // -MAX / -1 in 32-bit mode: 80000000h, upper half inverted (+MAX as 64-bit)
    div_set(ds, 0, 0x80000000u, 0xFFFFFFFFu);
    HDS_CHECK_EQ(ctx, rd64(ds, 0x040002A0), 0x0000000080000000ull);
    // 64/32 and 64/64
    div_set(ds, 1, 0x123456789ull, 0x10);
    HDS_CHECK_EQ(ctx, rd64(ds, 0x040002A0), 0x12345678ull);
    HDS_CHECK_EQ(ctx, rd64(ds, 0x040002A8), 9);
    div_set(ds, 2, 0x8000000000000000ull, 0xFFFFFFFFFFFFFFFFull);
    HDS_CHECK_EQ(ctx, rd64(ds, 0x040002A0), 0x8000000000000000ull);
    div_set(ds, 2, (u64)(s64)-9, 0);
    HDS_CHECK_EQ(ctx, rd64(ds, 0x040002A0), 1);
    // busy flag set right after a start
    HDS_CHECK(ctx, hds_math_read(ds, 0x04000280, 4) & 0x8000);
    // square roots
    hds_math_write(ds, 0x040002B8, 1000000, 4);
    hds_math_write(ds, 0x040002BC, 0, 4);
    hds_math_write(ds, 0x040002B0, 0, 4);
    HDS_CHECK_EQ(ctx, hds_math_read(ds, 0x040002B4, 4), 1000);
    hds_math_write(ds, 0x040002B8, 0xFFFFFFFFu, 4);
    hds_math_write(ds, 0x040002BC, 0xFFFFFFFFu, 4);
    hds_math_write(ds, 0x040002B0, 1, 4);
    HDS_CHECK_EQ(ctx, hds_math_read(ds, 0x040002B4, 4), 0xFFFFFFFFu);
    hds_math_write(ds, 0x040002B0, 0, 4);   // 32-bit mode: the upper half ignored
    HDS_CHECK_EQ(ctx, hds_math_read(ds, 0x040002B4, 4), 0xFFFF);
    hds_ds_destroy(ds);
}

void test_ds_vram(HdsTestContext *ctx)
{
    HdsDs *ds = hds_ds_create();
    if (!ds) { HDS_CHECK(ctx, ds != 0); return; }
    hds_vram_remap(ds);
    // A in LCDC mode at 6800000h
    ds->vramcnt[0] = 0x80;
    hds_vram_remap(ds);
    hds_store_le32(ds->vram + 0x10, 0x11223344);
    HDS_CHECK_EQ(ctx, hds_vram_read9(ds, 0x06800010, 4), 0x11223344u);
    // A as engine A BG, offset 1: 6020000h; B also at 6020000h: reads OR together
    ds->vramcnt[0] = 0x89;
    ds->vramcnt[1] = 0x89;
    hds_vram_remap(ds);
    HDS_CHECK_EQ(ctx, hds_vram_read9(ds, 0x06020010, 4), 0x11223344u);
    hds_store_le32(ds->vram + ds->vramBankOffset[1] + 0x10, 0x00000F00);
    HDS_CHECK_EQ(ctx, hds_vram_read9(ds, 0x06020010, 4), 0x11223F44u);
    HDS_CHECK_EQ(ctx, hds_vram_read9(ds, 0x06000010, 4), 0);   // nothing at offset 0
    HDS_CHECK_EQ(ctx, hds_vram_read9(ds, 0x060A0010, 4), 0x11223F44u);   // engine A BG mirrors every 512 KB
    HDS_CHECK_EQ(ctx, hds_vram_read9(ds, 0x06220010, 4), 0);             // engine B BG: nothing mapped
    // F at BG-A with OFS 3: 6000000h + 4000h + 10000h = 6014000h
    ds->vramcnt[0] = 0;
    ds->vramcnt[1] = 0;
    ds->vramcnt[5] = 0x99;
    hds_vram_remap(ds);
    hds_store_le16(ds->vram + ds->vramBankOffset[5] + 2, 0xBEEF);
    HDS_CHECK_EQ(ctx, hds_vram_read9(ds, 0x06014002, 2), 0xBEEF);
    HDS_CHECK_EQ(ctx, ds->vramBgA[5], 1u << 5);
    // C to the ARM7 (MST 2), slot 1: VRAMSTAT bit 0
    ds->vramcnt[2] = 0x8A;
    hds_vram_remap(ds);
    HDS_CHECK_EQ(ctx, ds->vramArm7[8], 1u << 2);
    HDS_CHECK_EQ(ctx, hds_io_read(ds, 1, 0x04000240, 1) & 1, 1);
    hds_ds_destroy(ds);
}

void test_ds_ipc(HdsTestContext *ctx)
{
    HdsDs *ds = hds_ds_create();
    int i;
    if (!ds) { HDS_CHECK(ctx, ds != 0); return; }
    // SYNC: ARM9 output bits 8-11 appear in the ARM7's input bits 0-3
    hds_ipc_sync_write(ds, 0, 0x0A00);
    HDS_CHECK_EQ(ctx, hds_ipc_sync_read(ds, 1) & 0xF, 0xA);
    // IRQ to the ARM7 when it enabled it
    hds_ipc_sync_write(ds, 1, 0x4000);
    hds_ipc_sync_write(ds, 0, 0x2000);
    HDS_CHECK(ctx, ds->io7.iflags & HDS_IRQ_IPCSYNC);
    // FIFO
    HDS_CHECK_EQ(ctx, hds_ipc_fifocnt_read(ds, 0), 0x0101);
    hds_ipc_fifocnt_write(ds, 0, 0x8000);
    hds_ipc_fifocnt_write(ds, 1, 0x8400);   // receive-not-empty IRQ
    for (i = 0; i < 16; i++) hds_ipc_send(ds, 0, 0x100u + (u32)i);
    HDS_CHECK(ctx, ds->io7.iflags & HDS_IRQ_IPCRECV);
    HDS_CHECK_EQ(ctx, hds_ipc_fifocnt_read(ds, 0) & 3, 2);        // send full
    hds_ipc_send(ds, 0, 0x999);                                     // overflow: error
    HDS_CHECK(ctx, hds_ipc_fifocnt_read(ds, 0) & 0x4000);
    HDS_CHECK_EQ(ctx, hds_ipc_recv(ds, 1), 0x100);
    HDS_CHECK_EQ(ctx, hds_ipc_recv(ds, 1), 0x101);
    for (i = 2; i < 16; i++) hds_ipc_recv(ds, 1);
    HDS_CHECK_EQ(ctx, hds_ipc_fifocnt_read(ds, 1) & 0x0100, 0x0100);   // receive empty
    HDS_CHECK_EQ(ctx, hds_ipc_recv(ds, 1), 0x10F);                     // empty: last value again
    HDS_CHECK(ctx, hds_ipc_fifocnt_read(ds, 1) & 0x4000);
    hds_ds_destroy(ds);
}

// Sends one RTC byte LSB first through 4000138h (CS high, SCK toggled).
static void rtc_send(HdsDs *ds, u8 v)
{
    int b;
    for (b = 0; b < 8; b++)
    {
        u8 d = (u8)((v >> b) & 1);
        hds_rtc_write(ds, (u8)(0x74 | d));        // CS=1, SCK=0, data out
        hds_rtc_write(ds, (u8)(0x76 | d));        // SCK=1
    }
}

static u8 rtc_recv(HdsDs *ds)
{
    int b;
    u8 v = 0;
    for (b = 0; b < 8; b++)
    {
        hds_rtc_write(ds, 0x64);                  // data direction: read
        hds_rtc_write(ds, 0x66);
        v |= (u8)((hds_rtc_read(ds) & 1) << b);
    }
    return v;
}

void test_ds_rtc(HdsTestContext *ctx)
{
    HdsDs *ds = hds_ds_create();
    u8 t[7];
    int i;
    if (!ds) { HDS_CHECK(ctx, ds != 0); return; }
    hds_rtc_reset(ds);
    // read date & time: command 0x26 | 0x80 (LSB-first form: fixed 0110, command 2, read)
    hds_rtc_write(ds, 0x60);   // CS low
    hds_rtc_write(ds, 0x64);   // CS high
    rtc_send(ds, 0xA6);
    for (i = 0; i < 7; i++) t[i] = rtc_recv(ds);
    hds_rtc_write(ds, 0x60);
    HDS_CHECK_EQ(ctx, t[0], 0x00);   // 2000
    HDS_CHECK_EQ(ctx, t[1], 0x01);
    HDS_CHECK_EQ(ctx, t[2], 0x01);
    HDS_CHECK_EQ(ctx, t[3], 6);      // Saturday (0 = Sunday)
    HDS_CHECK_EQ(ctx, t[4], 0x00);
    HDS_CHECK_EQ(ctx, t[6], 0x00);
    // status register 1, MSB-first command form (0x86 bit-reversed = 0x61): 24-hour bit set
    hds_rtc_write(ds, 0x64);
    rtc_send(ds, 0x61);
    HDS_CHECK_EQ(ctx, rtc_recv(ds) & 2, 2);
    hds_rtc_write(ds, 0x60);
    hds_ds_destroy(ds);
}

// ROM streaming (hds_ds_load_rom_stream): every byte through a 4-page cache
// (64 KB pages, constant evictions) equals the file's; close() at destroy.
struct StreamRom { const u8 *data; u32 size; int reads, closes; };

static int stream_read(void *user, u32 offset, void *dst, u32 size)
{
    StreamRom *r = (StreamRom *)user;
    if (offset + size > r->size) return -1;
    memcpy(dst, r->data + offset, size);
    r->reads++;
    return 0;
}

static void stream_close(void *user) { ((StreamRom *)user)->closes++; }

void test_ds_rom_stream(HdsTestContext *ctx)
{
    const u32 size = 0x1A1234;   // 26 pages and a bit
    u8 *img = (u8 *)malloc(size);
    HdsDs *ds = hds_ds_create();
    StreamRom r;
    u32 i, a, x = 12345, bad = 0;
    u64 pages, errors;
    if (!ds || !img) { HDS_CHECK(ctx, ds && img); free(img); hds_ds_destroy(ds); return; }
    for (i = 0; i < size; i++) img[i] = (u8)((i * 2654435761u) >> 13);
    r.data = img; r.size = size; r.reads = r.closes = 0;
    HDS_CHECK(ctx, hds_ds_load_rom_stream(ds, size, stream_read, stream_close, &r, 1) == 0);   // smallest cache: 4 pages
    HDS_CHECK(ctx, ds->cart.romSize == size && ds->cart.romHead == 0x8000 && ds->cart.romMask == 0x1FFFFF);
    for (i = 0; i < 200000; i++)
    {
        x = x * 1103515245u + 12345u;
        a = (x >> 4) % size;
        if (hds_cart_rom_byte(&ds->cart, a) != img[a]) bad++;
    }
    for (a = 0; a < size; a++)
        if (hds_cart_rom_byte(&ds->cart, a) != img[a]) bad++;
    HDS_CHECK(ctx, bad == 0);
    hds_ds_rom_stream_stats(ds, &pages, &errors);
    HDS_CHECK(ctx, errors == 0 && pages > 26 && (int)pages + 1 == r.reads);   // + the header read
    hds_ds_destroy(ds);
    HDS_CHECK(ctx, r.closes == 1);
    free(img);
}

// The microphone through the touch screen controller (channel 6, 12-bit conversion)
static u32 t_mic_read(HdsDs *ds)
{
    u32 hi, lo;
    hds_spi_write_cnt(ds, 0x8A00);   // enabled, touch screen controller, chip select held
    hds_spi_write_data(ds, 0xE4);    // start, channel 6, 12-bit
    hds_spi_write_data(ds, 0);
    hi = ds->spi.data;
    hds_spi_write_data(ds, 0);
    lo = ds->spi.data;
    hds_spi_write_cnt(ds, 0x8200);   // released
    return (hi << 5) | (lo >> 3);
}

void test_ds_lid_mic(HdsTestContext *ctx)
{
    HdsDs *ds = hds_ds_create();
    u32 v[16], lo = 0xFFF, hi = 0;
    int i, distinct = 0;
    if (!ds) { HDS_CHECK(ctx, ds != 0); return; }
    hds_ds_set_spi_instant(ds, 1);
    // lid: EXTKEYIN bit 7 while closed, the ARM7 lid IRQ when it opens (not when it closes)
    HDS_CHECK_EQ(ctx, hds_io_read(ds, 1, 0x04000136, 2) & 0x80, 0);
    hds_ds_set_keys(ds, HDS_KEY_LID);
    HDS_CHECK_EQ(ctx, hds_io_read(ds, 1, 0x04000136, 2) & 0x80, 0x80);
    HDS_CHECK_EQ(ctx, hds_io_read(ds, 1, 0x04000214, 4) & HDS_IRQ_LID, 0);
    HDS_CHECK_EQ(ctx, hds_io_read(ds, 1, 0x04000130, 2), 0x3FF);   // not a key
    hds_ds_set_keys(ds, 0);
    HDS_CHECK_EQ(ctx, hds_io_read(ds, 1, 0x04000136, 2) & 0x80, 0);
    HDS_CHECK_EQ(ctx, hds_io_read(ds, 1, 0x04000214, 4) & HDS_IRQ_LID, HDS_IRQ_LID);
    // microphone: mid-scale when silent, noise over the range while HDS_KEY_MIC is held
    HDS_CHECK_EQ(ctx, t_mic_read(ds), 0x800);
    hds_ds_set_keys(ds, HDS_KEY_MIC);
    HDS_CHECK_EQ(ctx, hds_io_read(ds, 1, 0x04000130, 2), 0x3FF);
    for (i = 0; i < 16; i++)
    {
        int k;
        ds->arm7.cycles += 512;
        v[i] = t_mic_read(ds);
        for (k = 0; k < i && v[k] != v[i]; k++) {}
        distinct += k == i;
        if (v[i] < lo) lo = v[i];
        if (v[i] > hi) hi = v[i];
    }
    HDS_CHECK(ctx, distinct >= 12);
    HDS_CHECK(ctx, hi - lo > 0x800);
    hds_ds_set_keys(ds, 0);
    HDS_CHECK_EQ(ctx, t_mic_read(ds), 0x800);
    // a clip (8 samples at 32768 Hz = 1023 ARM7 bus cycles each): from its start at each press, looped
    {
        static const s16 clip[8] = { -32768, -16384, 0, 16384, 32767, 8192, -8192, 4096 };
        s64 at;
        HDS_CHECK_EQ(ctx, hds_ds_set_mic_clip(ds, clip, 8, 32768), 0);
        ds->arm7.cycles += 777;
        hds_ds_set_keys(ds, HDS_KEY_MIC);
        at = ds->arm7.cycles;
        HDS_CHECK_EQ(ctx, t_mic_read(ds), 0x000);
        for (i = 1; i < 12; i++)
        {
            ds->arm7.cycles = at + (s64)i * 1023 + 200;   // inside sample i (mod 8)
            HDS_CHECK_EQ(ctx, t_mic_read(ds), (u32)((clip[i & 7] + 0x8000) >> 4));
        }
        hds_ds_set_keys(ds, 0);
        HDS_CHECK_EQ(ctx, t_mic_read(ds), 0x800);
        ds->arm7.cycles += 5000;
        hds_ds_set_keys(ds, HDS_KEY_MIC);   // again from the start
        HDS_CHECK_EQ(ctx, t_mic_read(ds), 0x000);
        hds_ds_set_keys(ds, 0);
        HDS_CHECK_EQ(ctx, hds_ds_set_mic_clip(ds, 0, 0, 0), 0);   // back to noise
        HDS_CHECK(ctx, ds->micClip == 0);
    }
    // sleep mode: HALTCNT C0h with only the lid IRQ enabled, ended by the lid opening
    hds_io_write(ds, 1, 0x04000210, HDS_IRQ_LID, 4);   // IE
    hds_io_write(ds, 1, 0x04000214, 0xFFFFFFFFu, 4);   // IF acknowledged
    hds_ds_set_keys(ds, HDS_KEY_LID);
    hds_io_write(ds, 1, 0x04000301, 0xC0, 1);
    HDS_CHECK(ctx, hds_ds_sleeping(ds));
    hds_ds_set_keys(ds, HDS_KEY_LID | HDS_KEY_A);       // other keys do not wake it
    HDS_CHECK(ctx, hds_ds_sleeping(ds));
    hds_ds_set_keys(ds, 0);
    HDS_CHECK(ctx, !hds_ds_sleeping(ds));
    hds_ds_destroy(ds);
}

// Firmware user settings override: language bits and nickname in both copies, CRCs valid,
// the other fields kept; an empty request changes nothing.
void test_firmware_user(HdsTestContext *ctx)
{
    static u8 fw[HDS_FIRMWARE_SIZE], ref[HDS_FIRMWARE_SIZE];
    u32 us;
    int i;
    hds_firmware_default(fw);
    us = (u32)hds_load_le16(fw + 0x20) * 8;
    fw[us + 0x65] = 0x0C;   // other bits of the settings word (kept)
    hds_store_le16(fw + us + 0x72, hds_crc16(0xFFFF, fw + us, 0x70));
    memcpy(ref, fw, sizeof(fw));
    HDS_CHECK_EQ(ctx, hds_firmware_set_user(fw, -1, ""), 0);
    HDS_CHECK(ctx, !memcmp(fw, ref, sizeof(fw)));
    HDS_CHECK_EQ(ctx, hds_firmware_set_user(fw, 2, "Aymen12345678"), 2);
    for (i = 0; i < 2; i++)
    {
        const u8 *u = fw + us + i * 0x100;
        HDS_CHECK_EQ(ctx, hds_load_le16(u + 0x64) & 7, 2);
        HDS_CHECK_EQ(ctx, hds_load_le16(u + 0x1A), 10);
        HDS_CHECK_EQ(ctx, hds_load_le16(u + 0x06), 'A');
        HDS_CHECK_EQ(ctx, hds_load_le16(u + 0x06 + 9 * 2), '5');
        HDS_CHECK_EQ(ctx, hds_load_le16(u + 0x72), hds_crc16(0xFFFF, u, 0x70));
        HDS_CHECK_EQ(ctx, u[0x03], 1);   // birthday kept
    }
    HDS_CHECK_EQ(ctx, fw[us + 0x65], 0x0C);
    HDS_CHECK_EQ(ctx, hds_firmware_set_user(fw, -1, "Bo"), 2);
    HDS_CHECK_EQ(ctx, hds_load_le16(fw + us + 0x1A), 2);
    HDS_CHECK_EQ(ctx, hds_load_le16(fw + us + 0x06 + 2 * 2), 0);
    HDS_CHECK_EQ(ctx, hds_load_le16(fw + us + 0x64) & 7, 2);
}

// Rumble Pak in the GBA slot (hds_ds_set_gba_slot): bit 1 low in its ROM reads, motor pulses on value changes
void test_ds_rumble(HdsTestContext *ctx)
{
    HdsDs *ds = hds_ds_create();
    HdsArm *c;
    if (!ds) { HDS_CHECK(ctx, ds != 0); return; }
    hds_ds_reset(ds, 1);
    c = &ds->arm9;
    HDS_CHECK_EQ(ctx, c->bus.read16(c, 0x080000C0, 0), 0xFFFF);   // empty slot
    c->bus.write16(c, 0x08000000, 2, 0);
    HDS_CHECK_EQ(ctx, hds_ds_take_rumble(ds), 0);
    hds_ds_set_gba_slot(ds, HDS_GBA_RUMBLE);
    HDS_CHECK_EQ(ctx, c->bus.read16(c, 0x080000C0, 0), 0xFFFD);
    HDS_CHECK_EQ(ctx, c->bus.read32(c, 0x09000000, 0), 0xFFFDFFFDu);
    HDS_CHECK_EQ(ctx, c->bus.read8(c, 0x08000001, 0), 0xFF);
    HDS_CHECK_EQ(ctx, c->bus.read16(c, 0x0A000000, 0), 0xFFFF);   // SRAM area: unchanged
    c->bus.write16(c, 0x08000000, 2, 0);
    c->bus.write16(c, 0x08000000, 2, 0);   // the same value: no pulse
    c->bus.write16(c, 0x08001000, 0, 0);
    HDS_CHECK_EQ(ctx, hds_ds_take_rumble(ds), 2);
    HDS_CHECK_EQ(ctx, hds_ds_take_rumble(ds), 0);
    hds_ds_destroy(ds);
}
