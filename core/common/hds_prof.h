// HarissaDS - section profiler: where each frame's wall time goes, cheap
// enough for the console. Off by default; when off, a section boundary costs
// one test of a global flag.
//
// Model: exactly one section is current at any time (exclusive time). A
// boundary reads the clock, adds the time since the previous boundary to the
// current section, and makes another section current; the macros below give
// the section back at the end of a block. So nested sections (a DMA started
// by the ARM9, the 2D line drawn from an event, the 3D wait inside the 2D)
// are charged to the innermost one, and the sections always add up to the
// wall time between two reports. Time outside any section is HDS_PROF_OTHER
// (the player's untracked work); inside hds_ds_run_frame the base section is
// HDS_PROF_SCHED (the slice loop, event dispatch, timers, IPC, cart, ...).
//
// Single-threaded: only the emulation thread may call it (the 3D worker
// thread does not; the main thread's wait for it is HDS_PROF_GX_RASTER).
// The clock is the platform's (hds_prof_set_clock): the core has no
// platform headers.
#ifndef HDS_PROF_H
#define HDS_PROF_H

#include "hds_types.h"

enum
{
    HDS_PROF_OTHER = 0,     // the player, untracked (input, menus, UI calls, trace, ...)
    HDS_PROF_SCHED,         // in hds_ds_run_frame, not in a section below
    HDS_PROF_ARM9,          // ARM9 run (interpreter or generated code)
    HDS_PROF_ARM7,          // ARM7 run
    HDS_PROF_2D_A,          // 2D engine A: one line (BGs, OBJs, compositing, capture, output)
    HDS_PROF_2D_B,          // 2D engine B
    HDS_PROF_GX_GEOM,       // 3D geometry commands (FIFO execution)
    HDS_PROF_GX_RASTER,     // 3D rasterizer: synchronous render, or the wait for the worker
    HDS_PROF_SPU,           // sound: one output sample (channels, capture, mixer)
    HDS_PROF_DMA,           // DMA transfers
    HDS_PROF_HOST_TEXTURE,  // player: screens to textures
    HDS_PROF_HOST_PRESENT,  // player: drawing and Present
    HDS_PROF_HOST_AUDIO,    // player: sound hand-off
    HDS_PROF_HOST_WAIT,     // player: pacing wait
    HDS_PROF_HOST_GPU2D,    // player: GPU 2D path (uploads, line tables, OBJ quads, its draws and checks)
    HDS_PROF_HOST_GPU3D,    // player: GPU 3D renderer (vertices, textures, its draws)
    // detail level (hds_prof_enable(2)): parts of the sections above, charged here instead
    HDS_PROF_GX_FIFO,       // 3D command FIFO: writes (CPU or DMA) and the engine's timing events
    HDS_PROF_2D_BG,         // 2D: BG layers (both engines)
    HDS_PROF_2D_OBJ,        // 2D: OBJ lines (both engines)
    // another thread's busy time (not part of the total): added with hds_prof_add
    HDS_PROF_2D_B_THREAD,   // 2D engine B on its worker thread (hds_ds_set_gx2d_thread)
    HDS_PROF_GX_GEOM_THREAD, // 3D geometry commands on their worker thread (hds_ds_set_gx_geom_thread)
    // level 3 (hds_prof_enable(3)): finer parts of the 2D line (engines on the
    // emulation thread only: engine B's worker is not broken down) and of the scheduler
    HDS_PROF_2D_VRAM,       // 2D: VRAM page views (resolve_vram)
    HDS_PROF_2D_TEXT,       // 2D: text BGs
    HDS_PROF_2D_AFFINE,     // 2D: affine BGs (8-bit map)
    HDS_PROF_2D_EXT,        // 2D: extended affine BGs, 16-bit map tiles
    HDS_PROF_2D_BITMAP,     // 2D: extended bitmaps and the large bitmap
    HDS_PROF_2D_3DBG,       // 2D: the 3D layer copy (its wait for the 3D worker is gxRaster)
    HDS_PROF_2D_WIN,        // 2D: window masks
    HDS_PROF_2D_COMP,       // 2D: compositing pixel loop (layer choice and colour effects)
    HDS_PROF_2D_OUT,        // 2D: master brightness and the copy to ds->screen
    HDS_PROF_EV_LINE,       // scheduler: line and H-Blank events (their 2D work excluded)
    HDS_PROF_EV_TIMER,      // scheduler: timer events
    HDS_PROF_EV_OTHER,      // scheduler: cart, SPI, maths and other small events
    HDS_PROF_ARM9_IO,       // ARM9: I/O accesses (4xxxxxxh) through the bus callbacks (their own sections excluded)
    HDS_PROF_ARM9_MEM,      // ARM9: other bus callback accesses (slow paths of RAM / VRAM / palette ...)
    HDS_PROF_GX_EVENT,      // prof=3: the 3D engine's timing events (out of gxFifo)
    HDS_PROF_GX_BURST,      // prof=3: DMA bursts to GXFIFO (out of gxFifo; gxFifo keeps the I/O write path)
    HDS_PROF_GX_WAIT_SYNC,  // main thread blocked on the geometry worker: a register / state needs its results
    HDS_PROF_GX_WAIT_FULL,  // main thread blocked on the geometry worker: its command ring is full
    HDS_PROF_SELF,          // the profiler itself: its calibrated cost per switch, taken out of the sections
    HDS_PROF_COUNT
};

#ifdef __cplusplus
extern "C" {
#endif

typedef u64 (*HdsProfClock)(void);

extern int hds_prof_active;   // read by the macros only: 0 off, 1 on, 2 with the detail sections

// The time source and its frequency (ticks per second). Needed before enabling.
void hds_prof_set_clock(HdsProfClock clock, u64 ticksPerSecond);
// Xbox 360: the clock is the timebase (mftb), read inline, whatever the callback
// (main.cpp's is __mftb too). A clock read from *time instead (unit tests).
void hds_prof_set_manual_clock(const u64 *time, u64 ticksPerSecond);
// 0 off, 1 on, 2 on with the detail sections; turning it on clears the
// totals. The current section becomes HDS_PROF_OTHER.
void hds_prof_enable(int level);
// Makes `section` current (time so far goes to the previous one); returns
// the previous one. Callers use the macros.
int hds_prof_switch(int section);
// Marks the end of a frame (counts frames for the averages).
void hds_prof_frame(void);
// The clock now (0 when off), usable from any thread; hds_prof_add (emulation
// thread only) adds another thread's measured time to a section.
u64 hds_prof_now(void);
void hds_prof_add(int section, u64 ticks);
// The clock whether the profiler is on or not (0 without a clock), and its frequency.
u64 hds_prof_clock(void);
u64 hds_prof_frequency(void);
// The calibrated cost of one section switch (clock ticks, 16.16 fixed point; hds_prof_enable).
u64 hds_prof_switch_cost16(void);

struct HdsProfStats
{
    u32 frames;                     // frames since the last reset
    u64 ticks[HDS_PROF_COUNT];      // time per section
    u32 entries[HDS_PROF_COUNT];    // times each section was made current
    u64 ticksPerSecond;
};
// The totals since the last reset (time up to now included); reset != 0 clears them.
void hds_prof_get(HdsProfStats *out, int reset);
// Short section name ("arm9", "2dA", ...).
const char *hds_prof_name(int section);
// One log line: "N frames, T ms/frame | arm9 x.xx | arm7 x.xx | ...", the
// average ms per frame of each section with time (sections under 0.005 ms
// left out), from `s`. Returns the length written.
int hds_prof_format(const HdsProfStats *s, char *buf, int size);

#ifdef __cplusplus
}
#endif

// A section for the rest of the enclosing block, ended by HDS_PROF_END(var)
// on every way out of it.
#define HDS_PROF_BEGIN(var, section) int var = hds_prof_active ? hds_prof_switch(section) : -1
#define HDS_PROF_END(var) do { if (var >= 0) hds_prof_switch(var); } while (0)
// A detail section (level 2 only), ended by HDS_PROF_END.
#define HDS_PROF_BEGIN_DETAIL(var, section) int var = hds_prof_active > 1 ? hds_prof_switch(section) : -1
// A level-3 section, ended by HDS_PROF_END.
#define HDS_PROF_BEGIN_L3(var, section) int var = hds_prof_active > 2 ? hds_prof_switch(section) : -1

#endif
