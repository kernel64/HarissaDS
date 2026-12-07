// HarissaDS - inter-processor communication: IPCSYNC and the two 16-word
// FIFOs. GBATEK "DS Inter Process Communication (IPC)".
#include "hds_ds.h"

static HdsCpuIo *IO(HdsDs *ds, int cpu) { return cpu ? &ds->io7 : &ds->io9; }

u16 hds_ipc_sync_read(HdsDs *ds, int cpu)
{
    return (u16)((IO(ds, cpu)->ipcSync & 0x4F00) | ((IO(ds, !cpu)->ipcSync >> 8) & 0xF));
}

void hds_ipc_sync_write(HdsDs *ds, int cpu, u16 value)
{
    HdsCpuIo *io = IO(ds, cpu);
    io->ipcSync = value & 0x4F00;
    if ((value & 0x2000) && (IO(ds, !cpu)->ipcSync & 0x4000)) hds_irq_raise(ds, !cpu, HDS_IRQ_IPCSYNC);
}

u16 hds_ipc_fifocnt_read(HdsDs *ds, int cpu)
{
    HdsCpuIo *io = IO(ds, cpu);
    const HdsFifo *send = &io->sendFifo, *recv = &IO(ds, !cpu)->sendFifo;
    u16 v = (u16)(io->ipcFifoCnt & 0x8404);
    if (send->count == 0) v |= 0x0001;
    if (send->count == 16) v |= 0x0002;
    if (recv->count == 0) v |= 0x0100;
    if (recv->count == 16) v |= 0x0200;
    if (io->ipcFifoError) v |= 0x4000;
    return v;
}

void hds_ipc_fifocnt_write(HdsDs *ds, int cpu, u16 value)
{
    HdsCpuIo *io = IO(ds, cpu);
    u16 old = io->ipcFifoCnt;
    if (value & 0x0008) io->sendFifo.count = io->sendFifo.head = 0;   // clear the send FIFO
    if (value & 0x4000) io->ipcFifoError = 0;                         // acknowledge the error
    io->ipcFifoCnt = value & 0x8404;
    // enabling an IRQ whose condition already holds raises it
    if (!(old & 0x0004) && (value & 0x0004) && io->sendFifo.count == 0) hds_irq_raise(ds, cpu, HDS_IRQ_IPCSEND);
    if (!(old & 0x0400) && (value & 0x0400) && IO(ds, !cpu)->sendFifo.count != 0) hds_irq_raise(ds, cpu, HDS_IRQ_IPCRECV);
}

void hds_ipc_send(HdsDs *ds, int cpu, u32 value)
{
    HdsCpuIo *io = IO(ds, cpu), *other = IO(ds, !cpu);
    HdsFifo *f = &io->sendFifo;
    if (!(io->ipcFifoCnt & 0x8000)) return;
    if (f->count == 16) { io->ipcFifoError = 1; return; }
    f->data[(f->head + f->count) & 15] = value;
    f->count++;
    if (f->count == 1 && (other->ipcFifoCnt & 0x0400)) hds_irq_raise(ds, !cpu, HDS_IRQ_IPCRECV);
}

u32 hds_ipc_recv(HdsDs *ds, int cpu)
{
    HdsCpuIo *io = IO(ds, cpu), *other = IO(ds, !cpu);
    HdsFifo *f = &other->sendFifo;
    if (!(io->ipcFifoCnt & 0x8000)) return f->count ? f->data[f->head] : io->ipcLastRecv;
    if (f->count == 0)
    {
        io->ipcFifoError = 1;
        return io->ipcLastRecv;
    }
    io->ipcLastRecv = f->data[f->head];
    f->head = (f->head + 1) & 15;
    f->count--;
    if (f->count == 0 && (other->ipcFifoCnt & 0x0004)) hds_irq_raise(ds, !cpu, HDS_IRQ_IPCSEND);
    return io->ipcLastRecv;
}
