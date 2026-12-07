// HarissaDS - DMA, 4 channels per CPU. GBATEK "DS DMA Transfers".
// A transfer runs at once when triggered; its memory time is charged to the
// owning CPU (DMA stalls it).
#include "hds_ds.h"
#include "hds_gpu.h"
#include "../common/hds_prof.h"

u32 hds_dma_read(HdsDs *ds, int cpu, u32 addr, int size);
void hds_dma_write_mem(HdsDs *ds, int cpu, u32 addr, u32 v, int size);
u32 hds_dma_cost(HdsDs *ds, int cpu, u32 addr, int size, int seq);

static HdsDma *D(HdsDs *ds, int cpu, int n) { return cpu ? &ds->io7.dma[n] : &ds->io9.dma[n]; }

static u32 start_mode(int cpu, u32 cnt)
{
    return cpu ? (cnt >> 28) & 3 : (cnt >> 27) & 7;
}

static u32 count_of(int cpu, int n, u32 cnt)
{
    u32 c;
    if (cpu == 0)
    {
        c = cnt & 0x1FFFFF;
        return c ? c : 0x200000;
    }
    c = cnt & (n == 3 ? 0xFFFF : 0x3FFF);
    return c ? c : (n == 3 ? 0x10000 : 0x4000);
}

static void run_units(HdsDs *ds, int cpu, int n);

static void run(HdsDs *ds, int cpu, int n)
{
    HDS_PROF_BEGIN(prof, HDS_PROF_DMA);
    run_units(ds, cpu, n);
    HDS_PROF_END(prof);
}

static void run_units(HdsDs *ds, int cpu, int n)
{
    HdsDma *d = D(ds, cpu, n);
    HdsArm *arm = cpu ? &ds->arm7 : &ds->arm9;
    int size = (d->cnt & 0x04000000) ? 4 : 2;
    u32 dctl = (d->cnt >> 21) & 3, sctl = (d->cnt >> 23) & 3, i;
    s32 sstep = sctl == 0 ? size : sctl == 1 ? -size : 0;
    s32 dstep = (dctl == 0 || dctl == 3) ? size : dctl == 1 ? -size : 0;
    u32 src = d->curSrc & ~(u32)(size - 1), dst = d->curDst & ~(u32)(size - 1);
    s64 cost = 0;
    // Geometry FIFO mode: 112 words per trigger (GBATEK "GXFIFO Access via DMA"); with fast
    // timing (hds_ds_set_gx_instant: the FIFO only fills while a SWAP_BUFFERS waits) 1024, which
    // the queue still takes when a swap starts waiting in the middle of them
    u32 chunk = ds->gxInstant ? 1024 : 112;
    u32 units = (cpu == 0 && start_mode(cpu, d->cnt) == 7 && d->curCount > chunk) ? chunk : d->curCount;
    // ARM9 words from main RAM (ascending, no wrap) to GXFIFO: one burst into
    // the 3D unit, the same reads, writes and summed costs as the loop below
    if (cpu == 0 && size == 4 && units && sstep == 4 && (src >> 24) == 0x02 &&
        (src & (HDS_MAIN_RAM_SIZE - 1)) + units * 4 <= HDS_MAIN_RAM_SIZE &&
        (dst & 0xFFFFFFC0u) == 0x04000400u && (dstep == 0 || (dstep == 4 && (dst & 0x3F) + units * 4 <= 0x40)))
    {
        cost = (s64)hds_dma_cost(ds, cpu, src, 4, 0) + hds_dma_cost(ds, cpu, dst, 4, 0) +
               (s64)(units - 1) * (hds_dma_cost(ds, cpu, src, 4, 1) + hds_dma_cost(ds, cpu, dst, 4, 1));
        hds_gpu3d_fifo_burst(ds, ds->mainRam + (src & (HDS_MAIN_RAM_SIZE - 1)), units);
        src += units * 4;
        dst += (u32)dstep * units;
        i = units;
    }
    else
    for (i = 0; i < units; i++)
    {
        u32 v = hds_dma_read(ds, cpu, src, size);
        cost += hds_dma_cost(ds, cpu, src, size, i != 0);
        hds_dma_write_mem(ds, cpu, dst, v, size);
        cost += hds_dma_cost(ds, cpu, dst, size, i != 0);
        src += (u32)sstep;
        dst += (u32)dstep;
    }
    arm->cycles += cost;
    d->curSrc = src;
    d->curDst = dst;
    if (units < d->curCount)
    {
        d->curCount -= units;   // the rest at the next trigger
        return;
    }
    if (d->cnt & 0x40000000) hds_irq_raise(ds, cpu, HDS_IRQ_DMA0 << n);
    if ((d->cnt & 0x02000000) && start_mode(cpu, d->cnt) != 0)
    {
        d->curCount = count_of(cpu, n, d->cnt);
        if (dctl == 3) d->curDst = d->dad;
    }
    else
    {
        d->cnt &= ~0x80000000u;
        d->active = 0;
    }
}

void hds_dma_write(HdsDs *ds, int cpu, int n, u32 reg, u32 value)
{
    HdsDma *d = D(ds, cpu, n);
    u32 r = reg & 0xFFFF, mask = reg >> 16, sh = (r & 2) * 8, old = d->cnt;
    u32 *target = r < 4 ? &d->sad : r < 8 ? &d->dad : &d->cnt;
    *target = (*target & ~(mask << sh)) | ((value & mask) << sh);
    if (r >= 8 && cpu == 1)
        d->cnt &= 0xF7E00000u | (n == 3 ? 0xFFFFu : 0x3FFFu);   // ARM7: 14-bit counts on channels 0-2
    if (r < 8)
    {
        u32 m = cpu == 0 ? 0x0FFFFFFFu : (r < 4 ? (n == 0 ? 0x07FFFFFFu : 0x0FFFFFFFu) : (n == 3 ? 0x0FFFFFFFu : 0x07FFFFFFu));
        *target &= m;
        return;
    }
    if (!(old & 0x80000000u) && (d->cnt & 0x80000000u))
    {
        d->curSrc = d->sad;
        d->curDst = d->dad;
        d->curCount = count_of(cpu, n, d->cnt);
        d->active = 1;
        if (start_mode(cpu, d->cnt) == 0) run(ds, cpu, n);
        else if (cpu == 0 && start_mode(cpu, d->cnt) == 7 && hds_gpu3d_fifo_below_half(ds))
            hds_dma_trigger(ds, 0, 7);   // geometry FIFO already below half: starts at once
        else if (ds->cartInstant && start_mode(cpu, d->cnt) == (cpu ? 2u : 5u) && (ds->cart.romCtrl & 0x00800000u))
            hds_dma_trigger(ds, cpu, cpu ? 2 : 5);   // cartridge instant: a word that came before the channel was enabled
    }
    else if (!(d->cnt & 0x80000000u))
        d->active = 0;
}

int hds_dma_armed(HdsDs *ds, int cpu, int mode)
{
    int n;
    for (n = 0; n < 4; n++)
    {
        HdsDma *d = D(ds, cpu, n);
        if (d->active && (d->cnt & 0x80000000u) && (int)start_mode(cpu, d->cnt) == mode) return 1;
    }
    return 0;
}

void hds_dma_trigger(HdsDs *ds, int cpu, int mode)
{
    int n;
    for (n = 0; n < 4; n++)
    {
        HdsDma *d = D(ds, cpu, n);
        if (d->active && (d->cnt & 0x80000000u) && (int)start_mode(cpu, d->cnt) == mode) run(ds, cpu, n);
    }
}
