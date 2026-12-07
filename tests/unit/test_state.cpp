// Save states (core/ds/hds_state): run-length coding, visitor round trip on a
// running machine (save, load into a fresh machine, save again: identical
// bytes; both machines then run on identically), damaged / truncated /
// foreign files refused with the machine left untouched, version handling.
#include <stdlib.h>
#include <string.h>

#include "../../core/common/hds_endian.h"
#include "../../core/common/hds_hash.h"
#include "../../core/common/hds_test.h"
#include "../../core/ds/hds_ds.h"
#include "../../core/ds/hds_state.h"

int hds_ds_set_save(HdsDs *ds, u32 size, const u8 *data, u32 dataSize);

// ---- run-length coding ----

static int rle_round_trip(const u8 *in, u32 size)
{
    u8 *coded = (u8 *)malloc(hds_rle_bound(size)), *back = (u8 *)malloc(size + 1);
    u32 n;
    int ok;
    if (!coded || !back) { free(coded); free(back); return 0; }
    n = hds_rle_encode(in, size, coded);
    ok = n <= hds_rle_bound(size) && hds_rle_decode(coded, n, back, size) == n && !memcmp(in, back, size);
    // a truncated stream does not decode
    if (ok && n > 0) ok = hds_rle_decode(coded, n - 1, back, size) == 0;
    free(coded);
    free(back);
    return ok;
}

void test_state_rle(HdsTestContext *ctx)
{
    static u8 buf[70000];
    u8 one[1] = { 7 };
    u32 i, n;
    u8 coded[64];
    HDS_CHECK(ctx, rle_round_trip(one, 1));
    memset(buf, 0, sizeof(buf));
    HDS_CHECK(ctx, rle_round_trip(buf, sizeof(buf)));
    // a long zero run takes one 6-byte code
    HDS_CHECK_EQ(ctx, hds_rle_encode(buf, 65536, coded), 6);
    for (i = 0; i < sizeof(buf); i++) buf[i] = (u8)(i * 7 + (i >> 5));   // literals
    HDS_CHECK(ctx, rle_round_trip(buf, sizeof(buf)));
    // runs of every length around the code limits, between literals
    for (n = 1, i = 0; i + n < sizeof(buf) && n < 300; i += n + 1, n++)
    {
        memset(buf + i, (int)(n & 0xFF), n);
        buf[i + n] = (u8)(n + 1);
    }
    HDS_CHECK(ctx, rle_round_trip(buf, sizeof(buf)));
    HDS_CHECK(ctx, rle_round_trip(buf, 129));
    HDS_CHECK(ctx, rle_round_trip(buf, 130));
    HDS_CHECK(ctx, rle_round_trip(buf, 131));
    // bad data: a long run code below its minimum length
    coded[0] = 255;
    hds_store_le32(coded + 1, 5);
    coded[5] = 0;
    HDS_CHECK_EQ(ctx, hds_rle_decode(coded, 6, buf, 5), 0);
}

// ---- machine round trip ----

// A tiny cartridge: the ARM9 counts in a loop and stores the count to main
// RAM, the ARM7 spins.
static u8 *make_rom(u32 *size, u8 titleByte)
{
    u32 n = 0x1000;
    u8 *r = (u8 *)calloc(1, n);
    static const u32 arm9[4] = { 0xE3A00622u /* mov r0, #0x02200000 */, 0xE2811001u /* add r1, r1, #1 */,
                                 0xE5801000u /* str r1, [r0] */, 0xEAFFFFFCu /* b -> add */ };
    u32 i;
    if (!r) return 0;
    memcpy(r, "STATETEST", 9);
    r[9] = titleByte;
    memcpy(r + 0x0C, "HDST", 4);
    hds_store_le32(r + 0x20, 0x200);        // ARM9: ROM offset, entry, RAM address, size
    hds_store_le32(r + 0x24, 0x02000000);
    hds_store_le32(r + 0x28, 0x02000000);
    hds_store_le32(r + 0x2C, 0x10);
    hds_store_le32(r + 0x30, 0x400);        // ARM7
    hds_store_le32(r + 0x34, 0x02380000);
    hds_store_le32(r + 0x38, 0x02380000);
    hds_store_le32(r + 0x3C, 4);
    for (i = 0; i < 4; i++) hds_store_le32(r + 0x200 + i * 4, arm9[i]);
    hds_store_le32(r + 0x400, 0xEAFFFFFEu);   // b .
    *size = n;
    return r;
}

static HdsDs *make_machine(u8 titleByte, int reset)
{
    u32 size = 0;
    u8 *rom = make_rom(&size, titleByte);
    HdsDs *ds = rom ? hds_ds_create() : 0;
    if (ds && hds_ds_load_rom(ds, rom, size)) { hds_ds_destroy(ds); ds = 0; }
    free(rom);
    if (ds && reset) hds_ds_reset(ds, 1);
    return ds;
}

static u64 machine_hash(HdsDs *ds)
{
    u8 *st = 0;
    u32 n = 0;
    u64 h;
    if (hds_state_save(ds, &st, &n)) return 0;
    h = hds_fnv1a64(HDS_FNV_BASIS, st, n);
    free(st);
    return h;
}

void test_state_round_trip(HdsTestContext *ctx)
{
    HdsDs *a = make_machine(0, 1), *b = make_machine(0, 0);
    u8 *s1 = 0, *s2 = 0;
    u32 n1 = 0, n2 = 0;
    int f;
    u8 saveData[512];
    if (!a || !b) { HDS_CHECK(ctx, a && b); hds_ds_destroy(a); hds_ds_destroy(b); return; }
    for (f = 0; f < 512; f++) saveData[f] = (u8)(f * 3);
    hds_ds_set_save(a, 512, saveData, 512);
    a->firmware[0x3FE10] ^= 0x55;   // as if the game had saved its user settings
    a->firmwareWritten = 1;
    hds_ds_set_keys(a, HDS_KEY_A);
    for (f = 0; f < 2; f++) hds_ds_run_frame(a);
    HDS_CHECK(ctx, hds_load_le32(a->mainRam + 0x200000) != 0);   // the program ran
    HDS_CHECK_EQ(ctx, hds_state_save(a, &s1, &n1), HDS_STATE_OK);
    HDS_CHECK(ctx, n1 > 0 && n1 < 512 * 1024);   // mostly-zero memories compress
    // into a machine never reset (and without a save chip)
    HDS_CHECK_EQ(ctx, hds_state_load(b, s1, n1), HDS_STATE_OK);
    HDS_CHECK_EQ(ctx, b->cart.saveSize, 512);
    HDS_CHECK(ctx, b->cart.save && !memcmp(b->cart.save, saveData, 512));
    HDS_CHECK(ctx, b->cart.saveDirty);
    HDS_CHECK(ctx, b->firmwareWritten && !memcmp(a->firmware, b->firmware, HDS_FIRMWARE_SIZE));
    HDS_CHECK_EQ(ctx, hds_state_save(b, &s2, &n2), HDS_STATE_OK);
    HDS_CHECK_EQ(ctx, n2, n1);
    HDS_CHECK(ctx, n1 == n2 && s1 && s2 && !memcmp(s1, s2, n1));
    HDS_CHECK_EQ(ctx, b->frames, 2);
    // both run on identically
    for (f = 0; f < 2; f++)
    {
        hds_ds_run_frame(a);
        hds_ds_run_frame(b);
    }
    HDS_CHECK(ctx, !memcmp(a->mainRam, b->mainRam, HDS_MAIN_RAM_SIZE));
    HDS_CHECK(ctx, !memcmp(a->screen, b->screen, sizeof(a->screen)));
    HDS_CHECK_EQ(ctx, a->arm9.cycles, b->arm9.cycles);
    HDS_CHECK_EQ(ctx, machine_hash(a), machine_hash(b));
    free(s1);
    free(s2);
    hds_ds_destroy(a);
    hds_ds_destroy(b);
}

void test_state_refused(HdsTestContext *ctx)
{
    HdsDs *a = make_machine(0, 1), *b = make_machine(0, 1), *other = make_machine(1, 1);
    u8 *st = 0, *bad;
    u32 n = 0;
    u64 before;
    int f;
    if (!a || !b || !other) { HDS_CHECK(ctx, a && b && other); hds_ds_destroy(a); hds_ds_destroy(b); hds_ds_destroy(other); return; }
    for (f = 0; f < 2; f++) hds_ds_run_frame(a);
    hds_ds_run_frame(b);
    HDS_CHECK_EQ(ctx, hds_state_save(a, &st, &n), HDS_STATE_OK);
    bad = (u8 *)malloc(n);
    if (!st || !bad) { HDS_CHECK(ctx, st && bad); free(st); free(bad); return; }
    before = machine_hash(b);

    // damaged byte in the middle (RAM contents): checksum
    memcpy(bad, st, n);
    bad[n / 2] ^= 0x10;
    HDS_CHECK_EQ(ctx, hds_state_load(b, bad, n), HDS_STATE_ERR_CHECKSUM);
    // truncated
    HDS_CHECK(ctx, hds_state_load(b, st, n - 100) != HDS_STATE_OK);
    HDS_CHECK(ctx, hds_state_load(b, st, 20) != HDS_STATE_OK);
    // truncated with a valid checksum: the verify pass finds it
    memcpy(bad, st, n - 108);
    hds_store_le64(bad + n - 108, hds_fnv1a64(HDS_FNV_BASIS, bad, n - 108));
    HDS_CHECK_EQ(ctx, hds_state_load(b, bad, n - 100), HDS_STATE_ERR_DATA);
    // a section tag damaged, checksum fixed: refused by the verify pass
    memcpy(bad, st, n);
    bad[36] ^= 1;   // first section tag ("CPU9") right after the header
    hds_store_le64(bad + n - 8, hds_fnv1a64(HDS_FNV_BASIS, bad, n - 8));
    HDS_CHECK_EQ(ctx, hds_state_load(b, bad, n), HDS_STATE_ERR_DATA);
    // not a state
    memcpy(bad, st, n);
    bad[0] = 'X';
    HDS_CHECK_EQ(ctx, hds_state_load(b, bad, n), HDS_STATE_ERR_FORMAT);
    // newer and invalid format versions
    memcpy(bad, st, n);
    hds_store_le32(bad + 4, HDS_STATE_VERSION + 1);
    HDS_CHECK_EQ(ctx, hds_state_load(b, bad, n), HDS_STATE_ERR_VERSION);
    hds_store_le32(bad + 4, 0);
    HDS_CHECK_EQ(ctx, hds_state_load(b, bad, n), HDS_STATE_ERR_VERSION);
    // another game, other BIOS files
    HDS_CHECK_EQ(ctx, hds_state_load(other, st, n), HDS_STATE_ERR_ROM);
    {
        u8 bios7[HDS_BIOS7_SIZE];
        memset(bios7, 0x5A, sizeof(bios7));
        hds_ds_set_bios(other, 0, bios7, 0, 0);
        HDS_CHECK_EQ(ctx, hds_state_load(other, st, n), HDS_STATE_ERR_ROM);   // the ROM is checked first
    }
    {
        HdsDs *c = make_machine(0, 1);
        u8 bios9[HDS_BIOS9_SIZE];
        memset(bios9, 0xA5, sizeof(bios9));
        if (c)
        {
            hds_ds_set_bios(c, bios9, 0, 0, 0);
            HDS_CHECK_EQ(ctx, hds_state_load(c, st, n), HDS_STATE_ERR_BIOS);
            hds_ds_destroy(c);
        }
    }
    {
        // another firmware (the state holds only its hash: never written)
        HdsDs *c = make_machine(0, 1);
        static u8 fw[HDS_FIRMWARE_SIZE];
        if (c)
        {
            memcpy(fw, c->firmware, sizeof(fw));
            fw[0x3FE10] ^= 1;
            hds_ds_set_bios(c, 0, 0, fw, sizeof(fw));
            HDS_CHECK_EQ(ctx, hds_state_load(c, st, n), HDS_STATE_ERR_BIOS);
            hds_ds_destroy(c);
        }
    }
    HDS_CHECK(ctx, hds_state_error(HDS_STATE_ERR_ROM)[0] != 0);
    // after all these, b is as it was; the good state still loads
    HDS_CHECK_EQ(ctx, machine_hash(b), before);
    HDS_CHECK_EQ(ctx, hds_state_load(b, st, n), HDS_STATE_OK);
    HDS_CHECK_EQ(ctx, machine_hash(b), machine_hash(a));
    free(st);
    free(bad);
    hds_ds_destroy(a);
    hds_ds_destroy(b);
    hds_ds_destroy(other);
}
