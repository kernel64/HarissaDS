// HarissaDS - memory maps of the ARM9 and the ARM7, VRAM bank mapping and
// access timings. GBATEK: "DS Memory Maps", "DS Memory Control - WRAM/VRAM/BIOS",
// "DS Memory Timings".
#include "hds_ds.h"
#include "../common/hds_prof.h"
#include "hds_gpu.h"
#include "hds_g2d.h"

#include <string.h>

#include "../common/hds_endian.h"
#include "../jit/hds_jit.h"

// ---------------------------------------------------------------------------
// Timings. GBATEK "DS Memory Timings", counted in 33 MHz bus cycles there;
// the ARM9 values below are in 67 MHz master cycles (x2). The ARM9 values
// include the 3-cycle penalty of nonsequential accesses. ARM9 opcode
// fetches are always nonsequential 32-bit; in Thumb state one 32-bit fetch
// brings two opcodes (the second costs nothing).

enum { R_TCM, R_MAIN, R_FAST, R_VRAM, R_GBAROM, R_GBARAM, R_NONE, R_COUNT };

// [region][N32, S32, N16, S16]
static const u8 s_t9data[R_COUNT][4] = {
    { 1, 1, 1, 1 },      // TCM
    { 20, 4, 18, 2 },    // main RAM
    { 8, 2, 8, 2 },      // WRAM, BIOS, I/O, OAM
    { 10, 4, 8, 2 },     // VRAM, palette
    { 38, 24, 26, 12 },  // GBA slot ROM (10/6 setting)
    { 26, 20, 26, 20 },  // GBA slot RAM (10 setting)
    { 8, 2, 8, 2 },      // unmapped
};
static const u8 s_t9code[R_COUNT] = { 1, 18, 8, 10, 38, 26, 8 };
static const u8 s_t7data[R_COUNT][4] = {
    { 1, 1, 1, 1 },
    { 10, 2, 9, 1 },
    { 1, 1, 1, 1 },
    { 2, 2, 1, 1 },
    { 15, 12, 9, 6 },
    { 9, 10, 9, 10 },
    { 1, 1, 1, 1 },
};
static const u8 s_t7code[R_COUNT][4] = {
    { 1, 1, 1, 1 },
    { 9, 2, 8, 1 },
    { 1, 1, 1, 1 },
    { 2, 2, 1, 1 },
    { 16, 12, 10, 6 },
    { 9, 10, 9, 10 },
    { 1, 1, 1, 1 },
};

static int region9(const HdsDs *ds, u32 addr)
{
    switch (addr >> 24)
    {
    case 0x02: return R_MAIN;
    case 0x03: case 0x04: case 0x07: return R_FAST;
    case 0x05: case 0x06: return R_VRAM;
    case 0x08: case 0x09: return R_GBAROM;
    case 0x0A: return R_GBARAM;
    case 0xFF: return R_FAST;
    default: (void)ds; return R_NONE;
    }
}

static int region7(u32 addr)
{
    switch (addr >> 24)
    {
    case 0x00: case 0x03: case 0x04: return R_FAST;
    case 0x02: return R_MAIN;
    case 0x06: return R_VRAM;
    case 0x08: case 0x09: return R_GBAROM;
    case 0x0A: return R_GBARAM;
    default: return R_NONE;
    }
}

static HDS_INLINE HdsDs *DS(HdsArm *cpu) { return (HdsDs *)cpu->sys; }

static HDS_INLINE int in_itcm(const HdsArm *c, u32 addr) { return addr < c->cp15.itcmSize; }
static HDS_INLINE int in_dtcm(const HdsArm *c, u32 addr)
{
    return c->cp15.dtcmSize && (addr - c->cp15.dtcmBase) < c->cp15.dtcmSize;
}

// ---------------------------------------------------------------------------
// VRAM

static const u32 s_bankSize[9] = { 0x20000, 0x20000, 0x20000, 0x20000, 0x10000, 0x4000, 0x4000, 0x8000, 0x4000 };

// The small banks appear several times in a region (melonDS's GPU::MapVRAM_FG / _H / _I): F and G again 32 KB
// further, H again 64 KB further, I again 64 KB further as BG and all over engine B's OBJ memory. Games use the
// copies: New Super Mario Bros.' world map has bank H's tiles read at 06210000h (issue #15).
// Every bank starts at a multiple of its size, so the page inside the bank is the region's page modulo its pages.
void hds_vram_remap(HdsDs *ds)
{
    int b;
    u32 off = 0;
    u16 was7[16];
    memcpy(was7, ds->vramArm7, sizeof(was7));
    hds_gpu2d_sync_worker(ds);   // queued 2D lines read the mapping (deferred ones: hds_gpu2d_vramcnt, or a sync by the caller)
    ds->vramGen++;
    memset(ds->vramBgA, 0, sizeof(ds->vramBgA));
    memset(ds->vramBgB, 0, sizeof(ds->vramBgB));
    memset(ds->vramObjA, 0, sizeof(ds->vramObjA));
    memset(ds->vramObjB, 0, sizeof(ds->vramObjB));
    memset(ds->vramLcdc, 0, sizeof(ds->vramLcdc));
    memset(ds->vramArm7, 0, sizeof(ds->vramArm7));
    for (b = 0; b < 9; b++)
    {
        ds->vramBankOffset[b] = off;
        ds->vramBankSize[b] = s_bankSize[b];
        off += s_bankSize[b];
    }
    for (b = 0; b < 9; b++)
    {
        u8 c = ds->vramcnt[b];
        u32 mst = c & 7, ofs = (c >> 3) & 3, pages = s_bankSize[b] >> 14, p;
        u16 *table = 0;
        u32 start = 0, tsize = 0, step = 0, copies = 1, k;
        static const u32 lcdcStart[9] = { 0, 8, 16, 24, 32, 36, 37, 38, 40 };
        if (!(c & 0x80)) continue;
        if (b < 2 || b > 6) mst &= 3;   // A, B, H, I: MST bit 2 unused
        switch (b)
        {
        case 0: case 1:   // A, B
            if (mst == 0) { table = ds->vramLcdc; start = lcdcStart[b]; tsize = 64; }
            else if (mst == 1) { table = ds->vramBgA; start = ofs * 8; tsize = 32; }
            else if (mst == 2) { table = ds->vramObjA; start = (ofs & 1) * 8; tsize = 16; }
            break;
        case 2: case 3:   // C, D
            if (mst == 0) { table = ds->vramLcdc; start = lcdcStart[b]; tsize = 64; }
            else if (mst == 1) { table = ds->vramBgA; start = ofs * 8; tsize = 32; }
            else if (mst == 2) { table = ds->vramArm7; start = (ofs & 1) * 8; tsize = 16; }
            else if (mst == 4) { table = b == 2 ? ds->vramBgB : ds->vramObjB; start = 0; tsize = 8; }
            break;
        case 4:           // E
            if (mst == 0) { table = ds->vramLcdc; start = lcdcStart[b]; tsize = 64; }
            else if (mst == 1) { table = ds->vramBgA; start = 0; tsize = 32; }
            else if (mst == 2) { table = ds->vramObjA; start = 0; tsize = 16; }
            break;
        case 5: case 6:   // F, G
            if (mst == 0) { table = ds->vramLcdc; start = lcdcStart[b]; tsize = 64; }
            else if (mst == 1) { table = ds->vramBgA; start = (ofs & 1) + (ofs >> 1) * 4; tsize = 32; step = 2; copies = 2; }
            else if (mst == 2) { table = ds->vramObjA; start = (ofs & 1) + (ofs >> 1) * 4; tsize = 16; step = 2; copies = 2; }
            break;
        case 7:           // H
            if (mst == 0) { table = ds->vramLcdc; start = lcdcStart[b]; tsize = 64; }
            else if (mst == 1) { table = ds->vramBgB; start = 0; tsize = 8; step = 4; copies = 2; }
            break;
        case 8:           // I
            if (mst == 0) { table = ds->vramLcdc; start = lcdcStart[b]; tsize = 64; }
            else if (mst == 1) { table = ds->vramBgB; start = 2; tsize = 8; step = 1; copies = 2; }
            else if (mst == 2) { table = ds->vramObjB; start = 0; tsize = 8; step = 1; copies = 8; }
            break;
        }
        if (!table) continue;
        for (k = 0; k < copies; k++)
            for (p = 0; p < pages && start + k * step + p < tsize; p++)
                table[start + k * step + p] |= (u16)(1u << b);
        if (b == 8 && mst == 1)   // pages 2-3 and 6-7
        {
            table[6] |= 1u << 8;
            table[7] |= 1u << 8;
        }
    }
    // the ARM7's recompiler holds code and fast pages from its VRAM (only the ARM7 writes a bank while it has it)
    if (ds->jitDomain && memcmp(was7, ds->vramArm7, sizeof(was7))) hds_jit_remap(&ds->arm7);
}

// Finds the 16 KB page table entry and the in-bank page for an address.
// (vram_ptr: where a bank mapped there has it).
static u16 *vram_page9(HdsDs *ds, u32 addr, int *page)
{
    switch ((addr >> 21) & 7)
    {
    case 0: *page = (addr >> 14) & 31; return ds->vramBgA;
    case 1: *page = (addr >> 14) & 7; return ds->vramBgB;
    case 2: *page = (addr >> 14) & 15; return ds->vramObjA;
    case 3: *page = (addr >> 14) & 7; return ds->vramObjB;
    default: *page = (addr >> 14) & 63; return ds->vramLcdc;
    }
}

static HDS_INLINE u8 *vram_ptr(HdsDs *ds, int page, int b, u32 addr)
{
    return ds->vram + ds->vramBankOffset[b] + (((u32)page << 14) & (s_bankSize[b] - 1)) + (addr & 0x3FFF);
}

static u32 vram_read(HdsDs *ds, u16 *table, int page, u32 addr, int size)
{
    u16 mask = table[page];
    u32 v = 0;
    int b;
    for (b = 0; mask; b++, mask >>= 1)
        if (mask & 1)
        {
            const u8 *p = vram_ptr(ds, page, b, addr);
            v |= size == 4 ? hds_load_le32(p) : size == 2 ? hds_load_le16(p) : p[0];
        }
    return v;
}

static void vram_write(HdsDs *ds, u16 *table, int page, u32 addr, u32 v, int size)
{
    u16 mask = table[page];
    int b;
    for (b = 0; mask; b++, mask >>= 1)
        if (mask & 1)
        {
            u8 *p = vram_ptr(ds, page, b, addr);
            // the value it already holds (Castlevania OoE rewrites ~35 textures a frame, 33 with the same bytes, issue
            // #9): the page has not changed, so the GPU texture caches need not hash it again
            if (size == 4 ? hds_load_le32(p) == v : size == 2 ? hds_load_le16(p) == (u16)v : p[0] == (u8)v) continue;
            ds->vramPageGen[(u32)(p - ds->vram) >> 14]++;   // GPU upload caches (hds_g2d.h)
            ds->vramSubGen[(u32)(p - ds->vram) >> 10]++;
            if (size == 4) hds_store_le32(p, v);
            else if (size == 2) hds_store_le16(p, (u16)v);
            else p[0] = (u8)v;
            if (table == ds->vramArm7 && ds->jitDomain) hds_jit_domain_wrote(ds->jitDomain, p);
        }
}

// Where the ARM7's VRAM page at `addr` is, when one bank alone is there (two overlap: their OR is read), else NULL.
static u8 *vram7_ptr(HdsDs *ds, u32 addr)
{
    int page = (addr >> 14) & 15, b;
    u16 mask = ds->vramArm7[page];
    if (!mask || (mask & (mask - 1))) return 0;
    for (b = 0; !(mask & 1); b++) mask >>= 1;
    return vram_ptr(ds, page, b, addr);
}

// Reads VRAM as the 2D/3D engines see it (used by the renderers too).
u32 hds_vram_read9(HdsDs *ds, u32 addr, int size)
{
    int page;
    u16 *t;
    // engine A's queued lines may still capture into LCDC memory
    if (ds->gx2dPendingA && ((addr >> 21) & 7) >= 4) hds_gpu2d_sync_worker(ds);
    t = vram_page9(ds, addr, &page);
    return vram_read(ds, t, page, addr, size);
}

// ---------------------------------------------------------------------------
// Shared WRAM

static u8 *swram9(HdsDs *ds, u32 addr)
{
    switch (ds->wramcnt & 3)
    {
    case 0: return ds->swram + (addr & 0x7FFF);
    case 1: return ds->swram + 0x4000 + (addr & 0x3FFF);
    case 2: return ds->swram + (addr & 0x3FFF);
    default: return 0;   // nothing allocated to the ARM9
    }
}

static u8 *swram7(HdsDs *ds, u32 addr)
{
    if (addr >= 0x03800000) return ds->wram7 + (addr & 0xFFFF);
    switch (ds->wramcnt & 3)
    {
    case 0: return ds->wram7 + (addr & 0xFFFF);   // nothing allocated: ARM7 WRAM mirrors
    case 1: return ds->swram + (addr & 0x3FFF);
    case 2: return ds->swram + 0x4000 + (addr & 0x3FFF);
    default: return ds->swram + (addr & 0x7FFF);
    }
}

// ---------------------------------------------------------------------------
// ARM9 bus

// The empty GBA slot (no cartridge is emulated): the owner reads all ones,
// ROM and SRAM alike (DS Lite hardware: SalsaDS docs/ds-real.md, "Ranura de
// GBA": 0xFFFF in 16 bits, 0xFF in 8; GBATEK agrees), the other CPU 0. The
// GBA's address-valued open bus does not apply on the DS.
static u32 gba_open_bus(HdsDs *ds, int cpu, u32 addr, int size)
{
    int owner = (ds->exmemcnt9 >> 7) & 1;   // 0 = ARM9
    if (owner != cpu) return 0;
    // Rumble Pak (hds_ds_set_gba_slot): ROM data line 1 pulled low (melonDS's CartRumblePak returns FFFDh)
    if (ds->gbaSlot == HDS_GBA_RUMBLE && (addr >> 24) < 0x0A)
        return size == 4 ? 0xFFFDFFFDu : size == 2 ? 0xFFFDu : (addr & 1) ? 0xFFu : 0xFDu;
    return size == 4 ? 0xFFFFFFFFu : size == 2 ? 0xFFFFu : 0xFFu;
}

// A write to the GBA slot: the Rumble Pak's motor moves when the value changes (melonDS: CartRumblePak::ROMWrite).
static void gba_slot_write(HdsDs *ds, int cpu, u32 addr, u32 v)
{
    if (ds->gbaSlot != HDS_GBA_RUMBLE || (addr >> 24) >= 0x0A || ((ds->exmemcnt9 >> 7) & 1) != cpu) return;
    if ((u16)v != ds->rumbleVal)
    {
        ds->rumbleVal = (u16)v;
        ds->rumbleToggles++;
    }
}

// The ARM9's bus outside its TCMs (also the DMA's view).
static HDS_INLINE u32 read9_bus(HdsDs *ds, u32 addr, int size)
{
    const u8 *p = 0;
    switch (addr >> 24)
    {
        case 0x02: p = ds->mainRam + (addr & (HDS_MAIN_RAM_SIZE - 1)); break;
        case 0x03: p = swram9(ds, addr); if (!p) return 0; break;
        case 0x04: return hds_io_read(ds, 0, addr, size);
        case 0x05: p = ds->palette + (addr & (HDS_PALETTE_SIZE - 1)); break;
        case 0x06: return hds_vram_read9(ds, addr, size);
        case 0x07: p = ds->oam + (addr & (HDS_OAM_SIZE - 1)); break;
        case 0x08: case 0x09: case 0x0A: return gba_open_bus(ds, 0, addr, size);
        case 0xFF: if (addr >= 0xFFFF0000u) { p = ds->bios9 + (addr & (HDS_BIOS9_SIZE - 1)); break; } return 0;
        default: return 0;
    }
    return size == 4 ? hds_load_le32(p) : size == 2 ? hds_load_le16(p) : p[0];
}

static u32 read9(HdsDs *ds, HdsArm *cpu, u32 addr, int size)
{
    const u8 *p;
    if (in_itcm(cpu, addr)) p = ds->itcm + (addr & (HDS_ITCM_SIZE - 1));
    else if (in_dtcm(cpu, addr)) p = ds->dtcm + ((addr - cpu->cp15.dtcmBase) & (HDS_DTCM_SIZE - 1));
    else return read9_bus(ds, addr, size);
    return size == 4 ? hds_load_le32(p) : size == 2 ? hds_load_le16(p) : p[0];
}

static HDS_INLINE void write9_bus(HdsDs *ds, u32 addr, u32 v, int size)
{
    u8 *p = 0;
    int code = 0;   // memory code may run from: tell the recompiler
    switch (addr >> 24)
    {
        case 0x02: p = ds->mainRam + (addr & (HDS_MAIN_RAM_SIZE - 1)); code = 1; break;
        case 0x03: p = swram9(ds, addr); if (!p) return; code = 1; break;
        case 0x04:
            // a GXFIFO word: hds_gpu3d_fifo_fast's common case without the I/O dispatch (as DMA does)
            if (size == 4 && (addr & 0xFFFFFFC0u) == 0x04000400u && hds_gpu3d_fifo_fast(ds, v)) return;
            if (size == 4 && (addr & 0xFFFFFE00u) == 0x04000400u && ds->gxInstant &&
                hds_gpu3d_fifo_word_instant(ds, addr & 0xFFF, v)) return;
            hds_io_write(ds, 0, addr, v, size);
            return;
        case 0x05:
            if (size == 1) return;
            p = ds->palette + (addr & (HDS_PALETTE_SIZE - 1));
            // the value it already holds (games copy whole palettes every frame): nothing changes for anyone
            if (size == 4 ? hds_load_le32(p) == v : hds_load_le16(p) == (u16)v) return;
            if (addr & 0x400) ds->gx2dPalDirty = 1;   // engine B's half (its worker gets a new copy)
            else ds->gx2dPalDirtyA = 1;                // engine A's
            // an engine's deferred frame reads its palette at the frame end: its lines are rendered first
            if (ds->g2dDefer) hds_gpu2d_pal_write(ds, (int)((addr >> 10) & 1), addr & 0x3FF);
            break;
        case 0x06:
            if (size == 1) return;   // 8-bit writes to VRAM are ignored
            // BG / OBJ VRAM written with the value it already holds (games copy the same tiles / maps every
            // frame, mid-frame: Castlevania DoS 32 KB a frame): nothing changes for anyone, so no worker sync
            // and the deferred GPU frames go on. Only where one bank is mapped (several: the read is their OR)
            // and never LCDC memory, which engine A's queued capture lines may still write.
            if (((addr >> 21) & 7) < 4)
            {
                int page;
                u16 *t = vram_page9(ds, addr, &page);
                u16 m = t[page];
                if (m && !(m & (m - 1)))
                {
                    int b = 0;
                    const u8 *q;
                    while (!(m & 1)) { m >>= 1; b++; }
                    q = vram_ptr(ds, page, b, addr);
                    if (size == 4 ? hds_load_le32(q) == v : hds_load_le16(q) == (u16)v) return;
                }
            }
            // engine B's BG / OBJ VRAM (the only VRAM it reads that a CPU or DMA
            // can write): its queued lines are rendered first
            if (ds->gx2dPending && ((addr >> 21) & 5) == 1) hds_gpu2d_sync_worker(ds);
            // engine A's queued lines read its BG / OBJ VRAM, and the capture writes / reads LCDC memory
            if (ds->gx2dPendingA && (((addr >> 21) & 5) == 0 || ((addr >> 21) & 7) >= 4)) hds_gpu2d_sync_worker(ds);
            // BG / OBJ VRAM of an engine whose frame is deferred: its lines are rendered first
            if (ds->g2dDefer && ((addr >> 21) & 7) < 4) hds_gpu2d_defer_write(ds, (int)((addr >> 21) & 1), HDS_G2D_R_VRAM);
            {
                int page;
                u16 *t = vram_page9(ds, addr, &page);
                vram_write(ds, t, page, addr, v, size);
            }
            return;
        case 0x07:
            if (size == 1) return;
            p = ds->oam + (addr & (HDS_OAM_SIZE - 1));
            if (size == 4 ? hds_load_le32(p) == v : hds_load_le16(p) == (u16)v) return;   // (as for the palettes)
            if (addr & 0x400) ds->gx2dOamDirty = 1;   // engine B's half
            else ds->gx2dOamDirtyA = 1;
            if (ds->g2dDefer) hds_gpu2d_oam_write(ds, (int)((addr >> 10) & 1), addr & 0x3FF, size, v);
            break;
        case 0x08: case 0x09: gba_slot_write(ds, 0, addr, v); return;
        default: return;
    }
    if (size == 4) hds_store_le32(p, v);
    else if (size == 2) hds_store_le16(p, (u16)v);
    else p[0] = (u8)v;
    if (code && ds->jitDomain) hds_jit_domain_wrote(ds->jitDomain, p);
}

static void write9(HdsDs *ds, HdsArm *cpu, u32 addr, u32 v, int size)
{
    u8 *p;
    int code = 0;
    if (in_itcm(cpu, addr)) { p = ds->itcm + (addr & (HDS_ITCM_SIZE - 1)); code = 1; }
    else if (in_dtcm(cpu, addr)) p = ds->dtcm + ((addr - cpu->cp15.dtcmBase) & (HDS_DTCM_SIZE - 1));
    else
    {
        write9_bus(ds, addr, v, size);
        return;
    }
    if (size == 4) hds_store_le32(p, v);
    else if (size == 2) hds_store_le16(p, (u16)v);
    else p[0] = (u8)v;
    if (code && ds->jitDomain) hds_jit_domain_wrote(ds->jitDomain, p);
}

// ARM9 D-cache timing (the reference's kDataCacheTiming, melonDS 1.1
// CP15.cpp UpdateRegionTimings): in a D-cacheable page (cpu->puMap) accesses
// outside the TCMs cost 3, sequential 32-bit ones 1, reads and writes alike
// (no write buffer model). Indexed like s_t9data: N32, S32, N16, S16.
static const u8 s_t9cache[4] = { 3, 1, 3, 3 };

static HDS_INLINE void charge9(HdsArm *cpu, u32 addr, int size, int seq)
{
    HdsDs *ds = DS(cpu);
    int i = (size == 4 ? 0 : 2) + (seq ? 1 : 0);
    // added at the end of the instruction (see HdsArmBus.codeCost)
    if (in_itcm(cpu, addr) || in_dtcm(cpu, addr)) cpu->dataCycles += s_t9data[R_TCM][i];
    else if (cpu->puMap[addr >> 12] & HDS_PU_DCACHE) cpu->dataCycles += s_t9cache[i];
    else
    {
        int r = region9(ds, addr);
        cpu->dataCycles += s_t9data[r][i] - (r == R_MAIN && !seq && ds->refTiming ? 2 : 0);
    }
}

// ARM9 instruction fetch outside the ITCM in I-cached code (codeCached,
// latched at the last jump as the reference latches RegionCodeCycles):
// 3 for the first fetch after a jump (non-sequential) or at a 32-byte line
// start, else 1 (melonDS 1.1 CP15.cpp CodeRead32, kCodeCacheTiming).
static HDS_INLINE u32 code_cost9(const HdsArm *c, u32 word, int region, int seq)
{
    if (region != R_TCM && c->codeCached) return (!seq || !(word & 0x1F)) ? 3u : 1u;
    return s_t9code[region];
}

// prof=3: the accesses' time by kind (I/O or other memory)
static u32 b9_read_prof(HdsArm *c, u32 a, int size, int s)
{
    HDS_PROF_BEGIN_L3(prof, (a >> 24) == 0x04 ? HDS_PROF_ARM9_IO : HDS_PROF_ARM9_MEM);
    u32 v;
    charge9(c, a, size, s);
    v = read9(DS(c), c, a, size);
    HDS_PROF_END(prof);
    return v;
}

static void b9_write_prof(HdsArm *c, u32 a, u32 v, int size, int s)
{
    HDS_PROF_BEGIN_L3(prof, (a >> 24) == 0x04 ? HDS_PROF_ARM9_IO : HDS_PROF_ARM9_MEM);
    charge9(c, a, size, s);
    write9(DS(c), c, a, v, size);
    HDS_PROF_END(prof);
}

static u32 b9_read32(HdsArm *c, u32 a, int s)
{
    a &= ~3u;
    if (hds_prof_active > 2) return b9_read_prof(c, a, 4, s);
    charge9(c, a, 4, s);
    return read9(DS(c), c, a, 4);
}
static u32 b9_read16(HdsArm *c, u32 a, int s)
{
    a &= ~1u;
    if (hds_prof_active > 2) return b9_read_prof(c, a, 2, s);
    charge9(c, a, 2, s);
    return read9(DS(c), c, a, 2);
}
static u32 b9_read8(HdsArm *c, u32 a, int s)
{
    if (hds_prof_active > 2) return b9_read_prof(c, a, 1, s);
    charge9(c, a, 1, s);
    return read9(DS(c), c, a, 1);
}
static void b9_write32(HdsArm *c, u32 a, u32 v, int s)
{
    a &= ~3u;
    if (hds_prof_active > 2) { b9_write_prof(c, a, v, 4, s); return; }
    charge9(c, a, 4, s);
    write9(DS(c), c, a, v, 4);
}
static void b9_write16(HdsArm *c, u32 a, u32 v, int s)
{
    a &= ~1u;
    if (hds_prof_active > 2) { b9_write_prof(c, a, v, 2, s); return; }
    charge9(c, a, 2, s);
    write9(DS(c), c, a, v, 2);
}
static void b9_write8(HdsArm *c, u32 a, u32 v, int s)
{
    if (hds_prof_active > 2) { b9_write_prof(c, a, v, 1, s); return; }
    charge9(c, a, 1, s);
    write9(DS(c), c, a, v, 1);
}

// Code fetches: no DTCM; always N32 (+penalty); Thumb: two opcodes per fetch.
static u32 code9(HdsDs *ds, HdsArm *cpu, u32 addr, int size)
{
    const u8 *p;
    if (in_itcm(cpu, addr)) p = ds->itcm + (addr & (HDS_ITCM_SIZE - 1));
    else
        switch (addr >> 24)
        {
        case 0x02: p = ds->mainRam + (addr & (HDS_MAIN_RAM_SIZE - 1)); break;
        case 0x03: p = swram9(ds, addr); if (!p) return 0; break;
        case 0x05: case 0x06: case 0x07: case 0x08: case 0x09: case 0x0A: case 0x04:
            return read9(ds, cpu, addr, size);   // unusual: no TCM check differences matter here
        case 0xFF: if (addr >= 0xFFFF0000u) { p = ds->bios9 + (addr & (HDS_BIOS9_SIZE - 1)); break; } return 0;
        default: return 0;
        }
    return size == 4 ? hds_load_le32(p) : hds_load_le16(p);
}

// The 16 KB code page holding `addr` when it is directly mapped memory (ITCM,
// main RAM, shared WRAM, BIOS), else NULL; *region receives its timing region.
static const u8 *code_page9(HdsDs *ds, HdsArm *cpu, u32 addr, int *region)
{
    if (in_itcm(cpu, addr)) { *region = R_TCM; return ds->itcm + (addr & 0x4000); }
    *region = region9(ds, addr);
    switch (addr >> 24)
    {
    case 0x02: return ds->mainRam + (addr & (HDS_MAIN_RAM_SIZE - 1) & ~0x3FFFu);
    case 0x03: { const u8 *p = swram9(ds, addr & ~0x3FFFu); return p; }
    case 0xFF: return addr >= 0xFFFF0000u ? ds->bios9 : 0;   // 4 KB, mirrored (masked below)
    }
    return 0;
}

static HDS_INLINE const u8 *fetch_ptr9(HdsArm *c, u32 a, int *region)
{
    HdsDs *ds = DS(c);
    u32 page = a >> 14;
    if (page != ds->fcPage[0])
    {
        const u8 *p = code_page9(ds, c, a, &ds->fcRegion[0]);
        if (!p)
        {
            *region = ds->fcRegion[0];
            ds->fcPage[0] = 0xFFFFFFFFu;
            return 0;
        }
        ds->fcPage[0] = page;
        ds->fcPtr[0] = p;
    }
    *region = ds->fcRegion[0];
    return ds->fcPtr[0];
}

static HDS_INLINE u32 page_off9(const HdsDs *ds, u32 a)
{
    return ds->fcPtr[0] == ds->bios9 ? (a & (HDS_BIOS9_SIZE - 1)) : (a & 0x3FFF);
}

// ARM9 fetches only read: the time is b9_code_cost's (HdsArmBus.codeCost).
static u32 b9_fetch32(HdsArm *c, u32 a, int s)
{
    int r;
    const u8 *p = fetch_ptr9(c, a, &r);
    (void)s;
    if (p) return hds_load_le32(p + (page_off9(DS(c), a) & ~3u));
    return code9(DS(c), c, a & ~3u, 4);
}

static u32 b9_fetch16(HdsArm *c, u32 a, int s)
{
    int r;
    const u8 *p = fetch_ptr9(c, a, &r);
    (void)s;
    a &= ~1u;
    if (p) return hds_load_le16(p + page_off9(DS(c), a));
    return code9(DS(c), c, a, 2);
}

static u32 b9_code_cost(HdsArm *c, u32 a, int branch)
{
    int r;
    fetch_ptr9(c, a, &r);
    return code_cost9(c, a & ~3u, r, !branch);
}

static void jit_map_check(HdsDs *ds);

void hds_fetch_invalidate(HdsDs *ds)
{
    ds->fcPage[0] = ds->fcPage[1] = 0xFFFFFFFFu;
    if (ds->jitDomain) jit_map_check(ds);
}

static void b9_cp15(HdsArm *c) { hds_fetch_invalidate(DS(c)); }   // TCM / control changes

// ---------------------------------------------------------------------------
// ARM7 bus

static u32 read7(HdsDs *ds, HdsArm *cpu, u32 addr, int size)
{
    const u8 *p;
    switch (addr >> 24)
    {
    case 0x00:
        if (addr >= HDS_BIOS7_SIZE) return 0;
        // Only code inside the BIOS can read the BIOS (GBATEK "DS Memory Control - BIOS")
        if (cpu->r[15] >= HDS_BIOS7_SIZE + 8) return size == 4 ? 0xFFFFFFFFu : size == 2 ? 0xFFFFu : 0xFFu;
        p = ds->bios7 + addr;
        break;
    case 0x02: p = ds->mainRam + (addr & (HDS_MAIN_RAM_SIZE - 1)); break;
    case 0x03: p = swram7(ds, addr); break;
    case 0x04:
        if (addr >= 0x04800000 && addr < 0x04810000) return hds_wifi_read(ds, addr, size);
        return hds_io_read(ds, 1, addr, size);
    case 0x06:
        {
            int page = (addr >> 14) & 15;
            return vram_read(ds, ds->vramArm7, page, addr, size);
        }
    case 0x08: case 0x09: case 0x0A: return gba_open_bus(ds, 1, addr, size);
    default: return 0;
    }
    return size == 4 ? hds_load_le32(p) : size == 2 ? hds_load_le16(p) : p[0];
}

static void write7(HdsDs *ds, HdsArm *cpu, u32 addr, u32 v, int size)
{
    u8 *p;
    int code = 0;
    (void)cpu;
    switch (addr >> 24)
    {
    case 0x02: p = ds->mainRam + (addr & (HDS_MAIN_RAM_SIZE - 1)); code = 1; break;
    case 0x03: p = swram7(ds, addr); code = 1; break;
    case 0x04:
        if (addr >= 0x04800000 && addr < 0x04810000)
        {
            hds_wifi_write(ds, addr, v, size);
            return;
        }
        hds_io_write(ds, 1, addr, v, size);
        return;
    case 0x06:
        {
            int page = (addr >> 14) & 15;
            vram_write(ds, ds->vramArm7, page, addr, v, size);   // 8-bit writes allowed here
        }
        return;
    case 0x08: case 0x09: gba_slot_write(ds, 1, addr, v); return;
    default: return;
    }
    if (size == 4) hds_store_le32(p, v);
    else if (size == 2) hds_store_le16(p, (u16)v);
    else p[0] = (u8)v;
    if (code && ds->jitDomain) hds_jit_domain_wrote(ds->jitDomain, p);
}

// Wi-Fi regions 4800000h-4807FFFh (WS0) and 4808000h-480FFFFh (WS1) with the Wi-Fi unit on (POWCNT2
// bit 1): a 16-bit bus with WIFIWAITCNT's wait states (GBATEK "DS Memory Control - Wifi Waitstates";
// first access 10 / 8 / 6 / 18, sequential WS0 6 / 4, WS1 10 / 4, as melonDS 1.1 UpdateWifiTimings);
// a 32-bit access is a first and a sequential one. Off: the I/O timing. Returns 0 outside them.
static HDS_INLINE int wifi_cost(const HdsDs *ds, u32 addr, int size, int seq)
{
    static const u8 first[4] = { 10, 8, 6, 18 };
    u32 w = ds->wifiwaitcnt;
    int n, s;
    if ((addr >> 16) != 0x0480 || !(ds->powcnt2 & 2)) return 0;
    if (addr & 0x8000) { n = first[(w >> 3) & 3]; s = (w & 0x20) ? 4 : 10; }
    else { n = first[w & 3]; s = (w & 4) ? 4 : 6; }
    if (size == 4) return seq ? 2 * s : n + s;
    return seq ? s : n;
}

static HDS_INLINE void charge7(HdsArm *cpu, u32 addr, int size, int seq, int code)
{
    int r = region7(addr);
    int i = (size == 4 ? 0 : 2) + (seq ? 1 : 0);
    if (!code && (addr >> 16) == 0x0480)
    {
        int w = wifi_cost(DS(cpu), addr, size, seq);
        if (w)
        {
            if (cpu->refTiming) { cpu->dataCycles += w; if (!seq) cpu->refDataMain = 0; }
            else cpu->cycles += w;
            return;
        }
    }
    if (!code && cpu->refTiming)
    {
        // reference timing: data time to dataCycles (step7ref), main RAM N
        // as the code fetch's, and where the last nonsequential access went
        cpu->dataCycles += s_t7data[r][i] - (r == R_MAIN && !seq ? 1 : 0);
        if (!seq) cpu->refDataMain = r == R_MAIN;
        return;
    }
    cpu->cycles += code ? s_t7code[r][i] : s_t7data[r][i];
}

// ARM7 reference timing (step7ref): the code fetch time at `addr`,
// nonsequential (`branch`) or sequential, at the current state's width.
static u32 b7_code_cost(HdsArm *c, u32 a, int branch)
{
    return s_t7code[region7(a)][((c->cpsr & HDS_PSR_T) ? 2 : 0) + (branch ? 0 : 1)];
}

static u32 b7_read32(HdsArm *c, u32 a, int s) { a &= ~3u; charge7(c, a, 4, s, 0); return read7(DS(c), c, a, 4); }
static u32 b7_read16(HdsArm *c, u32 a, int s) { a &= ~1u; charge7(c, a, 2, s, 0); return read7(DS(c), c, a, 2); }
static u32 b7_read8(HdsArm *c, u32 a, int s) { charge7(c, a, 1, s, 0); return read7(DS(c), c, a, 1); }
static void b7_write32(HdsArm *c, u32 a, u32 v, int s) { a &= ~3u; charge7(c, a, 4, s, 0); write7(DS(c), c, a, v, 4); }
static void b7_write16(HdsArm *c, u32 a, u32 v, int s) { a &= ~1u; charge7(c, a, 2, s, 0); write7(DS(c), c, a, v, 2); }
static void b7_write8(HdsArm *c, u32 a, u32 v, int s) { charge7(c, a, 1, s, 0); write7(DS(c), c, a, v, 1); }

// ARM7 fetches: BIOS code reads itself without the protection check.
static u32 code7(HdsDs *ds, HdsArm *cpu, u32 addr, int size)
{
    if ((addr >> 24) == 0 && addr < HDS_BIOS7_SIZE)
        return size == 4 ? hds_load_le32(ds->bios7 + addr) : hds_load_le16(ds->bios7 + addr);
    return read7(ds, cpu, addr, size);
}

static const u8 *fetch_ptr7(HdsArm *c, u32 a)
{
    HdsDs *ds = DS(c);
    u32 page = a >> 14;
    if (page != ds->fcPage[1])
    {
        const u8 *p = 0;
        switch (a >> 24)
        {
        case 0x00: if (a < HDS_BIOS7_SIZE) p = ds->bios7; break;
        case 0x02: p = ds->mainRam + (a & (HDS_MAIN_RAM_SIZE - 1) & ~0x3FFFu); break;
        case 0x03: p = swram7(ds, a & ~0x3FFFu); break;
        }
        if (!p) return 0;
        ds->fcPage[1] = page;
        ds->fcPtr[1] = p;
    }
    return ds->fcPtr[1];
}

static u32 b7_fetch32(HdsArm *c, u32 a, int s)
{
    const u8 *p;
    a &= ~3u;
    charge7(c, a, 4, s, 1);
    c->lastFetchAddr = a;
    p = fetch_ptr7(c, a);
    return p ? hds_load_le32(p + (a & 0x3FFF)) : code7(DS(c), c, a, 4);
}

static u32 b7_fetch16(HdsArm *c, u32 a, int s)
{
    const u8 *p;
    a &= ~1u;
    charge7(c, a, 2, s, 1);
    c->lastFetchAddr = a;
    p = fetch_ptr7(c, a);
    return p ? hds_load_le16(p + (a & 0x3FFF)) : code7(DS(c), c, a, 2);
}

// ---------------------------------------------------------------------------

void hds_mem_init(HdsDs *ds)
{
    if (ds->jitDomain) hds_jit_domain_flush(ds->jitDomain);   // memories reset
    hds_cp15_pu_rebuild(&ds->arm9);   // (after a state load: from the registers)
    hds_fetch_invalidate(ds);
    HdsArmBus *b = &ds->arm9.bus;
    b->read32 = b9_read32;
    b->read16 = b9_read16;
    b->read8 = b9_read8;
    b->write32 = b9_write32;
    b->write16 = b9_write16;
    b->write8 = b9_write8;
    b->fetch32 = b9_fetch32;
    b->fetch16 = b9_fetch16;
    b->codeCost = b9_code_cost;
    b->cp15Changed = b9_cp15;
    b = &ds->arm7.bus;
    b->read32 = b7_read32;
    b->read16 = b7_read16;
    b->read8 = b7_read8;
    b->write32 = b7_write32;
    b->write16 = b7_write16;
    b->write8 = b7_write8;
    b->fetch32 = b7_fetch32;
    b->fetch16 = b7_fetch16;
    b->codeCost = b7_code_cost;   // used by the reference timing only
    b->cp15Changed = 0;
    ds->arm9.sys = ds;
    ds->arm7.sys = ds;
}

// DMA accesses (no TCM on the ARM9 side, no timing charged here). The ARM9's
// bus outside its TCMs is read9_bus / write9_bus; only I/O handlers could
// look at the CPU's state, so I/O accesses still see the TCMs disabled
// meanwhile, except writes to the 3D engine's registers (the geometry FIFO,
// the usual DMA target), whose handlers never read CP15. On the ARM7 side main RAM is
// read directly; elsewhere the protected BIOS reads as protected.
static HDS_INLINE int dma9_plain(u32 addr)
{
    u32 off = addr & 0x00FFFFFF;
    return (addr >> 24) != 0x04 || (off >= 0x320 && off < 0x6A4);
}

u32 hds_dma_read(HdsDs *ds, int cpu, u32 addr, int size)
{
    if (cpu == 0 && (addr >> 24) != 0x04) return read9_bus(ds, addr, size);
    if (cpu == 1 && (addr >> 24) == 0x02)
    {
        const u8 *p = ds->mainRam + (addr & (HDS_MAIN_RAM_SIZE - 1));
        return size == 4 ? hds_load_le32(p) : size == 2 ? hds_load_le16(p) : p[0];
    }
    if (cpu == 0)
    {
        HdsCp15 saved = ds->arm9.cp15;
        u32 v;
        ds->arm9.cp15.itcmSize = 0;
        ds->arm9.cp15.dtcmSize = 0;
        v = read9(ds, &ds->arm9, addr, size);
        ds->arm9.cp15 = saved;
        return v;
    }
    {
        u32 savedPc = ds->arm7.r[15];
        u32 v;
        ds->arm7.r[15] = 0xFFFFFFFFu;   // DMA cannot read the protected BIOS
        v = read7(ds, &ds->arm7, addr, size);
        ds->arm7.r[15] = savedPc;
        return v;
    }
}

void hds_dma_write_mem(HdsDs *ds, int cpu, u32 addr, u32 v, int size)
{
    if (cpu == 0 && (addr & 0xFFFFFFC0u) == 0x04000400u)
    {
        // GXFIFO: where write9_bus / hds_io_write lead
        if (!hds_gpu3d_fifo_fast(ds, v)) hds_gpu3d_io_write(ds, addr, v, size);
        return;
    }
    if (cpu == 0 && dma9_plain(addr))
    {
        write9_bus(ds, addr, v, size);
        return;
    }
    if (cpu == 0)
    {
        HdsCp15 saved = ds->arm9.cp15;
        ds->arm9.cp15.itcmSize = 0;
        ds->arm9.cp15.dtcmSize = 0;
        write9(ds, &ds->arm9, addr, v, size);
        ds->arm9.cp15 = saved;
        return;
    }
    write7(ds, &ds->arm7, addr, v, size);
}

// DMA timing per unit (bus-region based, in the owning CPU's cycles).
u32 hds_dma_cost(HdsDs *ds, int cpu, u32 addr, int size, int seq)
{
    int i = (size == 4 ? 0 : 2) + (seq ? 1 : 0);
    if (cpu == 0)
    {
        int r = region9(ds, addr);
        return s_t9data[r][i];
    }
    {
        int w = wifi_cost(ds, addr, size, seq);
        if (w) return (u32)w;
    }
    return s_t7data[region7(addr)][i];
}

// ---------------------------------------------------------------------------
// Recompiler glue (core/jit/hds_jit.h): where code can be compiled from, the
// fast data pages (directly mapped RAM / TCM, with the timing classes of the
// tables above), and the memory map changes that invalidate both.

static const u8 *jit_code_at(void *user, HdsArm *cpu, u32 a, u32 *avail)
{
    HdsDs *ds = (HdsDs *)user;
    u32 left = 0x4000 - (a & 0x3FFF);
    const u8 *p = 0;
    if (cpu == &ds->arm9)
    {
        if (in_itcm(cpu, a))
        {
            p = ds->itcm + (a & (HDS_ITCM_SIZE - 1));
            if (cpu->cp15.itcmSize - a < left) left = cpu->cp15.itcmSize - a;
        }
        else
            switch (a >> 24)
            {
            case 0x02: p = ds->mainRam + (a & (HDS_MAIN_RAM_SIZE - 1)); break;
            case 0x03: p = swram9(ds, a); break;
            case 0xFF:
                if (a >= 0xFFFF0000u)
                {
                    p = ds->bios9 + (a & (HDS_BIOS9_SIZE - 1));
                    left = HDS_BIOS9_SIZE - (a & (HDS_BIOS9_SIZE - 1));
                }
                break;
            }
    }
    else
        switch (a >> 24)
        {
        case 0x00: if (a < HDS_BIOS7_SIZE) p = ds->bios7 + a; break;
        case 0x02: p = ds->mainRam + (a & (HDS_MAIN_RAM_SIZE - 1)); break;
        case 0x03: p = swram7(ds, a); break;
        case 0x06: p = vram7_ptr(ds, a); break;   // (the SDK's wireless library can run from there: Mario Kart DS)
        }
    *avail = p ? left : 0;
    return p;
}

static HdsJitPage jit_page(const u8 *host, int cls)
{
    if (!host || ((uintptr_t)host & 3)) return 0;
    return (HdsJitPage)(uintptr_t)host | (HdsJitPage)cls;
}

static void jit_fill(void *user, HdsArm *cpu, HdsJitPage *rd, HdsJitPage *wr, u32 first, u32 last)
{
    HdsDs *ds = (HdsDs *)user;
    u32 pg;
    for (pg = first; pg <= last; pg++)
    {
        u32 a = pg << 14;
        HdsJitPage e = 0;
        if (cpu == &ds->arm9)
        {
            u64 lo = a, hi = (u64)a + 0x4000;
            u64 itcm = cpu->cp15.itcmSize, db = cpu->cp15.dtcmBase, de = db + cpu->cp15.dtcmSize;
            if (lo < itcm)
                e = hi <= itcm ? jit_page(ds->itcm + (a & 0x4000), R_TCM) : 0;
            else if (cpu->cp15.dtcmSize && lo < de && db < hi)
                e = (lo >= db && hi <= de && !(db & 0x3FFF)) ? jit_page(ds->dtcm, R_TCM) : 0;
            else
            {
                // D-cacheable: its own timing class (3), when all 4 KB pages agree
                u32 k, dc = 0;
                for (k = 0; k < 4; k++) dc += (cpu->puMap[(a >> 12) + k] & HDS_PU_DCACHE) ? 1u : 0u;
                if (dc == 0 || dc == 4)
                {
                    if ((a >> 24) == 0x02)
                        e = jit_page(ds->mainRam + (a & (HDS_MAIN_RAM_SIZE - 1)), dc ? 3 : R_MAIN);
                    else if ((a >> 24) == 0x03)
                        e = jit_page(swram9(ds, a), dc ? 3 : R_FAST);
                }
            }
        }
        else
        {
            if ((a >> 24) == 0x02) e = jit_page(ds->mainRam + (a & (HDS_MAIN_RAM_SIZE - 1)), R_MAIN);
            else if ((a >> 24) == 0x03) e = jit_page(swram7(ds, a), R_FAST);
            else if ((a >> 24) == 0x06)
            {
                rd[pg] = jit_page(vram7_ptr(ds, a), 3);
                wr[pg] = 0;   // (stores count in vramPageGen)
                continue;
            }
        }
        rd[pg] = e;
        wr[pg] = e;
    }
}

static void jit_map_key(HdsDs *ds, u32 *key)
{
    key[0] = ds->arm9.cp15.itcmSize;
    key[1] = ds->arm9.cp15.dtcmBase;
    key[2] = ds->arm9.cp15.dtcmSize;
    key[3] = ds->wramcnt;
    key[4] = ds->arm9.puGen;   // protection unit map (cache timing)
}

// HDS_JIT_OPT_IODIRECT: the data time of an I/O access (4000000h-4FFFFFFh) as
// charge9 / charge7 give it, when it is the same over the whole region and no
// TCM covers any of it (none with the reference timing).
static void jit_io_cost(HdsDs *ds)
{
    HdsArm *c = &ds->arm9;
    u8 cost[4];
    int i, ok = !ds->refTiming, dc = 0;
    if (!ds->jitDomain) return;
    if (c->cp15.itcmSize > 0x04000000u) ok = 0;
    if (c->cp15.dtcmSize && (u64)c->cp15.dtcmBase < 0x05000000ull &&
        (u64)c->cp15.dtcmBase + c->cp15.dtcmSize > 0x04000000ull)
        ok = 0;
    if (c->puMap)
    {
        u32 p;
        dc = c->puMap[0x04000u] & HDS_PU_DCACHE;
        for (p = 0x04001u; p < 0x05000u && ok; p++)
            if ((c->puMap[p] & HDS_PU_DCACHE) != dc) ok = 0;
    }
    for (i = 0; i < 4; i++) cost[i] = dc ? s_t9cache[i] : s_t9data[R_FAST][i];
    hds_jit_set_io_cost(c, ok ? cost : 0);
    for (i = 0; i < 4; i++) cost[i] = s_t7data[R_FAST][i];
    hds_jit_set_io_cost(&ds->arm7, ds->refTiming ? 0 : cost);
}

// HDS_JIT_OPT_IODIRECT: what the bus does for an I/O access after its data
// time (read9_bus / write9_bus, read7 / write7 for 4000000h-4FFFFFFh).
static u32 jit_io_read9(void *user, u32 addr, int size)
{
    HdsDs *ds = (HdsDs *)user;
    u32 v;
    if (hds_prof_active > 2)
    {
        HDS_PROF_BEGIN_L3(prof, HDS_PROF_ARM9_IO);
        v = hds_io_read(ds, 0, addr, size);
        HDS_PROF_END(prof);
        return v;
    }
    return hds_io_read(ds, 0, addr, size);
}

static void jit_io_write9(void *user, u32 addr, u32 v, int size)
{
    HdsDs *ds = (HdsDs *)user;
    if (hds_prof_active > 2)
    {
        HDS_PROF_BEGIN_L3(prof, HDS_PROF_ARM9_IO);
        write9_bus(ds, addr, v, size);
        HDS_PROF_END(prof);
        return;
    }
    // (write9_bus's case 4: the GXFIFO word's fast path, then the I/O write)
    if (size == 4 && (addr & 0xFFFFFFC0u) == 0x04000400u && hds_gpu3d_fifo_fast(ds, v)) return;
    if (size == 4 && (addr & 0xFFFFFE00u) == 0x04000400u && ds->gxInstant && hds_gpu3d_fifo_word_instant(ds, addr & 0xFFF, v))
        return;
    hds_io_write(ds, 0, addr, v, size);
}

// (The generated code charged the I/O data time before the call: a Wi-Fi access adds the rest of
// its own, as charge7 would give it; single loads / stores are nonsequential.)
static HDS_INLINE void jit_wifi_extra7(HdsDs *ds, u32 addr, int size)
{
    int w = wifi_cost(ds, addr, size, 0);
    if (w) ds->arm7.cycles += w - s_t7data[R_FAST][size == 4 ? 0 : 2];
}

static u32 jit_io_read7(void *user, u32 addr, int size)
{
    HdsDs *ds = (HdsDs *)user;
    if ((addr >> 16) == 0x0480) jit_wifi_extra7(ds, addr, size);
    return read7(ds, &ds->arm7, addr, size);
}

static void jit_io_write7(void *user, u32 addr, u32 v, int size)
{
    HdsDs *ds = (HdsDs *)user;
    if ((addr >> 16) == 0x0480) jit_wifi_extra7(ds, addr, size);
    write7(ds, &ds->arm7, addr, v, size);
}

// HDS_JIT_OPT_IRQREGS: IME / IE / IF and their data time as charge9 / charge7
// give it now (none while a TCM covers them, or with the reference timing).
void hds_bus_jit_irq_regs(HdsDs *ds)
{
    static const u32 a[3] = { 0x04000208u, 0x04000210u, 0x04000214u };
    u8 cost[4];
    int i, k, ok = !ds->refTiming;
    HdsArm *c = &ds->arm9;
    if (!ds->jitDomain) return;
    for (k = 0; k < 3; k++)
        if (in_itcm(c, a[k]) || in_dtcm(c, a[k])) ok = 0;
    for (i = 0; i < 4; i++)
        cost[i] = (c->puMap && (c->puMap[0x04000208u >> 12] & HDS_PU_DCACHE)) ? s_t9cache[i] : s_t9data[region9(ds, 0x04000208u)][i];
    if (ok) hds_jit_set_irq_regs(c, &ds->io9.ime, &ds->io9.ie, &ds->io9.iflags, cost);
    else hds_jit_set_irq_regs(c, 0, 0, 0, 0);
    for (i = 0; i < 4; i++) cost[i] = s_t7data[region7(0x04000208u)][i];
    if (!ds->refTiming) hds_jit_set_irq_regs(&ds->arm7, &ds->io7.ime, &ds->io7.ie, &ds->io7.iflags, cost);
    else hds_jit_set_irq_regs(&ds->arm7, 0, 0, 0, 0);
    hds_bus_jit_math_regs(ds);
    jit_io_cost(ds);
}

// HDS_JIT_OPT_MATHREGS: the maths unit's registers (hds_math.cpp) as the
// ARM9's memory thunks read them, and their data time as charge9 gives it
// (none while a TCM covers them, or with the reference timing). The 64-bit
// registers' words are their halves in host order.
void hds_bus_jit_math_regs(HdsDs *ds)
{
    HdsJitMathRegs m;
    HdsArm *c = &ds->arm9;
    const u16 one = 1;
    int i, lo = *(const u8 *)&one ? 0 : 1;   // the u32 holding bits 0-31 of a u64 (little-endian host: the first)
    if (!ds->jitDomain) return;
    if (ds->refTiming || in_itcm(c, 0x04000280u) || in_dtcm(c, 0x04000280u) || in_itcm(c, 0x040002BCu) ||
        in_dtcm(c, 0x040002BCu))
    {
        hds_jit_set_math_regs(c, 0);
        return;
    }
    memset(&m, 0, sizeof(m));
    {
        u64 *const r64[5] = { &ds->divNumer, &ds->divDenom, &ds->divResult, &ds->divRem, &ds->sqrtParam };
        static const int at[5] = { 4, 6, 8, 10, 14 };   // their first word (offset / 4)
        for (i = 0; i < 5; i++)
        {
            m.word[at[i]] = (const u32 *)(const void *)r64[i] + lo;
            m.word[at[i] + 1] = (const u32 *)(const void *)r64[i] + (1 - lo);
        }
    }
    m.word[13] = &ds->sqrtResult;   // (words 1-3 read 0; 0 and 12 are the control registers)
    m.cnt[0] = &ds->divCnt;
    m.cnt[1] = &ds->sqrtCnt;
    m.end[0] = &ds->evTime[HDS_EV_DIV];
    m.end[1] = &ds->evTime[HDS_EV_SQRT];
    for (i = 0; i < 4; i++)
        m.cost[i] = (c->puMap && (c->puMap[0x04000280u >> 12] & HDS_PU_DCACHE)) ? s_t9cache[i] : s_t9data[region9(ds, 0x04000280u)][i];
    hds_jit_set_math_regs(c, &m);
}

static void jit_map_check(HdsDs *ds)
{
    u32 key[5];
    int tcm, wram;
    jit_map_key(ds, key);
    tcm = key[0] != ds->jitMapKey[0] || key[1] != ds->jitMapKey[1] || key[2] != ds->jitMapKey[2] ||
          key[4] != ds->jitMapKey[4];
    wram = key[3] != ds->jitMapKey[3];
    if (tcm) hds_bus_jit_irq_regs(ds);
    if (!tcm && !wram) return;
    memcpy(ds->jitMapKey, key, sizeof(key));
    hds_jit_remap(&ds->arm9);
    if (wram) hds_jit_remap(&ds->arm7);
}

// HDS_JIT_OPT_MATHREGS: a store the memory thunk recognised (an aligned word
// or halfword of 4000280h-2BFh): where the bus's write leads (write9_bus ->
// hds_io_write -> hds_math_write, or io_write16 with the whole halfword).
static void jit_math_write(void *user, u32 addr, u32 v, int size)
{
    hds_math_write((HdsDs *)user, addr, v, size);
}

static int jit_attach(HdsDs *ds, HdsArm *cpu, u32 bytes)
{
    HdsJitConfig cfg;
    int c, i;
    memset(&cfg, 0, sizeof(cfg));
    cfg.domain = ds->jitDomain;
    cfg.codeBytes = bytes;
    cfg.user = ds;
    cfg.codeAt = jit_code_at;
    cfg.fillPages = jit_fill;
    cfg.arch = cpu == &ds->arm9 ? 5 : 4;   // (not cpu->arch: the player attaches before the first reset)
    for (c = 0; c < 4; c++)
        for (i = 0; i < 4; i++)
        {
            int r = c == 0 ? R_TCM : c == 1 ? R_MAIN : c == 2 ? R_FAST : R_NONE;
            if (cpu == &ds->arm9) cfg.cost[c][i] = c == 3 ? s_t9cache[i] : s_t9data[r][i];   // 3: D-cached
            else cfg.cost[c][i] = s_t7data[c == 3 ? R_VRAM : r][i];   // 3: the ARM7's VRAM
            if (r == R_MAIN && c != 3 && !(i & 1) && ds->refTiming) cfg.cost[c][i] -= cpu == &ds->arm9 ? 2 : 1;
        }
    cfg.scanFirst = 0;
    cfg.scanLast = (0x04000000u >> 14) - 1;   // ITCM mirrors, main RAM, WRAM
    cfg.sliceEnd = cpu == &ds->arm9 ? hds_ds_arm9_slice_end : hds_ds_arm7_slice_end;
    cfg.sliceEndFast = cpu == &ds->arm9 ? hds_ds_arm9_slice_end_fast : 0;
    cfg.sliceEndSlow = cpu == &ds->arm9 ? hds_ds_arm9_slice_end_slow : 0;
    cfg.mathRegsAddr = cpu == &ds->arm9 ? 0x04000280u : 0;
    cfg.mathWrite = cpu == &ds->arm9 ? jit_math_write : 0;
    cfg.irqRegsAddr = 0x04000208u;
    cfg.ioRead = cpu == &ds->arm9 ? jit_io_read9 : jit_io_read7;
    cfg.ioWrite = cpu == &ds->arm9 ? jit_io_write9 : jit_io_write7;
    cfg.irqAckSlow = cpu == &ds->arm9 ? &ds->gxIrqMode : 0;   // (GXFIFO IRQ: hds_gpu3d_irq_check after a word acknowledge)
    cfg.irqAckClear = cpu == &ds->arm9 ? HDS_IRQ_GXFIFO : 0;
    if (hds_jit_attach(cpu, &cfg)) return -1;
    hds_ds_jit_set_options(ds, ds->jitOpts);
    return 0;
}

// The options of one CPU in the ds mask.
static u32 jit_cpu_opts(u32 m, int arm7)
{
    u32 o = 0;
    if (m & (arm7 ? HDS_DS_JIT_CHAIN7 : HDS_DS_JIT_CHAIN9)) o |= HDS_JIT_OPT_CHAIN;
    if (m & HDS_DS_JIT_JUMPCACHE) o |= HDS_JIT_OPT_JUMPCACHE;
    if (m & HDS_DS_JIT_TRAMP2) o |= HDS_JIT_OPT_TRAMP2;
    if (m & HDS_DS_JIT_DIRECTCALL) o |= HDS_JIT_OPT_DIRECTCALL;
    if (m & HDS_DS_JIT_JUMPEARLY) o |= HDS_JIT_OPT_JUMPEARLY;
    if (m & HDS_DS_JIT_MFOCRF) o |= HDS_JIT_OPT_MFOCRF;
    if (m & HDS_DS_JIT_SHAREDJUMP) o |= HDS_JIT_OPT_SHAREDJUMP;
    if (m & HDS_DS_JIT_MEMTHUNK) o |= HDS_JIT_OPT_MEMTHUNK;
    if (m & HDS_DS_JIT_COSTOV) o |= HDS_JIT_OPT_COSTOV;
    if (m & HDS_DS_JIT_JMPHASH) o |= HDS_JIT_OPT_JMPHASH;
    if (m & HDS_DS_JIT_PROF) o |= HDS_JIT_OPT_PROF;
    if (m & HDS_DS_JIT_MSRC) o |= HDS_JIT_OPT_MSRC;
    if (m & HDS_DS_JIT_LITERAL) o |= HDS_JIT_OPT_LITERAL;
    if (m & HDS_DS_JIT_ISEL) o |= HDS_JIT_OPT_ISEL;
    if (m & HDS_DS_JIT_BLOCK) o |= HDS_JIT_OPT_BLOCK;
    if (m & HDS_DS_JIT_ALIGNED) o |= HDS_JIT_OPT_ALIGNED;
    if (m & HDS_DS_JIT_IRQREGS) o |= HDS_JIT_OPT_IRQREGS;
    if (m & HDS_DS_JIT_SENDLOOP) o |= HDS_JIT_OPT_SENDLOOP;
    if (m & HDS_DS_JIT_ENTRY) o |= HDS_JIT_OPT_ENTRY;
    if (m & HDS_DS_JIT_STUBS) o |= HDS_JIT_OPT_STUBS;
    if (m & HDS_DS_JIT_ARENA) o |= HDS_JIT_OPT_ARENA;
    if (m & HDS_DS_JIT_INPLACE) o |= HDS_JIT_OPT_INPLACE;
    if (m & HDS_DS_JIT_INPLACEGEN) o |= HDS_JIT_OPT_INPLACEGEN;
    if (m & HDS_DS_JIT_MATHREGS) o |= HDS_JIT_OPT_MATHREGS;
    if (m & HDS_DS_JIT_IODIRECT) o |= HDS_JIT_OPT_IODIRECT;
    if (m & HDS_DS_JIT_PSR) o |= HDS_JIT_OPT_PSR;
    return o;
}

u32 hds_ds_jit_cpu_options(u32 mask, int arm7) { return jit_cpu_opts(mask, arm7); }

void hds_ds_jit_set_options(HdsDs *ds, u32 mask)
{
    ds->jitOpts = mask;
    ds->jitChain7Gate = (mask & (HDS_DS_JIT_CHAIN7 | HDS_DS_JIT_CHAIN7HALT)) == (HDS_DS_JIT_CHAIN7 | HDS_DS_JIT_CHAIN7HALT);
    ds->jitChain7 = 1;
    hds_jit_set_options(&ds->arm9, jit_cpu_opts(mask, 0));   // no-ops without a recompiler
    hds_jit_set_options(&ds->arm7, jit_cpu_opts(mask, 1));
    hds_jit_set_chain(&ds->arm7, 1);
    hds_bus_jit_irq_regs(ds);
}

void hds_ds_jit_prof_report(HdsDs *ds, int top)
{
    hds_jit_prof_report(&ds->arm9, top, "arm9");
    hds_jit_prof_report(&ds->arm7, top, "arm7");
}

int hds_ds_jit_enable(HdsDs *ds, u32 codeBytes9, u32 codeBytes7)
{
    if (!hds_jit_available()) return -1;
    hds_ds_jit_disable(ds);
    ds->jitDomain = hds_jit_domain_create();
    if (!ds->jitDomain) return -1;
    hds_jit_domain_add_memory(ds->jitDomain, ds->mainRam, HDS_MAIN_RAM_SIZE);
    hds_jit_domain_add_memory(ds->jitDomain, ds->swram, HDS_SWRAM_SIZE);
    hds_jit_domain_add_memory(ds->jitDomain, ds->wram7, HDS_WRAM7_SIZE);
    hds_jit_domain_add_memory(ds->jitDomain, ds->itcm, HDS_ITCM_SIZE);
    hds_jit_domain_add_memory(ds->jitDomain, ds->vram + 0x40000, 0x40000);   // banks C and D (the ARM7's when mapped there)
    jit_map_key(ds, ds->jitMapKey);
    if ((codeBytes9 && jit_attach(ds, &ds->arm9, codeBytes9)) || (codeBytes7 && jit_attach(ds, &ds->arm7, codeBytes7)))
    {
        hds_ds_jit_disable(ds);
        return -1;
    }
    return 0;
}

void hds_ds_jit_disable(HdsDs *ds)
{
    // the ARM7 first: code memory goes back when the last attached CPU leaves
    hds_jit_detach(&ds->arm7);
    hds_jit_detach(&ds->arm9);
    hds_jit_domain_destroy(ds->jitDomain);
    ds->jitDomain = 0;
}

void hds_ds_jit_flush(HdsDs *ds)
{
    if (!ds->jitDomain) return;
    hds_jit_domain_flush(ds->jitDomain);
    jit_map_key(ds, ds->jitMapKey);
    hds_jit_remap(&ds->arm9);
    hds_jit_remap(&ds->arm7);
}
