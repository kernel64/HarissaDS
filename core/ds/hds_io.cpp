// HarissaDS - I/O register dispatch for both CPUs, interrupts, keypad,
// display status, memory / power control. GBATEK: "ARM9 I/O Map",
// "ARM7 I/O Map", "DS Interrupts", "DS Keypad", "DS Power Control",
// "DS Memory Control".
#include "hds_ds.h"

#include <string.h>

#include "../common/hds_endian.h"
#include "hds_gpu.h"
#include "hds_spu.h"

static HDS_INLINE HdsCpuIo *IO(HdsDs *ds, int cpu) { return cpu ? &ds->io7 : &ds->io9; }

// ---------------------------------------------------------------------------
// Interrupts

void hds_irq_update(HdsDs *ds, int cpu)
{
    HdsCpuIo *io = IO(ds, cpu);
    HdsArm *arm = cpu ? &ds->arm7 : &ds->arm9;
    u32 pending = io->ie & io->iflags;
    arm->irqLine = (io->ime & 1) && pending;
    if (pending && arm->halted)
        arm->halted = 0;   // HALT ends on any enabled request, even with IME = 0
}

void hds_irq_raise(HdsDs *ds, int cpu, u32 bits)
{
    IO(ds, cpu)->iflags |= bits;
    hds_irq_update(ds, cpu);
    // fast timing with long slices (hds_ds_set_slice_cap): the ARM7 runs after the ARM9, from the
    // slice's start; an IRQ the running ARM9 raises on it ends the ARM9's slice here, so the ARM7
    // takes it about when it was raised, not up to a slice earlier in its own time
    if (cpu == 1 && ds->curCpu == 0 && ds->sliceCap > 128)
    {
        s64 t = hds_bus_time_now(ds, 0) * 2;
        if (t < ds->arm9.runTarget) ds->arm9.runTarget = t;
    }
}

// ---------------------------------------------------------------------------
// Display status

static u16 dispstat_read(HdsDs *ds, int cpu)
{
    HdsCpuIo *io = IO(ds, cpu);
    u16 v = (u16)(io->dispstat & 0xFFB8);
    u32 lyc = ((io->dispstat >> 8) & 0xFF) | ((io->dispstat & 0x80) << 1);
    if (ds->line >= 192 && ds->line < 262) v |= 1;
    if (cpu ? ds->inHblank7 : ds->inHblank9) v |= 2;
    if ((u32)ds->line == lyc) v |= 4;
    return v;
}

// ---------------------------------------------------------------------------
// Keypad

static u16 keyinput(HdsDs *ds) { return (u16)(0x3FF & ~ds->keys); }

static u16 extkeyin(HdsDs *ds)
{
    u16 v = 0x7F;
    if (ds->keys & HDS_KEY_X) v &= ~1;
    if (ds->keys & HDS_KEY_Y) v &= ~2;
    if (ds->touchDown) v &= ~0x40;
    if (ds->keys & HDS_KEY_LID) v |= 0x80;   // hinge: 1 = closed
    return v;
}

static void key_irq_check(HdsDs *ds, int cpu)
{
    HdsCpuIo *io = IO(ds, cpu);
    u16 mask = io->keycnt & 0x3FF, pressed = ds->keys & 0x3FF;
    int hit;
    if (!(io->keycnt & 0x4000)) return;
    if (io->keycnt & 0x8000) hit = mask && (pressed & mask) == mask;   // AND
    else hit = (pressed & mask) != 0;                                // OR
    if (hit) hds_irq_raise(ds, cpu, HDS_IRQ_KEYPAD);
}

void hds_ds_set_keys(HdsDs *ds, u16 keys)
{
    u16 old = ds->keys;
    ds->keys = keys;
    if ((old & HDS_KEY_LID) && !(keys & HDS_KEY_LID)) hds_irq_raise(ds, 1, HDS_IRQ_LID);   // screens unfolding
    if ((keys & HDS_KEY_MIC) && !(old & HDS_KEY_MIC)) ds->micStart = hds_bus_time_now(ds, 1);   // the mic clip from its start
    key_irq_check(ds, 0);
    key_irq_check(ds, 1);
}

void hds_ds_set_touch(HdsDs *ds, int down, int x, int y)
{
    ds->touchDown = down;
    ds->touchX = x < 0 ? 0 : x > 255 ? 255 : x;
    ds->touchY = y < 0 ? 0 : y > 191 ? 191 : y;
}

// ---------------------------------------------------------------------------
// Register access. The core works on aligned 16-bit units with a byte mask;
// 32-bit accesses are split except for the registers that need a 32-bit view.

static u16 io_read16(HdsDs *ds, int cpu, u32 addr)
{
    HdsCpuIo *io = IO(ds, cpu);
    u32 off = addr & 0x00FFFFFF;
    if (cpu == 0)
    {
        if (off < 0x70 && off != 4 && off != 6)
        {
            if (off == 0x60 && ds->gxGeomPending) hds_gpu3d_geom_sync(ds);   // DISP3DCNT bit 13: the queued commands' overflow
            return (u16)(ds->io2dA[off >> 2] >> ((off & 2) * 8));
        }
        if (off >= 0x1000 && off < 0x1070) return (u16)(ds->io2dB[(off - 0x1000) >> 2] >> ((off & 2) * 8));
    }
    switch (off)
    {
    case 0x004: return dispstat_read(ds, cpu);
    case 0x006: return (u16)ds->line;
    case 0x130: return keyinput(ds);
    case 0x132: return io->keycnt;
    case 0x180: return hds_ipc_sync_read(ds, cpu);
    case 0x184: return hds_ipc_fifocnt_read(ds, cpu);
    case 0x204: return cpu ? (u16)((ds->exmemcnt9 & 0xFF80) | (io->exmem & 0x7F)) : ds->exmemcnt9;
    case 0x208: return (u16)io->ime;
    case 0x20A: return 0;
    case 0x210: return (u16)io->ie;
    case 0x212: return (u16)(io->ie >> 16);
    case 0x214: return (u16)io->iflags;
    case 0x216: return (u16)(io->iflags >> 16);
    }
    if (off >= 0x0B0 && off < 0x0F0)
    {
        if (off < 0x0E0)
        {
            int n = (off - 0x0B0) / 12, r = (off - 0x0B0) % 12;
            HdsDma *d = &io->dma[n];
            // all DMA registers are R/W on the DS (GBATEK "DS DMA Transfers")
            if (r < 4) return (u16)(d->sad >> (r * 8));
            if (r < 8) return (u16)(d->dad >> ((r - 4) * 8));
            return (u16)(d->cnt >> ((r - 8) * 8));
        }
        if (cpu == 0)
        {
            int n = (off - 0x0E0) >> 2;
            return (u16)(io->dma[n].fill >> ((off & 2) * 8));
        }
        return 0;
    }
    if (off >= 0x100 && off < 0x110)
    {
        int n = (off - 0x100) >> 2;
        return (off & 2) ? io->timer[n].control : hds_timer_read(ds, cpu, n);
    }
    if (off >= 0x1A0 && off < 0x1BC) return (u16)hds_cart_read(ds, cpu, addr, 2);
    if (off >= 0x280 && off < 0x2C0 && cpu == 0) return (u16)hds_math_read(ds, addr, 2);
    if (cpu == 0)
    {
        switch (off)
        {
        case 0x240: return (u16)(ds->vramcnt[0] | (ds->vramcnt[1] << 8));
        case 0x242: return (u16)(ds->vramcnt[2] | (ds->vramcnt[3] << 8));
        case 0x244: return (u16)(ds->vramcnt[4] | (ds->vramcnt[5] << 8));
        case 0x246: return (u16)(ds->vramcnt[6] | (ds->wramcnt << 8));
        case 0x248: return (u16)(ds->vramcnt[7] | (ds->vramcnt[8] << 8));
        case 0x300: return io->postflg;
        case 0x304: return ds->powcnt1;
        }
        return 0;
    }
    switch (off)
    {
    case 0x134: return ds->rcnt;
    case 0x136: return extkeyin(ds);
    case 0x138: return hds_rtc_read(ds);
    case 0x1C0: return ds->spi.cnt;
    case 0x1C2: return ds->spi.data;
    case 0x240:
        {
            u16 v = 0;
            if ((ds->vramcnt[2] & 0x87) == 0x82) v |= 1;
            if ((ds->vramcnt[3] & 0x87) == 0x82) v |= 2;
            return (u16)(v | (ds->wramcnt << 8));
        }
    case 0x300: return (u16)(io->postflg | (ds->haltcnt << 8));
    case 0x304: return ds->powcnt2;
    case 0x308: return ds->biosprot;
    case 0x206: return (ds->powcnt2 & 2) ? ds->wifiwaitcnt : 0;   // WIFIWAITCNT: reads 0 with the Wi-Fi unit off
    }
    return 0;
}

static void vram_cnt_write(HdsDs *ds, int bank, u8 v)
{
    static const u8 mask[9] = { 0x9B, 0x9B, 0x9F, 0x9F, 0x87, 0x9F, 0x9F, 0x83, 0x83 };
    v &= mask[bank];
    if (ds->vramcnt[bank] == v) return;
    hds_gpu2d_vramcnt(ds, bank, v);   // the 2D engines' queued or deferred lines read the mapping
    hds_gpu3d_vramcnt(ds, bank, v);   // texture VRAM: the 3D worker's render ends first
    ds->vramcnt[bank] = v;
    hds_vram_remap(ds);
}

static void io_write8_sys(HdsDs *ds, int cpu, u32 off, u8 v)
{
    HdsCpuIo *io = IO(ds, cpu);
    if (cpu == 0)
    {
        if (off >= 0x240 && off <= 0x249 && off != 0x247)
        {
            vram_cnt_write(ds, off < 0x247 ? (int)(off - 0x240) : (int)(off - 0x241), v);
            return;
        }
        if (off == 0x247) { ds->wramcnt = v & 3; hds_fetch_invalidate(ds); return; }
        if (off == 0x300) { io->postflg = (u8)((io->postflg & 1) | (v & 3)); return; }
        return;
    }
    if (off == 0x300) { if (!(io->postflg & 1)) io->postflg = v & 1; return; }
    if (off == 0x301)
    {
        ds->haltcnt = v;
        if ((v & 0xC0) == 0x80)
        {
            ds->arm7.halted = 1;
            hds_irq_update(ds, 1);   // an already pending request ends it at once
        }
        // 0xC0 = sleep: halted and the whole system stopped (hds_ds_sleeping), 0x40 = GBA mode (not supported)
        if ((v & 0xC0) == 0xC0) ds->arm7.halted = 1;
        return;
    }
    if (off == 0x138) { hds_rtc_write(ds, v); return; }
}

static void io_write16(HdsDs *ds, int cpu, u32 addr, u16 v, u16 mask)
{
    HdsCpuIo *io = IO(ds, cpu);
    u32 off = addr & 0x00FFFFFE;
    u16 old;
    if (cpu == 0)
    {
        if (off < 0x70 && off != 4 && off != 6)
        {
            u32 *w = &ds->io2dA[off >> 2], sh = (off & 2) * 8, was = *w;
            if (off == 0x60 && ds->gxGeomPending) hds_gpu3d_geom_sync(ds);   // the queued commands' overflow bit first
            *w = (*w & ~((u32)mask << sh)) | ((u32)(v & mask) << sh);
            hds_gpu2d_reg_written(ds, 0, off);
            if (off == 0x66 && (*w & ~was & 0x80000000u)) hds_gpu3d_capture_set(ds);   // early render (hds_ds_set_gx_spec)
            return;
        }
        if (off >= 0x1000 && off < 0x1070)
        {
            u32 *w = &ds->io2dB[(off - 0x1000) >> 2], sh = (off & 2) * 8;
            *w = (*w & ~((u32)mask << sh)) | ((u32)(v & mask) << sh);
            hds_gpu2d_reg_written(ds, 1, off - 0x1000);
            return;
        }
    }
    if (off >= 0x0B0 && off < 0x0F0)
    {
        if (off < 0x0E0)
        {
            int n = (off - 0x0B0) / 12, r = (off - 0x0B0) % 12;
            hds_dma_write(ds, cpu, n, (u32)r | ((u32)mask << 16), v);
        }
        else if (cpu == 0)
        {
            int n = (off - 0x0E0) >> 2;
            u32 sh = (off & 2) * 8;
            io->dma[n].fill = (io->dma[n].fill & ~((u32)mask << sh)) | ((u32)(v & mask) << sh);
        }
        return;
    }
    if (off >= 0x100 && off < 0x110)
    {
        int n = (off - 0x100) >> 2;
        if (off & 2)
            hds_timer_write(ds, cpu, n, (io->timer[n].control & ~mask) | (v & mask), 1);
        else
            hds_timer_write(ds, cpu, n, (io->timer[n].reload & ~mask) | (v & mask), 0);
        return;
    }
    if (off >= 0x1A0 && off < 0x1BC)
    {
        if (mask == 0xFFFF) hds_cart_write(ds, cpu, off | 0x04000000, v, 2);
        else if (mask == 0x00FF) hds_cart_write(ds, cpu, off | 0x04000000, v & 0xFF, 1);
        else hds_cart_write(ds, cpu, (off + 1) | 0x04000000, v >> 8, 1);
        return;
    }
    if (cpu == 0 && off >= 0x280 && off < 0x2C0)
    {
        if (mask == 0xFFFF) hds_math_write(ds, addr, v, 2);
        else
        {
            u16 cur = (u16)hds_math_read(ds, addr, 2);
            hds_math_write(ds, addr, (cur & ~mask) | (v & mask), 2);
        }
        return;
    }
    switch (off)
    {
    case 0x004:
        old = io->dispstat;
        io->dispstat = (u16)((old & ~(mask & 0xFFB8)) | (v & mask & 0xFFB8));
        return;
    case 0x006:
        // VCOUNT: the value of the next line (SDK GX_SetVCount: "takes effect when the V-Counter is updated", lines 202-211,
        // never ahead; the wireless library uses it to keep linked consoles in step, NSMB writes its current line = one more line)
        v = (u16)((ds->line & ~mask) | (v & mask)) & 0x1FF;
        if (v < HDS_LINES) ds->vcount = (u16)(v + 1);
        return;
    case 0x132: io->keycnt = (u16)((io->keycnt & ~mask) | (v & mask & 0xC3FF)); key_irq_check(ds, cpu); return;
    case 0x180: hds_ipc_sync_write(ds, cpu, (u16)((hds_ipc_sync_read(ds, cpu) & ~mask) | (v & mask))); return;
    case 0x184: hds_ipc_fifocnt_write(ds, cpu, (u16)((io->ipcFifoCnt & ~mask) | (v & mask))); return;
    case 0x204:
        if (cpu == 0) ds->exmemcnt9 = (u16)((ds->exmemcnt9 & ~(mask & 0xE8FF)) | (v & mask & 0xE8FF));
        else io->exmem = (u16)((io->exmem & ~(mask & 0x7F)) | (v & mask & 0x7F));
        return;
    case 0x208: io->ime = (io->ime & ~mask) | (v & mask & 1); hds_irq_update(ds, cpu); return;
    case 0x210: io->ie = (io->ie & ~(u32)mask) | (v & mask); hds_irq_update(ds, cpu); return;
    case 0x212: io->ie = (io->ie & ~((u32)mask << 16)) | ((u32)(v & mask) << 16); hds_irq_update(ds, cpu); return;
    case 0x214: io->iflags &= ~(u32)(v & mask); hds_irq_update(ds, cpu); return;
    case 0x216:
        io->iflags &= ~((u32)(v & mask) << 16);
        if (cpu == 0) hds_gpu3d_irq_check(ds);   // GXFIFO IRQ is level-triggered: acknowledging has no effect
        hds_irq_update(ds, cpu);
        return;
    }
    if (cpu == 0)
    {
        if (off == 0x304)
        {
            ds->powcnt1 = (u16)((ds->powcnt1 & ~(mask & 0x820F)) | (v & mask & 0x820F));
            return;
        }
    }
    else
    {
        switch (off)
        {
        case 0x1C0: if (mask == 0xFFFF || mask == 0xFF00) hds_spi_write_cnt(ds, (u16)((ds->spi.cnt & ~mask) | (v & mask))); else hds_spi_write_cnt(ds, (u16)((ds->spi.cnt & 0xFF00) | (v & 0xFF))); return;
        case 0x1C2: if (mask & 0x00FF) hds_spi_write_data(ds, (u8)v); return;
        case 0x304: ds->powcnt2 = (u16)((ds->powcnt2 & ~(mask & 3)) | (v & mask & 3)); hds_wifi_powcnt(ds); return;
        case 0x308: if (!ds->biosprot) ds->biosprot = (u16)(v & 0xFFFE); return;
        case 0x206: if (ds->powcnt2 & 2) ds->wifiwaitcnt = (u16)((ds->wifiwaitcnt & ~mask) | (v & mask)); return;   // WIFIWAITCNT (ignored with the unit off)
        case 0x134: ds->rcnt = (u16)((ds->rcnt & ~mask) | (v & mask)); return;
        }
    }
    // byte-granular registers
    if (mask & 0x00FF) io_write8_sys(ds, cpu, off, (u8)v);
    if (mask & 0xFF00) io_write8_sys(ds, cpu, off + 1, (u8)(v >> 8));
}

// Diagnostic (hdstest --io-stats): accesses per register, [cpu][write][offset / 4] for offsets below 1000h
u32 *hds_io_stats;

u32 hds_io_read(HdsDs *ds, int cpu, u32 addr, int size)
{
    if (hds_io_stats && (addr & 0x00FFF000) == 0) hds_io_stats[(cpu ? 0x800 : 0) + ((addr & 0xFFC) >> 2)]++;
    u32 off = addr & 0x00FFFFFF;
    if (off == 0x100000 || off == 0x100010)
    {
        u32 w = off == 0x100000 ? hds_ipc_recv(ds, cpu) : hds_cart_read_data(ds, cpu);
        return size == 4 ? w : size == 2 ? (w >> ((addr & 2) * 8)) & 0xFFFF : (w >> ((addr & 3) * 8)) & 0xFF;
    }
    if (off >= 0x100000) return 0;
    // IPCFIFOCNT as a halfword (the ARM7 polls it): what io_read16 gives
    if (off == 0x184 && size == 2) return hds_ipc_fifocnt_read(ds, cpu);
    // ROMCTRL as a word (cartridge read loops poll it): what the two halves give
    if (off == 0x1A4 && size == 4) return hds_cart_read(ds, cpu, addr, 4);
    // other hot word reads, as their two 16-bit halves give them (io_read16)
    if (size == 4)
    {
        HdsCpuIo *io = IO(ds, cpu);
        switch (off)
        {
        case 0x208: return (u16)io->ime;   // IME (20Ah reads 0)
        case 0x210: return io->ie;
        case 0x214: return io->iflags;
        }
        if (off >= 0x0B0 && off < 0x0E0 && !((off - 0x0B0) & 3))
        {
            u32 r = (off - 0x0B0) % 12;
            const HdsDma *d = &io->dma[(off - 0x0B0) / 12];
            return r == 0 ? d->sad : r == 4 ? d->dad : d->cnt;
        }
        if (off >= 0x0E0 && off < 0x0F0 && !(off & 3)) return cpu == 0 ? io->dma[(off - 0x0E0) >> 2].fill : 0;
    }
    if (cpu == 0 && off >= 0x280 && off < 0x2C0) return hds_math_read(ds, addr, size);
    if (cpu == 0 && off >= 0x320 && off < 0x6A4) return hds_gpu3d_io_read(ds, addr, size);
    if (cpu == 1 && off >= 0x400 && off < 0x520) return hds_spu_io_read(ds, addr, size);
    if (size == 4) return io_read16(ds, cpu, addr) | ((u32)io_read16(ds, cpu, addr + 2) << 16);
    {
        u16 v = io_read16(ds, cpu, addr & ~1u);
        return size == 2 ? v : (u32)((v >> ((addr & 1) * 8)) & 0xFF);
    }
}

void hds_io_write(HdsDs *ds, int cpu, u32 addr, u32 value, int size)
{
    u32 off = addr & 0x00FFFFFF;
    if (hds_io_stats && off < 0x1000) hds_io_stats[(cpu ? 0x800 : 0) + 0x400 + (off >> 2)]++;
    if (off == 0x188)
    {
        if (size == 4) hds_ipc_send(ds, cpu, value);
        return;   // 8/16-bit writes to IPCFIFOSEND: not supported by the hardware either
    }
    if (off >= 0x100000)
    {
        if (off == 0x100010) hds_cart_write(ds, cpu, addr, value, size);
        return;
    }
    if (cpu == 0 && off >= 0x280 && off < 0x2C0 && size == 4) { hds_math_write(ds, addr, value, 4); return; }
    if (cpu == 0 && off >= 0x320 && off < 0x6A4) { hds_gpu3d_io_write(ds, addr, value, size); return; }
    if (cpu == 1 && off >= 0x400 && off < 0x520) { hds_spu_io_write(ds, addr, value, size); return; }
    if (off >= 0x100 && off < 0x110 && size == 4)
    {
        // timer reload and control written together: the reload takes effect at the start
        int n = (off - 0x100) >> 2;
        hds_timer_write(ds, cpu, n, value & 0xFFFF, 0);
        hds_timer_write(ds, cpu, n, value >> 16, 1);
        return;
    }
    if (size == 4)
    {
        io_write16(ds, cpu, addr, (u16)value, 0xFFFF);
        io_write16(ds, cpu, addr + 2, (u16)(value >> 16), 0xFFFF);
    }
    else if (size == 2) io_write16(ds, cpu, addr & ~1u, (u16)value, 0xFFFF);
    else io_write16(ds, cpu, addr & ~1u, (u16)((value & 0xFF) << ((addr & 1) * 8)), (u16)(0xFF << ((addr & 1) * 8)));
}
