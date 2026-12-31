// HarissaDS - 3D engine glue: geometry command FIFO / PIPE, packed and port
// commands, execution timing on the scheduler, GXSTAT and its IRQ, DMA start
// mode 7, SWAP_BUFFERS at V-Blank, register reads, and the rendering of a
// frame for the 2D compositor. GBATEK "DS 3D Geometry Commands", "DS 3D
// Status", "DS 3D Display Control", "DS Memory Control - VRAM".
//
// Timing model: a command starts when all its parameters are in the FIFO and
// the previous one has finished; it takes the GBATEK cycle count (33 MHz
// cycles, x2 in master cycles). Its effects are applied when it starts; the
// busy flags stay set until it ends. SWAP_BUFFERS halts the engine until the
// next V-Blank (line 192), then 392 cycles.
//
// Frame-render point: the hardware renders 48 lines ahead from line 214 on.
// We render the whole frame at the first hds_gpu3d_line() request after the
// V-Blank start (normally the H-Blank of line 0), using the rendering
// registers and texture VRAM as they are then, from the polygon list of the
// latest SWAP_BUFFERS. Without a new SWAP the same list is rendered again
// (as the hardware does). RDLINES_COUNT reads 46 (no rendering load model).
//
// Threaded rendering (hds_ds_set_gx_thread): the same render, started at the
// same point with the same inputs, runs on a worker thread in scanline order
// (hds_gx_render_lines) while the emulation goes on; hds_gpu3d_line() waits
// until the line it returns is final. Its inputs stay fixed until it ends:
// the rendering registers and DISP3DCNT are copied into the job, the polygon /
// vertex lists it reads only change at the next V-Blank, and texture VRAM can
// only change through a VRAMCNT write (banks used as texture image / palette
// memory are not mapped to any CPU, display capture or DMA): every point that
// could change them (V-Blank, a VRAMCNT write moving a bank out of or into
// texture use, reset, save state save / load, destroy) first waits for the
// render to end (hds_gpu3d_sync). So the output is the synchronous one, bit
// for bit, whatever the threads' timing. melonDS's threaded software renderer
// (GPU3D_Soft.cpp RenderThreadFunc / GetLine, GPL-3.0: studied, not copied)
// has the same shape: start semaphore, a per-scanline count the line reads
// wait on, a done wait before the next frame; it snapshots texture VRAM into
// a flat copy instead of waiting on VRAMCNT writes.
//
// Geometry worker (hds_ds_set_gx_geom_thread): the FIFO, the PIPE, the
// command timing and the engine's start points stay here; a started command
// (with its parameters) goes into a single-producer ring that a worker thread
// executes in order (hds_gx_geom_exec), instead of being executed here. The
// timing needs only the matrix mode and POLYGON_ATTR's lights, GXSTAT the
// stack pointers and error flag besides: an HdsGxShadow follows them from
// the command stream (the same rules as the engine; compared with it at every
// wait). Everything else the engine produces is read only after a wait for
// the queued commands (geom_sync): register reads 4000604h-40006A3h, GXSTAT
// while a BOX_TEST is queued, the writes that change the engine directly
// (GXSTAT bit 15, DISP_1DOT_DEPTH), DISP3DCNT reads and writes (bit 13, the
// overflow, is applied at the wait), SWAP_BUFFERS at V-Blank (the lists),
// save states, reset, the option and hds_gpu3d_sync. The engine's state and
// polygon / vertex RAM are touched by one side at a time, and in the order
// of the synchronous path: the results are the same, bit for bit.
#include "hds_gpu.h"
#include "../common/hds_mem.h"

#include <stdlib.h>
#include <stdio.h>
#include <string.h>

#include "../common/hds_atomic.h"
#include "../common/hds_endian.h"
#include "../common/hds_log.h"
#include "../common/hds_prof.h"
#include "../common/hds_thread.h"
#include "hds_gx.h"
#include "hds_state.h"

#define QCAP 4096          // FIFO (256) + PIPE (4) + writes accepted while full (stall not possible)
#define FIFO_FULL 260

struct GxEntry
{
    u32 param;
    u8 cmd;
};

struct Gpu3d
{
    HdsGxGeom geom;
    HdsGxShadow sh;           // the engine's timing / GXSTAT fields, from the command stream
    int boxPending;           // a BOX_TEST queued to the geometry worker since the last wait
    int shadowWarned;
    struct GeomWorker *gw;    // geometry worker (kept across resets)
    int gwFailed;
    HdsGxPoly polyBuf[2][HDS_GX_MAX_POLYS];
    HdsGxVertex vertBuf[2][HDS_GX_MAX_VERTS];
    int geomBuf;              // buffer the geometry engine writes
    int renderNpolys;
    int renderManual;

    GxEntry q[QCAP];
    int qHead, qCount, pipe;  // pipe: entries of qCount in the PIPE
    int testsQueued;          // BOX/POS/VEC_TEST entries queued
    u32 packed;               // packed command word being decoded
    int packedLeft;
    int curCmd, paramsLeft;
    u32 pushed;               // entries pushed (DMA progress)

    int executing, swapWait, execCmd;
    s64 execEnd, engineTime;
    u32 swapParam;
    u32 gxstatIrq;            // GXSTAT bits 30-31
    int dmaCheck;             // DMA start mode 7 check pending (event)
    int inEvent;
    s64 lastEvent;            // the last HDS_EV_GX's time (coarse timing; not in save states)

    HdsGxRaster *raster;
    u32 frame[256 * 192];
    int frameValid;
    u8 *merge;                // texture slots shared by several banks: OR of their contents

    // the frame's render input (kept for the worker while it renders)
    HdsGxRenderIn job;
    int rendering;            // the worker renders the frame (not joined yet)
    struct GxWorker *worker;  // created on the first threaded frame (kept across resets)
    int workerFailed;         // no worker could be created: synchronous
    // GPU rendering (hds_ds_set_gpu3d): this frame's render was taken by the
    // sink; its software render is pending until something needs the pixels
    int gpuFrame, softPending;
    int lastRendered;         // g->frame holds a render (hds_ds_gpu3d_frame)
    // early render (worker only): started at V-Blank from the inputs of that moment for a frame rendered in
    // software; kept at the render point if the inputs built there are the same (else joined and rendered again)
    int spec;
    u32 specStarted, specKept;  // statistics (hds_ds_gpu3d_spec_stats)
    u32 helpBlocks, helpWaits;  // blocks drawn by the main thread while it waited, waits (hds_ds_gpu3d_help_stats)
};

// The rasterizer's worker threads: a lead (HDS_THREAD_ROLE_GX3D) and up to two
// helpers sharing the frame's line blocks (hds_gx_mt_run). lineDone[y]: line
// y of `frame` is final; threadsDone: threads whose part of the render has
// returned (their last access to the job, the raster and the frame). A thread
// publishes with lwsync before the flag (the main thread reads the flags,
// then lwsync, then the pixels); `waitFor` against the flags is a
// store-then-load handshake with full barriers on both sides, so a wake-up is
// never lost; waits block on `progress`.
struct GxWorker;

struct GxHelper
{
    HdsThread *thread;
    HdsSignal *start;         // lead -> helper: the set-up is done (or quit)
    HdsGxRasterThread *rt;
    GxWorker *w;
    int index;                // its blocks: index, index + threads, ...
};

struct GxWorker
{
    HdsThread *thread;
    HdsSignal *start;         // main -> lead: a job (or quit) is ready
    HdsSignal *progress;      // workers -> main: what waitFor names may be done
    volatile int lineDone[192];
    volatile long threadsDone;
    volatile int waitFor;     // main waits for lines 0 .. waitFor - 1 (193: the end; 0: not waiting)
    HdsSignal *progress2;     // workers -> the 2D worker (engine A's queued lines): what waitLine2 names may be done
    volatile int waitLine2;   // the 2D worker waits for line waitLine2 - 1 alone (0: not waiting)
    volatile int quit;
    int threads;              // this render's threads (main sets it before the start)
    int prefix;               // (main) lines 0 .. prefix - 1 seen final
    HdsGxRasterThread *rt;    // the lead's
    HdsGxRasterThread *rtMain;   // the main thread's, for the blocks it draws while it waits (hds_ds_set_gx_help)
    volatile int mtReady;     // this render's hds_gx_mt_setup has returned (cleared by main before the start)
    int help;                 // (main) hds_ds_set_gx_help at the render's start
    HdsGxMt mt;
    GxHelper helper[2];
    int nhelpers;             // helpers created
    int helpersTried;
    Gpu3d *g;
};

static Gpu3d *G(HdsDs *ds) { return (Gpu3d *)ds->gpu3d; }

static HDS_INLINE s64 now_master(HdsDs *ds) { return hds_bus_time_now(ds, 0) * 2; }

static int fifo_level(const Gpu3d *g)
{
    int f = g->qCount - g->pipe;
    return f > 256 ? 256 : f;
}

static int is_test(int c) { return c >= 0x70 && c <= 0x72; }

// ---------------------------------------------------------------------------
// Queue

static HDS_INLINE void push(Gpu3d *g, int cmd, u32 param)
{
    GxEntry *e;
    if (g->qCount >= QCAP) return;   // cannot happen in practice (see stall)
    e = &g->q[(g->qHead + g->qCount) & (QCAP - 1)];   // (both counts >= 0; QCAP a power of 2)
    e->cmd = (u8)cmd;
    e->param = param;
    g->qCount++;
    if (g->qCount - g->pipe == 1 && g->pipe < 4) g->pipe++;   // FIFO empty, PIPE not full: straight to the PIPE
    if (is_test(cmd)) g->testsQueued++;
    g->pushed++;
}

// The next entry's parameter, taken out of the FIFO (returned alone: a
// structure returned by value goes through memory on PowerPC).
static HDS_INLINE u32 pop(Gpu3d *g)
{
    const GxEntry *e = &g->q[g->qHead];
    u32 param = e->param;
    int test = is_test(e->cmd);
    g->qHead = (g->qHead + 1) & (QCAP - 1);
    g->qCount--;
    if (g->pipe > 0) g->pipe--;
    if (g->pipe < 3)
    {
        // the PIPE takes 2 entries from the FIFO when it runs half empty
        int f = g->qCount - g->pipe, m = f < 2 ? f : 2;
        g->pipe += m;
    }
    if (test) g->testsQueued--;
    return param;
}

// `need` entries' parameters at once: pop() with the queue state in locals,
// written back once (on Xenon, pop()'s store / reload of each field is a
// load-hit-store per entry). The same state afterwards.
static HDS_INLINE void pop_n(Gpu3d *g, u32 *params, int need)
{
    int head = g->qHead, count = g->qCount, pipe = g->pipe, tests = 0, i;
    for (i = 0; i < need; i++)
    {
        const GxEntry *e = &g->q[head];
        params[i] = e->param;
        tests += is_test(e->cmd);
        head = (head + 1) & (QCAP - 1);
        count--;
        if (pipe > 0) pipe--;
        if (pipe < 3)
        {
            int f = count - pipe, m = f < 2 ? f : 2;
            pipe += m;
        }
    }
    g->qHead = head;
    g->qCount = count;
    g->pipe = pipe;
    g->testsQueued -= tests;
}

// ---------------------------------------------------------------------------
// Engine

static void irq_check(HdsDs *ds)
{
    Gpu3d *g = G(ds);
    int f = g->qCount - g->pipe;
    // level-triggered: IF bit 21 follows the condition (set while true, cleared when false)
    if ((g->gxstatIrq == 1 && f < 128) || (g->gxstatIrq == 2 && f == 0)) hds_irq_raise(ds, 0, HDS_IRQ_GXFIFO);
    else if (ds->io9.iflags & HDS_IRQ_GXFIFO)
    {
        ds->io9.iflags &= ~HDS_IRQ_GXFIFO;
        hds_irq_update(ds, 0);
    }
}

static HDS_INLINE int dma7_active(HdsDs *ds)
{
    int n;
    // (asked for each word a game writes to a command port, 8-10 thousand a frame in Castlevania PoR: one test)
    if (!(ds->io9.dma[0].active | ds->io9.dma[1].active | ds->io9.dma[2].active | ds->io9.dma[3].active)) return 0;
    for (n = 0; n < 4; n++)
    {
        const HdsDma *d = &ds->io9.dma[n];
        if (d->active && (d->cnt & 0x80000000u) && ((d->cnt >> 27) & 7) == 7) return 1;
    }
    return 0;
}

static void set_overflow(HdsDs *ds)
{
    Gpu3d *g = G(ds);
    if (g->geom.overflow)
    {
        ds->io2dA[0x60 / 4] |= 0x2000;   // DISP3DCNT bit 13
        g->geom.overflow = 0;
    }
}

static int geom_post(HdsDs *ds, Gpu3d *g, int cmd, const u32 *params, int n);
static void geom_sync(HdsDs *ds);

// Runs the engine up to master time t (catch_up, below: its two
// nothing-to-start cases inline, as they are most calls: a command still
// running at t, or an idle engine with nothing queued).
static void catch_up_run(HdsDs *ds, s64 t);

static HDS_INLINE void catch_up(HdsDs *ds, s64 t)
{
    Gpu3d *g = G(ds);
    if (g->executing)
    {
        if (g->swapWait || g->execEnd > t) return;
    }
    else
    {
        // idle, and the next command (if any) still lacks parameters: nothing starts
        int need = g->qCount ? hds_gx_cmd_params_fast(g->q[g->qHead].cmd) : 0;
        if (g->qCount < (need > 0 ? need : 1))
        {
            if (g->engineTime < t) g->engineTime = t;
            return;
        }
    }
    catch_up_run(ds, t);
}

static void catch_up_run(HdsDs *ds, s64 t)
{
    Gpu3d *g = G(ds);
    for (;;)
    {
        int cmd, n, need;
        u32 params[32];
        if (g->executing)
        {
            if (g->swapWait || g->execEnd > t) return;
            g->executing = 0;
            g->engineTime = g->execEnd;
        }
        if (g->qCount == 0) break;
        cmd = g->q[g->qHead].cmd;
        n = hds_gx_cmd_params_fast(cmd);
        need = n > 0 ? n : 1;
        if (g->qCount < need) break;
        pop_n(g, params, need);
        g->executing = 1;
        g->execCmd = cmd;
        // (fast timing, hds_ds_set_gx_instant: the command takes no time)
        g->execEnd = g->engineTime + (ds->gxInstant ? 0 : 2 * (s64)hds_gx_shadow_cycles(&g->sh, cmd));
        if (cmd == 0x50)
        {
            g->swapWait = 1;
            g->swapParam = params[0];
        }
        else
        {
            HDS_PROF_BEGIN(prof, HDS_PROF_GX_GEOM);
            hds_gx_shadow_exec(&g->sh, cmd, params);
            if (cmd == 0x70) g->boxPending = 1;
            if (!geom_post(ds, g, cmd, params, need))
            {
                hds_gx_geom_exec(&g->geom, cmd, params);
                set_overflow(ds);
            }
            HDS_PROF_END(prof);
        }
    }
    // idle: the engine has caught up with t
    if (g->engineTime < t) g->engineTime = t;
}

static HDS_INLINE void schedule(HdsDs *ds, s64 t)
{
    Gpu3d *g = G(ds);
    s64 when = -1;
    if (g->executing && !g->swapWait) when = g->execEnd;
    if (g->dmaCheck && (when < 0 || when > t)) when = t;
    // coarse timing (hds_ds_set_gx_quantum): at most one event per quantum
    if (when >= 0 && ds->gxQuantum && when < g->lastEvent + ds->gxQuantum) when = g->lastEvent + ds->gxQuantum;
    if (when < 0) hds_sched_cancel(ds, HDS_EV_GX);
    else hds_sched_set_now(ds, HDS_EV_GX, when);
}

// After a change seen from the CPU side (no DMA may be started from here:
// a DMA may be writing to the FIFO right now).
static HDS_INLINE void after_io(HdsDs *ds, s64 t)
{
    Gpu3d *g = G(ds);
    if (g->qCount - g->pipe < 128 && dma7_active(ds)) g->dmaCheck = 1;
    // irq_check, its no-change case inline (GXSTAT IRQs off, IF bit 21 clear)
    if (g->gxstatIrq || (ds->io9.iflags & HDS_IRQ_GXFIFO)) irq_check(ds);
    if (!g->inEvent) schedule(ds, t);
}

void hds_gpu3d_event(HdsDs *ds)
{
    Gpu3d *g = G(ds);
    s64 t = ds->evTime[HDS_EV_GX];
    int k;
    hds_sched_cancel(ds, HDS_EV_GX);
    if (g) g->lastEvent = t;
    if (!g) return;
    HDS_PROF_BEGIN_DETAIL(prof, hds_prof_active > 2 ? HDS_PROF_GX_EVENT : HDS_PROF_GX_FIFO);
    g->inEvent = 1;
    catch_up(ds, t);
    g->dmaCheck = 0;
    // DMA start mode 7: 112 words per request, while the FIFO is below half
    for (k = 0; (k < 16 || ds->gxInstant) && g->qCount - g->pipe < 128; k++)
    {
        u32 before = g->pushed;
        hds_dma_trigger(ds, 0, 7);
        if (g->pushed == before) break;
        catch_up(ds, t);
    }
    irq_check(ds);
    g->inEvent = 0;
    schedule(ds, t);
    HDS_PROF_END(prof);
}

// A geometry entry from the CPU or a DMA (FIFO full: the CPU waits until
// commands have executed).
// The FIFO full: the writer waits until commands have executed (out of line:
// write_entry below stays small).
static s64 write_stall(HdsDs *ds, s64 t)
{
    Gpu3d *g = G(ds);
    while (g->qCount >= FIFO_FULL && g->executing && !g->swapWait)
    {
        s64 e = g->execEnd;
        catch_up(ds, e);
        if (!g->inEvent && ds->arm9.cycles < e) ds->arm9.cycles = e;
        t = e;
    }
    return t;
}

static HDS_INLINE void write_entry(HdsDs *ds, int cmd, u32 param)
{
    Gpu3d *g = G(ds);
    s64 t = now_master(ds);
    catch_up(ds, t);
    if (g->qCount >= FIFO_FULL) t = write_stall(ds, t);
    push(g, cmd, param);
    catch_up(ds, t);
}

// A parameter word for the command being collected, in the common case,
// without a call (the general path below saves many registers in short
// functions: their reloads are load-hit-stores on Xenon): the engine does not
// start a command because of it (busy past now, or still short of
// parameters), the FIFO is not full, the word does not end a packed command
// word with more commands, no GXFIFO IRQ is involved, not from the 3D event.
// Decided before anything changes; then exactly what hds_gpu3d_io_write does
// for it (write_fifo, write_entry, both catch_ups, after_io). 0: not this
// case, nothing changed.
int hds_gpu3d_fifo_fast(HdsDs *ds, u32 v)
{
    Gpu3d *g = G(ds);
    s64 t, when;
    if (!g || !ds->gxFifoFast || hds_prof_active > 1) return 0;
    if (!(ds->powcnt1 & 0x0008) || g->paramsLeft <= 0 || (g->paramsLeft == 1 && g->packedLeft > 0)) return 0;
    if (g->qCount >= FIFO_FULL || g->inEvent || g->gxstatIrq || (ds->io9.iflags & HDS_IRQ_GXFIFO)) return 0;
    t = now_master(ds);
    if (g->executing)
    {
        if (!g->swapWait && g->execEnd <= t) return 0;   // a command ends: the engine moves on
    }
    else
    {
        int head = g->qCount ? g->q[g->qHead].cmd : g->curCmd, need = hds_gx_cmd_params_fast(head);
        if (g->qCount + 1 >= (need > 0 ? need : 1)) return 0;   // the command would start
        if (g->engineTime < t) g->engineTime = t;               // catch_up's idle update
    }
    push(g, g->curCmd, v);
    g->paramsLeft--;
    // after_io(ds, t), its no-IRQ case
    if (g->qCount - g->pipe < 128 && dma7_active(ds)) g->dmaCheck = 1;
    when = -1;
    if (g->executing && !g->swapWait) when = g->execEnd;
    if (g->dmaCheck && (when < 0 || when > t)) when = t;
    if (when >= 0 && ds->gxQuantum && when < g->lastEvent + ds->gxQuantum) when = g->lastEvent + ds->gxQuantum;
    if (when >= 0) hds_sched_set_now(ds, HDS_EV_GX, when);
    else if (ds->evTime[HDS_EV_GX] != 0x7FFFFFFFFFFFFFFFll)
    {
        // hds_sched_cancel, inline
        ds->evTime[HDS_EV_GX] = 0x7FFFFFFFFFFFFFFFll;
        if (ds->evNextIdx == HDS_EV_GX) ds->evDirty = 1;
    }
    return 1;
}

static void write_fifo(HdsDs *ds, u32 v);

// Fast timing (hds_ds_set_gx_instant): whole packed command words of a DMA
// run, with all their parameters, straight to the geometry engine (or its
// worker's ring), without the FIFO / PIPE entries, the per-command timing and
// the catch-ups: with commands that take no time these leave no trace when a
// command is complete (the queue is empty again). Called with the engine idle,
// the queue empty and no command being collected; stops before a packed word
// that is not whole in the run or holds SWAP_BUFFERS or a test command (those
// go the general way). The same command stream reaches the engine. Returns the
// words used.
static u32 fifo_direct(HdsDs *ds, Gpu3d *g, const u8 *p, u32 n);   // (below, after the geometry worker)

// A DMA run's words to GXFIFO (4000400h-400043Fh), from host memory (little-
// endian): what hds_gpu3d_fifo_fast / hds_gpu3d_io_write do for each, except
// that the event is rescheduled once at the end (its time is set from the
// final state; nothing reads it in between), and that parameter words which
// start nothing are pushed directly also from the 3D event (where
// hds_gpu3d_fifo_fast declines: its inline reschedule is the reason).
void hds_gpu3d_fifo_burst(HdsDs *ds, const u8 *p, u32 n)
{
    Gpu3d *g = G(ds);
    u32 i = 0;
    int dma7 = -1;   // dma7_active(ds), once (the DMA registers do not change in the fast runs)
    if (!g || !(ds->powcnt1 & 0x0008)) return;   // geometry engine off: writes ignored
    HDS_PROF_BEGIN_DETAIL(prof, hds_prof_active > 2 ? HDS_PROF_GX_BURST : HDS_PROF_GX_FIFO);
    while (i < n)
    {
        s64 t = now_master(ds);
        int irq = g->gxstatIrq || (ds->io9.iflags & HDS_IRQ_GXFIFO);
        if (ds->gxInstant && g->paramsLeft == 0 && g->packedLeft == 0)
        {
            catch_up(ds, t);   // (a command just started has ended: it takes no time)
            if (g->qCount == 0 && !g->executing)
            {
                u32 used = fifo_direct(ds, g, p + i * 4, n - i);
                if (used)
                {
                    i += used;
                    if (dma7_active(ds)) g->dmaCheck = 1;
                    if (g->gxstatIrq || (ds->io9.iflags & HDS_IRQ_GXFIFO)) irq_check(ds);
                    dma7 = -1;
                    continue;
                }
            }
        }
        // a run of parameter words that start nothing (the fast case of
        // hds_gpu3d_fifo_fast, without its reschedule): how many, decided
        // before any of them (time does not move inside the burst), then
        // pushed with the queue state in locals (no load-hit-store per word)
        if (!irq && g->paramsLeft > 0 && g->qCount < FIFO_FULL)
        {
            int count = g->qCount, run = g->paramsLeft - (g->packedLeft > 0 ? 1 : 0), room = FIFO_FULL - count;
            if (run > room) run = room;
            if (g->executing)
            {
                if (!g->swapWait && g->execEnd <= t) run = 0;
            }
            else
            {
                int head = count ? g->q[g->qHead].cmd : g->curCmd, need = hds_gx_cmd_params_fast(head), lim;
                lim = (need > 0 ? need : 1) - 1 - count;   // each word: qCount + 1 < need before it
                if (run > lim) run = lim;
                if (run > 0 && g->engineTime < t) g->engineTime = t;
            }
            if ((u32)run > n - i) run = (int)(n - i);
            if (run > 0)
            {
                int pipe = g->pipe, qh = g->qHead, cmd = g->curCmd, k;
                GxEntry *q = g->q;
                for (k = 0; k < run; k++)
                {
                    GxEntry *e = &q[(qh + count) & (QCAP - 1)];
                    e->cmd = (u8)cmd;
                    e->param = hds_load_le32(p + (i + (u32)k) * 4);
                    count++;
                    if (count - pipe == 1 && pipe < 4) pipe++;
                }
                // the FIFO level (count - pipe) never drops in a run of pushes:
                // "below 128 after some word" = "below 128 after the first"
                {
                    int first = g->qCount + 1, pipe1 = g->pipe + (g->qCount - g->pipe == 0 && g->pipe < 4 ? 1 : 0);
                    if (first - pipe1 < 128)
                    {
                        if (dma7 < 0) dma7 = dma7_active(ds);
                        if (dma7) g->dmaCheck = 1;
                    }
                }
                g->qCount = count;
                g->pipe = pipe;
                if (is_test(cmd)) g->testsQueued += run;
                g->pushed += (u32)run;
                g->paramsLeft -= run;
                i += (u32)run;
                continue;
            }
        }
        // hds_gpu3d_io_write's GXFIFO case, its reschedule left for the end
        write_fifo(ds, hds_load_le32(p + i * 4));
        i++;
        dma7 = -1;
        if (g->qCount - g->pipe < 128 && dma7_active(ds)) g->dmaCheck = 1;
        if (g->gxstatIrq || (ds->io9.iflags & HDS_IRQ_GXFIFO)) irq_check(ds);
    }
    if (!g->inEvent) schedule(ds, now_master(ds));
    HDS_PROF_END(prof);
}

static void write_fifo(HdsDs *ds, u32 v)
{
    Gpu3d *g = G(ds);
    if (g->paramsLeft > 0)
    {
        write_entry(ds, g->curCmd, v);
        g->paramsLeft--;
        if (g->paramsLeft) return;
    }
    else
    {
        g->packed = v;
        g->packedLeft = 4;
    }
    // next commands of the packed word: those without parameters go in at once
    while (g->packedLeft > 0)
    {
        int cmd = (int)(g->packed & 0xFF), n = hds_gx_cmd_params_fast(cmd);
        g->packed >>= 8;
        g->packedLeft--;
        if (cmd == 0 || n < 0) continue;   // NOP padding, invalid commands: nothing
        if (n == 0) { write_entry(ds, cmd, 0); continue; }
        g->curCmd = cmd;
        g->paramsLeft = n;
        return;
    }
}

// ---------------------------------------------------------------------------
// Texture VRAM view (banks are not CPU-mapped while used as texture memory)

static const u8 *slot_ptr(HdsDs *ds, u8 *mergeBuf, int nb, const int *banks, const u32 *offs, u32 size)
{
    int i;
    if (nb == 0) return 0;
    if (nb == 1) return ds->vram + ds->vramBankOffset[banks[0]] + offs[0];
    memset(mergeBuf, 0, size);
    for (i = 0; i < nb; i++)
    {
        const u8 *s = ds->vram + ds->vramBankOffset[banks[i]] + offs[i];
        u32 k;
        for (k = 0; k < size; k++) mergeBuf[k] |= s[k];
    }
    return mergeBuf;
}

static void tex_view(HdsDs *ds, HdsGxRenderIn *in)
{
    Gpu3d *g = G(ds);
    int slot, b;
    for (slot = 0; slot < 4; slot++)
    {
        int banks[4], nb = 0;
        u32 offs[4];
        for (b = 0; b < 4; b++)
        {
            u8 c = ds->vramcnt[b];
            int mst = b < 2 ? (c & 3) : (c & 7);
            if ((c & 0x80) && mst == 3 && ((c >> 3) & 3) == slot) { banks[nb] = b; offs[nb] = 0; nb++; }
        }
        in->texImage[slot] = slot_ptr(ds, g->merge + slot * 0x20000, nb, banks, offs, 0x20000);
    }
    for (slot = 0; slot < 6; slot++)
    {
        int banks[3], nb = 0;
        u32 offs[3];
        u8 c = ds->vramcnt[4];
        if (slot < 4 && (c & 0x80) && (c & 7) == 3) { banks[nb] = 4; offs[nb] = (u32)slot * 0x4000; nb++; }
        for (b = 5; b <= 6; b++)
        {
            int ofs;
            c = ds->vramcnt[b];
            ofs = (c >> 3) & 3;
            if ((c & 0x80) && (c & 7) == 3 && (ofs & 1) + ((ofs >> 1) & 1) * 4 == slot) { banks[nb] = b; offs[nb] = 0; nb++; }
        }
        in->texPal[slot] = slot_ptr(ds, g->merge + 0x80000 + slot * 0x4000, nb, banks, offs, 0x4000);
    }
}

// ---------------------------------------------------------------------------
// Rendering worker

static void worker_line(void *user, int y)
{
    GxWorker *w = (GxWorker *)user;
    hds_lwsync();             // the line's pixels before its flag
    w->lineDone[y] = 1;
    hds_sync();               // the flag before reading `waitFor` / `waitLine2`
    if (y < w->waitFor) hds_signal_post(w->progress);
    if (w->waitLine2 == y + 1) hds_signal_post(w->progress2);
}

// A thread's part of the render has returned (a full barrier, then the wake-up check).
static void worker_end(GxWorker *w)
{
    hds_atomic_inc(&w->threadsDone);
    if (w->waitFor) hds_signal_post(w->progress);
    if (w->waitLine2) hds_signal_post(w->progress2);
}

static void worker_main(void *arg)
{
    GxWorker *w = (GxWorker *)arg;
    for (;;)
    {
        Gpu3d *g;
        hds_signal_wait(w->start);   // a full barrier: the job is visible
        if (w->quit) return;
        g = w->g;
        if (w->threads == 1)
            hds_gx_render_lines(g->raster, &g->job, g->frame, worker_line, w);
        else
        {
            int i;
            hds_gx_mt_setup(g->raster, &g->job, &w->mt);
            hds_lwsync();             // the set-up before its flag
            w->mtReady = 1;
            for (i = 0; i < w->threads - 1; i++) hds_signal_post(w->helper[i].start);   // full barriers: the set-up first
            hds_gx_mt_run(g->raster, &g->job, w->rt, &w->mt, 0, w->threads, g->frame, worker_line, w);
        }
        worker_end(w);
    }
}

static void helper_main(void *arg)
{
    GxHelper *h = (GxHelper *)arg;
    GxWorker *w = h->w;
    for (;;)
    {
        Gpu3d *g;
        hds_signal_wait(h->start);
        if (w->quit) return;
        g = w->g;
        hds_gx_mt_run(g->raster, &g->job, h->rt, &w->mt, h->index, w->threads, g->frame, worker_line, w);
        worker_end(w);
    }
}

// (main) n lines final (n <= 192), or every thread's part returned (n = 193)
static int worker_ready(GxWorker *w, int n)
{
    if (n > 192) return w->threadsDone >= w->threads;
    while (w->prefix < n && w->lineDone[w->prefix]) w->prefix++;
    return w->prefix >= n;
}

// Waits until worker_ready(n) (blocking, never spinning). With hds_ds_set_gx_help the main thread draws
// blocks of the frame itself rather than sleep while some are left (the same pixels whoever draws a block):
// it only waits when the rasterizer is behind, and its core is idle then.
static void worker_wait(GxWorker *w, int n)
{
    if (!worker_ready(w, n))
    {
        HDS_PROF_BEGIN(prof, HDS_PROF_GX_RASTER);
        w->g->helpWaits++;
        for (;;)
        {
            if (w->help && w->mtReady)
            {
                hds_lwsync();         // the flag before the set-up's data
                if (hds_gx_mt_step(w->g->raster, &w->g->job, w->rtMain, &w->mt, w->g->frame, worker_line, w))
                {
                    w->g->helpBlocks++;
                    if (worker_ready(w, n)) break;
                    continue;
                }
            }
            w->waitFor = n;
            hds_sync();       // `waitFor` before reading the flags
            if (worker_ready(w, n)) break;
            hds_signal_wait(w->progress);
        }
        w->waitFor = 0;
        HDS_PROF_END(prof);
    }
    hds_lwsync();             // the flags before the lines' pixels
}

static void worker_free(GxWorker *w)
{
    int i;
    if (!w) return;
    w->quit = 1;
    for (i = 0; i < w->nhelpers; i++)
    {
        hds_signal_post(w->helper[i].start);
        hds_thread_join(w->helper[i].thread);
    }
    for (i = 0; i < 2; i++)
    {
        if (w->helper[i].start) hds_signal_destroy(w->helper[i].start);
        hds_gx_raster_thread_destroy(w->helper[i].rt);
    }
    if (w->thread)
    {
        hds_signal_post(w->start);
        hds_thread_join(w->thread);
    }
    if (w->start) hds_signal_destroy(w->start);
    if (w->progress) hds_signal_destroy(w->progress);
    if (w->progress2) hds_signal_destroy(w->progress2);
    hds_gx_raster_thread_destroy(w->rt);
    hds_gx_raster_thread_destroy(w->rtMain);
    free(w);
}

static GxWorker *worker_get(Gpu3d *g)
{
    GxWorker *w;
    if (g->worker || g->workerFailed) return g->worker;
    g->workerFailed = 1;
    if (!hds_thread_available()) return 0;
    w = (GxWorker *)calloc(1, sizeof(GxWorker));
    if (!w) return 0;
    w->g = g;
    w->threads = 1;
    w->threadsDone = 1;
    w->start = hds_signal_create();
    w->progress = hds_signal_create();
    w->progress2 = hds_signal_create();
    w->rt = hds_gx_raster_thread_create();
    w->rtMain = hds_gx_raster_thread_create();
    if (w->start && w->progress && w->progress2 && w->rt && w->rtMain) w->thread = hds_thread_create(worker_main, w, HDS_THREAD_ROLE_GX3D);
    if (!w->thread)
    {
        worker_free(w);
        HDS_WARN("[gx3d] no worker thread: synchronous rendering");
        return 0;
    }
    HDS_INFO("[gx3d] rendering on a worker thread");
    g->workerFailed = 0;
    g->worker = w;
    return w;
}

// The render's thread count: n if its helpers exist or can be created (once), fewer otherwise.
static int worker_threads(GxWorker *w, int n)
{
    if (n > 1 && w->nhelpers < n - 1 && !w->helpersTried)
    {
        static const int roles[2] = { HDS_THREAD_ROLE_GX3D_B, HDS_THREAD_ROLE_GX3D_C };
        w->helpersTried = 1;
        while (w->nhelpers < n - 1)
        {
            GxHelper *h = &w->helper[w->nhelpers];
            h->w = w;
            h->index = w->nhelpers + 1;
            h->start = hds_signal_create();
            h->rt = hds_gx_raster_thread_create();
            if (!h->start || !h->rt) break;
            h->thread = hds_thread_create(helper_main, h, roles[w->nhelpers]);
            if (!h->thread) break;
            w->nhelpers++;
        }
        HDS_INFO("[gx3d] %d rasterizer threads", 1 + w->nhelpers);
    }
    return n > 1 + w->nhelpers ? 1 + w->nhelpers : n;
}

// Waits for the worker's render to end (no-op when none runs).
// ---------------------------------------------------------------------------
// Geometry worker. The ring holds a word per command (cmd | n << 8) and its
// n parameters. `wpos` (main only) is where the next command goes; `posted`
// publishes the commands before it (lwsync between the words and the count;
// every 256 words, and at every wait); `done` is how far the worker has
// executed (lwsync between the engine's results and the count). The sleep /
// wake handshake and the waits are those of the 2D worker (hds_gpu2d.cpp):
// stores then loads with full barriers on both sides, so a wake-up is never
// lost. A sleeping worker is woken at each publication (a wake-up costs a
// system call: at most one per 256 words) and by every wait.

#define GEOM_RING 0x10000u     // words (256 KB)
#define GEOM_PUBLISH 256u

struct GeomWorker
{
    HdsThread *thread;
    HdsSignal *start;         // main -> worker: commands published (or quit)
    HdsSignal *progress;      // worker -> main: done reached waitFor
    u8 pad0[128];
    volatile u32 posted;      // (main)
    volatile u32 waitFor;     // the count main waits for (0: not waiting) (main)
    volatile int quit;        // (main)
    u32 wpos;                 // (main, not shared)
    u32 doneSeen;             // (main) a past value of `done`: the ring-full check reads `done` (a line
                              // the worker keeps writing) only when this one says full
    u8 pad1[128];
    volatile u32 done;        // (worker)
    volatile int sleeping;    // the worker is (about to be) waiting on `start` (worker)
    u8 pad2[128];
    HdsGxGeom *geom;
    u64 busy;                 // worker time executing (profiler, read by main after a full wait)
    u64 busyTaken;
    u32 ring[GEOM_RING];
};

static void gw_main(void *arg)
{
    GeomWorker *w = (GeomWorker *)arg;
    for (;;)
    {
        u32 d, end;
        u64 t0;
        while (w->done == w->posted && !w->quit)
        {
            w->sleeping = 1;
            hds_sync();
            if (w->done == w->posted && !w->quit) hds_signal_wait(w->start);
            w->sleeping = 0;
        }
        if (w->done == w->posted) return;   // quit, nothing left
        end = w->posted;
        hds_lwsync();                       // the count before the words
        d = w->done;
        t0 = hds_prof_now();
        while (d != end)
        {
            u32 h = w->ring[d & (GEOM_RING - 1)], params[32];
            u32 n = h >> 8, i;
            for (i = 0; i < n; i++) params[i] = w->ring[(d + 1 + i) & (GEOM_RING - 1)];
            hds_gx_geom_exec(w->geom, (int)(h & 0xFF), params);
            d += 1 + n;
        }
        if (t0) w->busy += hds_prof_now() - t0;
        hds_lwsync();                       // the engine's results before the count
        w->done = d;
        hds_sync();                         // the count before reading `waitFor`
        if (w->waitFor && (s32)(d - w->waitFor) >= 0) hds_signal_post(w->progress);
    }
}

static void gw_publish(GeomWorker *w)
{
    hds_lwsync();                           // the words before the count
    w->posted = w->wpos;
}

// Waits until `done` reaches n (main thread; everything written is published first).
static void gw_wait(GeomWorker *w, u32 n, int why)
{
    if (w->posted != w->wpos) gw_publish(w);
    if ((s32)(w->done - n) < 0)
    {
        HDS_PROF_BEGIN(prof, why);
        hds_sync();                         // `posted` before reading `sleeping`
        if (w->sleeping) hds_signal_post(w->start);
        for (;;)
        {
            w->waitFor = n;
            hds_sync();                     // `waitFor` before reading the count
            if ((s32)(w->done - n) >= 0) break;
            hds_signal_wait(w->progress);
        }
        w->waitFor = 0;
        HDS_PROF_END(prof);
    }
    hds_lwsync();                           // the count before the results
}

static void gw_free(GeomWorker *w)
{
    if (!w) return;
    if (w->thread)
    {
        w->quit = 1;
        hds_sync();
        hds_signal_post(w->start);
        hds_thread_join(w->thread);
    }
    if (w->start) hds_signal_destroy(w->start);
    if (w->progress) hds_signal_destroy(w->progress);
    free(w);
}

static GeomWorker *gw_create(Gpu3d *g);

// The worker (created at first use); inline: a call that saves registers pays load-hit-stores on its return
static HDS_INLINE GeomWorker *gw_get(Gpu3d *g)
{
    if (g->gw || g->gwFailed) return g->gw;
    return gw_create(g);
}

static GeomWorker *gw_create(Gpu3d *g)
{
    GeomWorker *w;
    w = (GeomWorker *)calloc(1, sizeof(GeomWorker));
    if (w && hds_thread_available())
    {
        w->geom = &g->geom;
        w->start = hds_signal_create();
        w->progress = hds_signal_create();
        if (w->start && w->progress) w->thread = hds_thread_create(gw_main, w, HDS_THREAD_ROLE_GXGEOM);
    }
    if (!w || !w->thread)
    {
        gw_free(w);
        g->gwFailed = 1;
        HDS_WARN("[gx] no worker thread: geometry synchronous");
        return 0;
    }
    HDS_INFO("[gx] geometry engine on a worker thread");
    g->gw = w;
    return w;
}

// Queues a started command (n words of parameters); 0 when there is no worker.
static int geom_post(HdsDs *ds, Gpu3d *g, int cmd, const u32 *params, int n)
{
    GeomWorker *w;
    u32 pos;
    int i;
    if (!ds->gxGeomThread) return 0;
    w = gw_get(g);
    if (!w) return 0;
    if (GEOM_RING - (w->wpos - w->doneSeen) < (u32)n + 1)
    {
        w->doneSeen = w->done;
        if (GEOM_RING - (w->wpos - w->doneSeen) < (u32)n + 1)
        {
            gw_wait(w, w->wpos + (u32)n + 1 - GEOM_RING, HDS_PROF_GX_WAIT_FULL);   // ring full
            w->doneSeen = w->done;
        }
    }
    pos = w->wpos;
    w->ring[pos & (GEOM_RING - 1)] = (u32)cmd | ((u32)n << 8);
    for (i = 0; i < n; i++) w->ring[(pos + 1 + (u32)i) & (GEOM_RING - 1)] = params[i];
    pos += 1 + (u32)n;
    w->wpos = pos;
    ds->gxGeomPending = 1;
    if (pos - w->posted >= GEOM_PUBLISH)   // (pos, not w->wpos read back: a load-hit-store)
    {
        gw_publish(w);
        hds_sync();                         // the count before reading `sleeping`
        if (w->sleeping) hds_signal_post(w->start);
    }
    return 1;
}

// fifo_direct's decode table: a command byte's parameter count (low byte) and kind
enum { DK_SKIP = 0x100, DK_STOP = 0x200, DK_SHADOW = 0x400 };
static u16 s_dk[256];
static int s_dkReady;

static void dk_init(void)
{
    int c;
    for (c = 0; c < 256; c++)
    {
        int np = hds_gx_cmd_params_fast(c);
        u16 d;
        if (c == 0 || np < 0) d = DK_SKIP;   // (no parameters, nothing posted)
        else
        {
            d = (u16)np;
            if (c == 0x50 || is_test(c)) d |= DK_STOP;
            if ((c >= 0x10 && c <= 0x14) || c == 0x29 || c == 0x40) d |= DK_SHADOW;
        }
        s_dk[c] = d;
    }
    s_dkReady = 1;
}

// hds_gpu3d_fifo_burst's direct path (fast timing; described above it).
static u32 fifo_direct(HdsDs *ds, Gpu3d *g, const u8 *p, u32 n)
{
    GeomWorker *w = ds->gxGeomThread ? gw_get(g) : 0;
    u32 i = 0, pos = 0, entries = 0;
    u32 *ring = 0;
    HDS_PROF_BEGIN(prof, HDS_PROF_GX_GEOM);
    if (n > 2048) n = 2048;   // (the caller comes back for the rest)
    if (w)
    {
        // room for all this run can post (a command: its header and at least one word),
        // checked once; the write position stays in a local until the end
        const u32 room = 8 * n + 8;
        if (GEOM_RING - (w->wpos - w->doneSeen) < room)
        {
            w->doneSeen = w->done;
            if (GEOM_RING - (w->wpos - w->doneSeen) < room)
            {
                gw_wait(w, w->wpos + room - GEOM_RING, HDS_PROF_GX_WAIT_FULL);
                w->doneSeen = w->done;
            }
        }
        pos = w->wpos;
        ring = w->ring;
    }
    if (!s_dkReady) dk_init();
    while (i < n)
    {
        u32 packed = hds_load_le32(p + i * 4), total, src = i + 1;
        u32 d0 = s_dk[packed & 0xFF], d1 = s_dk[(packed >> 8) & 0xFF], d2 = s_dk[(packed >> 16) & 0xFF], d3 = s_dk[packed >> 24];
        u32 any = d0 | d1 | d2 | d3;
        int k;
        hds_prefetch(p + i * 4 + 512);   // (display lists come from main RAM, not in the cache yet)
        // a SWAP_BUFFERS or a test command ends the run (taken the general way), with the commands before it in
        // this word; a word whose parameters are not all here waits for the caller
        if (any & DK_STOP) break;
        total = (d0 & 0xFF) + (d1 & 0xFF) + (d2 & 0xFF) + (d3 & 0xFF);
        if (src + total > n) break;
        if (ring && !(any & DK_SHADOW))
        {
            // the common case: commands the shadow does not follow, straight to the ring (unrolled: the four
            // decoded values stay in registers)
#define FD_EMIT(d, sh) \
            if (!((d) & DK_SKIP)) \
            { \
                u32 np_ = (d) & 0xFF, q_; \
                const u8 *s_ = p + src * 4; \
                ring[pos & (GEOM_RING - 1)] = ((packed >> (sh)) & 0xFF) | ((np_ ? np_ : 1u) << 8); \
                if (!np_) { ring[(pos + 1) & (GEOM_RING - 1)] = 0; pos += 2; entries++; } \
                else \
                { \
                    for (q_ = 0; q_ < np_; q_++) ring[(pos + 1 + q_) & (GEOM_RING - 1)] = hds_load_le32(s_ + q_ * 4); \
                    pos += 1 + np_; \
                    src += np_; \
                    entries += np_; \
                } \
            }
            FD_EMIT(d0, 0)
            FD_EMIT(d1, 8)
            FD_EMIT(d2, 16)
            FD_EMIT(d3, 24)
#undef FD_EMIT
            i = src;
            continue;
        }
        for (k = 0; k < 4; k++)
        {
            int cmd = (int)((packed >> (8 * k)) & 0xFF), np = hds_gx_cmd_params_fast(cmd), need, q;
            u32 params[32];
            if (cmd == 0 || np < 0) continue;
            need = np > 0 ? np : 1;
            // the shadow follows the matrix mode / stacks and the polygon attributes only
            // (few commands: the others' parameters go from the source to the ring without a
            // copy through the stack, whose reload would be a load-hit-store per word on Xenon)
            if (!ring || (cmd >= 0x10 && cmd <= 0x14) || cmd == 0x29 || cmd == 0x40)
            {
                params[0] = 0;
                for (q = 0; q < np; q++) params[q] = hds_load_le32(p + (src + (u32)q) * 4);
                if (ring) hds_gx_shadow_exec(&g->sh, cmd, params);
                else
                {
                    hds_gx_shadow_exec(&g->sh, cmd, params);
                    hds_gx_geom_exec(&g->geom, cmd, params);
                    set_overflow(ds);
                }
            }
            if (ring)
            {
                ring[pos & (GEOM_RING - 1)] = (u32)cmd | ((u32)need << 8);
                if (np == 0) ring[(pos + 1) & (GEOM_RING - 1)] = 0;
                else
                    for (q = 0; q < np; q++) ring[(pos + 1 + (u32)q) & (GEOM_RING - 1)] = hds_load_le32(p + (src + (u32)q) * 4);
                pos += 1 + (u32)need;
            }
            src += (u32)np;
            entries += (u32)need;
        }
        i = src;
    }
    if (ring && pos != w->wpos)
    {
        w->wpos = pos;
        ds->gxGeomPending = 1;
        if (w->wpos - w->posted >= GEOM_PUBLISH)
        {
            gw_publish(w);
            hds_sync();                         // the count before reading `sleeping`
            if (w->sleeping) hds_signal_post(w->start);
        }
    }
    g->pushed += entries;
    HDS_PROF_END(prof);
    return i;
}

static void shadow_mismatch(Gpu3d *g)
{
    if (!g->shadowWarned)
        HDS_ERROR("[gx] geometry shadow differs from the engine (mode %d/%d, sp %d %d %d / %d %d %d, error %d/%d, attr %08x/%08x)",
                  g->sh.mtxMode, g->geom.mtxMode, g->sh.projSp, g->sh.texSp, g->sh.posSp, g->geom.projSp, g->geom.texSp,
                  g->geom.posSp, g->sh.stackError, g->geom.stackError, (unsigned)g->sh.attr, (unsigned)g->geom.attr);
    g->shadowWarned = 1;
    hds_gx_shadow_from(&g->sh, &g->geom);
}

// Waits for the queued commands, then applies what they report.
static void geom_sync(HdsDs *ds)
{
    Gpu3d *g = G(ds);
    GeomWorker *w;
    if (!ds->gxGeomPending) return;
    w = g->gw;
    gw_wait(w, w->wpos, HDS_PROF_GX_WAIT_SYNC);
    ds->gxGeomPending = 0;
    g->boxPending = 0;
    set_overflow(ds);
    if (w->busy != w->busyTaken)
    {
        hds_prof_add(HDS_PROF_GX_GEOM_THREAD, w->busy - w->busyTaken);
        w->busyTaken = w->busy;
    }
    if (!hds_gx_shadow_same(&g->sh, &g->geom)) shadow_mismatch(g);
}

static void render_join(Gpu3d *g)
{
    if (!g->rendering) return;
    worker_wait(g->worker, 193);
    g->rendering = 0;
}

// The GPU sink's work on the render input ends (hds_ds_set_gpu3d_join)
static HDS_INLINE void sink_join(HdsDs *ds)
{
    // (1: the sink could not draw the frame it took, its pixels stay to be rendered: softPending)
    if (ds->gpu3dJoin && ds->gpu3dJoin(ds->gpu3dUser)) G(ds)->gpuFrame = 0;
}

static void render_frame_in(HdsDs *ds);
static void render_soft(HdsDs *ds);
static void worker_start(HdsDs *ds, struct GxWorker *w);
static void render_pending(HdsDs *ds);
static void bench_capture(const HdsGxRenderIn *in);

// the frame's render (synchronous) or its start (worker), with the texture snapshot
static void render_frame(HdsDs *ds)
{
    HDS_PROF_BEGIN(prof, HDS_PROF_GX_RASTER);
    render_frame_in(ds);
    HDS_PROF_END(prof);
}

// the frame's render input from the registers, lists and VRAM mapping of now
static void job_build(HdsDs *ds, HdsGxRenderIn &in)
{
    Gpu3d *g = G(ds);
    HdsGxRenderRegs *r = &in.regs;
    const u8 *io = ds->io3d;
    int i;
    memset(&in, 0, sizeof(in));
    in.polys = g->polyBuf[g->geomBuf ^ 1];
    in.verts = g->vertBuf[g->geomBuf ^ 1];
    in.npolys = g->renderNpolys;
    in.manualSort = g->renderManual;
    r->disp3dcnt = (u16)ds->io2dA[0x60 / 4];
    for (i = 0; i < 8; i++) r->edgeColor[i] = hds_load_le16(io + 0x10 + i * 2);
    r->alphaRef = io[0x20] & 31;
    r->clearColor = hds_load_le32(io + 0x30);
    r->clearDepth = hds_load_le16(io + 0x34) & 0x7FFF;
    r->clearOffset = hds_load_le16(io + 0x36);
    r->fogColor = hds_load_le32(io + 0x38);
    r->fogOffset = hds_load_le16(io + 0x3C) & 0x7FFF;
    for (i = 0; i < 32; i++) r->fogTable[i] = io[0x40 + i] & 127;
    for (i = 0; i < 32; i++) r->toon[i] = hds_load_le16(io + 0x60 + i * 2);
    tex_view(ds, &in);
}

// a frame engine A captures (DISPCAPCNT enable) needs its pixels anyway: rendered in software only, so the
// GPU does not draw a picture the capture renders again (same pixels: emulation unchanged)
static HDS_INLINE int soft_only(HdsDs *ds)
{
    return !ds->gpu3dSink || (ds->io2dA[0x64 / 4] & 0x80000000u);
}

// two render inputs give the same pixels: equal, but for the edge colours without edge marking and the fog
// fields without fog (the rasterizers read them only then: hds_gx_raster.cpp finish_line, xb_gpu3d.cpp)
static int job_same(const HdsGxRenderIn &a, const HdsGxRenderIn &b)
{
    HdsGxRenderIn x = a, y = b;
    HdsGxRenderIn *p[2] = { &x, &y };
    int k;
    for (k = 0; k < 2; k++)
    {
        HdsGxRenderRegs *r = &p[k]->regs;
        if (!(r->disp3dcnt & 0x20)) memset(r->edgeColor, 0, sizeof(r->edgeColor));
        if (!(r->disp3dcnt & 0x80))
        {
            r->fogColor = 0;
            r->fogOffset = 0;
            memset(r->fogTable, 0, sizeof(r->fogTable));
        }
    }
    return !memcmp(&x, &y, sizeof(x));
}

static void render_frame_in(HdsDs *ds)
{
    Gpu3d *g = G(ds);
    HdsGxRenderIn &in = g->job;
    if (g->spec)
    {
        // the early render: kept if its input is the one of now (then its pixels are this frame's)
        HdsGxRenderIn now;
        g->spec = 0;
        job_build(ds, now);   // (merged texture slots: the same bytes as the early one's, read by it meanwhile)
        if (soft_only(ds) && job_same(now, in))
        {
            g->specKept++;
            bench_capture(&in);
            g->gpuFrame = g->softPending = 0;
            g->lastRendered = 1;
            return;
        }
        hds_gpu2d_sync_a(ds);   // (no queued line reads the early render: not chosen yet)
        if (g->worker) g->worker->mt.abort = 1;   // its remaining blocks are not drawn (several threads)
        render_join(g);
    }
    job_build(ds, in);
    bench_capture(&in);   // gxbench: armed, the input copied
    g->gpuFrame = g->softPending = 0;
    if (!soft_only(ds) && ds->gpu3dSink(ds->gpu3dUser, &in))
    {
        // the GPU's frame: the software render waits for a pixel consumer
        g->gpuFrame = g->softPending = 1;
        if (ds->gpu3dCheck) render_soft(ds);   // validation: the software picture too
        g->lastRendered = 1;
        return;
    }
    render_soft(ds);
}

// A taken frame's pixels are needed: the sink's picture (hds_ds_set_gpu3d_pixels), else the software render.
static void render_pending(HdsDs *ds)
{
    Gpu3d *g = G(ds);
    hds_gpu2d_sync_a(ds);   // engine A's queued lines read the frame's pixels
    if (ds->gpu3dPixels && ds->gpu3dPixels(ds->gpu3dUser, g->frame) == 0)
    {
        g->softPending = 0;
        g->lastRendered = 1;
        return;
    }
    render_soft(ds);
}

// The frame's software render (the job is set up): on the worker, or here.
static void render_soft(HdsDs *ds)
{
    Gpu3d *g = G(ds);
    HdsGxRenderIn &in = g->job;
    GxWorker *w;
    hds_gpu2d_sync_a(ds);   // engine A's queued lines read the frame's pixels
    g->softPending = 0;
    g->lastRendered = 1;
    w = ds->gxThread ? worker_get(g) : 0;
    if (w) worker_start(ds, w);
    else hds_gx_render(g->raster, &in, g->frame);
}

static void worker_start(HdsDs *ds, GxWorker *w)
{
    Gpu3d *g = G(ds);
    int y;
    hds_gpu2d_sync_a(ds);   // engine A's queued lines read the frame's pixels and flags
    w->threads = worker_threads(w, ds->gxThreads);
    for (y = 0; y < 192; y++) w->lineDone[y] = 0;
    w->prefix = 0;
    w->threadsDone = 0;
    w->mt.abort = 0;
    w->mtReady = 0;
    w->help = ds->gxHelp;
    g->rendering = 1;
    hds_signal_post(w->start);   // a full barrier: the job and its buffers first
}

// V-Blank: the next frame's render started now on the worker when it will be rendered in software
static void spec_start(HdsDs *ds)
{
    Gpu3d *g = G(ds);
    GxWorker *w;
    if (!ds->gxThread || !ds->gxSpec || !g->raster || !g->merge || !(ds->powcnt1 & 0x0004) || !soft_only(ds)) return;
    w = worker_get(g);
    if (!w) return;
    HDS_PROF_BEGIN(prof, HDS_PROF_GX_RASTER);
    job_build(ds, g->job);
    g->spec = 1;
    g->specStarted++;
    worker_start(ds, w);
    HDS_PROF_END(prof);
}

// ---------------------------------------------------------------------------
// Interface

void hds_gpu3d_reset(HdsDs *ds)
{
    Gpu3d *g = G(ds);
    if (!g)
    {
        g = (Gpu3d *)calloc(1, sizeof(Gpu3d));
        ds->gpu3d = g;
        if (!g) return;
        g->raster = hds_gx_raster_create();
        g->merge = (u8 *)hds_malloc(0x80000 + 6 * 0x4000);
    }
    hds_gpu2d_sync_a(ds);   // engine A's queued lines read the frame
    sink_join(ds);
    render_join(g);
    g->spec = 0;
    geom_sync(ds);
    {
        HdsGxRaster *ras = g->raster;
        u8 *merge = g->merge;
        GxWorker *w = g->worker;
        int failed = g->workerFailed;
        GeomWorker *gw = g->gw;
        int gwFailed = g->gwFailed;
        memset(g, 0, sizeof(*g));
        ds->gxIrqMode = 0;
        g->raster = ras;
        g->merge = merge;
        g->worker = w;
        g->workerFailed = failed;
        g->gw = gw;
        g->gwFailed = gwFailed;
    }
    // Rear plane at power-on: CLEAR_COLOR 3F000000h (polygon ID 63, alpha 0) and
    // CLEAR_DEPTH 7FFFh. A game that never writes CLEAR_DEPTH relies on it (Plants
    // vs. Zombies: with 0 every polygon of its menus failed the depth test). Values
    // as melonDS 1.1 resets them (docs/REFERENCE.md).
    hds_store_le32(ds->io3d + 0x30, 0x3F000000u);
    hds_store_le16(ds->io3d + 0x34, 0x7FFF);
    g->geom.polys = g->polyBuf[0];
    g->geom.verts = g->vertBuf[0];
    hds_gx_geom_reset(&g->geom);
    hds_gx_shadow_from(&g->sh, &g->geom);
    hds_sched_cancel(ds, HDS_EV_GX);
}

void hds_gpu3d_destroy(HdsDs *ds)
{
    Gpu3d *g = G(ds);
    if (!g) return;
    hds_gpu2d_sync_a(ds);
    sink_join(ds);
    render_join(g);
    geom_sync(ds);
    gw_free(g->gw);
    worker_free(g->worker);
    hds_gx_raster_destroy(g->raster);
    free(g->merge);
    free(g);
    ds->gpu3d = 0;
}

const u32 *hds_gpu3d_line(HdsDs *ds, int line)
{
    Gpu3d *g = G(ds);
    if (!g || !g->raster || !g->merge || line < 0 || line >= 192) return 0;
    if (!(ds->powcnt1 & 0x0004)) return 0;   // rendering engine off
    if (!g->frameValid)
    {
        render_frame(ds);
        g->frameValid = 1;
    }
    if (g->softPending)
    {
        // a GPU frame's pixels wanted here (software 2D, capture, replay): the
        // software render now, from the same job (its inputs have not changed)
        HDS_PROF_BEGIN(prof, HDS_PROF_GX_RASTER);
        render_pending(ds);
        HDS_PROF_END(prof);
    }
    if (g->rendering) worker_wait(g->worker, line + 1);
    return g->frame + line * 256;
}

const u32 *hds_gpu3d_line_ref(HdsDs *ds, int line)
{
    Gpu3d *g = G(ds);
    if (!g || !g->raster || !g->merge || line < 0 || line >= 192) return 0;
    if (!(ds->powcnt1 & 0x0004)) return 0;
    if (!g->frameValid)
    {
        render_frame(ds);
        g->frameValid = 1;
    }
    if (g->softPending) return g->frame + line * 256;   // pixels on demand (hds_gpu3d_line)
    if (g->rendering) worker_wait(g->worker, line + 1);
    return g->frame + line * 256;
}

void hds_gpu3d_need(HdsDs *ds, int line)
{
    Gpu3d *g = G(ds);
    if (!g || line < 0 || line >= 192) return;
    if (g->softPending)
    {
        HDS_PROF_BEGIN(prof, HDS_PROF_GX_RASTER);
        render_pending(ds);
        HDS_PROF_END(prof);
    }
    if (g->rendering) worker_wait(g->worker, line + 1);
}

// Engine A's line queued on the 2D worker (hds_gpu2d.cpp): hds_gpu3d_line's work on the emulation thread
// (render point, a GPU frame's software render) without the wait; *wait: the 2D worker waits for the line
// (hds_gpu3d_line_wait_async) before it reads the pixels.
const u32 *hds_gpu3d_line_async(HdsDs *ds, int line, int *wait)
{
    Gpu3d *g = G(ds);
    *wait = 0;
    if (!g || !g->raster || !g->merge || line < 0 || line >= 192) return 0;
    if (!(ds->powcnt1 & 0x0004)) return 0;
    if (!g->frameValid)
    {
        render_frame(ds);
        g->frameValid = 1;
    }
    if (g->softPending)
    {
        HDS_PROF_BEGIN(prof, HDS_PROF_GX_RASTER);
        render_pending(ds);
        HDS_PROF_END(prof);
    }
    *wait = g->rendering;
    return g->frame + line * 256;
}

// (2D worker) line `line` of the render is final. Its own handshake with the rasterizer threads
// (waitLine2 / progress2, the flags of worker_line), so the emulation thread's waits are untouched;
// lineDone is only cleared by worker_start, which waits for engine A's queued lines first.
// (Tried on the console, Zelda ST's two-screen 3D: the 2D worker drawing blocks of the render while it
// waits here, on the emulation thread's core: no gain, 22.2 / 23.0 / 22.3 against 22.1 / 23.2 / 22.2 ms.)
void hds_gpu3d_line_wait_async(HdsDs *ds, int line)
{
    Gpu3d *g = G(ds);
    GxWorker *w = g ? g->worker : 0;
    if (!w) return;
    if (!w->lineDone[line])
    {
        for (;;)
        {
            w->waitLine2 = line + 1;
            hds_sync();       // `waitLine2` before reading the flag
            if (w->lineDone[line]) break;
            hds_signal_wait(w->progress2);
        }
        w->waitLine2 = 0;
    }
    hds_lwsync();             // the flag before the line's pixels
}

int hds_gpu3d_help_step(HdsDs *ds)
{
    Gpu3d *g = G(ds);
    GxWorker *w = g ? g->worker : 0;
    if (!w || !g->rendering || !w->help || !w->mtReady) return 0;
    hds_lwsync();             // the flag before the set-up's data
    if (!hds_gx_mt_step(g->raster, &g->job, w->rtMain, &w->mt, g->frame, worker_line, w)) return 0;
    g->helpBlocks++;
    return 1;
}

const u32 *hds_ds_gpu3d_frame(HdsDs *ds, int *gpu)
{
    Gpu3d *g = G(ds);
    if (gpu) *gpu = 0;
    if (!g || !g->lastRendered || g->softPending) return 0;
    render_join(g);
    if (gpu) *gpu = g->gpuFrame;
    return g->frame;
}

void hds_ds_gpu3d_help_stats(HdsDs *ds, u32 *waits, u32 *blocks)
{
    Gpu3d *g = G(ds);
    *waits = g ? g->helpWaits : 0;
    *blocks = g ? g->helpBlocks : 0;
}

void hds_ds_gpu3d_spec_stats(HdsDs *ds, u32 *started, u32 *kept)
{
    Gpu3d *g = G(ds);
    *started = g ? g->specStarted : 0;
    *kept = g ? g->specKept : 0;
}

const HdsGxRenderIn *hds_ds_gpu3d_job(HdsDs *ds)
{
    Gpu3d *g = G(ds);
    if (!g) return 0;
    sink_join(ds);
    render_join(g);
    return &g->job;
}

int hds_gpu3d_gpu_frame(HdsDs *ds, int pixels)
{
    Gpu3d *g = G(ds);
    if (!g || !g->frameValid || !g->gpuFrame) return 0;
    sink_join(ds);
    if (g->gpuFrame) return 1;
    if (pixels) hds_gpu3d_need(ds, 191);   // taken, not drawn: the software render, whole
    return 0;
}

void hds_gpu3d_sync(HdsDs *ds)
{
    Gpu3d *g = G(ds);
    if (!g) return;
    sink_join(ds);
    if (g->softPending) render_pending(ds);   // what follows may need or change the frame
    render_join(g);
    geom_sync(ds);
}

void hds_gpu3d_geom_sync(HdsDs *ds)
{
    if (G(ds)) geom_sync(ds);
}

// Banks A-G used as texture image / palette memory (MST 3) are what the
// render reads: a VRAMCNT change taking a bank out of that use (it becomes
// writable) or into it waits for the render first.
static int tex_bank(int bank, u8 c)
{
    if (bank > 6 || !(c & 0x80)) return 0;
    return (bank < 2 ? (c & 3) : (c & 7)) == 3;
}

void hds_gpu3d_vramcnt(HdsDs *ds, int bank, u8 value)
{
    Gpu3d *g = G(ds);
    if (!g || (!g->rendering && !g->softPending && !g->spec)) return;
    if (tex_bank(bank, ds->vramcnt[bank]) || tex_bank(bank, value))
    {
        sink_join(ds);
        if (g->softPending) render_pending(ds);   // its textures are about to change: render now
        render_join(g);
        g->spec = 0;   // an early render's textures may differ from the render point's
    }
}

// The frame starting now is not drawn: an early render of it is given up.
void hds_gpu3d_skip(HdsDs *ds)
{
    Gpu3d *g = G(ds);
    if (!g || !g->spec) return;
    g->spec = 0;
    if (g->worker) g->worker->mt.abort = 1;
    render_join(g);
}

void hds_gpu3d_capture_set(HdsDs *ds)
{
    Gpu3d *g = G(ds);
    // the frame to render has not been rendered yet (between V-Blank and the render point, normally)
    if (g && !g->frameValid && !g->spec && !g->rendering) spec_start(ds);
}

void hds_gpu3d_vblank(HdsDs *ds)
{
    Gpu3d *g = G(ds);
    s64 t;
    if (!g) return;
    sink_join(ds);
    g->softPending = 0;   // a GPU frame's software render is no longer wanted
    render_join(g);   // the render's lists and frame change from here on
    t = now_master(ds);
    catch_up(ds, t);
    if (g->executing && g->swapWait)
    {
        // SWAP_BUFFERS: the new lists go to the rendering engine; its bits
        // apply to the polygons defined from now on
        geom_sync(ds);
        g->renderNpolys = g->geom.npolys;
        g->renderManual = (int)(g->geom.swapFlags & 1);
        g->geomBuf ^= 1;
        g->geom.polys = g->polyBuf[g->geomBuf];
        g->geom.verts = g->vertBuf[g->geomBuf];
        g->geom.npolys = 0;
        g->geom.nverts = 0;
        g->geom.swapFlags = g->swapParam & 3;
        g->swapWait = 0;
        g->engineTime = t;
        g->execEnd = t + 2 * 392;
    }
    g->frameValid = 0;   // next frame: rendered again
    g->spec = 0;
    spec_start(ds);
    after_io(ds, t);
}

int hds_gpu3d_fifo_below_half(HdsDs *ds)
{
    Gpu3d *g = G(ds);
    if (!g) return 1;
    catch_up(ds, now_master(ds));
    return g->qCount - g->pipe < 128;
}

void hds_gpu3d_irq_check(HdsDs *ds)
{
    if (G(ds)) irq_check(ds);
}

static u32 gxstat(HdsDs *ds)
{
    Gpu3d *g = G(ds);
    const HdsGxShadow *sh = &g->sh;   // (the engine's own fields: on the worker meanwhile)
    int f = fifo_level(g), raw = g->qCount - g->pipe;
    u32 v = 0;
    if (!ds->gxGeomPending && !hds_gx_shadow_same(sh, &g->geom)) shadow_mismatch(g);
    if (g->testsQueued > 0 || (g->executing && is_test(g->execCmd))) v |= 1;
    if (g->geom.boxResult) v |= 2;   // (a queued BOX_TEST is waited for first)
    v |= (u32)(sh->posSp & 31) << 8;
    v |= (u32)(sh->projSp & 1) << 13;
    if (g->executing && g->execCmd >= 0x11 && g->execCmd <= 0x14) v |= 1u << 14;
    if (sh->stackError) v |= 1u << 15;
    v |= (u32)f << 16;
    if (raw < 128) v |= 1u << 25;
    if (raw == 0) v |= 1u << 26;
    if (g->executing || g->qCount) v |= 1u << 27;
    v |= g->gxstatIrq << 30;
    return v;
}

static u32 read32(HdsDs *ds, u32 off)
{
    Gpu3d *g = G(ds);
    const HdsGxGeom *ge = &g->geom;
    if (off == 0x320) return 46;   // RDLINES_COUNT
    if (off == 0x600) return gxstat(ds);
    if (off == 0x604) return (u32)ge->npolys | ((u32)ge->nverts << 16);
    if (off >= 0x620 && off < 0x630) return (u32)ge->posResult[(off - 0x620) >> 2];
    if (off >= 0x630 && off < 0x638)
    {
        // 1.0.12 with a 4-bit sign (sign of bit 12)
        int i = (int)((off - 0x630) >> 1);
        u32 lo = (u32)(((s32)((u32)ge->vecResult[i] << 19)) >> 19) & 0xFFFF;
        u32 hi = i + 1 < 3 ? (u32)(((s32)((u32)ge->vecResult[i + 1] << 19)) >> 19) & 0xFFFF : 0;
        return lo | (hi << 16);
    }
    if (off >= 0x640 && off < 0x680) return (u32)hds_gx_clip((HdsGxGeom *)ge)[(off - 0x640) >> 2];
    if (off >= 0x680 && off < 0x6A4)
    {
        int i = (int)((off - 0x680) >> 2);
        return (u32)ge->vec[(i / 3) * 4 + (i % 3)];
    }
    return 0;   // write-only registers
}

u32 hds_gpu3d_io_read(HdsDs *ds, u32 addr, int size)
{
    u32 off = addr & 0xFFF, v;
    if (!G(ds)) return 0;
    catch_up(ds, now_master(ds));
    // the engine's results: after the queued commands (GXSTAT: only the BOX_TEST result)
    if (ds->gxGeomPending && off >= 0x600 && off < 0x6A4 && (off >= 0x604 || G(ds)->boxPending)) geom_sync(ds);
    if (off >= 0x630 && off < 0x638 && size == 2) return read32(ds, off) & 0xFFFF;
    v = read32(ds, off & ~3u);
    if (size == 4) return v;
    v >>= (off & 3) * 8;
    return size == 2 ? v & 0xFFFF : v & 0xFF;
}

// Fast timing (hds_ds_set_gx_instant), words written by the CPU: one entry of
// command `cmd` (a GXFIFO parameter, or a command port write). Commands take no
// time, so the queue only ever holds the earlier parameters of the command
// being collected; the last one sends the command straight to the geometry
// engine (as fifo_direct does for DMA runs) instead of going through the FIFO
// entries, the timing and the catch-ups. 0: not this case (SWAP_BUFFERS and
// test commands, a swap waiting for V-Blank, anything else queued), nothing
// changed: the general path takes the word.
static int entry_direct(HdsDs *ds, Gpu3d *g, int cmd, u32 v)
{
    int np = hds_gx_cmd_params_fast(cmd), need = np > 0 ? np : 1, i, have = g->qCount;
    u32 params[32];
    if (g->swapWait || cmd == 0x50 || is_test(cmd) || have + 1 > need) return 0;
    for (i = 0; i < have; i++)
    {
        const GxEntry *e = &g->q[(g->qHead + i) & (QCAP - 1)];
        if (e->cmd != cmd) return 0;
        params[i] = e->param;
    }
    if (have + 1 < need)
    {
        push(g, cmd, v);
        return 1;
    }
    params[need - 1] = v;
    g->qHead = (g->qHead + have) & (QCAP - 1);
    g->qCount = 0;
    g->pipe = 0;
    g->pushed++;
    if ((cmd >= 0x10 && cmd <= 0x14) || cmd == 0x29 || cmd == 0x40) hds_gx_shadow_exec(&g->sh, cmd, params);
    {
        HDS_PROF_BEGIN(prof, HDS_PROF_GX_GEOM);
        if (!geom_post(ds, g, cmd, params, need))
        {
            hds_gx_geom_exec(&g->geom, cmd, params);
            set_overflow(ds);
        }
        HDS_PROF_END(prof);
    }
    return 1;
}

// A word written to GXFIFO, the same way (write_fifo's decoding). 0: the
// general path takes it (nothing changed).
static int fifo_word_direct(HdsDs *ds, Gpu3d *g, u32 v)
{
    if (g->paramsLeft > 0)
    {
        if (!entry_direct(ds, g, g->curCmd, v)) return 0;
        if (--g->paramsLeft) return 1;
    }
    else
    {
        if (g->swapWait) return 0;
        g->packed = v;
        g->packedLeft = 4;
    }
    while (g->packedLeft > 0)
    {
        int cmd = (int)(g->packed & 0xFF), n = hds_gx_cmd_params_fast(cmd);
        g->packed >>= 8;
        g->packedLeft--;
        if (cmd == 0 || n < 0) continue;
        if (n == 0)
        {
            if (!entry_direct(ds, g, cmd, 0)) write_entry(ds, cmd, 0);
            continue;
        }
        g->curCmd = cmd;
        g->paramsLeft = n;
        return 1;
    }
    return 1;
}

// entry_direct for hds_gpu3d_fifo_word_instant: the same decisions and effects, the complete command's words
// going from the queue to the worker's ring without a copy on the stack. 0: not taken (nothing changed).
static HDS_INLINE int entry_instant(HdsDs *ds, Gpu3d *g, GeomWorker *w, int cmd, u32 v)
{
    u32 d = s_dk[cmd & 0xFF], need = (d & 0xFF) ? (d & 0xFF) : 1, have = (u32)g->qCount, i, pos;
    if (d & (DK_SKIP | DK_STOP | DK_SHADOW)) return 0;   // (shadow commands: the general way follows them)
    if (have + 1 > need) return 0;
    for (i = 0; i < have; i++)
        if (g->q[(g->qHead + (int)i) & (QCAP - 1)].cmd != cmd) return 0;
    if (have + 1 < need)
    {
        push(g, cmd, v);
        return 1;
    }
    if (GEOM_RING - (w->wpos - w->doneSeen) < need + 1)
    {
        w->doneSeen = w->done;
        if (GEOM_RING - (w->wpos - w->doneSeen) < need + 1) return 0;   // (the general way waits)
    }
    pos = w->wpos;
    w->ring[pos & (GEOM_RING - 1)] = (u32)cmd | (need << 8);
    for (i = 0; i < have; i++) w->ring[(pos + 1 + i) & (GEOM_RING - 1)] = g->q[(g->qHead + (int)i) & (QCAP - 1)].param;
    w->ring[(pos + 1 + have) & (GEOM_RING - 1)] = v;   // (a command without parameters: the word written, unused)
    pos += 1 + need;
    w->wpos = pos;
    ds->gxGeomPending = 1;
    if (pos - w->posted >= GEOM_PUBLISH)
    {
        gw_publish(w);
        hds_sync();                         // the count before reading `sleeping`
        if (w->sleeping) hds_signal_post(w->start);
    }
    g->qHead = (g->qHead + (int)have) & (QCAP - 1);
    g->qCount = 0;
    g->pipe = 0;
    g->pushed++;
    return 1;
}

int hds_gpu3d_fifo_word_instant(HdsDs *ds, u32 off, u32 v)
{
    // hds_gpu3d_io_write's direct branch (fifo_word_direct / entry_direct / geom_post, then its after_io part)
    // with the worker's ring, in one function: each call of that chain saves and reloads registers, which costs
    // load-hit-stores on Xenon. Declined before anything changes: no worker, a SWAP_BUFFERS wait, an ARM7 DMA
    // to GXFIFO running, a packed command word, an unknown port, the cases entry_instant declines.
    Gpu3d *g = G(ds);
    GeomWorker *w;
    if (!g || !ds->gxWordFast || !ds->gxInstant || hds_prof_active > 1 || !(ds->powcnt1 & 0x0008) || !ds->gxGeomThread)
        return 0;
    w = g->gw;
    if (!w || g->swapWait || dma7_active(ds)) return 0;
    if (!s_dkReady) dk_init();
    if (off < 0x440)
    {
        if (g->paramsLeft <= 0) return 0;
        if (!entry_instant(ds, g, w, g->curCmd, v)) return 0;
        if (!--g->paramsLeft)
        {
            // fifo_word_direct's rest: the next commands of the packed word
            while (g->packedLeft > 0)
            {
                int cmd = (int)(g->packed & 0xFF), n = hds_gx_cmd_params_fast(cmd);
                g->packed >>= 8;
                g->packedLeft--;
                if (cmd == 0 || n < 0) continue;
                if (n == 0)
                {
                    if (!entry_direct(ds, g, cmd, 0)) write_entry(ds, cmd, 0);
                    continue;
                }
                g->curCmd = cmd;
                g->paramsLeft = n;
                break;
            }
        }
    }
    else
    {
        int cmd = 0x10 + (int)((off - 0x440) >> 2);
        if (off >= 0x600) return 0;
        if (!entry_instant(ds, g, w, cmd, v)) return 0;
    }
    // after_io, for an engine that is never busy (its ARM7 DMA part: none was running above, and nothing here
    // starts one)
    if (g->gxstatIrq || (ds->io9.iflags & HDS_IRQ_GXFIFO)) irq_check(ds);
    return 1;
}

void hds_gpu3d_io_write(HdsDs *ds, u32 addr, u32 value, int size)
{
    Gpu3d *g = G(ds);
    u32 off = addr & 0xFFF;
    s64 t;
    if (!g) return;
    t = now_master(ds);
    if (off >= 0x400 && off < 0x600)
    {
        if (!(ds->powcnt1 & 0x0008)) return;   // geometry engine off: writes ignored
        {
            HDS_PROF_BEGIN_DETAIL(prof, HDS_PROF_GX_FIFO);
            int direct = 0;
            if (ds->gxInstant)
            {
                if (off < 0x440) direct = fifo_word_direct(ds, g, value);
                else
                {
                    int cmd = 0x10 + (int)((off - 0x440) >> 2);
                    if (hds_gx_cmd_params_fast(cmd) < 0 || cmd == 0) direct = 1;   // no such command: ignored
                    else direct = entry_direct(ds, g, cmd, value);
                }
            }
            if (direct)
            {
                // after_io, for an engine that is never busy
                if (g->gxstatIrq || (ds->io9.iflags & HDS_IRQ_GXFIFO)) irq_check(ds);
                if (dma7_active(ds))
                {
                    g->dmaCheck = 1;
                    if (!g->inEvent) schedule(ds, t);
                }
                HDS_PROF_END(prof);
                return;
            }
            if (off < 0x440) write_fifo(ds, value);
            else
            {
                int cmd = 0x10 + (int)((off - 0x440) >> 2);
                if (hds_gx_cmd_params_fast(cmd) >= 0 && cmd != 0) write_entry(ds, cmd, value);
            }
            after_io(ds, now_master(ds));
            HDS_PROF_END(prof);
        }
        return;
    }
    if (off >= 0x600 && off < 0x604)
    {
        u32 v = size == 4 ? value : size == 2 ? value << ((off & 2) * 8) : value << ((off & 3) * 8);
        u32 mask = size == 4 ? 0xFFFFFFFFu : size == 2 ? 0xFFFFu << ((off & 2) * 8) : 0xFFu << ((off & 3) * 8);
        catch_up(ds, t);
        if ((mask & 0x8000) && (v & 0x8000))
        {
            // acknowledge the stack error; resets the projection (and texture) stack pointer
            geom_sync(ds);
            g->geom.stackError = 0;
            g->geom.projSp = 0;
            g->geom.texSp = 0;
            g->sh.stackError = 0;
            g->sh.projSp = 0;
            g->sh.texSp = 0;
        }
        if (mask & 0xC0000000u) ds->gxIrqMode = g->gxstatIrq = (v >> 30) & 3;
        after_io(ds, t);
        return;
    }
    if (off == 0x610 || off == 0x611)
    {
        geom_sync(ds);   // the engine's own field
        if (size == 1)
        {
            u16 d = g->geom.dot1Depth;
            d = (u16)(off == 0x610 ? (d & 0xFF00) | (value & 0xFF) : (d & 0xFF) | ((value & 0xFF) << 8));
            g->geom.dot1Depth = (u16)(d & 0x7FFF);
        }
        else
            g->geom.dot1Depth = (u16)(value & 0x7FFF);
        return;
    }
    if (off >= 0x320 && off < 0x400)
    {
        u32 o = off - 0x320;
        if (size == 4) hds_store_le32(ds->io3d + o, value);
        else if (size == 2) hds_store_le16(ds->io3d + o, (u16)value);
        else ds->io3d[o] = (u8)value;
    }
}

// ---------------------------------------------------------------------------
// Save state. Polygon / vertex RAM: the geometry side up to its counts (and
// the shared strip vertices, which a strip continued after SWAP_BUFFERS
// reads from the stale buffer), the rendering side up to its polygon count
// and the highest vertex those polygons use. The queue is saved in order
// from its head. The rendered frame is saved when it is valid (it is not at
// frame boundaries: rendering happens at the first line request after the
// V-Blank start).

static u32 used_verts(const HdsGxPoly *p, int n)
{
    u32 m = 0;
    int i, k;
    for (i = 0; i < n; i++)
        for (k = 0; k < p[i].nv && k < HDS_GX_POLY_MAXV; k++)
            if ((u32)p[i].v[k] + 1 > m) m = (u32)p[i].v[k] + 1;
    return m;
}

void hds_gpu3d_state(HdsStateIO *io, HdsDs *ds)
{
    Gpu3d *g = G(ds);
    HdsGxGeom *ge = &g->geom;
    u32 gp, gv, rp, rv, qn, i;
    int gb;
    hds_gpu2d_sync_a(ds);   // engine A's queued lines read the frame
    sink_join(ds);
    render_join(g);   // the frame is complete and the buffers are free
    geom_sync(ds);    // the queued commands have executed
    gb = g->geomBuf;
    hds_sio_marker(io, "3D  ");
    hds_sio_range(io, &gb, 0, 1);
    hds_gx_geom_state(io, ge);
    // geometry-side buffers
    gp = (u32)ge->npolys;
    gv = (u32)ge->nverts;
    if (io->mode == HDS_SIO_SAVE)
    {
        if ((u32)(ge->shared[0] + 1) > gv) gv = (u32)(ge->shared[0] + 1);
        if ((u32)(ge->shared[1] + 1) > gv) gv = (u32)(ge->shared[1] + 1);
    }
    hds_sio_count(io, &gp, HDS_GX_MAX_POLYS);
    hds_sio_count(io, &gv, HDS_GX_MAX_VERTS);
    {
        u32 nv = (u32)ge->nverts;
        hds_sio_count(io, &nv, HDS_GX_MAX_VERTS);
        if (hds_sio_loading(io))
        {
            g->geomBuf = gb;
            ge->polys = g->polyBuf[gb];
            ge->verts = g->vertBuf[gb];
            ge->npolys = (int)gp;
            ge->nverts = (int)nv;
        }
    }
    hds_gx_polys_state(io, g->polyBuf[hds_sio_loading(io) ? gb : g->geomBuf], gp);
    hds_gx_verts_state(io, g->vertBuf[hds_sio_loading(io) ? gb : g->geomBuf], gv);
    // rendering-side buffers
    rp = (u32)g->renderNpolys;
    rv = io->mode == HDS_SIO_SAVE ? used_verts(g->polyBuf[g->geomBuf ^ 1], g->renderNpolys) : 0;
    hds_sio_count(io, &rp, HDS_GX_MAX_POLYS);
    hds_sio_count(io, &rv, HDS_GX_MAX_VERTS);
    if (hds_sio_loading(io)) g->renderNpolys = (int)rp;
    hds_gx_polys_state(io, g->polyBuf[(hds_sio_loading(io) ? gb : g->geomBuf) ^ 1], rp);
    hds_gx_verts_state(io, g->vertBuf[(hds_sio_loading(io) ? gb : g->geomBuf) ^ 1], rv);
    hds_sio_int(io, &g->renderManual);
    // FIFO / PIPE
    qn = (u32)g->qCount;
    hds_sio_count(io, &qn, QCAP);
    for (i = 0; i < qn; i++)
    {
        GxEntry tmp, *e = &tmp;
        if (io->mode == HDS_SIO_SAVE) e = &g->q[(g->qHead + (int)i) % QCAP];
        else if (io->mode == HDS_SIO_LOAD) e = &g->q[i];
        hds_sio_u8(io, &e->cmd);
        hds_sio_u32(io, &e->param);
    }
    if (hds_sio_loading(io))
    {
        g->qHead = 0;
        g->qCount = (int)qn;
    }
    hds_sio_range(io, &g->pipe, 0, 4);
    hds_sio_range(io, &g->testsQueued, 0, QCAP);
    hds_sio_u32(io, &g->packed);
    hds_sio_range(io, &g->packedLeft, 0, 4);
    hds_sio_range(io, &g->curCmd, 0, 255);
    hds_sio_range(io, &g->paramsLeft, 0, 32);
    hds_sio_u32(io, &g->pushed);
    // engine timing
    hds_sio_int(io, &g->executing);
    hds_sio_int(io, &g->swapWait);
    hds_sio_range(io, &g->execCmd, 0, 255);
    hds_sio_s64(io, &g->execEnd);
    hds_sio_s64(io, &g->engineTime);
    hds_sio_u32(io, &g->swapParam);
    hds_sio_u32(io, &g->gxstatIrq);
    ds->gxIrqMode = g->gxstatIrq;
    hds_sio_int(io, &g->dmaCheck);
    hds_sio_int(io, &g->inEvent);
    // rendered frame cache
    {
        u32 valid = g->frameValid ? 1u : 0u;
        hds_sio_count(io, &valid, 1);
        if (valid) hds_sio_words(io, g->frame, 256 * 192);
        if (hds_sio_loading(io)) { g->frameValid = (int)valid; g->spec = 0; }
    }
    if (hds_sio_loading(io)) hds_gx_shadow_from(&g->sh, ge);
}

// ---------------------------------------------------------------------------
// Rasterizer micro-benchmark (hds_gpu.h): the next frame's render input copied
// whole (polygons, vertices, texture slots), then rendered on 1, 2 and 3
// threads of the worker roles (pinned as the real workers, idle meanwhile).
// A diagnostic, outside the machine state.

struct BenchCopy
{
    int armed, ready;
    HdsGxRenderIn in;
    HdsGxPoly *polys;
    HdsGxVertex *verts;
    u8 *tex;                  // 4 image slots then 6 palette slots
};

struct BenchThread
{
    HdsThread *th;
    HdsSignal *go, *done;
    HdsGxRasterThread *rt;
    int index;
};

static BenchCopy s_bench;
static struct
{
    HdsGxRaster *ras;
    HdsGxMt mt;
    u32 *out;
    int threads;
    volatile int quit;
    BenchThread t[3];
} s_bt;

static void bench_capture(const HdsGxRenderIn *in)
{
    BenchCopy *b = &s_bench;
    int i;
    if (!b->armed) return;
    b->armed = 0;
    if (!b->polys) b->polys = (HdsGxPoly *)malloc(HDS_GX_MAX_POLYS * sizeof(HdsGxPoly));
    if (!b->verts) b->verts = (HdsGxVertex *)malloc(HDS_GX_MAX_VERTS * sizeof(HdsGxVertex));
    if (!b->tex) b->tex = (u8 *)malloc(4 * 0x20000 + 6 * 0x4000);
    if (!b->polys || !b->verts || !b->tex) return;
    b->in = *in;
    memcpy(b->polys, in->polys, (size_t)in->npolys * sizeof(HdsGxPoly));
    memcpy(b->verts, in->verts, HDS_GX_MAX_VERTS * sizeof(HdsGxVertex));
    b->in.polys = b->polys;
    b->in.verts = b->verts;
    for (i = 0; i < 4; i++)
        if (in->texImage[i])
        {
            memcpy(b->tex + i * 0x20000, in->texImage[i], 0x20000);
            b->in.texImage[i] = b->tex + i * 0x20000;
        }
    for (i = 0; i < 6; i++)
        if (in->texPal[i])
        {
            memcpy(b->tex + 0x80000 + i * 0x4000, in->texPal[i], 0x4000);
            b->in.texPal[i] = b->tex + 0x80000 + i * 0x4000;
        }
    b->ready = 1;
}

static void bench_thread(void *arg)
{
    BenchThread *t = (BenchThread *)arg;
    for (;;)
    {
        hds_signal_wait(t->go);
        if (s_bt.quit) return;
        if (s_bt.threads == 1)
            hds_gx_render(s_bt.ras, &s_bench.in, s_bt.out);
        else
        {
            if (t->index == 0)
            {
                int i;
                hds_gx_mt_setup(s_bt.ras, &s_bench.in, &s_bt.mt);
                for (i = 1; i < s_bt.threads; i++) hds_signal_post(s_bt.t[i].go);
            }
            hds_gx_mt_run(s_bt.ras, &s_bench.in, t->rt, &s_bt.mt, t->index, s_bt.threads, s_bt.out, 0, 0);
        }
        hds_signal_post(t->done);
    }
}

void hds_gpu3d_bench_arm(HdsDs *ds)
{
    (void)ds;
    s_bench.armed = 1;
    s_bench.ready = 0;
}

void hds_gpu3d_bench_run(HdsDs *ds, int reps)
{
    static const int roles[3] = { HDS_THREAD_ROLE_GX3D, HDS_THREAD_ROLE_GX3D_B, HDS_THREAD_ROLE_GX3D_C };
    u64 freq = hds_prof_frequency(), best[4] = { 0, 0, 0, 0 };
    u32 *ref = 0;
    int n, k, r, made = 0, same[4] = { 1, 1, 1, 1 };
    (void)ds;
    if (!s_bench.ready) { HDS_WARN("[gxbench] no frame captured (3D off?)"); return; }
    if (!hds_prof_clock() || !freq) { HDS_WARN("[gxbench] no clock"); return; }
    if (reps < 1) reps = 1;
    memset(&s_bt, 0, sizeof(s_bt));
    s_bt.ras = hds_gx_raster_create();
    s_bt.out = (u32 *)malloc(256 * 192 * 4);
    ref = (u32 *)malloc(256 * 192 * 4);
    for (k = 0; k < 3 && s_bt.ras && s_bt.out && ref && hds_thread_available(); k++)
    {
        BenchThread *t = &s_bt.t[k];
        t->index = k;
        t->go = hds_signal_create();
        t->done = hds_signal_create();
        t->rt = hds_gx_raster_thread_create();
        if (!t->go || !t->done || !t->rt) break;
        t->th = hds_thread_create(bench_thread, t, roles[k]);
        if (!t->th) break;
        made++;
    }
    for (n = 1; n <= made; n++)
    {
        best[n] = ~0ull;
        s_bt.threads = n;
        for (r = 0; r < reps; r++)
        {
            u64 t0 = hds_prof_clock(), t;
            hds_signal_post(s_bt.t[0].go);   // a full barrier
            for (k = 0; k < n; k++) hds_signal_wait(s_bt.t[k].done);
            t = hds_prof_clock() - t0;
            if (t < best[n]) best[n] = t;
            if (n == 1 && r == 0) memcpy(ref, s_bt.out, 256 * 192 * 4);
            else if (memcmp(ref, s_bt.out, 256 * 192 * 4)) same[n] = 0;
        }
    }
    if (made)
    {
        // one more single-thread render with the rasterizer's statistics
        static HdsGxStats st;
        double ms = 1000.0 / (double)freq;
        memset(&st, 0, sizeof(st));
        hds_gx_stats = &st;
        s_bt.threads = 1;
        hds_signal_post(s_bt.t[0].go);
        hds_signal_wait(s_bt.t[0].done);
        hds_gx_stats = 0;
        HDS_INFO("[gxbench] 1 thread: setup %.2f ms, line lists %.2f ms, drawing %.2f ms, final passes %.2f ms | %u polygon lines, "
                 "%u pixels tested (%u in the fast loop), %u shaded (%.0f ns a polygon line + pixel, drawing)",
                 st.setup * ms, st.merge * ms, st.draw * ms, st.finish * ms, (u32)st.polyLines, (u32)st.tested, (u32)st.fastTested, (u32)st.shaded,
                 st.draw * 1e6 * ms / (double)(st.polyLines + st.tested + 1));
        // the rasterizer's fast paths one by one (hds_gx_raster_fast masks), single thread
        {
            static const int masks[9] = { 0, 1, 3, 7, 15, 31, 63, 127, HDS_GX_RASTER_FAST_ALL };
            const int saved = hds_gx_raster_fast, mreps = reps < 6 ? reps : 6;
            double mt[9];
            int m, diff = 0;
            for (m = 0; m < 9; m++)
            {
                u64 b = ~0ull;
                hds_gx_raster_fast = masks[m];
                for (r = 0; r < mreps; r++)
                {
                    u64 t0 = hds_prof_clock(), t;
                    hds_signal_post(s_bt.t[0].go);
                    hds_signal_wait(s_bt.t[0].done);
                    t = hds_prof_clock() - t0;
                    if (t < b) b = t;
                    if (memcmp(ref, s_bt.out, 256 * 192 * 4)) diff = 1;
                }
                mt[m] = (double)b * ms;
            }
            hds_gx_raster_fast = saved;
            HDS_INFO("[gxbench] fast paths, 1 thread, best of %d: none %.2f ms, inside loops %.2f, + edge parts %.2f, + under edges %.2f, "
                     "+ blend %.2f, + fog %.2f, + shadows %.2f, + edge attributes %.2f, + edge writes %.2f%s", mreps, mt[0], mt[1], mt[2], mt[3], mt[4], mt[5], mt[6], mt[7], mt[8], diff ? " (OUTPUT DIFFERS)" : " (same output)");
        }
    }
    s_bt.quit = 1;
    for (k = 0; k < 3; k++)
    {
        BenchThread *t = &s_bt.t[k];
        if (t->th)
        {
            hds_signal_post(t->go);
            hds_thread_join(t->th);
        }
        if (t->go) hds_signal_destroy(t->go);
        if (t->done) hds_signal_destroy(t->done);
        hds_gx_raster_thread_destroy(t->rt);
    }
    if (made)
        HDS_INFO("[gxbench] %d polygons, disp3dcnt %04x, best of %d: 1 thread %.2f ms, 2 threads %.2f ms%s, 3 threads %.2f ms%s",
                 s_bench.in.npolys, s_bench.in.regs.disp3dcnt, reps, best[1] * 1000.0 / (double)freq,
                 best[2] * 1000.0 / (double)freq, made < 2 ? " (no thread)" : same[2] ? " (same output)" : " (OUTPUT DIFFERS)",
                 best[3] * 1000.0 / (double)freq, made < 3 ? " (no thread)" : same[3] ? " (same output)" : " (OUTPUT DIFFERS)");
    else
        HDS_WARN("[gxbench] no thread could be created");
    hds_gx_raster_destroy(s_bt.ras);
    free(s_bt.out);
    free(ref);
    s_bt.ras = 0;
    s_bt.out = 0;
}

// Diagnostic (hdstest --dump-video FRAME): the last render job's registers and
// its first polygons (attributes, texture, screen vertices).
void hds_gpu3d_debug_dump(HdsDs *ds)
{
    Gpu3d *g = G(ds);
    const HdsGxRenderIn *in;
    int rb, i, k;
    if (!g) return;
    hds_gpu3d_sync(ds);
    in = &g->job;
    rb = g->geomBuf ^ 1;
    HDS_INFO("[video] 3D: %d polygons rendered (manual sort %d), DISP3DCNT %04x, alpha ref %d, clear colour %08x depth %04x, "
             "texture slots %d%d%d%d, palette slots %d%d%d%d%d%d",
             g->renderNpolys, g->renderManual, in->regs.disp3dcnt, in->regs.alphaRef, (unsigned)in->regs.clearColor, in->regs.clearDepth,
             in->texImage[0] != 0, in->texImage[1] != 0, in->texImage[2] != 0, in->texImage[3] != 0, in->texPal[0] != 0,
             in->texPal[1] != 0, in->texPal[2] != 0, in->texPal[3] != 0, in->texPal[4] != 0, in->texPal[5] != 0);
    // the first polygon of each (attributes, texture, palette) combination, 24 at most
    {
    int shown = 0;
    for (i = 0; i < g->renderNpolys && shown < 24; i++)
    {
        const HdsGxPoly *p = &g->polyBuf[rb][i];
        char text[256];
        int len = 0, same = 0, count = 0;
        for (k = 0; k < g->renderNpolys; k++)
        {
            const HdsGxPoly *o = &g->polyBuf[rb][k];
            if (o->attr == p->attr && o->tex == p->tex && o->pltt == p->pltt)
            {
                if (k < i) same = 1;
                count++;
            }
        }
        if (same) continue;
        shown++;
        for (k = 0; k < p->nv && len < 200; k++)
        {
            const HdsGxVertex *v = &g->vertBuf[rb][p->v[k]];
            len += sprintf(text + len, " (%d,%d z %x rgb %d %d %d st %d %d)", (int)v->sx, (int)v->sy, (unsigned)v->depth,
                           (int)v->r >> 3, (int)v->g >> 3, (int)v->b >> 3, (int)v->s >> 4, (int)v->t >> 4);
        }
        HDS_INFO("[video]   polygon %3d (%d alike, %d vertices): attr %08x tex %08x pltt %04x front %d%s:%s", i, count, p->nv, (unsigned)p->attr,
                 (unsigned)p->tex, (unsigned)p->pltt, p->front, p->wbuffer ? " w-buffer" : "", text);
    }
    }
}
