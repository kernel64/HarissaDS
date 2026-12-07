// HarissaDS - timers (4 per CPU), GBATEK "DS Timers" / "GBA Timers".
// Counters run at the bus clock (33.51 MHz) divided by 1, 64, 256 or 1024,
// or count overflows of the previous timer (count-up). A running timer's
// value is computed from the time elapsed since `base`; overflows are
// scheduler events.
#include "hds_ds.h"

static const u32 s_presc[4] = { 1, 64, 256, 1024 };

static HdsTimer *T(HdsDs *ds, int cpu, int n) { return cpu ? &ds->io7.timer[n] : &ds->io9.timer[n]; }
static int ev_of(int cpu, int n) { return (cpu ? HDS_EV_TIMER7_0 : HDS_EV_TIMER9_0) + n; }

static void schedule(HdsDs *ds, int cpu, int n)
{
    HdsTimer *t = T(ds, cpu, n);
    if (!t->running) { hds_sched_cancel(ds, ev_of(cpu, n)); return; }
    hds_sched_set(ds, ev_of(cpu, n), (t->base + (s64)(0x10000u - t->counter) * s_presc[t->control & 3]) * 2);
}

// The counter value at bus time `now`, handling overflows not yet processed.
static u16 value_at(HdsTimer *t, s64 now)
{
    u64 ticks, v, period;
    if (!t->running || now <= t->base) return t->counter;
    ticks = (u64)(now - t->base) / s_presc[t->control & 3];
    v = t->counter + ticks;
    if (v < 0x10000) return (u16)v;
    period = 0x10000u - t->reload;
    return (u16)(t->reload + (v - 0x10000) % period);
}

u16 hds_timer_read(HdsDs *ds, int cpu, int n)
{
    return value_at(T(ds, cpu, n), hds_bus_time(ds, cpu));
}

static void overflow(HdsDs *ds, int cpu, int n);

static void count_up(HdsDs *ds, int cpu, int n)
{
    HdsTimer *t = T(ds, cpu, n);
    if (!(t->control & 0x80) || !(t->control & 4) || n == 0) return;
    if (++t->counter == 0) overflow(ds, cpu, n);
}

static void overflow(HdsDs *ds, int cpu, int n)
{
    HdsTimer *t = T(ds, cpu, n);
    t->counter = t->reload;
    if (t->control & 0x40) hds_irq_raise(ds, cpu, HDS_IRQ_TIMER0 << n);
    if (n < 3) count_up(ds, cpu, n + 1);
}

void hds_timer_event(HdsDs *ds, int cpu, int n)
{
    HdsTimer *t = T(ds, cpu, n);
    s64 when = ds->evTime[ev_of(cpu, n)] / 2;
    t->base = when;
    overflow(ds, cpu, n);
    schedule(ds, cpu, n);
}

void hds_timer_write(HdsDs *ds, int cpu, int n, u32 value, int part)
{
    HdsTimer *t = T(ds, cpu, n);
    s64 now = hds_bus_time(ds, cpu);
    if (part == 0)
    {
        t->reload = (u16)value;
        return;
    }
    // bring the counter up to date before changing the mode
    if (t->running)
    {
        t->counter = value_at(t, now);
        t->base = now;
    }
    {
        u16 old = t->control;
        t->control = (u16)(value & (n ? 0xC7 : 0xC3));
        if (!(old & 0x80) && (t->control & 0x80))
        {
            t->counter = t->reload;   // started: the reload value is loaded
            t->base = now;
        }
        t->running = (t->control & 0x80) && !(n && (t->control & 4));
        if (t->running && (old & 3) != (t->control & 3) && (old & 0x80)) t->base = now;
    }
    schedule(ds, cpu, n);
}
