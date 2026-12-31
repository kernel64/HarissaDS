// HarissaDS - system creation, reset, the scheduler and the frame loop.
// The two CPUs run in short slices (at most HDS_SLICE master cycles), the
// ARM9 first, then the ARM7 up to the same time; events (scanlines, timers,
// transfers) are processed between slices in time order. The whole machine
// is deterministic.
#include "hds_ds.h"
#include "../jit/hds_jit.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../common/hds_endian.h"
#include "../common/hds_hash.h"
#include "../common/hds_mem.h"
#include "../common/hds_prof.h"
#include "hds_gpu.h"
#include "hds_spu.h"

// The interleaving of the two CPUs, as the reference runs it (melonDS 1.1
// NDS.cpp RunFrame / NextTarget / Reschedule; studied, not copied): the ARM9
// runs to the next event, at most HDS_SLICE master cycles ahead (64 bus
// cycles), or to the event when it falls within HDS_SLICE_MARGIN beyond;
// an event scheduled while it runs stops it there; then the ARM7 runs to
// that same target, and the events due by then run. (The reference's ARM7
// catches up to where the ARM9 actually stopped, its last instruction's
// overshoot included; measured, that brought the BIOS boot trace one frame
// further from it, so the ARM7 stops at the target as before.)
#define HDS_SLICE 128       // master cycles
#define HDS_SLICE_MARGIN 16
#define HDS_NEVER 0x7FFFFFFFFFFFFFFFll

// prof=3, the scheduler line (hds_ds_prof_sched_line): slices, slices with a CPU halted, events
static u64 s_slices, s_slices9Halted, s_slices7Halted, s_events[HDS_EV_COUNT];

s64 hds_bus_time(HdsDs *ds, int cpu) { return hds_bus_time_now(ds, cpu); }

// The earliest event (evNext, evNextIdx) is kept up to date here when it can
// be without a scan: an unchanged time changes nothing; an earlier one (or an
// equal one with a lower index) becomes the earliest; only moving the
// earliest event later needs the scan of next_event (evDirty).
void hds_sched_set(HdsDs *ds, int ev, s64 masterTime)
{
    hds_sched_set_now(ds, ev, masterTime);
}

void hds_sched_cancel(HdsDs *ds, int ev)
{
    if (ds->evTime[ev] == HDS_NEVER) return;
    ds->evTime[ev] = HDS_NEVER;
    if (ev == ds->evNextIdx) ds->evDirty = 1;
}

static HDS_INLINE s64 next_event(HdsDs *ds)
{
    if (ds->evDirty)
    {
        s64 next = HDS_NEVER;
        int ev, idx = -1;
        for (ev = 0; ev < HDS_EV_COUNT; ev++)
            if (ds->evTime[ev] < next)
            {
                next = ds->evTime[ev];
                idx = ev;
            }
        ds->evNext = next;
        ds->evNextIdx = idx;
        ds->evDirty = 0;
    }
    return ds->evNext;
}

// ---------------------------------------------------------------------------
// Display timing

static void line_event(HdsDs *ds)
{
    s64 t = ds->evTime[HDS_EV_LINE];
    int cpu;
    ds->line = (ds->line + 1) % HDS_LINES;
    if (ds->vcount)
    {
        // a written VCOUNT counts from the line after the write (GBATEK: linked consoles align their frames by it in
        // V-Blank, lines 202-212)
        if (ds->line) ds->line = ds->vcount - 1;
        ds->vcount = 0;
    }
    ds->lineStart = t / 2;
    ds->inHblank9 = ds->inHblank7 = 0;
    for (cpu = 0; cpu < 2; cpu++)
    {
        HdsCpuIo *io = cpu ? &ds->io7 : &ds->io9;
        u32 lyc = ((io->dispstat >> 8) & 0xFF) | ((io->dispstat & 0x80) << 1);
        if ((u32)ds->line == lyc && (io->dispstat & 0x20)) hds_irq_raise(ds, cpu, HDS_IRQ_VCOUNT);
        if (ds->line == 192)
        {
            if (io->dispstat & 0x08) hds_irq_raise(ds, cpu, HDS_IRQ_VBLANK);
            hds_dma_trigger(ds, cpu, 1);
        }
    }
    // ARM9 DMA start mode 3, "synchronize to start of display": once per
    // visible line, at its start (like the GBA's video capture DMA)
    if (ds->line < 192) hds_dma_trigger(ds, 0, 3);
    if (ds->line == 192)
    {
        hds_gpu2d_vblank(ds);
        hds_gpu3d_vblank(ds);
    }
    ds->evTime[HDS_EV_LINE] = t + 2 * HDS_LINE_CYCLES;
    ds->evTime[HDS_EV_HBLANK9] = t + 2 * HDS_HBLANK9_CYCLE;
    ds->evTime[HDS_EV_HBLANK7] = t + 2 * HDS_HBLANK7_CYCLE;
}

static void hblank_event(HdsDs *ds, int cpu)
{
    HdsCpuIo *io = cpu ? &ds->io7 : &ds->io9;
    if (cpu) ds->inHblank7 = 1;
    else ds->inHblank9 = 1;
    hds_sched_cancel(ds, cpu ? HDS_EV_HBLANK7 : HDS_EV_HBLANK9);
    if (io->dispstat & 0x10) hds_irq_raise(ds, cpu, HDS_IRQ_HBLANK);
    if (cpu == 0 && ds->line < 192)
    {
        hds_gpu2d_line(ds, ds->line);   // the line's picture, before its H-Blank DMA
        hds_dma_trigger(ds, 0, 2);
    }
}

static void run_event_in(HdsDs *ds, int ev);

static void run_event(HdsDs *ds, int ev)
{
    if (hds_prof_active > 2) s_events[ev]++;
    if (hds_prof_active > 2 && ev != HDS_EV_GX && ev != HDS_EV_SPU)
    {
        // (the 3D and sound events have their own sections)
        int prof = hds_prof_switch(ev <= HDS_EV_HBLANK7 ? HDS_PROF_EV_LINE
                                   : ev <= HDS_EV_TIMER7_3 ? HDS_PROF_EV_TIMER : HDS_PROF_EV_OTHER);
        run_event_in(ds, ev);
        HDS_PROF_END(prof);
    }
    else
        run_event_in(ds, ev);
}

static void run_event_in(HdsDs *ds, int ev)
{
    switch (ev)
    {
    case HDS_EV_LINE: line_event(ds); return;
    case HDS_EV_HBLANK9: hblank_event(ds, 0); return;
    case HDS_EV_HBLANK7: hblank_event(ds, 1); return;
    case HDS_EV_CART: hds_sched_cancel(ds, ev); hds_cart_event(ds, ev); return;
    case HDS_EV_SPI: hds_sched_cancel(ds, ev); hds_spi_event(ds); return;
    case HDS_EV_DIV: case HDS_EV_SQRT: hds_sched_cancel(ds, ev); hds_math_event(ds, ev); return;
    case HDS_EV_AUXSPI: hds_sched_cancel(ds, ev); return;
    case HDS_EV_GX: hds_gpu3d_event(ds); return;
    case HDS_EV_SPU: hds_spu_event(ds); return;
    case HDS_EV_WIFI: hds_sched_cancel(ds, ev); hds_wifi_event(ds); return;
    default:
        if (ev >= HDS_EV_TIMER9_0 && ev <= HDS_EV_TIMER9_3) hds_timer_event(ds, 0, ev - HDS_EV_TIMER9_0);
        else if (ev >= HDS_EV_TIMER7_0 && ev <= HDS_EV_TIMER7_3) hds_timer_event(ds, 1, ev - HDS_EV_TIMER7_0);
        return;
    }
}

static void process_events_run(HdsDs *ds);

// (inline: most calls find nothing due, and the loop below saves many
// registers, whose reloads right after are load-hit-stores on Xenon)
static HDS_INLINE void process_events(HdsDs *ds)
{
    if (!ds->evDirty && ds->evNext > ds->now) return;
    process_events_run(ds);
}

static void process_events_run(HdsDs *ds)
{
    for (;;)
    {
        // the earliest event due (the lowest index among equal times): the
        // one next_event found
        int best;
        s64 bt = next_event(ds);
        if (bt > ds->now) return;
        best = ds->evNextIdx;
        if (best < 0) return;
        // A frame ends at the end of the last line (262), before the next
        // line 0 starts: where the reference ends its frames (its frame end
        // event, then line 0 at the start of the next frame), so frame N's
        // outputs and the input of frame N + 1 line up. The line event stays
        // due; hds_ds_run_frame / _run_slice run it first (frameDone set).
        if (best == HDS_EV_LINE && ds->line == HDS_LINES - 1 && !ds->frameDone)
        {
            ds->frames++;
            ds->frameDone = 1;
            return;
        }
        ds->evRunTime = bt;
        run_event(ds, best);
        ds->evRunTime = -1;
        if (best == HDS_EV_LINE) ds->evDirty = 1;   // the line events write evTime directly
    }
}

// A slice: the ARM9 to its target (lowered by events it schedules
// meanwhile), then the ARM7 to the same point, then the events due.
static HDS_INLINE s64 slice_head(HdsDs *ds)
{
    s64 next = next_event(ds), target;
    if (hds_prof_active > 2)
    {
        s_slices++;
        s_slices9Halted += ds->arm9.halted != 0;
        s_slices7Halted += ds->arm7.halted != 0;
    }
    target = ds->now + ds->sliceCap;
    if (next < target + HDS_SLICE_MARGIN) target = next;
    // both CPUs halted (HDS_DS_LONG_IDLE): nothing runs until an event (only
    // events can raise their IRQs then), so the slices up to it would only
    // move the halted clocks to their ends: one slice to the event leaves the
    // same state. Not for hds_ds_run_slice (its callers look at every slice).
    if (ds->longIdle && ds->inFrame && ds->arm9.halted && ds->arm7.halted && !ds->refTiming) target = next;
    if (target <= ds->now) target = ds->now + 1;
    ds->arm9.runTarget = target;
    return target;
}

static HDS_INLINE void slice_tail(HdsDs *ds)
{
    s64 end = ds->arm9.runTarget, t7 = (end + 1) / 2, refEnd = 0;
    if (ds->arm9.halted && ds->arm9.cycles < end) ds->arm9.cycles = end;
    if (ds->refTiming && ds->arm9.cycles > end)
    {
        // reference timing: the ARM7 and the events catch up with where the
        // ARM9 actually stopped (its last instruction's overshoot included,
        // in whole bus cycles), as the reference's frame loop does
        t7 = ds->arm9.cycles / 2;
        end = refEnd = 2 * t7;
    }
    if (ds->arm7.cycles < t7)
    {
        if (ds->jitChain7Gate && ds->jitChain7 != (ds->arm9.halted != 0))
        {
            // HDS_DS_JIT_CHAIN7HALT: the ARM7's hook only chains while the
            // ARM9 does not run next, which (overshoots aside) needs it
            // halted; else the hook's call costs more than it saves
            ds->jitChain7 = ds->arm9.halted != 0;
            hds_jit_set_chain(&ds->arm7, ds->jitChain7);
        }
        ds->curCpu = 1;
        if (!ds->arm7.halted)
        {
            HDS_PROF_BEGIN(prof, HDS_PROF_ARM7);
            hds_arm_run(&ds->arm7, t7);
            HDS_PROF_END(prof);
        }
        ds->curCpu = -1;
        if (ds->tailDone7)
        {
            ds->tailDone7 = 0;
            return;
        }
        // (the ARM7's hook may have gone on into later slices, the ARM9 not
        // running in them: the current one ends at the ARM9's target)
        end = refEnd ? refEnd : ds->arm9.runTarget;
        t7 = refEnd ? refEnd / 2 : (end + 1) / 2;
        if (ds->arm7.halted && ds->arm7.cycles < t7) ds->arm7.cycles = t7;
    }
    ds->now = end;
    process_events(ds);
}

static HDS_INLINE void run_slice(HdsDs *ds)
{
    s64 target = slice_head(ds);
    if (ds->arm9.cycles < target)
    {
        ds->curCpu = 0;
        if (!ds->arm9.halted)
        {
            HDS_PROF_BEGIN(prof, HDS_PROF_ARM9);
            hds_arm_run(&ds->arm9, target);
            HDS_PROF_END(prof);
        }
        ds->curCpu = -1;
        if (ds->tailDone)
        {
            ds->tailDone = 0;
            return;
        }
    }
    slice_tail(ds);
}

// Called by the ARM9's recompiler when the ARM9 reaches its target with
// nothing else pending (its state in memory, as when hds_arm_run returns):
// runs what run_slice would run next, without leaving generated code, up to
// the next slice the ARM9 runs in. Returns its target (the ARM9 continues
// there), 0 (nothing done: not within hds_ds_run_frame), or -1 (the frame
// ended: hds_arm_run returns, and run_slice skips the tail it ran here).
// prof=3: the ARM9 / ARM7 slice-end hooks' calls and wall time (their
// ARM7 runs and events included), for hds_ds_prof_jit_line
static u64 s_hookCalls[2], s_hookTicks[2];
static u64 s_hookFast;   // slice ends taken by arm9_slice_end_fast (its time counts as ARM9)
static u64 s_hookFastTicks, s_hookFastTimed;   // prof=3: its time (two clock reads included)

static s64 arm9_slice_end_run(HdsDs *ds);

// The common slice end, without a call: the ARM7 has nothing to run (halted,
// or already at the slice end), no event is due at the slice end, and the
// ARM9 runs in the next slice. Then this is exactly what slice_tail and
// slice_head do in arm9_slice_end_run's first turn, decided before anything
// changes (only next_event's cache may be refreshed, as both would do).
// Returns the ARM9's next target, or 0: not this case, nothing changed. (A
// leaf function: the general hook below saves many registers, whose reloads
// right after are load-hit-stores on Xenon; most slice ends come here.)
// Sleep mode (hds_ds_sleeping, below): slice ends in place stop at it like at a frame end
static HDS_INLINE int sleeping(const HdsDs *ds) { return (ds->haltcnt & 0xC0) == 0xC0 && ds->arm7.halted; }

static HDS_INLINE s64 arm9_slice_end_fast(HdsDs *ds)
{
    s64 end = ds->arm9.runTarget, t7 = (end + 1) / 2, next, target;
    int arm7Catch = 0;
    if (ds->refTiming || ds->arm9.halted || ds->tailDone7 || sleeping(ds)) return 0;
    if (ds->arm7.cycles < t7)
    {
        if (!ds->arm7.halted) return 0;   // the ARM7 runs
        if (ds->jitChain7Gate && ds->jitChain7 != 0) return 0;   // its chaining changes
        arm7Catch = 1;
    }
    next = next_event(ds);
    if (next <= end) return 0;   // events due
    target = end + ds->sliceCap;
    if (next < target + HDS_SLICE_MARGIN) target = next;
    if (target <= end) target = end + 1;
    if (ds->arm9.cycles >= target) return 0;   // the ARM9 does not run in the next slice
    if (arm7Catch) ds->arm7.cycles = t7;       // halted: its clock to the slice end
    if (hds_prof_active > 2)
    {
        s_slices++;
        s_slices7Halted += ds->arm7.halted != 0;
    }
    ds->now = end;
    ds->arm9.runTarget = target;
    ds->curCpu = 0;
    s_hookFast++;
    return target;
}

// The profiled fast try, then the general path (out of line: the hook
// below stays a function without a frame on its fast path).
static s64 arm9_slice_end_slow(HdsDs *ds)
{
    if (hds_prof_active > 2 && ds->fastSlice)
    {
        // timed (prof=3): the fast slice end's own cost
        u64 t0 = hds_prof_clock();
        s64 r = arm9_slice_end_fast(ds);
        if (r)
        {
            s_hookFastTicks += hds_prof_clock() - t0;
            s_hookFastTimed++;
            return r;
        }
    }
    return arm9_slice_end_run(ds);
}

s64 hds_ds_arm9_slice_end(void *user, HdsArm *cpu)
{
    HdsDs *ds = (HdsDs *)user;
    (void)cpu;
    if (!ds->inFrame) return 0;
    if (!hds_prof_active && ds->fastSlice)
    {
        s64 r = arm9_slice_end_fast(ds);
        if (r) return r;
    }
    return arm9_slice_end_slow(ds);   // (a tail call)
}

// The ARM9's recompiler calls this one from generated code in place
// (HDS_JIT_OPT_INPLACEGEN) right after hds_ds_arm9_slice_end_fast declined
// with the same state (that decline changes nothing: no second try). The
// hook contract (hds_jit_int.h): while it runs, the ARM9's registers, flags,
// r15, instruction count, lastFetchAddr, branched and interlock state are
// stale in memory; only cycles are current. What this path runs and what it
// touches of the ARM9 (checked 2026-11-28; keep this list current):
//   - slice_tail / slice_head / process_events, the ARM7's run
//     (hds_arm_run, its recompiler and hds_ds_arm7_slice_end): ARM9 cycles,
//     halted (read), runTarget (written), curCpu; nothing else of the ARM9.
//   - events: line / H-Blank (IRQs: hds_irq_raise -> irqLine, halted; 2D
//     lines, DMA triggers), timers, cartridge, SPI, divider / square root,
//     3D (hds_gpu3d_event; write_stall moves ARM9 cycles only outside
//     events), sound; the 3D sink at V-Blank (renderer data only).
//   - ARM9 DMA (hds_dma.cpp run_units): arm9.cycles += its time; memory
//     through read9 / write9 with ARM9 CP15 (TCMs masked); main RAM writes
//     report code (hds_jit_wrote -> the ARM9's blocks invalidated: counted,
//     the run then leaves through the dispatcher); VRAMCNT / WRAMCNT writes
//     by a DMA remap (hds_jit_remap: counted the same way).
//   - the ARM7's writes to shared memory: the same code reports.
//   - IRQ registers, IPC, timers of both CPUs: ds state, not the CPU's.
//   Not reached from here: save states, cheats, the input script, the
//   lockstep checker (chaining off while tracing), hds_ds_reset; host
//   diagnostics that read the other CPU's registers (hdstest --watch:
//   interpreter only) are outside the contract.
s64 hds_ds_arm9_slice_end_slow(void *user, HdsArm *cpu)
{
    HdsDs *ds = (HdsDs *)user;
    (void)cpu;
    if (!ds->inFrame) return 0;
    if (!hds_prof_active && ds->fastSlice) return arm9_slice_end_run(ds);   // (the fast case was just tried)
    return arm9_slice_end_slow(ds);
}

s64 hds_ds_arm9_slice_end_fast(void *user)
{
    HdsDs *ds = (HdsDs *)user;
    // (the profiler's timed form goes through hds_ds_arm9_slice_end)
    if (!ds->inFrame || hds_prof_active || !ds->fastSlice) return 0;
    return arm9_slice_end_fast(ds);
}

static s64 arm9_slice_end_run(HdsDs *ds)
{
    u64 t0;
    ds->curCpu = -1;
    t0 = hds_prof_active > 2 ? hds_prof_clock() : 0;
    {
        HDS_PROF_BEGIN(prof, HDS_PROF_SCHED);   // back to ARM9 on return
        for (;;)
        {
            s64 target;
            slice_tail(ds);
            if (ds->frameDone || sleeping(ds))
            {
                ds->tailDone = 1;
                HDS_PROF_END(prof);
                if (t0) { s_hookCalls[0]++; s_hookTicks[0] += hds_prof_clock() - t0; }
                return -1;
            }
            target = slice_head(ds);
            if (ds->arm9.cycles < target && !ds->arm9.halted)
            {
                ds->curCpu = 0;
                HDS_PROF_END(prof);
                if (t0) { s_hookCalls[0]++; s_hookTicks[0] += hds_prof_clock() - t0; }
                return target;
            }
        }
    }
}

// The ARM7's: it reached its target in slice_tail (curCpu 1 meanwhile: the
// ARM9's target is the slice's end). The rest of slice_tail, then the next
// slices while the ARM9 does not run in them; when it does (or the frame
// ends), -1: slice_tail returns at once.
s64 hds_ds_arm7_slice_end(void *user, HdsArm *cpu)
{
    HdsDs *ds = (HdsDs *)user;
    (void)cpu;
    if (!ds->inFrame) return 0;
    ds->curCpu = -1;
    if (hds_prof_active > 2) s_hookCalls[1]++;
    {
        HDS_PROF_BEGIN(prof, HDS_PROF_SCHED);   // back to ARM7 on return
        ds->now = ds->arm9.runTarget;
        process_events(ds);
        for (;;)
        {
            s64 end, t7;
            if (ds->frameDone || sleeping(ds)) break;
            end = slice_head(ds);
            if (ds->arm9.cycles < end && !ds->arm9.halted) break;
            // run_slice with the ARM9 not running: slice_tail
            t7 = (end + 1) / 2;
            if (ds->arm9.halted && ds->arm9.cycles < end) ds->arm9.cycles = end;
            if (ds->arm7.cycles < t7)
            {
                if (!ds->arm7.halted)
                {
                    ds->curCpu = 1;
                    ds->arm7.runTarget = t7;
                    HDS_PROF_END(prof);
                    return t7;
                }
                ds->arm7.cycles = t7;
            }
            ds->now = end;
            process_events(ds);
        }
        HDS_PROF_END(prof);
    }
    ds->tailDone7 = 1;
    return -1;
}

// After a frame end: the events due at that point (line 0's start first).
static void frame_resume(HdsDs *ds)
{
    if (ds->frameDone) process_events(ds);
    ds->frameDone = 0;
}

int hds_ds_sleeping(const HdsDs *ds) { return sleeping(ds); }

void hds_ds_run_frame(HdsDs *ds)
{
    HDS_PROF_BEGIN(prof, HDS_PROF_SCHED);
    // sleep mode (the ARM7 wrote C0h to HALTCNT, usually when the lid closes): the whole system
    // stops where it is (as the reference: no CPU, timer, display or sound) until an ARM7 IRQ
    // that IE enables (the lid opening) ends the halt; the frame then goes on from that point
    if (hds_ds_sleeping(ds)) { HDS_PROF_END(prof); return; }
    frame_resume(ds);
    ds->inFrame = 1;
    while (!ds->frameDone && !hds_ds_sleeping(ds)) run_slice(ds);
    ds->inFrame = 0;
    hds_gpu2d_sync(ds);   // both screens complete
    HDS_PROF_END(prof);
}

int hds_ds_run_slice(HdsDs *ds)
{
    HDS_PROF_BEGIN(prof, HDS_PROF_SCHED);
    frame_resume(ds);
    run_slice(ds);
    if (ds->frameDone) hds_gpu2d_sync(ds);
    HDS_PROF_END(prof);
    return ds->frameDone;
}

// ---------------------------------------------------------------------------

HdsDs *hds_ds_create(void)
{
    HdsDs *ds = (HdsDs *)calloc(1, sizeof(HdsDs));
    if (!ds) return 0;
    ds->mainRam = (u8 *)hds_big_alloc(HDS_MAIN_RAM_SIZE);
    hds_mem_poison(ds->mainRam, HDS_MAIN_RAM_SIZE);
    ds->vram = (u8 *)calloc(1, HDS_VRAM_SIZE);
    ds->firmware = (u8 *)hds_malloc(HDS_FIRMWARE_SIZE);
    ds->puMap9 = (u8 *)calloc(1, HDS_PU_PAGES);
    ds->arm9.puMap = ds->puMap9;   // kept by hds_arm_reset
    ds->jitOpts = HDS_DS_JIT_DEFAULT;
    if (!ds->mainRam || !ds->vram || !ds->firmware || !ds->puMap9)
    {
        hds_ds_destroy(ds);
        return 0;
    }
    ds->curCpu = -1;
    ds->evRunTime = -1;
    ds->longIdle = 1;
    ds->sliceCap = HDS_SLICE;
    ds->fastSlice = 1;
    ds->gxFifoFast = 1;
    ds->gxThreads = 1;
    hds_firmware_default(ds->firmware);
    ds->rtcBase[0] = 2000;
    ds->rtcBase[1] = 1;
    ds->rtcBase[2] = 1;
    hds_mem_init(ds);
    return ds;
}

void hds_ds_destroy(HdsDs *ds)
{
    if (!ds) return;
    hds_gpu2d_sync(ds);   // the 2D worker reads VRAM until its lines are done
    hds_gpu3d_sync(ds);   // the 3D worker reads VRAM until its frame is done
    hds_ds_set_air(ds, 0);
    hds_ds_jit_disable(ds);
    if (ds->mainRam) hds_big_free(ds->mainRam);
    free(ds->vram);
    free(ds->firmware);
    free(ds->micClip);
    free(ds->micRing);
    free(ds->puMap9);
    hds_cart_rom_free(&ds->cart);
    free(ds->cart.save);
    hds_gpu2d_destroy(ds);
    hds_gpu3d_destroy(ds);
    hds_spu_destroy(ds);
    free(ds);
}

void hds_ds_set_bios(HdsDs *ds, const u8 *bios9, const u8 *bios7, const u8 *firmware, u32 firmwareSize)
{
    if (bios9) memcpy(ds->bios9, bios9, HDS_BIOS9_SIZE);
    if (bios7) memcpy(ds->bios7, bios7, HDS_BIOS7_SIZE);
    ds->haveBios = bios9 && bios7;
    if (ds->haveBios)
    {
        ds->hleBios = 0;
        ds->arm9.hleTrap = ds->arm7.hleTrap = 0;
    }
    if (firmware && firmwareSize)
    {
        memset(ds->firmware, 0xFF, HDS_FIRMWARE_SIZE);
        ds->firmwareWritten = 0;
        ds->fwUserSel = 0;
        memcpy(ds->firmware, firmware, firmwareSize < HDS_FIRMWARE_SIZE ? firmwareSize : HDS_FIRMWARE_SIZE);
    }
}

void hds_ds_set_bios_hle(HdsDs *ds)
{
    memcpy(ds->bios9, hds_hle_bios9_image, HDS_BIOS9_SIZE);
    memcpy(ds->bios7, hds_hle_bios7_image, HDS_BIOS7_SIZE);
    ds->haveBios = 0;
    ds->hleBios = 1;
    ds->arm9.hleTrap = ds->arm7.hleTrap = hds_hle_bios_trap;
}

void hds_ds_set_key1_source(HdsDs *ds, const u8 *bios7)
{
    ds->key1Ext = bios7 != 0;
    if (bios7) memcpy(ds->key1Table, bios7 + 0x30, sizeof(ds->key1Table));
}

int hds_ds_load_rom(HdsDs *ds, const u8 *rom, u32 size)
{
    HdsCart *c = &ds->cart;
    u32 m = 1;
    if (hds_header_parse(&c->header, rom, size)) return -1;
    hds_cart_rom_free(c);
    c->rom = (u8 *)hds_malloc(size);
    if (!c->rom) return -1;
    memcpy(c->rom, rom, size);
    c->romSize = c->romHead = size;
    while (m < size) m <<= 1;
    c->romMask = m - 1;
    return 0;
}

int hds_ds_prof_sched_line(HdsDs *ds, char *buf, int size)
{
    static const char *const evName[HDS_EV_COUNT] = { "line", "hblank9", "hblank7", "tm9.0", "tm9.1", "tm9.2", "tm9.3",
                                                      "tm7.0", "tm7.1", "tm7.2", "tm7.3", "cart", "spi", "auxspi", "div",
                                                      "sqrt", "gx", "spu", "wifi" };
    static u64 lastFrames, lastSlices, last9H, last7H, lastEv[HDS_EV_COUNT], lastIdle[2][2], lastFast[2];
    static int primed;
    char line[1024];
    u64 nf, idle[2][2], f = hds_prof_frequency(), cost16 = hds_prof_switch_cost16();
    int c, k, n = 0;
    HdsJitStats st;
    if (size <= 0) return 0;
    for (c = 0; c < 2; c++) hds_arm_idle_stats(c, &idle[c][0], &idle[c][1]);
    if (!primed || lastFrames > ds->frames)
    {
        lastFrames = ds->frames;
        lastSlices = s_slices;
        last9H = s_slices9Halted;
        last7H = s_slices7Halted;
        memcpy(lastEv, s_events, sizeof(lastEv));
        memcpy(lastIdle, idle, sizeof(lastIdle));
        lastFast[0] = s_hookFastTimed;
        lastFast[1] = s_hookFastTicks;
        primed = 1;
        n = sprintf(line, "(counting from frame %llu)", (unsigned long long)ds->frames);
    }
    else
    {
        u64 sl, fc, ft;
        nf = ds->frames - lastFrames;
        if (!nf) nf = 1;
        sl = s_slices - lastSlices;
        n = sprintf(line, "slices %llu, ARM9 halted in %.0f%%, ARM7 halted in %.0f%% | events", (unsigned long long)(sl / nf),
                    sl ? 100.0 * (double)(s_slices9Halted - last9H) / (double)sl : 0.0,
                    sl ? 100.0 * (double)(s_slices7Halted - last7H) / (double)sl : 0.0);
        for (k = 0; k < HDS_EV_COUNT; k++)
            if (s_events[k] != lastEv[k])
                n += sprintf(line + n, " %s %llu", evName[k], (unsigned long long)((s_events[k] - lastEv[k]) / nf));
        n += sprintf(line + n, " | interpreter idle skips arm9 %llu (%llu cycles) arm7 %llu (%llu cycles)",
                     (unsigned long long)((idle[0][0] - lastIdle[0][0]) / nf), (unsigned long long)((idle[0][1] - lastIdle[0][1]) / nf),
                     (unsigned long long)((idle[1][0] - lastIdle[1][0]) / nf), (unsigned long long)((idle[1][1] - lastIdle[1][1]) / nf));
        fc = s_hookFastTimed - lastFast[0];
        ft = s_hookFastTicks - lastFast[1];
        n += sprintf(line + n, " | fast slice end %.3f us (two clock reads included), profiler switch %.3f us",
                     fc && f ? (double)ft * 1e6 / (double)f / (double)fc : 0.0, f ? (double)cost16 / 65536.0 * 1e6 / (double)f : 0.0);
        for (c = 0; c < 2; c++)
        {
            hds_jit_get_stats(c ? &ds->arm7 : &ds->arm9, &st);
            n += sprintf(line + n, " | %s code: %.1f hot + %.1f cold PPC bytes a guest instruction", c ? "arm7" : "arm9",
                         st.guestInsns ? 4.0 * (double)st.hostWords / (double)st.guestInsns : 0.0,
                         st.guestInsns ? 4.0 * (double)st.coldWords / (double)st.guestInsns : 0.0);
        }
        lastFrames = ds->frames;
        lastSlices = s_slices;
        last9H = s_slices9Halted;
        last7H = s_slices7Halted;
        memcpy(lastEv, s_events, sizeof(lastEv));
        memcpy(lastIdle, idle, sizeof(lastIdle));
        lastFast[0] = s_hookFastTimed;
        lastFast[1] = s_hookFastTicks;
    }
    if (n >= size) n = size - 1;
    memcpy(buf, line, (size_t)n);
    buf[n] = 0;
    return n;
}

int hds_ds_prof_jit_line(HdsDs *ds, char *buf, int size)
{
    // since the last call: per frame (ds->frames), the JIT's dispatcher work
    static HdsJitStats last[2];
    static u64 lastFrames, lastHook[2], lastHookTicks, lastFast;
    static int primed;
    char line[640];
    u64 nf;
    int c, n = 0;
    if (size <= 0) return 0;
    if (!primed || lastFrames > ds->frames)
    {
        // the first call (or after a reset / state load): counts from here
        for (c = 0; c < 2; c++) hds_jit_get_stats(c ? &ds->arm7 : &ds->arm9, &last[c]);
        lastFrames = ds->frames;
        lastHook[0] = s_hookCalls[0];
        lastHook[1] = s_hookCalls[1];
        lastHookTicks = s_hookTicks[0];
        lastFast = s_hookFast;
        primed = 1;
        n = sprintf(line, "(counting from frame %llu)", (unsigned long long)ds->frames);
        if (n >= size) n = size - 1;
        memcpy(buf, line, (size_t)n);
        buf[n] = 0;
        return n;
    }
    nf = ds->frames - lastFrames;
    if (!nf) nf = 1;
    for (c = 0; c < 2; c++)
    {
        HdsJitStats st, *l = &last[c];
        hds_jit_get_stats(c ? &ds->arm7 : &ds->arm9, &st);
        n += sprintf(line + n, "%s%s: entries %llu turns %llu runs %llu chained %llu | exits target %llu stop %llu unlinked %llu "
                     "jump %llu irqs %llu | interpreted %llu", c ? " || " : "", c ? "arm7" : "arm9",
                     (unsigned long long)((st.entries - l->entries) / nf), (unsigned long long)((st.turns - l->turns) / nf),
                     (unsigned long long)((st.runs - l->runs) / nf), (unsigned long long)((st.chained - l->chained) / nf),
                     (unsigned long long)((st.exitTarget - l->exitTarget) / nf), (unsigned long long)((st.exitStop - l->exitStop) / nf),
                     (unsigned long long)((st.exitUnlinked - l->exitUnlinked) / nf),
                     (unsigned long long)((st.exitJump[0] + st.exitJump[1] + st.exitJump[2] + st.exitJump[3] -
                                           l->exitJump[0] - l->exitJump[1] - l->exitJump[2] - l->exitJump[3]) / nf),
                     (unsigned long long)((st.irqs - l->irqs) / nf), (unsigned long long)((st.interpreted - l->interpreted) / nf));
        *l = st;
    }
    {
        u64 calls = s_hookCalls[0] - lastHook[0], ticks = s_hookTicks[0] - lastHookTicks, f = hds_prof_frequency();
        n += sprintf(line + n, " || hooks: arm9 fast %llu/frame (in arm9), general %llu/frame, %.2f us each (its ARM7 runs and "
                     "events included), arm7 %llu/frame", (unsigned long long)((s_hookFast - lastFast) / nf),
                     (unsigned long long)(calls / nf), calls && f ? (double)ticks * 1e6 / (double)f / (double)calls : 0.0,
                     (unsigned long long)((s_hookCalls[1] - lastHook[1]) / nf));
        lastFast = s_hookFast;
        lastHook[0] = s_hookCalls[0];
        lastHook[1] = s_hookCalls[1];
        lastHookTicks = s_hookTicks[0];
    }
    lastFrames = ds->frames;
    if (n >= size) n = size - 1;
    memcpy(buf, line, (size_t)n);
    buf[n] = 0;
    return n;
}

void hds_ds_set_gx_fifo_fast(HdsDs *ds, int on)
{
    ds->gxFifoFast = on ? 1 : 0;
}

void hds_ds_set_fast_slice(HdsDs *ds, int on)
{
    ds->fastSlice = on ? 1 : 0;
}

void hds_ds_set_long_idle(HdsDs *ds, int on)
{
    ds->longIdle = on ? 1 : 0;
}

void hds_ds_set_compose2d(HdsDs *ds, int layers)
{
    hds_gpu2d_sync(ds);
    ds->compose2dLayers = layers ? 1 : 0;
}

void hds_ds_set_gx2d_thread(HdsDs *ds, int on)
{
    hds_gpu2d_sync(ds);
    ds->gx2dThread = on ? 1 : 0;
}

void hds_ds_set_gx2d_thread_a(HdsDs *ds, int on)
{
    hds_gpu2d_sync(ds);
    ds->gx2dThreadA = on ? 1 : 0;
}

void hds_ds_set_gx_geom_thread(HdsDs *ds, int on)
{
    hds_gpu3d_sync(ds);
    ds->gxGeomThread = on ? 1 : 0;
}

void hds_ds_set_gx_thread(HdsDs *ds, int on)
{
    hds_gpu3d_sync(ds);
    ds->gxThread = on ? 1 : 0;
}

void hds_ds_set_gx_spec(HdsDs *ds, int on)
{
    hds_gpu3d_sync(ds);
    ds->gxSpec = on ? 1 : 0;
}

void hds_ds_set_gx_help(HdsDs *ds, int on)
{
    hds_gpu3d_sync(ds);
    ds->gxHelp = on ? 1 : 0;
}

void hds_ds_set_gx_threads(HdsDs *ds, int n)
{
    hds_gpu3d_sync(ds);
    ds->gxThreads = n < 1 ? 1 : n > 3 ? 3 : n;
}

void hds_ds_set_gpu3d(HdsDs *ds, int (*sink)(void *user, const struct HdsGxRenderIn *in), void *user)
{
    hds_gpu3d_sync(ds);
    ds->gpu3dSink = sink;
    ds->gpu3dUser = user;
}

void hds_ds_set_gpu3d_join(HdsDs *ds, int (*join)(void *user))
{
    hds_gpu3d_sync(ds);
    ds->gpu3dJoin = join;
}

void hds_ds_set_gpu3d_pixels(HdsDs *ds, int (*pixels)(void *user, u32 *frame))
{
    hds_gpu3d_sync(ds);
    ds->gpu3dPixels = pixels;
}

void hds_ds_set_gpu3d_check(HdsDs *ds, int on)
{
    ds->gpu3dCheck = on ? 1 : 0;
}

void hds_ds_set_gx_quantum(HdsDs *ds, int q)
{
    ds->gxQuantum = q > 0 ? q : 0;
}

void hds_ds_set_gx_instant(HdsDs *ds, int on)
{
    ds->gxInstant = on ? 1 : 0;
}

void hds_ds_set_gx_word_fast(HdsDs *ds, int on)
{
    ds->gxWordFast = on ? 1 : 0;
}

void hds_ds_set_skip_draw(HdsDs *ds, int on)
{
    ds->skipDraw = on ? 1 : 0;
}

int hds_ds_draw_skipped(const HdsDs *ds) { return ds->drawSkipped; }

void hds_ds_set_spi_instant(HdsDs *ds, int on)
{
    ds->spiInstant = on ? 1 : 0;
}

void hds_ds_set_gba_slot(HdsDs *ds, int device)
{
    ds->gbaSlot = device == HDS_GBA_RUMBLE ? HDS_GBA_RUMBLE : HDS_GBA_NONE;
    ds->rumbleToggles = 0;
}

int hds_ds_set_mic_clip(HdsDs *ds, const s16 *pcm, u32 count, u32 rate)
{
    free(ds->micClip);
    ds->micClip = 0;
    ds->micClipLen = ds->micClipRate = 0;
    if (!pcm || !count || !rate) return 0;
    ds->micClip = (s16 *)malloc(count * sizeof(s16));
    if (!ds->micClip) return -1;
    memcpy(ds->micClip, pcm, count * sizeof(s16));
    ds->micClipLen = count;
    ds->micClipRate = rate;
    return 0;
}

u32 hds_ds_take_rumble(HdsDs *ds)
{
    u32 n = ds->rumbleToggles;
    ds->rumbleToggles = 0;
    return n;
}

void hds_ds_set_cart_instant(HdsDs *ds, int on)
{
    ds->cartInstant = on ? 1 : 0;
}

void hds_ds_set_math_instant(HdsDs *ds, int on)
{
    ds->mathInstant = on ? 1 : 0;
}

void hds_ds_set_spu_batch(HdsDs *ds, int samples)
{
    ds->spuBatch = samples > 1 && samples <= 64 ? samples : 0;
}

void hds_ds_set_slice_cap(HdsDs *ds, int cycles)
{
    ds->sliceCap = cycles >= HDS_SLICE && cycles <= 16384 ? cycles : HDS_SLICE;
}

void hds_ds_set_ref_timing(HdsDs *ds, int on)
{
    ds->refTiming = on ? 1 : 0;
    ds->arm9.refTiming = ds->refTiming;
    ds->arm7.refTiming = ds->refTiming;
    hds_bus_jit_irq_regs(ds);
}

void hds_ds_reset(HdsDs *ds, int directBoot)
{
    int ev;
    if (ds->hleBios) directBoot = 1;   // the built-in BIOS cannot boot the firmware
    ds->micFresh = 1;                  // the live microphone stream re-anchors at its next push
    hds_gpu2d_sync(ds);   // the 2D worker reads VRAM until its lines are done
    hds_gpu3d_sync(ds);   // the 3D worker reads VRAM until its frame is done
    memset(ds->mainRam, 0, HDS_MAIN_RAM_SIZE);
    memset(ds->swram, 0, sizeof(ds->swram));
    memset(ds->wram7, 0, sizeof(ds->wram7));
    memset(ds->itcm, 0, sizeof(ds->itcm));
    memset(ds->dtcm, 0, sizeof(ds->dtcm));
    memset(ds->palette, 0, sizeof(ds->palette));
    memset(ds->oam, 0, sizeof(ds->oam));
    memset(ds->vram, 0, HDS_VRAM_SIZE);
    memset(&ds->io9, 0, sizeof(ds->io9));
    memset(&ds->io7, 0, sizeof(ds->io7));
    memset(ds->vramcnt, 0, sizeof(ds->vramcnt));
    memset(ds->io2dA, 0, sizeof(ds->io2dA));
    memset(ds->io2dB, 0, sizeof(ds->io2dB));
    memset(ds->io3d, 0, sizeof(ds->io3d));
    memset(ds->sound, 0, sizeof(ds->sound));
    memset(ds->screen, 0, sizeof(ds->screen));
    ds->wramcnt = 0;
    ds->exmemcnt9 = 0;
    ds->powcnt1 = 0;
    ds->powcnt2 = 1;   // speakers on at power-up (GBATEK "DS Power Control")
    ds->wifiwaitcnt = 0;
    ds->rcnt = 0;
    ds->biosprot = 0;
    ds->haltcnt = 0;
    ds->keys = 0;
    ds->touchDown = 0;
    ds->divCnt = ds->sqrtCnt = 0;
    ds->divNumer = ds->divDenom = ds->divResult = ds->divRem = ds->sqrtParam = 0;
    ds->sqrtResult = 0;
    ds->frames = 0;
    hds_gpu2d_sync(ds);
    hds_vram_remap(ds);

    hds_arm_reset(&ds->arm9, 5, 0);
    hds_arm_reset(&ds->arm7, 4, 1);
    ds->arm9.sys = ds;
    ds->arm7.sys = ds;
    hds_mem_init(ds);

    for (ev = 0; ev < HDS_EV_COUNT; ev++) ds->evTime[ev] = HDS_NEVER;
    ds->now = 0;
    ds->curCpu = -1;
    // the ARM9's reset refill (its two fetches at the reset vector, which the
    // reference also charges): before the first instruction
    ds->arm9.cycles = ds->arm9.bus.codeCost(&ds->arm9, ds->arm9.r[15] - 8, 1) +
                      ds->arm9.bus.codeCost(&ds->arm9, ds->arm9.r[15] - 4, 0);
    ds->arm7.cycles = 0;
    ds->line = 0;
    ds->vcount = 0;
    ds->lineStart = 0;
    ds->inHblank9 = ds->inHblank7 = 0;
    ds->evTime[HDS_EV_LINE] = 2 * HDS_LINE_CYCLES;
    ds->evTime[HDS_EV_HBLANK9] = 2 * HDS_HBLANK9_CYCLE;
    ds->evTime[HDS_EV_HBLANK7] = 2 * HDS_HBLANK7_CYCLE;
    ds->evDirty = 1;

    hds_cart_reset(ds, directBoot);
    hds_spi_reset(ds);
    hds_rtc_reset(ds);
    hds_wifi_reset(ds);
    hds_gpu2d_reset(ds);
    hds_gpu3d_reset(ds);
    hds_spu_reset(ds);
    if (directBoot)
    {
        hds_boot_direct(ds);
        hds_wifi_direct_boot(ds);
    }
    if (ds->arm7.refTiming)
    {
        // ARM7 reference timing: the reset's refill (BIOS) and the boot's jump
        ds->arm7.cycles += ds->arm7.bus.codeCost(&ds->arm7, 0, 1) + ds->arm7.bus.codeCost(&ds->arm7, 0, 0) + ds->arm7.refJump;
        ds->arm7.refJump = 0;
    }
    // the recompiler's page tables follow the memory map (CP15 TCM, WRAMCNT):
    // refill them (and the map key) for the reset state; hds_mem_init only drops the blocks
    hds_ds_jit_flush(ds);
}

// Save chip by size (GBATEK "DS Cartridge Backup"): 512 bytes = small EEPROM,
// 8/64/128 KB = EEPROM, 32 KB = FRAM, 256 KB and more = FLASH. 0 = none.
int hds_ds_set_save(HdsDs *ds, u32 size, const u8 *data, u32 dataSize)
{
    HdsCart *c = &ds->cart;
    free(c->save);
    c->save = 0;
    c->saveSize = 0;
    c->saveType = 0;
    c->saveMode = 1;   // HDS_SAVE_MODE_FIXED (hds_save.h): this chip, not auto-detected
    if (!size) return 0;
    c->save = (u8 *)hds_malloc(size);
    if (!c->save) return -1;
    memset(c->save, 0xFF, size);
    if (data) memcpy(c->save, data, dataSize < size ? dataSize : size);
    c->saveSize = size;
    if (size <= 512) c->saveType = 1;
    else if (size == 0x8000) c->saveType = 4;
    else if (size <= 0x20000) c->saveType = 2;
    else c->saveType = 3;
    return 0;
}

void hds_ds_set_rtc(HdsDs *ds, const u32 *ymdhms)
{
    memcpy(ds->rtcBase, ymdhms, sizeof(ds->rtcBase));
}

// ---------------------------------------------------------------------------
// State dump (keys as in mdsoracle --dump-state)

int hds_ds_dump_state(HdsDs *ds, const char *path)
{
    FILE *f = fopen(path, "w");
    int c, i, b;
    static const char *bankName[4] = { "svc", "abt", "irq", "und" };
    static const int bankIdx[4] = { HDS_BANK_SVC, HDS_BANK_ABT, HDS_BANK_IRQ, HDS_BANK_UND };
    static const u32 io9[] = { 0x04000000, 0x04000004, 0x04000130, 0x04000180, 0x04000184, 0x040001A0, 0x040001A4,
                               0x04000204, 0x04000208, 0x04000210, 0x04000214, 0x04000240, 0x04000244, 0x04000248,
                               0x04000280, 0x040002B0, 0x04000300, 0x04000304, 0x04001000 };
    static const u32 io7[] = { 0x04000004, 0x04000130, 0x04000134, 0x04000138, 0x04000180, 0x04000184, 0x040001A0,
                               0x040001A4, 0x040001C0, 0x04000204, 0x04000208, 0x04000210, 0x04000214, 0x04000240,
                               0x04000300, 0x04000304, 0x04000308, 0x04000500, 0x04000504 };
    if (!f) return -1;
    for (c = 0; c < 2; c++)
    {
        HdsArm *a = c ? &ds->arm7 : &ds->arm9;
        const char *n = c ? "arm7" : "arm9";
        for (i = 0; i < 16; i++)
            fprintf(f, "%s.r%d %08x\n", n, i, i == 15 ? a->r[15] - ((a->cpsr & HDS_PSR_T) ? 4 : 8) : a->r[i]);
        fprintf(f, "%s.cpsr %08x\n", n, a->cpsr);
        for (i = 8; i < 15; i++) fprintf(f, "%s.fiq.r%d %08x\n", n, i, hds_arm_get_banked(a, HDS_BANK_FIQ, i));
        fprintf(f, "%s.fiq.spsr %08x\n", n, hds_arm_get_banked(a, HDS_BANK_FIQ, 16));
        for (b = 0; b < 4; b++)
            fprintf(f, "%s.%s.r13 %08x\n%s.%s.r14 %08x\n%s.%s.spsr %08x\n", n, bankName[b],
                    hds_arm_get_banked(a, bankIdx[b], 13), n, bankName[b], hds_arm_get_banked(a, bankIdx[b], 14), n,
                    bankName[b], hds_arm_get_banked(a, bankIdx[b], 16));
    }
    fprintf(f, "cp15.control %08x\ncp15.dtcm %08x\ncp15.itcm %08x\n", ds->arm9.cp15.control, ds->arm9.cp15.dtcmRegion,
            ds->arm9.cp15.itcmRegion);
    for (i = 0; i < 8; i++) fprintf(f, "cp15.region%d %08x\n", i, ds->arm9.cp15.region[i]);
    for (i = 0; i < (int)HDS_ARRAY_COUNT(io9); i++) fprintf(f, "io9.%08x %08x\n", io9[i], hds_io_read(ds, 0, io9[i], 4));
    for (i = 0; i < (int)HDS_ARRAY_COUNT(io7); i++) fprintf(f, "io7.%08x %08x\n", io7[i], hds_io_read(ds, 1, io7[i], 4));
    fprintf(f, "mainram.fnv %016llx\n", (unsigned long long)hds_fnv1a64(HDS_FNV_BASIS, ds->mainRam, HDS_MAIN_RAM_SIZE));
    fclose(f);
    return 0;
}
