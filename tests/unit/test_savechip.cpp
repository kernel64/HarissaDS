// Save chip (core/ds/hds_save.h, core/cart/hds_save_profile): the profile
// file parser, the auto-detection of the address width from command
// sequences like those of commercial games (NitroSDK: status polls, a short
// read, then sector reads), the size rule, restored and fixed chips, the
// default per cartridge kind, and save states taken during the detection.
#include <stdlib.h>
#include <string.h>

#include "../../core/common/hds_endian.h"
#include "../../core/common/hds_hash.h"
#include "../../core/common/hds_test.h"
#include "../../core/ds/hds_ds.h"
#include "../../core/ds/hds_save.h"
#include "../../core/ds/hds_state.h"

int hds_ds_set_save(HdsDs *ds, u32 size, const u8 *data, u32 dataSize);

// ---- profile parser ----

void test_save_profile(HdsTestContext *ctx)
{
    static const char text[] =
        "# overrides\n"
        "AMCE save=flash 256K\n"
        "ASM  save=eeprom 8192   # every region\n"
        "ASMJ save=EEPROM 0x10000\r\n"
        "ABCD save=none\n"
        "\n"
        "BADX save=flash 300K\n"      // line 7: not a FLASH size
        "BADY save=eeprom\n"
        "CPUE save=fram 32kb\n"
        "XYZW save=flash 8M\n"
        "AMCE save=eeprom 512\n";     // later duplicate: the first wins
    int kind = -1, bad = -1;
    u32 size = 1;
    u32 v = 0;
    HDS_CHECK(ctx, hds_save_profile_find(text, "AMCE", &kind, &size, &bad));
    HDS_CHECK_EQ(ctx, kind, HDS_SAVE_FLASH);
    HDS_CHECK_EQ(ctx, size, 0x40000);
    HDS_CHECK_EQ(ctx, bad, 7);
    // a 3-character code matches every region; an exact one wins
    HDS_CHECK(ctx, hds_save_profile_find(text, "ASME", &kind, &size, 0));
    HDS_CHECK_EQ(ctx, kind, HDS_SAVE_EEPROM);
    HDS_CHECK_EQ(ctx, size, 8192);
    HDS_CHECK(ctx, hds_save_profile_find(text, "ASMJ", &kind, &size, 0));
    HDS_CHECK_EQ(ctx, size, 0x10000);
    HDS_CHECK(ctx, hds_save_profile_find(text, "ABCD", &kind, &size, 0));
    HDS_CHECK_EQ(ctx, kind, HDS_SAVE_NONE);
    HDS_CHECK_EQ(ctx, size, 0);
    HDS_CHECK(ctx, hds_save_profile_find(text, "CPUE", &kind, &size, 0));
    HDS_CHECK_EQ(ctx, kind, HDS_SAVE_FRAM);
    HDS_CHECK_EQ(ctx, size, 0x8000);
    HDS_CHECK(ctx, hds_save_profile_find(text, "XYZW", &kind, &size, 0));
    HDS_CHECK_EQ(ctx, size, 0x800000);
    HDS_CHECK(ctx, !hds_save_profile_find(text, "BADX", &kind, &size, 0));
    HDS_CHECK(ctx, !hds_save_profile_find(text, "BADY", &kind, &size, 0));
    HDS_CHECK(ctx, !hds_save_profile_find(text, "QQQQ", &kind, &size, 0));
    HDS_CHECK(ctx, !hds_save_profile_find("", "AMCE", &kind, &size, &bad));
    HDS_CHECK_EQ(ctx, bad, 0);
    // more malformed lines
    HDS_CHECK(ctx, !hds_save_profile_find("AMCE flash 256K\n", "AMCE", &kind, &size, &bad));
    HDS_CHECK_EQ(ctx, bad, 1);
    HDS_CHECK(ctx, !hds_save_profile_find("AMCE save=auto\n", "AMCE", &kind, &size, &bad));
    HDS_CHECK(ctx, !hds_save_profile_find("AMCE save=flash 256K extra\n", "AMCE", &kind, &size, &bad));
    HDS_CHECK(ctx, !hds_save_profile_find("AM save=flash 256K\n", "AMCE", &kind, &size, &bad));
    // sizes and names
    HDS_CHECK(ctx, !hds_save_size_parse("1MB", &v) && v == 0x100000);
    HDS_CHECK(ctx, !hds_save_size_parse("0x200", &v) && v == 512);
    HDS_CHECK(ctx, hds_save_size_parse("12Q", &v) != 0);
    HDS_CHECK(ctx, hds_save_size_parse("", &v) != 0);
    HDS_CHECK(ctx, hds_save_size_parse("99999999999", &v) != 0);
    HDS_CHECK_EQ(ctx, hds_save_kind_parse("Flash"), HDS_SAVE_FLASH);
    HDS_CHECK_EQ(ctx, hds_save_kind_parse("auto"), HDS_SAVE_AUTO);
    HDS_CHECK_EQ(ctx, hds_save_kind_parse("sram"), -1);
    HDS_CHECK(ctx, hds_save_kind_valid(HDS_SAVE_EEPROM, 0x20000));
    HDS_CHECK(ctx, !hds_save_kind_valid(HDS_SAVE_FRAM, 0x10000));
    HDS_CHECK(ctx, !hds_save_kind_valid(HDS_SAVE_FLASH, 0x20000));
}

// ---- a machine with a retail-looking cartridge (ARM9 binary at 4000h) ----

static HdsDs *make_cart(int retail)
{
    u32 n = 0x8000, off = retail ? 0x4000 : 0x200;
    u8 *r = (u8 *)calloc(1, n);
    HdsDs *ds;
    if (!r) return 0;
    memcpy(r, "SAVETEST", 8);
    memcpy(r + 0x0C, retail ? "SAVE" : "####", 4);
    hds_store_le32(r + 0x20, off);           // ARM9: ROM offset, entry, RAM address, size
    hds_store_le32(r + 0x24, 0x02000000);
    hds_store_le32(r + 0x28, 0x02000000);
    hds_store_le32(r + 0x2C, 4);
    hds_store_le32(r + 0x30, off + 0x100);   // ARM7
    hds_store_le32(r + 0x34, 0x02380000);
    hds_store_le32(r + 0x38, 0x02380000);
    hds_store_le32(r + 0x3C, 4);
    hds_store_le32(r + off, 0xEAFFFFFEu);    // b .
    hds_store_le32(r + off + 0x100, 0xEAFFFFFEu);
    ds = hds_ds_create();
    if (ds && hds_ds_load_rom(ds, r, n)) { hds_ds_destroy(ds); ds = 0; }
    free(r);
    return ds;
}

// One AUXSPI transfer from the ARM9: n bytes out, the answers in `in` (may be NULL).
static void xfer(HdsDs *ds, const u8 *out, u32 n, u8 *in)
{
    u32 i;
    for (i = 0; i < n; i++)
    {
        hds_cart_write(ds, 0, 0x040001A0, i + 1 < n ? 0xA040u : 0xA000u, 2);   // enable, SPI, hold CS but on the last
        hds_cart_write(ds, 0, 0x040001A2, out[i], 1);
        if (in) in[i] = (u8)hds_cart_read(ds, 0, 0x040001A2, 1);
    }
}

static void cmd1(HdsDs *ds, u8 c) { xfer(ds, &c, 1, 0); }

static u8 status(HdsDs *ds)
{
    u8 o[2] = { 0x05, 0 }, i[2];
    xfer(ds, o, 2, i);
    return i[1];
}

// Read (03h) of len bytes at addr with `width` address bytes; the data in buf.
static void rd(HdsDs *ds, int width, u32 addr, u32 len, u8 *buf)
{
    static u8 o[0x1100], i[0x1100];
    u32 n = 1 + (u32)width + len, k;
    memset(o, 0, sizeof(o));
    o[0] = 0x03;
    for (k = 0; k < (u32)width; k++) o[1 + k] = (u8)(addr >> (8 * (width - 1 - k)));
    xfer(ds, o, n, i);
    if (buf) memcpy(buf, i + 1 + width, len);
}

static void wr(HdsDs *ds, u8 cmd, int width, u32 addr, const u8 *data, u32 len)
{
    static u8 o[0x1100];
    u32 k;
    o[0] = cmd;
    for (k = 0; k < (u32)width; k++) o[1 + k] = (u8)(addr >> (8 * (width - 1 - k)));
    memcpy(o + 1 + width, data, len);
    cmd1(ds, 0x06);   // WREN
    xfer(ds, o, 1 + (u32)width + len, 0);
}

static int all_ff(const u8 *p, u32 n)
{
    u32 i;
    for (i = 0; i < n; i++)
        if (p[i] != 0xFF) return 0;
    return 1;
}

static void info(HdsDs *ds, HdsSaveInfo *si) { hds_ds_get_save_chip(ds, si); }

void test_save_detect(HdsTestContext *ctx)
{
    HdsSaveInfo si;
    u8 buf[0x1000], pat[256];
    u32 i;
    HdsDs *ds;
    for (i = 0; i < sizeof(pat); i++) pat[i] = (u8)(i * 7 + 1);

    // homebrew: no chip by default (as before: FFh everywhere)
    ds = make_cart(0);
    if (!ds) { HDS_CHECK(ctx, ds != 0); return; }
    hds_ds_reset(ds, 1);
    info(ds, &si);
    HDS_CHECK_EQ(ctx, si.kind, HDS_SAVE_NONE);
    HDS_CHECK_EQ(ctx, status(ds), 0xFF);
    hds_ds_destroy(ds);

    // 2 address bytes, decided by continuing reads (NSMB-like: 0000h x1, 0100h x10, 010Ah x256)
    ds = make_cart(1);
    if (!ds) { HDS_CHECK(ctx, ds != 0); return; }
    hds_ds_reset(ds, 1);
    info(ds, &si);
    HDS_CHECK_EQ(ctx, si.state, HDS_SAVE_STATE_UNDETECTED);
    HDS_CHECK_EQ(ctx, status(ds), 0x00);   // ready
    cmd1(ds, 0x06);
    HDS_CHECK_EQ(ctx, status(ds), 0x02);   // write enable latch
    cmd1(ds, 0x04);
    rd(ds, 2, 0x0000, 1, buf);
    rd(ds, 2, 0x0100, 10, buf);
    HDS_CHECK(ctx, all_ff(buf, 10));
    info(ds, &si);
    HDS_CHECK_EQ(ctx, si.state, HDS_SAVE_STATE_UNDETECTED);
    rd(ds, 2, 0x010A, 256, buf);
    info(ds, &si);
    HDS_CHECK_EQ(ctx, si.state, HDS_SAVE_STATE_DETECTED);
    HDS_CHECK_EQ(ctx, si.width, 2);
    HDS_CHECK_EQ(ctx, si.kind, HDS_SAVE_EEPROM);
    HDS_CHECK_EQ(ctx, si.size, 0x2000);
    HDS_CHECK(ctx, !si.dirty);
    wr(ds, 0x02, 2, 0x0010, pat, 32);
    rd(ds, 2, 0x0010, 32, buf);
    HDS_CHECK(ctx, !memcmp(buf, pat, 32));
    rd(ds, 2, 0x2010, 32, buf);   // auto chips have no mirrors
    HDS_CHECK(ctx, all_ff(buf, 32));
    // size rule: a write longer than the 8K EEPROM's page -> 64K
    wr(ds, 0x02, 2, 0x0100, pat, 64);
    info(ds, &si);
    HDS_CHECK_EQ(ctx, si.size, 0x10000);
    HDS_CHECK_EQ(ctx, si.kind, HDS_SAVE_EEPROM);
    HDS_CHECK(ctx, si.dirty && si.data && !memcmp(si.data + 0x10, pat, 32) && !memcmp(si.data + 0x100, pat, 64));
    // the detection survives a reset (the cartridge keeps its chip)
    hds_ds_reset(ds, 1);
    info(ds, &si);
    HDS_CHECK_EQ(ctx, si.state, HDS_SAVE_STATE_DETECTED);
    HDS_CHECK_EQ(ctx, si.size, 0x10000);
    hds_ds_destroy(ds);

    // 2 bytes, decided at the first write (Castlevania-like: one read, then a 32-byte write at 0)
    ds = make_cart(1);
    if (!ds) { HDS_CHECK(ctx, ds != 0); return; }
    hds_ds_reset(ds, 1);
    rd(ds, 2, 0x0000, 4, buf);
    wr(ds, 0x02, 2, 0x0000, pat, 32);
    info(ds, &si);
    HDS_CHECK_EQ(ctx, si.width, 2);
    HDS_CHECK_EQ(ctx, si.size, 0x2000);
    rd(ds, 2, 0x0000, 32, buf);
    HDS_CHECK(ctx, !memcmp(buf, pat, 32));   // the deciding write was replayed
    hds_ds_destroy(ds);

    // FRAM: a write longer than any EEPROM page
    ds = make_cart(1);
    if (!ds) { HDS_CHECK(ctx, ds != 0); return; }
    hds_ds_reset(ds, 1);
    rd(ds, 2, 0x0000, 1, buf);
    for (i = 0; i < 200; i++) buf[i] = (u8)i;
    wr(ds, 0x02, 2, 0x0040, buf, 200);
    info(ds, &si);
    HDS_CHECK_EQ(ctx, si.kind, HDS_SAVE_FRAM);
    HDS_CHECK_EQ(ctx, si.size, 0x8000);
    rd(ds, 2, 0x0040 + 150, 50, buf + 0x800);
    HDS_CHECK(ctx, !memcmp(buf + 0x800, buf + 150, 50));
    hds_ds_destroy(ds);

    // 3 bytes, FLASH: decided by a 0Ah page write (Mario Kart-like), replayed
    ds = make_cart(1);
    if (!ds) { HDS_CHECK(ctx, ds != 0); return; }
    hds_ds_reset(ds, 1);
    rd(ds, 3, 0x000000, 1, buf);
    rd(ds, 3, 0x000000, 256, buf);
    wr(ds, 0x0A, 3, 0x000100, pat, 256);
    info(ds, &si);
    HDS_CHECK_EQ(ctx, si.width, 3);
    HDS_CHECK_EQ(ctx, si.kind, HDS_SAVE_FLASH);
    HDS_CHECK_EQ(ctx, si.size, 0x40000);
    rd(ds, 3, 0x000100, 256, buf);
    HDS_CHECK(ctx, !memcmp(buf, pat, 256));
    {
        u8 o[4] = { 0x9F, 0, 0, 0 }, in[4];   // RDID: ST M45PE20
        xfer(ds, o, 4, in);
        HDS_CHECK(ctx, in[1] == 0x20 && in[2] == 0x40 && in[3] == 0x12);
    }
    // growth: a write above 256K -> 512K
    wr(ds, 0x0A, 3, 0x050000, pat, 16);
    info(ds, &si);
    HDS_CHECK_EQ(ctx, si.size, 0x80000);
    hds_ds_destroy(ds);

    // 3 bytes by continuing reads (Pokemon-like), then 02h writes only: EEPROM 128K
    ds = make_cart(1);
    if (!ds) { HDS_CHECK(ctx, ds != 0); return; }
    hds_ds_reset(ds, 1);
    rd(ds, 3, 0x000000, 1, buf);
    rd(ds, 3, 0x000000, 256, buf);
    rd(ds, 3, 0x000100, 256, buf);
    info(ds, &si);
    HDS_CHECK_EQ(ctx, si.width, 3);
    HDS_CHECK_EQ(ctx, si.kind, HDS_SAVE_FLASH);   // nothing written yet
    wr(ds, 0x02, 3, 0x000200, pat, 256);
    wr(ds, 0x02, 3, 0x000200, pat + 1, 16);       // written over: EEPROM semantics, not FLASH's AND
    rd(ds, 3, 0x000200, 16, buf);
    HDS_CHECK(ctx, !memcmp(buf, pat + 1, 16));
    info(ds, &si);
    HDS_CHECK_EQ(ctx, si.kind, HDS_SAVE_EEPROM);
    HDS_CHECK_EQ(ctx, si.size, 0x20000);
    hds_ds_destroy(ds);

    // RDID first: FLASH at once, answered
    ds = make_cart(1);
    if (!ds) { HDS_CHECK(ctx, ds != 0); return; }
    hds_ds_reset(ds, 1);
    {
        u8 o[4] = { 0x9F, 0, 0, 0 }, in[4];
        xfer(ds, o, 4, in);
        HDS_CHECK(ctx, in[1] == 0x20 && in[2] == 0x40 && in[3] == 0x12);
    }
    info(ds, &si);
    HDS_CHECK_EQ(ctx, si.kind, HDS_SAVE_FLASH);
    hds_ds_destroy(ds);

    // 1 address byte: a read with one byte after a single address byte
    ds = make_cart(1);
    if (!ds) { HDS_CHECK(ctx, ds != 0); return; }
    hds_ds_reset(ds, 1);
    rd(ds, 1, 0x00, 1, buf);
    info(ds, &si);
    HDS_CHECK_EQ(ctx, si.width, 1);
    HDS_CHECK_EQ(ctx, si.size, 512);
    HDS_CHECK_EQ(ctx, status(ds), 0xF0);   // the 0.5K EEPROM's status
    wr(ds, 0x0A, 1, 0x10, pat, 16);       // WRHI: 110h
    {
        u8 o[2 + 16] = { 0x0B, 0x10 }, in[2 + 16];
        xfer(ds, o, sizeof(o), in);
        HDS_CHECK(ctx, !memcmp(in + 2, pat, 16));
    }
    hds_ds_destroy(ds);

    // a read too long to keep: decided in its middle
    ds = make_cart(1);
    if (!ds) { HDS_CHECK(ctx, ds != 0); return; }
    hds_ds_reset(ds, 1);
    rd(ds, 2, 0x0000, 0x1000, buf);
    info(ds, &si);
    HDS_CHECK_EQ(ctx, si.state, HDS_SAVE_STATE_DETECTED);
    HDS_CHECK(ctx, all_ff(buf, 0x1000));
    hds_ds_destroy(ds);
}

void test_save_chips(HdsTestContext *ctx)
{
    HdsSaveInfo si;
    u8 data[0x2000], buf[64];
    u32 i;
    HdsDs *ds = make_cart(1);
    if (!ds) { HDS_CHECK(ctx, ds != 0); return; }
    for (i = 0; i < sizeof(data); i++) data[i] = (u8)(i ^ (i >> 8));
    // restored from an earlier detection: no mirror, grows
    HDS_CHECK_EQ(ctx, hds_ds_set_save_chip(ds, HDS_SAVE_EEPROM, 0x2000, data, sizeof(data), 1), 0);
    hds_ds_reset(ds, 1);
    info(ds, &si);
    HDS_CHECK_EQ(ctx, si.state, HDS_SAVE_STATE_DETECTED);
    HDS_CHECK_EQ(ctx, si.size, 0x2000);
    rd(ds, 2, 0x1000, 64, buf);
    HDS_CHECK(ctx, !memcmp(buf, data + 0x1000, 64));
    rd(ds, 2, 0x3000, 64, buf);
    HDS_CHECK(ctx, all_ff(buf, 64));
    // fixed (an override): mirrors at its size
    HDS_CHECK_EQ(ctx, hds_ds_set_save_chip(ds, HDS_SAVE_EEPROM, 0x2000, data, sizeof(data), 0), 0);
    hds_ds_reset(ds, 1);
    info(ds, &si);
    HDS_CHECK_EQ(ctx, si.state, HDS_SAVE_STATE_FIXED);
    rd(ds, 2, 0x3000, 64, buf);
    HDS_CHECK(ctx, !memcmp(buf, data + 0x1000, 64));
    // none on a retail cart; bad sizes refused
    HDS_CHECK_EQ(ctx, hds_ds_set_save_chip(ds, HDS_SAVE_NONE, 0, 0, 0, 0), 0);
    hds_ds_reset(ds, 1);
    HDS_CHECK_EQ(ctx, status(ds), 0xFF);
    HDS_CHECK(ctx, hds_ds_set_save_chip(ds, HDS_SAVE_FLASH, 0x1000, 0, 0, 0) != 0);
    HDS_CHECK(ctx, hds_ds_set_save_chip(ds, HDS_SAVE_FRAM, 0x10000, 0, 0, 0) != 0);
    // FLASH 1M: RDID capacity byte 14h
    HDS_CHECK_EQ(ctx, hds_ds_set_save_chip(ds, HDS_SAVE_FLASH, 0x100000, 0, 0, 0), 0);
    hds_ds_reset(ds, 1);
    {
        u8 o[4] = { 0x9F, 0, 0, 0 }, in[4];
        xfer(ds, o, 4, in);
        HDS_CHECK_EQ(ctx, in[3], 0x14);
    }
    // the size-only setter is a fixed chip too
    HDS_CHECK_EQ(ctx, hds_ds_set_save(ds, 0x8000, 0, 0), 0);
    info(ds, &si);
    HDS_CHECK_EQ(ctx, si.kind, HDS_SAVE_FRAM);
    HDS_CHECK_EQ(ctx, si.state, HDS_SAVE_STATE_FIXED);
    hds_ds_destroy(ds);
}

// A state taken in the middle of the detection carries it: both machines
// then decide the same way.
void test_save_state_detect(HdsTestContext *ctx)
{
    HdsDs *a = make_cart(1), *b = make_cart(1);
    HdsSaveInfo sa, sb;
    u8 *st = 0, buf[16];
    u32 n = 0;
    if (!a || !b) { HDS_CHECK(ctx, a && b); hds_ds_destroy(a); hds_ds_destroy(b); return; }
    hds_ds_reset(a, 1);
    hds_ds_reset(b, 1);
    rd(a, 2, 0x0000, 1, buf);
    rd(a, 2, 0x0100, 10, buf);
    HDS_CHECK_EQ(ctx, hds_state_save(a, &st, &n), HDS_STATE_OK);
    HDS_CHECK_EQ(ctx, hds_state_load(b, st, n), HDS_STATE_OK);
    free(st);
    rd(a, 2, 0x010A, 16, buf);
    rd(b, 2, 0x010A, 16, buf);
    info(a, &sa);
    info(b, &sb);
    HDS_CHECK_EQ(ctx, sa.state, HDS_SAVE_STATE_DETECTED);
    HDS_CHECK_EQ(ctx, sb.state, HDS_SAVE_STATE_DETECTED);
    HDS_CHECK_EQ(ctx, sb.width, 2);
    HDS_CHECK_EQ(ctx, sb.size, sa.size);
    hds_ds_destroy(a);
    hds_ds_destroy(b);
}
