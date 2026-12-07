// HarissaDS - NDS slot: ROM transfers (ROMCTRL / command / data port) and
// the save chip on AUXSPI. GBATEK "DS Cartridge I/O Ports", "DS Cartridge
// Protocol", "DS Cartridge Backup".
//
// The ROM is served decrypted: after the boot (direct boot, or BIOS boot
// once KEY1 is emulated) the cartridge is in its data mode, where the
// controller's KEY2 layer is transparent to the CPU.
#include "hds_ds.h"
#include "../common/hds_mem.h"
#include "hds_save.h"

#include <stdlib.h>
#include <string.h>

#include "../common/hds_endian.h"
#include "../common/hds_log.h"

static int owner_cpu(HdsDs *ds) { return (ds->exmemcnt9 >> 11) & 1; }   // 0 ARM9, 1 ARM7

static u32 block_size(u32 romctrl)
{
    u32 bs = (romctrl >> 24) & 7;
    if (bs == 0) return 0;
    if (bs == 7) return 4;
    return 0x100u << bs;
}

// Bus cycles per transferred byte: ROMCTRL bit 27 (0 = 6.7 MHz: 5, 1 = 4.2 MHz: 8).
static u32 byte_cycles(u32 romctrl) { return (romctrl & 0x08000000) ? 8 : 5; }

// ---------------------------------------------------------------------------
// ROM data. A ROM too big for memory (hds_ds_load_rom_stream) keeps its first
// 32 KB in rom[] and reads the rest from its file through a page cache:
// 64 KB pages, clock replacement. The bytes are the file's either way.

#define ROM_PAGE_SHIFT 16
#define ROM_PAGE_SIZE (1u << ROM_PAGE_SHIFT)
#define ROM_STREAM_HEAD 0x8000u

struct HdsRomStream
{
    HdsRomReadFn read;
    HdsRomCloseFn close;
    void *user;
    u32 pages, slots, hand;
    u16 *pageSlot;      // per ROM page: slot + 1 (0 = not in the cache)
    u32 *slotPage;      // per slot: page + 1 (0 = free)
    u8 *slotRef;        // per slot: used since the hand last passed
    u8 *data;           // slots x 64 KB
    u32 lastPage;       // the page last asked for (+ 1) and its data
    const u8 *lastData;
    u64 pagesRead, readErrors;
};

static const u8 *stream_page(HdsCart *c, u32 page)
{
    HdsRomStream *s = c->stream;
    u32 slot, off, n;
    u8 *d;
    if (page + 1 == s->lastPage) return s->lastData;
    slot = s->pageSlot[page];
    if (slot) slot--;
    else
    {
        while (s->slotRef[s->hand]) { s->slotRef[s->hand] = 0; s->hand = s->hand + 1 == s->slots ? 0 : s->hand + 1; }
        slot = s->hand;
        s->hand = s->hand + 1 == s->slots ? 0 : s->hand + 1;
        if (s->slotPage[slot]) s->pageSlot[s->slotPage[slot] - 1] = 0;
        d = s->data + ((size_t)slot << ROM_PAGE_SHIFT);
        off = page << ROM_PAGE_SHIFT;
        n = c->romSize - off < ROM_PAGE_SIZE ? c->romSize - off : ROM_PAGE_SIZE;
        if (s->read(s->user, off, d, n))
        {
            // the file could not be read: open bus, as a missing ROM byte
            memset(d, 0xFF, n);
            if (!s->readErrors++) HDS_ERROR("[cart] ROM file read error at %08X", off);
        }
        s->pagesRead++;
        s->slotPage[slot] = page + 1;
        s->pageSlot[page] = (u16)(slot + 1);
    }
    s->slotRef[slot] = 1;
    s->lastPage = page + 1;
    s->lastData = s->data + ((size_t)slot << ROM_PAGE_SHIFT);
    return s->lastData;
}

u8 hds_cart_rom_byte(HdsCart *c, u32 a)
{
    if (a < c->romHead) return c->rom[a];
    return stream_page(c, a >> ROM_PAGE_SHIFT)[a & (ROM_PAGE_SIZE - 1)];
}

void hds_cart_rom_free(HdsCart *c)
{
    HdsRomStream *s = c->stream;
    free(c->rom);
    c->rom = 0;
    c->romSize = c->romHead = c->romMask = 0;
    c->stream = 0;
    if (!s) return;
    if (s->close) s->close(s->user);
    free(s->pageSlot);
    free(s->slotPage);
    free(s->slotRef);
    free(s->data);
    free(s);
}

int hds_ds_load_rom_stream(HdsDs *ds, u32 size, HdsRomReadFn read, HdsRomCloseFn close, void *user, u32 cacheBytes)
{
    HdsCart *c = &ds->cart;
    HdsRomStream *s;
    u32 head = size < ROM_STREAM_HEAD ? size : ROM_STREAM_HEAD, m = 1, slots;
    u8 *h = (u8 *)hds_malloc(head ? head : 1);
    if (!h || !size || read(user, 0, h, head) || hds_header_parse(&c->header, h, size)) { free(h); return -1; }
    s = (HdsRomStream *)calloc(1, sizeof(HdsRomStream));
    slots = cacheBytes >> ROM_PAGE_SHIFT;
    if (slots < 4) slots = 4;
    if (slots > 0xFFFE) slots = 0xFFFE;
    if (s)
    {
        s->pages = (u32)(((u64)size + ROM_PAGE_SIZE - 1) >> ROM_PAGE_SHIFT);
        if (slots > s->pages) slots = s->pages;
        s->slots = slots;
        s->pageSlot = (u16 *)calloc(s->pages, sizeof(u16));
        s->slotPage = (u32 *)calloc(slots, sizeof(u32));
        s->slotRef = (u8 *)calloc(slots, 1);
        s->data = (u8 *)malloc((size_t)slots << ROM_PAGE_SHIFT);
    }
    if (!s || !s->pageSlot || !s->slotPage || !s->slotRef || !s->data)
    {
        if (s) { free(s->pageSlot); free(s->slotPage); free(s->slotRef); free(s->data); free(s); }
        free(h);
        return -1;
    }
    s->read = read;
    s->close = close;
    s->user = user;
    hds_cart_rom_free(c);
    c->rom = h;
    c->romHead = head;
    c->romSize = size;
    c->stream = s;
    while (m < size) m <<= 1;
    c->romMask = m - 1;
    HDS_INFO("[cart] ROM streamed from its file: %u MB, %u KB in memory + a %u KB page cache", size >> 20, head >> 10, slots << (ROM_PAGE_SHIFT - 10));
    return 0;
}

void hds_ds_rom_stream_stats(const HdsDs *ds, u64 *pagesRead, u64 *readErrors)
{
    const HdsRomStream *s = ds->cart.stream;
    *pagesRead = s ? s->pagesRead : 0;
    *readErrors = s ? s->readErrors : 0;
}

static u32 rom_read32(HdsCart *c, u32 addr)
{
    u8 b[4];
    int i;
    for (i = 0; i < 4; i++)
    {
        u32 a = addr + (u32)i;
        b[i] = (c->rom && a < c->romSize) ? hds_cart_rom_byte(c, a) : 0xFF;
    }
    return (u32)b[0] | ((u32)b[1] << 8) | ((u32)b[2] << 16) | ((u32)b[3] << 24);
}

// ---------------------------------------------------------------------------
// KEY1 (GBATEK "DS Encryption by Gamecode/Idcode (KEY1)"): Blowfish keyed by
// the 1048h-byte table of the ARM7 BIOS (30h..1077h) and the gamecode.

static void key1_crypt(const u32 *kb, u32 *p, int decrypt)
{
    u32 y = p[0], x = p[1], z;
    int i;
    for (i = 0; i < 16; i++)
    {
        int k = decrypt ? 0x11 - i : i;
        z = kb[k] ^ x;
        x = kb[0x12 + ((z >> 24) & 0xFF)];
        x = kb[0x112 + ((z >> 16) & 0xFF)] + x;
        x = kb[0x212 + ((z >> 8) & 0xFF)] ^ x;
        x = kb[0x312 + (z & 0xFF)] + x;
        x = y ^ x;
        y = z;
    }
    p[0] = x ^ kb[decrypt ? 1 : 0x10];
    p[1] = y ^ kb[decrypt ? 0 : 0x11];
}

static u32 bswap32(u32 v) { return (v >> 24) | ((v >> 8) & 0xFF00) | ((v << 8) & 0xFF0000) | (v << 24); }

static void key1_apply(HdsCart *c, u32 modulo)
{
    u32 scratch[2] = { 0, 0 }, i;
    key1_crypt(c->key1, &c->keycode[1], 0);
    key1_crypt(c->key1, &c->keycode[0], 0);
    for (i = 0; i <= 0x44; i += 4)
        c->key1[i / 4] ^= bswap32(c->keycode[(i % modulo) / 4]);
    for (i = 0; i <= 0x1040; i += 8)
    {
        key1_crypt(c->key1, scratch, 0);
        c->key1[i / 4] = scratch[1];
        c->key1[i / 4 + 1] = scratch[0];
    }
}

static void key1_init(HdsDs *ds, int level, u32 modulo)
{
    HdsCart *c = &ds->cart;
    u32 i, id = c->rom ? hds_load_le32(c->rom + 0x0C) : 0;
    // (the built-in BIOS has no table: a real bios7.bin's when one was given)
    const u8 *t = ds->hleBios && ds->key1Ext ? ds->key1Table : ds->bios7 + 0x30;
    for (i = 0; i < 0x1048 / 4; i++) c->key1[i] = hds_load_le32(t + i * 4);
    c->keycode[0] = id;
    c->keycode[1] = id >> 1;
    c->keycode[2] = id << 1;
    if (level >= 1) key1_apply(c, modulo);
    if (level >= 2) key1_apply(c, modulo);
    c->keycode[1] <<= 1;
    c->keycode[2] >>= 1;
    if (level >= 3) key1_apply(c, modulo);
}

// The first 2 KB of the secure area (ROM 4000h) as the BIOS leaves them for the
// direct boot (GBATEK "DS Cartridge Secure Area"): an encrypted area is decrypted
// (level 2 over the first 8 bytes, then level 3 over the 2 KB); if it then starts
// with "encryObj" those 8 bytes become E7FFDEFFh x 2, otherwise the whole 2 KB is
// E7FFDEFFh. A decrypted dump is used as is. The cart's KEY1 state is preserved.
// A decrypted dump: "encryObj", or what decryption tools leave (the BIOS's
// E7FFDEFFh x 2 in its place; homebrew's all-E7FFDEFFh fill is excluded by the
// word at 10h). Rule from melonDS 1.1 NDSCart.cpp (re-encrypt on insert).
static int secure_decrypted(const u8 *a)
{
    if (!memcmp(a, "encryObj", 8)) return 1;
    return hds_load_le32(a) == 0xE7FFDEFFu && hds_load_le32(a + 0x10) != 0xE7FFDEFFu;
}

void hds_cart_boot_secure_area(HdsDs *ds, u8 *out)
{
    HdsCart *c = &ds->cart;
    u32 i, w[2];
    u32 *saveKey1 = (u32 *)hds_malloc(sizeof(c->key1));
    u32 saveCode[3];
    int ok;
    memset(out, 0, 0x800);
    if (!c->rom || c->romSize < 0x4800) return;
    memcpy(out, c->rom + 0x4000, 0x800);
    if (secure_decrypted(out)) memcpy(out, "encryObj", 8);
    else if (saveKey1)
    {
        memcpy(saveKey1, c->key1, sizeof(c->key1));
        memcpy(saveCode, c->keycode, sizeof(saveCode));
        key1_init(ds, 2, 8);
        w[0] = hds_load_le32(out);
        w[1] = hds_load_le32(out + 4);
        key1_crypt(c->key1, w, 1);
        hds_store_le32(out, w[0]);
        hds_store_le32(out + 4, w[1]);
        key1_init(ds, 3, 8);
        for (i = 0; i < 0x800; i += 8)
        {
            w[0] = hds_load_le32(out + i);
            w[1] = hds_load_le32(out + i + 4);
            key1_crypt(c->key1, w, 1);
            hds_store_le32(out + i, w[0]);
            hds_store_le32(out + i + 4, w[1]);
        }
        memcpy(c->key1, saveKey1, sizeof(c->key1));
        memcpy(c->keycode, saveCode, sizeof(saveCode));
    }
    free(saveKey1);
    ok = !memcmp(out, "encryObj", 8);
    for (i = 0; i < (ok ? 8u : 0x800u); i += 4) hds_store_le32(out + i, 0xE7FFDEFFu);
}

// Retail dump whose secure area is still encrypted: the direct boot decrypts it with
// the ARM7 BIOS's KEY1 table (the built-in BIOS has none: hds_ds_set_key1_source gives
// one). Decrypted dumps and homebrew (all E7FFDEFFh, which the BIOS replaces by the
// same fill) do not need it.
int hds_cart_needs_key1(const HdsDs *ds)
{
    const HdsCart *c = &ds->cart;
    const u8 *a;
    if (ds->key1Ext) return 0;
    if (!c->rom || c->romHead < 0x4800 || c->header.arm9.romOffset != 0x4000) return 0;
    if (!memcmp(c->header.gameCode, "####", 4)) return 0;
    a = c->rom + 0x4000;
    if (secure_decrypted(a)) return 0;
    if (hds_load_le32(a) == 0xE7FFDEFFu && hds_load_le32(a + 4) == 0xE7FFDEFFu) return 0;
    return 1;
}

// The secure area as a real cart returns it: a decrypted dump ("encryObj")
// is encrypted again (level 3 over the first 2 KB, then level 2 over the
// first 8 bytes: the reverse of what the BIOS does).
static void make_secure_area(HdsDs *ds)
{
    HdsCart *c = &ds->cart;
    u32 i, w[2];
    free(c->secure);
    c->secure = 0;
    if (!c->rom || c->romSize < 0x8000 || c->header.arm9.romOffset >= 0x8000) return;
    c->secure = (u8 *)hds_malloc(0x4000);
    if (!c->secure) return;
    memcpy(c->secure, c->rom + 0x4000, 0x4000);
    if (!secure_decrypted(c->secure)) return;   // already encrypted (or none): as is
    memcpy(c->secure, "encryObj", 8);
    key1_init(ds, 3, 8);
    for (i = 0; i < 0x800; i += 8)
    {
        w[0] = hds_load_le32(c->secure + i);
        w[1] = hds_load_le32(c->secure + i + 4);
        key1_crypt(c->key1, w, 0);
        hds_store_le32(c->secure + i, w[0]);
        hds_store_le32(c->secure + i + 4, w[1]);
    }
    key1_init(ds, 2, 8);
    w[0] = hds_load_le32(c->secure);
    w[1] = hds_load_le32(c->secure + 4);
    key1_crypt(c->key1, w, 0);
    hds_store_le32(c->secure, w[0]);
    hds_store_le32(c->secure + 4, w[1]);
}

// Decrypts the KEY1 command in c->command (first byte = MSB of the 64-bit value).
static void key1_command(HdsDs *ds, u8 *out)
{
    HdsCart *c = &ds->cart;
    u32 w[2];
    int i;
    w[1] = ((u32)c->command[0] << 24) | ((u32)c->command[1] << 16) | ((u32)c->command[2] << 8) | c->command[3];
    w[0] = ((u32)c->command[4] << 24) | ((u32)c->command[5] << 16) | ((u32)c->command[6] << 8) | c->command[7];
    key1_crypt(c->key1, w, 1);
    for (i = 0; i < 4; i++)
    {
        out[i] = (u8)(w[1] >> (24 - i * 8));
        out[4 + i] = (u8)(w[0] >> (24 - i * 8));
    }
}

static void prepare_data(HdsDs *ds)
{
    HdsCart *c = &ds->cart;
    u32 len = c->dataLen, i;
    u8 cmd = c->command[0];
    memset(c->data, 0xFF, sizeof(c->data));
    if (c->cmdMode == 1)
    {
        u8 d[8];
        key1_command(ds, d);
        switch (d[0] >> 4)
        {
        case 0x1:   // 2nd chip ID
            for (i = 0; i < len; i += 4) hds_store_le32(c->data + i, c->chipId);
            break;
        case 0x2:   // secure area block bbbb (4 KB)
            {
                u32 block = ((u32)(d[0] & 0xF) << 12) | ((u32)d[1] << 4) | (d[2] >> 4);
                u32 base = (block & 7) * 0x1000;
                for (i = 0; i < len; i++)
                {
                    u32 a = base + (i & 0xFFF);
                    c->data[i] = (c->secure && a >= 0x4000 && a < 0x8000) ? c->secure[a - 0x4000]
                               : (c->rom && a < c->romSize ? hds_cart_rom_byte(c, a) : 0);
                }
            }
            break;
        case 0xA:   // enter main data mode
            c->cmdMode = 2;
            break;
        default:    // 4 (KEY2 on), 6 (KEY2 off): no data
            break;
        }
        return;
    }
    if (c->cmdMode == 2)
    {
        if (cmd == 0xB7)
        {
            u32 addr = ((u32)c->command[1] << 24) | ((u32)c->command[2] << 16) | ((u32)c->command[3] << 8) | c->command[4];
            if (c->romSize) addr &= c->romMask;
            if (addr < 0x8000) addr = 0x8000 + (addr & 0x1FF);   // the secure area cannot be read this way
            for (i = 0; i < len; i += 4)
            {
                // reads wrap inside 4 KB pages
                u32 a = (addr & ~0xFFFu) | ((addr + i) & 0xFFF);
                hds_store_le32(c->data + i, rom_read32(c, a));
            }
        }
        else if (cmd == 0xB8)
            for (i = 0; i < len; i += 4) hds_store_le32(c->data + i, c->chipId);
    }
    else if (c->cmdMode == 0)
    {
        if (cmd == 0x00)        // header (the first 4 KB, repeated)
            for (i = 0; i < len; i += 4) hds_store_le32(c->data + i, rom_read32(c, i & 0xFFF));
        else if (cmd == 0x90)   // chip ID
            for (i = 0; i < len; i += 4) hds_store_le32(c->data + i, c->chipId);
        else if (cmd == 0x3C)   // enter KEY1 mode: commands are KEY1-encrypted (level 2)
        {
            c->cmdMode = 1;
            key1_init(ds, 2, 8);
        }
    }
}

// Next data word (or the end of a command without data): the 8 command
// bytes, gap1 (leading gap) and the 4 bytes of the word, then 4 bytes per
// word, plus gap2 before each 200h-byte block (GBATEK ROMCTRL: "gap2 ...
// (200h-byte gap)"; placed as the reference places it: with the first block's
// leading delay and after every 200h bytes). Writes (bit 30) have no gaps.
static void schedule_word(HdsDs *ds, s64 busNow, int first)
{
    HdsCart *c = &ds->cart;
    u32 bc = byte_cycles(c->romCtrl);
    int gaps = !(c->romCtrl & 0x40000000u);
    u32 gap1 = gaps ? c->romCtrl & 0x1FFF : 0, gap2 = gaps ? (c->romCtrl >> 16) & 0x3F : 0;
    s64 delay;
    if (first) delay = (s64)(8 + gap1 + (c->dataLen ? gap2 + 4 : 0)) * bc;
    else delay = (s64)(4 + (!(c->dataPos & 0x1FF) ? gap2 : 0)) * bc;
    hds_sched_set(ds, HDS_EV_CART, (busNow + delay) * 2);
}

// Cartridge instant (fast timing): the transfer's next word is there at once,
// unless a DMA channel waits for it (those transfers keep their timing).
static int word_now(HdsDs *ds)
{
    HdsCart *c = &ds->cart;
    int cpu = owner_cpu(ds);
    if (!ds->cartInstant || c->dataPos >= c->dataLen || hds_dma_armed(ds, cpu, cpu ? 2 : 5)) return 0;
    c->dataLatch = hds_load_le32(c->data + (c->dataPos & 0x3FFF));
    c->dataReady = 1;
    c->romCtrl |= 0x00800000u;
    return 1;
}

static void start_transfer(HdsDs *ds, int cpu)
{
    HdsCart *c = &ds->cart;
    c->dataLen = block_size(c->romCtrl);
    c->dataPos = 0;
    c->dataReady = 0;
    c->romCtrl &= ~0x00800000u;
    prepare_data(ds);
    if (c->dataLen == 0)
    {
        // command only: completes after the command bytes
        c->romCtrl |= 0x80000000u;
        schedule_word(ds, hds_bus_time(ds, cpu), 1);
        return;
    }
    c->romCtrl |= 0x80000000u;
    if (word_now(ds)) return;
    schedule_word(ds, hds_bus_time(ds, cpu), 1);
}

static void finish(HdsDs *ds)
{
    HdsCart *c = &ds->cart;
    c->romCtrl &= ~0x80800000u;
    if (c->auxSpiCnt & 0x4000) hds_irq_raise(ds, owner_cpu(ds), HDS_IRQ_CARTDONE);
}

void hds_cart_event(HdsDs *ds, int ev)
{
    HdsCart *c = &ds->cart;
    (void)ev;
    if (!(c->romCtrl & 0x80000000u)) return;
    if (c->dataPos >= c->dataLen)
    {
        finish(ds);
        return;
    }
    c->dataLatch = hds_load_le32(c->data + (c->dataPos & 0x3FFF));
    c->dataReady = 1;
    c->romCtrl |= 0x00800000u;
    // DMA: ARM9 start mode 5, ARM7 start mode 2 ("DS cartridge slot")
    hds_dma_trigger(ds, owner_cpu(ds), owner_cpu(ds) ? 2 : 5);
}

u32 hds_cart_read_data(HdsDs *ds, int cpu)
{
    HdsCart *c = &ds->cart;
    u32 v = c->dataLatch;
    if (cpu != owner_cpu(ds)) return 0;
    if (!c->dataReady) return v;
    c->dataReady = 0;
    c->romCtrl &= ~0x00800000u;
    c->dataPos += 4;
    if (c->dataPos >= c->dataLen)
        finish(ds);
    else if (!word_now(ds))
        schedule_word(ds, hds_bus_time(ds, cpu), 0);
    return v;
}

// ---------------------------------------------------------------------------
// Save chip (AUXSPI). Types: 1 EEPROM 0.5 KB, 2 EEPROM 8/64/128 KB, 3 FLASH,
// 4 FRAM. Auto chips (hds_save.h): type 1 (1 address byte), 4 (2 bytes: no
// page limit) or 3 (3 bytes), growing up to the largest chip of their width.

static int undetected(const HdsCart *c) { return c->saveMode == HDS_SAVE_MODE_AUTO && c->saveWidth == 0; }
static int growing(const HdsCart *c) { return c->saveMode == HDS_SAVE_MODE_AUTO && c->saveWidth > 1; }
static u32 auto_cap(const HdsCart *c) { return c->saveWidth == 1 ? 512 : c->saveWidth == 2 ? 0x10000 : 0x800000; }
static int det_data_cmd(u8 cmd)
{
    return cmd == 0x02 || cmd == 0x03 || cmd == 0x0A || cmd == 0x0B || cmd == 0xD8 || cmd == 0xDB;
}

// An auto chip's size for what was written (the size rule of hds_save.h; never shrinks).
static u32 auto_size(const HdsCart *c)
{
    u32 s;
    if (c->saveWidth == 1) s = 512;
    else if (c->saveWidth == 2)
    {
        if (c->saveHigh <= 0x2000 && c->saveMaxWrite <= 32) s = 0x2000;
        else if (c->saveMaxWrite > 128 && c->saveHigh <= 0x8000) s = 0x8000;
        else s = 0x10000;
    }
    else
        for (s = 0x40000; s < c->saveHigh && s < 0x800000; s <<= 1) {}
    return s > c->saveSize ? s : c->saveSize;
}

static void auto_grow(HdsCart *c)
{
    u32 size = auto_size(c);
    u8 *p;
    if (size <= c->saveSize) return;
    p = (u8 *)realloc(c->save, size);
    if (!p) return;   // stays at its size (writes beyond it are dropped)
    memset(p + c->saveSize, 0xFF, size - c->saveSize);
    c->save = p;
    c->saveSize = size;
}

static u8 save_read(const HdsCart *c, u32 a)
{
    if (!growing(c)) return c->save[a % c->saveSize];
    a &= auto_cap(c) - 1;
    return a < c->saveSize ? c->save[a] : 0xFF;   // never written: erased
}

static void save_write(HdsCart *c, u32 a, u8 v, int program)
{
    u8 *p;
    if (growing(c))
    {
        a &= auto_cap(c) - 1;
        if (a + 1 > c->saveHigh) c->saveHigh = a + 1;
        // grows here only for an address beyond it; the longest write's share of
        // the size rule is applied at the end of the write (auxspi_data), so a
        // long FRAM write is not taken for an EEPROM 64K on its 33rd byte
        if (a >= c->saveSize) auto_grow(c);
        if (a >= c->saveSize) return;
        p = &c->save[a];
    }
    else
        p = &c->save[a % c->saveSize];
    if (program) *p &= v;   // FLASH page program: bits only cleared
    else *p = v;
    c->saveDirty = 1;
}

static void save_erase(HdsCart *c, u32 base, u32 sz)
{
    u32 a = base & ~(sz - 1);
    if (growing(c))
    {
        a &= auto_cap(c) - 1;
        if (a < c->saveSize) memset(c->save + a, 0xFF, sz < c->saveSize - a ? sz : c->saveSize - a);
    }
    else
        memset(c->save + (a % c->saveSize), 0xFF, sz);
    c->saveDirty = 1;
}

// ---- auto-detection (hds_save.h) ----

static void det_clear(HdsCart *c)
{
    c->detMask = 0x0E;
    memset(c->detContig, 0, sizeof(c->detContig));
    c->detTransfers = 0;
    c->detFirstN = 0;
    c->detPrevN = 0;
    memset(c->detPrev, 0, sizeof(c->detPrev));
    c->detLen = 0;
}

// The address of a kept transfer (b[0] = command) read with `a` address bytes.
static u32 det_addr(const u8 *b, int a)
{
    u32 v = 0;
    int i;
    for (i = 1; i <= a; i++) v = (v << 8) | b[i];
    if (a == 1 && (b[0] == 0x0A || b[0] == 0x0B)) v |= 0x100;   // 0.5K EEPROM: A8 in the command
    return v;
}

// Data bytes of an n-byte transfer with `a` address bytes, or -1 when a chip
// of that width cannot do it.
static int det_data(const u8 *b, u32 n, int a)
{
    u8 cmd = b[0];
    int d = (int)n - 1 - a;
    if (cmd == 0x0B && a == 3) d--;                                      // FLASH fast read: dummy byte
    if ((cmd == 0x0A || cmd == 0x0B) && a == 2) return -1;               // no such command on 16-bit chips
    if (cmd == 0xD8 || cmd == 0xDB) return a == 3 && d >= 0 ? d : -1;   // FLASH erase: address only
    if (d < 1) return -1;
    if (a == 1 && d > 512) return -1;
    if (cmd == 0x02 || cmd == 0x0A)
    {
        u32 page = a == 1 ? 16 : a == 3 ? 256 : 0;   // a write stays inside its page
        if (page && (det_addr(b, a) & (page - 1)) + (u32)d > page) return -1;
    }
    return d;
}

static void det_decide(HdsDs *ds, int width, int flashSure, const char *why)
{
    HdsCart *c = &ds->cart;
    u32 size = width == 1 ? 512 : width == 2 ? 0x2000 : 0x40000;
    free(c->save);
    c->save = (u8 *)hds_malloc(size);
    if (!c->save)
    {
        c->saveSize = 0;
        c->saveType = 0;
        c->saveMode = HDS_SAVE_MODE_FIXED;   // out of memory: no chip
        return;
    }
    memset(c->save, 0xFF, size);
    c->saveSize = size;
    c->saveType = width == 1 ? 1 : width == 2 ? 4 : 3;
    c->saveWidth = width;
    c->saveFlashSure = width == 3 && flashSure;
    c->saveWrote02 = 0;
    c->saveHigh = 0;
    c->saveMaxWrite = 0;
    HDS_INFO("[save] auto-detected %d address byte%s (%s, after %d transfers)", width, width > 1 ? "s" : "", why,
             c->detTransfers);
}

// The best width when the decision is due: continuing transfers, then a first
// read of one data byte, then a write aligned to its power-of-two length, then
// the preference 2 > 3 > 1 bytes.
static int det_best(const HdsCart *c, const u8 *b, u32 n)
{
    int a, best = 0, bestScore = -1;
    for (a = 1; a <= 3; a++)
    {
        int s, d;
        if (!(c->detMask & (1 << a))) continue;
        s = c->detContig[a] * 64;
        if (c->detFirstN && (int)c->detFirstN - 1 - a == 1) s += 16;
        d = det_data(b, n, a);
        if ((b[0] == 0x02 || b[0] == 0x0A) && d > 0 && !(d & (d - 1)) && !(det_addr(b, a) % (u32)d)) s += 4;
        s += a == 2 ? 3 : a == 3 ? 2 : 1;
        if (s > bestScore) { bestScore = s; best = a; }
    }
    return best ? best : 2;
}

// End of a kept data transfer (or a forced decision in its middle).
static void det_end(HdsDs *ds, int force)
{
    HdsCart *c = &ds->cart;
    const u8 *b = c->detBuf;
    u32 n = c->detLen;
    u8 cmd = b[0];
    int a, cur = 0, mask, only = 0, count = 0, withContig = 0, nContig = 0, pick = 0;
    int write = cmd == 0x02 || cmd == 0x0A || cmd == 0xD8 || cmd == 0xDB;
    const char *why = "one width left";
    for (a = 1; a <= 3; a++)
        if (det_data(b, n, a) >= 0) cur |= 1 << a;
    if (cur)
    {
        mask = c->detMask & cur;
        if (!mask) mask = cur;   // contradiction: start over from this transfer
        if (c->detPrevN)
            for (a = 1; a <= 3; a++)
            {
                int pd = det_data(c->detPrev, c->detPrevN, a);
                if ((mask & (1 << a)) && pd > 0 && det_addr(b, a) == det_addr(c->detPrev, a) + (u32)pd) c->detContig[a]++;
            }
        c->detMask = mask;
        c->detPrevN = n;
        memcpy(c->detPrev, b, 4);
        c->detTransfers++;
        if (!c->detFirstN && cmd == 0x03) c->detFirstN = n;
    }
    for (a = 1; a <= 3; a++)
        if (c->detMask & (1 << a))
        {
            count++;
            only = a;
            if (c->detContig[a]) { nContig++; withContig = a; }
        }
    if (count == 1) pick = only;
    else if (nContig == 1) { pick = withContig; why = "continuing addresses"; }
    else if (force || write || c->detTransfers >= 16)
    {
        pick = det_best(c, b, n);
        why = write ? "best guess at the first write" : "best guess";
    }
    if (pick) det_decide(ds, pick, cmd == 0x0A || cmd == 0x0B || cmd == 0xD8 || cmd == 0xDB, why);
}

static u8 save_byte(HdsDs *ds, u8 in);

// The kept bytes of the current transfer, through the chip just decided.
static void det_replay(HdsDs *ds)
{
    HdsCart *c = &ds->cart;
    u32 i, n = c->detLen;
    c->saveIdx = 0;
    for (i = 0; i < n; i++) save_byte(ds, c->detBuf[i]);
}

// Bytes after the command while undetected. Returns 1 when the byte was
// handled (*out), 0 when the chip was just decided (then handled as usual).
static int det_byte(HdsDs *ds, u8 in, u8 *out)
{
    HdsCart *c = &ds->cart;
    *out = 0xFF;
    switch (c->saveCmd)
    {
    case 0x05: *out = c->saveStatus; return 1;   // ready, and the write enable latch
    case 0x01: c->saveStatus = (u8)((c->saveStatus & 0x01) | (in & 0x8C)); return 1;
    case 0x9F:   // RDID: only FLASH answers it
        det_decide(ds, 3, 1, "RDID");
        return 0;
    }
    if (!det_data_cmd(c->saveCmd)) return 1;
    if (c->detLen < sizeof(c->detBuf))
    {
        c->detBuf[c->detLen++] = in;   // reads return FFh: the chip is erased
        return 1;
    }
    // too long to keep: decide now, replay what was kept, then this byte
    det_end(ds, 1);
    det_replay(ds);
    return 0;
}

static u8 save_byte(HdsDs *ds, u8 in)
{
    HdsCart *c = &ds->cart;
    u32 idx = c->saveIdx++;
    if (idx == 0)
    {
        c->saveCmd = in;
        c->saveAddr = 0;
        switch (in)
        {
        case 0x06: c->saveStatus |= 2; break;    // WREN
        case 0x04: c->saveStatus &= ~2; break;   // WRDI
        }
        if (undetected(c))
        {
            c->detBuf[0] = in;
            c->detLen = 1;
        }
        else if (growing(c) && c->saveWidth == 3 && (in == 0x0A || in == 0x0B || in == 0xD8 || in == 0xDB || in == 0x9F))
            c->saveFlashSure = 1;
        return 0xFF;
    }
    if (undetected(c))
    {
        u8 out;
        if (det_byte(ds, in, &out)) return out;
        if (c->saveIdx != idx + 1) return save_byte(ds, in);   // replayed up to this byte: now this one
    }
    if (c->saveType == 0 || !c->save) return 0xFF;
    switch (c->saveCmd)
    {
    // RDSR: on the 0.5 KB EEPROM bits 4-7 always read 1 (GBATEK "DS Cartridge Backup")
    case 0x05: return c->saveType == 1 ? (u8)(c->saveStatus | 0xF0) : c->saveStatus;
    case 0x01:   // WRSR: only WP (and SRWD on EEPROM/FRAM) change; WEL resets
        c->saveStatus = (u8)((c->saveStatus & 0x01) | (in & (c->saveType == 1 || c->saveType == 3 ? 0x0C : 0x8C)));
        return 0xFF;
    case 0x9F:   // RDID (FLASH): ST M45PExx, 20h 40h, then the capacity byte log2(size)
        if (c->saveType == 3)
        {
            u8 sz = 0;
            u32 s;
            if (idx % 3 == 1) return 0x20;
            if (idx % 3 == 2) return 0x40;
            for (s = c->saveSize; s > 1; s >>= 1) sz++;
            return sz;
        }
        return 0xFF;
    }
    {
        u32 abytes = c->saveType == 1 ? 1 : c->saveType == 3 ? 3 : (c->saveSize > 0x10000 ? 3 : 2);
        u8 cmd = c->saveCmd;
        if (idx <= abytes)
        {
            c->saveAddr = (c->saveAddr << 8) | in;
            if (idx == abytes && c->saveType == 1 && (cmd & 0x08)) c->saveAddr |= 0x100;   // A8 in the command
            return 0xFF;
        }
        {
            u32 pos = idx - abytes - 1;
            u32 base = c->saveAddr;
            int read = (cmd & 0xF7) == 0x03 || cmd == 0x0B;
            if (c->saveType == 3 && cmd == 0x0B) { if (pos == 0) return 0xFF; pos--; }   // fast read: dummy byte
            if (read)
                return save_read(c, base + pos);
            if ((c->saveStatus & 2) && ((cmd & 0xF7) == 0x02 || cmd == 0x0A))
            {
                u32 page = c->saveType == 3 ? 256 : c->saveType == 4 ? (growing(c) ? auto_cap(c) : c->saveSize)
                         : c->saveType == 1 ? 16 : (c->saveSize <= 0x2000 ? 32 : 128);
                u32 a = (base & ~(page - 1)) | ((base + pos) & (page - 1));
                int program = c->saveType == 3 && cmd == 0x02;
                if (growing(c))
                {
                    if (pos + 1 > c->saveMaxWrite) c->saveMaxWrite = pos + 1;
                    if (program && !c->saveFlashSure)
                    {
                        // 02h on a 3-byte chip not known as FLASH: written as on an
                        // EEPROM (the same as a page program on erased FLASH)
                        program = 0;
                        c->saveWrote02 = 1;
                    }
                }
                save_write(c, a, in, program);
                return 0xFF;
            }
            if (c->saveType == 3 && (c->saveStatus & 2) && (cmd == 0xDB || cmd == 0xD8) && pos == 0)
                save_erase(c, base, cmd == 0xDB ? 256 : 0x10000);
            return 0xFF;
        }
    }
}

// Infrared cartridges (NTR-031 / NTR-032: Pokemon HeartGold / SoulSilver, Black /
// White and their sequels; game codes I***): an IR controller sits between
// AUXSPI and the save chip and takes the first byte of every transfer.
// 00h forwards the rest of the transfer to the save chip, 08h answers the
// controller's ID (AAh); the IR link itself is not emulated (other commands
// read 0). Source: GBATEK "DS Cartridge Infrared", and melonDS's CartRetailIR
// for the 08h answer (behaviour only, no code taken).
static int retail_cart(const HdsCart *c);
static int ir_cart(const HdsCart *c) { return c->header.gameCode[0] == 'I' && retail_cart(c); }

static void auxspi_data(HdsDs *ds, u8 v)
{
    HdsCart *c = &ds->cart;
    int toChip = 1;
    if (!(c->auxSpiCnt & 0x2000)) return;   // ROM mode
    if (ir_cart(c))
    {
        if (!c->irBusy)
        {
            c->irBusy = 1;
            c->irCmd = v;
            c->auxData = 0;
            toChip = 0;
            c->saveIdx = 0;
        }
        else if (c->irCmd != 0x00)
        {
            c->auxData = c->irCmd == 0x08 ? 0xAA : 0;
            toChip = 0;
        }
        if (!(c->auxSpiCnt & 0x0040)) c->irBusy = 0;
        // a transfer the chip saw no byte of ends nothing there
        if (!toChip && (c->irCmd != 0x00 || c->saveIdx == 0)) return;
    }
    if (toChip) c->auxData = save_byte(ds, v);
    if (!(c->auxSpiCnt & 0x0040))
    {
        // chip select released after this byte: the command ends
        if (undetected(c) && det_data_cmd(c->saveCmd) && c->detLen > 1)
        {
            det_end(ds, 0);
            // decided by a write: it goes into the chip now
            if (!undetected(c) && c->saveCmd != 0x03 && c->saveCmd != 0x0B) det_replay(ds);
        }
        if ((c->saveCmd & 0xF7) == 0x02 || c->saveCmd == 0x0A || c->saveCmd == 0xDB || c->saveCmd == 0xD8)
        {
            c->saveStatus &= ~2;   // write enable latch resets after a write
            if (growing(c)) auto_grow(c);   // size rule with this write's length
        }
        c->saveIdx = 0;
    }
}

// ---- chip choice (hds_save.h) ----

static int retail_cart(const HdsCart *c)
{
    return c->rom && c->header.arm9.romOffset >= 0x4000 && memcmp(c->header.gameCode, "####", 4);
}

int hds_ds_set_save_chip(HdsDs *ds, int kind, u32 size, const u8 *data, u32 dataSize, int detected)
{
    HdsCart *c = &ds->cart;
    int type, width;
    u32 alloc = size;
    free(c->save);
    c->save = 0;
    c->saveSize = 0;
    c->saveType = 0;
    c->saveMode = HDS_SAVE_MODE_FIXED;
    c->saveWidth = 0;
    c->saveFlashSure = c->saveWrote02 = 0;
    c->saveHigh = c->saveMaxWrite = 0;
    c->saveDirty = 0;
    det_clear(c);
    if (kind == HDS_SAVE_AUTO) { c->saveMode = HDS_SAVE_MODE_AUTO; return 0; }
    if (kind == HDS_SAVE_NONE) return 0;
    if (!hds_save_kind_valid(kind, size)) return -1;
    switch (kind)
    {
    case HDS_SAVE_EEPROM: type = size == 512 ? 1 : 2; width = size == 512 ? 1 : size > 0x10000 ? 3 : 2; break;
    case HDS_SAVE_FRAM: type = 4; width = 2; break;
    default: type = 3; width = 3; break;
    }
    if (detected && width == 3 && alloc < 0x40000) alloc = 0x40000;   // EEPROM 128K as a 3-byte auto chip
    c->save = (u8 *)hds_malloc(alloc);
    if (!c->save) return -1;
    memset(c->save, 0xFF, alloc);
    if (data) memcpy(c->save, data, dataSize < size ? dataSize : size);
    c->saveSize = alloc;
    c->saveType = type;
    if (detected)
    {
        c->saveMode = HDS_SAVE_MODE_AUTO;
        c->saveWidth = width;
        if (width == 2)
        {
            c->saveType = 4;   // no page limit
            // what the stored kind and size say about the longest write (size rule)
            c->saveMaxWrite = kind == HDS_SAVE_FRAM ? 129 : size > 0x2000 ? 33 : 0;
        }
        else if (width == 3)
        {
            c->saveType = 3;
            c->saveFlashSure = kind == HDS_SAVE_FLASH;
            c->saveWrote02 = kind == HDS_SAVE_EEPROM;
        }
    }
    return 0;
}

void hds_ds_get_save_chip(HdsDs *ds, HdsSaveInfo *info)
{
    HdsCart *c = &ds->cart;
    memset(info, 0, sizeof(*info));
    info->data = c->save;
    info->dirty = c->saveDirty;
    if (c->saveMode == HDS_SAVE_MODE_AUTO)
    {
        if (!c->saveWidth)
        {
            info->kind = HDS_SAVE_AUTO;
            info->state = HDS_SAVE_STATE_UNDETECTED;
            return;
        }
        info->state = HDS_SAVE_STATE_DETECTED;
        info->width = c->saveWidth;
        info->size = c->saveSize;
        if (c->saveWidth == 1) info->kind = HDS_SAVE_EEPROM;
        else if (c->saveWidth == 2)
            info->kind = c->saveMaxWrite > 128 && c->saveSize <= 0x8000 ? HDS_SAVE_FRAM : HDS_SAVE_EEPROM;
        else if (!c->saveFlashSure && c->saveWrote02 && c->saveHigh <= 0x20000)
        {
            info->kind = HDS_SAVE_EEPROM;
            info->size = 0x20000;
        }
        else
            info->kind = HDS_SAVE_FLASH;
        return;
    }
    info->state = HDS_SAVE_STATE_FIXED;
    info->size = c->saveType ? c->saveSize : 0;
    switch (c->saveType)
    {
    case 1: info->kind = HDS_SAVE_EEPROM; info->width = 1; break;
    case 2: info->kind = HDS_SAVE_EEPROM; info->width = c->saveSize > 0x10000 ? 3 : 2; break;
    case 3: info->kind = HDS_SAVE_FLASH; info->width = 3; break;
    case 4: info->kind = HDS_SAVE_FRAM; info->width = 2; break;
    default: info->kind = HDS_SAVE_NONE; break;
    }
}

void hds_ds_clear_save_dirty(HdsDs *ds) { ds->cart.saveDirty = 0; }

// ---------------------------------------------------------------------------

u32 hds_cart_read(HdsDs *ds, int cpu, u32 addr, int size)
{
    HdsCart *c = &ds->cart;
    u32 off = addr & 0xFFF;
    u32 v;
    if (cpu != owner_cpu(ds)) return 0;
    switch (off & ~3u)
    {
    case 0x1A0: v = c->auxSpiCnt | ((u32)c->auxData << 16); break;
    case 0x1A4: v = c->romCtrl; break;
    default: v = 0; break;
    }
    if (size == 4) return v;
    if (size == 2) return (v >> ((off & 2) * 8)) & 0xFFFF;
    return (v >> ((off & 3) * 8)) & 0xFF;
}

void hds_cart_write(HdsDs *ds, int cpu, u32 addr, u32 value, int size)
{
    HdsCart *c = &ds->cart;
    u32 off = addr & 0xFFF;
    if (cpu != owner_cpu(ds)) return;
    if (off >= 0x1A8 && off < 0x1B0)
    {
        u32 i;
        for (i = 0; i < (u32)size; i++) c->command[off - 0x1A8 + i] = (u8)(value >> (i * 8));
        return;
    }
    if (off == 0x1A0 || off == 0x1A1)
    {
        u16 mask = size == 1 ? (u16)(0xFF << ((off & 1) * 8)) : 0xFFFF;
        u16 v = (u16)(size == 1 ? (value << ((off & 1) * 8)) : value);
        c->auxSpiCnt = (u16)((c->auxSpiCnt & ~(mask & 0xE043)) | (v & mask & 0xE043));
        if (size >= 4) auxspi_data(ds, (u8)(value >> 16));
        return;
    }
    if (off == 0x1A2)
    {
        auxspi_data(ds, (u8)value);
        return;
    }
    if (off >= 0x1A4 && off < 0x1A8)
    {
        u32 sh = (off & 3) * 8, mask = (size == 4 ? 0xFFFFFFFFu : size == 2 ? 0xFFFFu : 0xFFu) << sh;
        u32 nv = (c->romCtrl & ~mask) | ((value << sh) & mask);
        u32 start = !(c->romCtrl & 0x80000000u) && (nv & 0x80000000u);
        c->romCtrl = (nv & ~0x00800000u) | (c->romCtrl & 0x00800000u);
        if (start && (c->auxSpiCnt & 0x8000)) start_transfer(ds, cpu);
        else if (start) c->romCtrl &= ~0x80000000u;
        return;
    }
    (void)cpu;
}

void hds_cart_reset(HdsDs *ds, int directBoot)
{
    HdsCart *c = &ds->cart;
    u32 mb;
    c->auxSpiCnt = 0;
    c->romCtrl = 0;
    memset(c->command, 0, sizeof(c->command));
    c->dataPos = c->dataLen = 0;
    c->dataReady = 0;
    c->dataLatch = 0;
    c->cmdMode = directBoot ? 2 : 0;
    c->saveIdx = 0;
    c->saveStatus = 0;
    c->irCmd = c->irBusy = 0;
    // no chip chosen: auto-detected on retail carts, none on homebrew (hds_save.h)
    if (c->saveMode == HDS_SAVE_MODE_DEFAULT && retail_cart(c)) hds_ds_set_save_chip(ds, HDS_SAVE_AUTO, 0, 0, 0, 0);
    if (undetected(c)) det_clear(c);
    // Chip ID: maker C2h (Macronix), byte 1 = size in MB - 1 (GBATEK "DS Cartridge Protocol")
    // Chip ID (GBATEK "DS Cartridge Protocol"): byte 0 maker (C2h), byte 1 size
    // (00h..7Fh = N+1 MB, F0h..FFh = (100h-N) x 256 MB), byte 3 bit 6 DSi.
    // Smaller-than-1 MB homebrew images get 100h in bits 8-16, as the
    // reference does (no such cartridge exists).
    {
        u32 size = c->romSize;
        mb = size >> 20;
        if (size >= (1u << 20) && size <= (128u << 20)) c->chipId = 0xC2u | ((mb - 1) << 8);
        else c->chipId = 0xC2u | ((0x100u - (size >> 28)) << 8);
        if (c->header.unitCode & 2) c->chipId |= 0x40000000u;
    }
    if (!directBoot) make_secure_area(ds);
}
