// HarissaDS - interfaces between the system and the video units.
//
// 2D engines (hds_gpu2d.cpp): the system calls hds_gpu2d_line() once per
// scanline, at the ARM9-side H-Blank of that line (0-191), and
// hds_gpu2d_vblank() at the start of line 192. The 2D unit writes the final
// pixels of both screens to ds->screen (6-bit RGB, see hds_ds.h), taking
// POWCNT1 bit 15 (which engine shows on the top screen) and master
// brightness into account, and performs display capture.
//
// 3D engine (hds_gpu3d.cpp, phase 4): the 2D unit asks for the 3D picture
// of a line when engine A shows 3D as BG0 (DISPCNT bit 3). Pixel format of
// the returned 256 entries: bits 0-5 R, 6-11 G, 12-17 B (6-bit), bits 18-22
// alpha (0-31); a pixel with alpha 0 is transparent (no polygon there; the
// rear plane counts as a polygon only if its alpha is nonzero). NULL means
// "no 3D picture" (3D disabled or not implemented yet): BG0 is then transparent.
#ifndef HDS_GPU_H
#define HDS_GPU_H

#include "hds_ds.h"

#define HDS_3D_R(p) ((p) & 63)
#define HDS_3D_G(p) (((p) >> 6) & 63)
#define HDS_3D_B(p) (((p) >> 12) & 63)
#define HDS_3D_A(p) (((p) >> 18) & 31)

void hds_gpu2d_reset(HdsDs *ds);
void hds_gpu2d_line(HdsDs *ds, int line);
void hds_gpu2d_vblank(HdsDs *ds);
// 2D unit state lives behind ds->gpu2d (allocated by hds_gpu2d_reset).
void hds_gpu2d_destroy(HdsDs *ds);
// After a write to a 2D register (engine 0 = A at 4000000h, 1 = B at
// 4001000h; off = offset in the engine's block): BGxX/BGxY reload the
// internal affine reference points, 400006Ah completes a main memory
// display FIFO word.
void hds_gpu2d_reg_written(HdsDs *ds, int engine, u32 off);
// Engine B on its worker thread: waits until the lines queued to it are
// done. Called before anything they read changes outside their snapshot
// (VRAM of engine B, the VRAM mapping), before its state is read or reset,
// and at each frame end (ds->screen complete).
void hds_gpu2d_sync(HdsDs *ds);
// Before VRAMCNT of `bank` becomes `value` (the mapping may then change): a deferred frame goes on unless the
// bank gives or will give its engine something else than BG extended palettes.
void hds_gpu2d_vramcnt(HdsDs *ds, int bank, u8 value);
// The same, engine B's worker only (a deferred frame stays deferred): the
// bus before a write to engine B's VRAM, which the worker's lines read.
void hds_gpu2d_sync_worker(HdsDs *ds);
// The same when engine A's lines are queued (hds_ds_set_gx2d_thread_a), else nothing: before anything they
// read changes (the 3D frame's pixels, engine A's VRAM, LCDC memory the capture writes or reads).
void hds_gpu2d_sync_a(HdsDs *ds);
// A write the bus is about to make to what `engine` reads (HDS_G2D_R_VRAM /
// _PAL / _OAM) while its frame is deferred (ds->g2dDefer, hds_g2d.h): the
// lines recorded so far are rendered in software first, the rest of the frame
// is rendered as usual.
void hds_gpu2d_defer_write(HdsDs *ds, int engine, int reason);
// The same for a write (not yet done) at offset `off` of an engine's standard
// palettes: the BG half is kept as a snapshot for the lines recorded so far
// instead (hds_g2d.h).
void hds_gpu2d_pal_write(HdsDs *ds, int engine, u32 off);
// The same for a write (not yet done) of `size` bytes `v` at offset `off` of an engine's OAM: the frame stays
// deferred when the OBJs it changes show on none of the lines recorded so far.
void hds_gpu2d_oam_write(HdsDs *ds, int engine, u32 off, int size, u32 v);

// 3D unit state lives behind ds->gpu3d (allocated by the 3D module).
void hds_gpu3d_reset(HdsDs *ds);
void hds_gpu3d_destroy(HdsDs *ds);
const u32 *hds_gpu3d_line(HdsDs *ds, int line);
// The same pointer without needing the pixels yet (the GPU 2D recorder): a GPU
// frame's software render is not started for it (hds_gpu3d_need before reading).
const u32 *hds_gpu3d_line_ref(HdsDs *ds, int line);
// Before reading a line from hds_gpu3d_line_ref: its pixels final.
void hds_gpu3d_need(HdsDs *ds, int line);
// Engine A's line queued on the 2D worker: hds_gpu3d_line's work without the wait (emulation thread);
// *wait: the worker calls hds_gpu3d_line_wait_async(line) before reading the pixels.
const u32 *hds_gpu3d_line_async(HdsDs *ds, int line, int *wait);
void hds_gpu3d_line_wait_async(HdsDs *ds, int line);
// (emulation thread, waiting for engine A's queued lines) draws a block of the running render when the
// main thread may help (hds_ds_set_gx_help) and one is left; 0: nothing drawn.
int hds_gpu3d_help_step(HdsDs *ds);
// 1: this frame's render was taken by the GPU sink (hds_ds_set_gpu3d).
int hds_gpu3d_gpu_frame(HdsDs *ds, int pixels);
// ARM9 I/O 4000320h-40006A3h (3D registers, GXFIFO, command ports, GXSTAT,
// RAM_COUNT, test results, matrix reads). size 1, 2 or 4; aligned addresses.
u32 hds_gpu3d_io_read(HdsDs *ds, u32 addr, int size);
void hds_gpu3d_io_write(HdsDs *ds, u32 addr, u32 value, int size);
// A geometry FIFO word (4000400h-400043Fh), its common case without a call;
// 0: not handled (nothing changed), hds_gpu3d_io_write does it.
int hds_gpu3d_fifo_fast(HdsDs *ds, u32 v);
// Instant mode (hds_ds_set_gx_instant), a 32-bit CPU write to GXFIFO or a command port (off = address & FFFh,
// 400h-5FFh): its most common case (a one-word command complete with this word, the geometry worker's ring)
// without the I/O dispatch; the same as hds_gpu3d_io_write. 0: not handled (nothing changed).
int hds_gpu3d_fifo_word_instant(HdsDs *ds, u32 off, u32 v);
// A DMA run's n words to GXFIFO from host memory p (little-endian), as n
// hds_dma_write_mem calls to 4000400h would do (hds_dma.cpp).
void hds_gpu3d_fifo_burst(HdsDs *ds, const u8 *p, u32 n);
// Line 192 start (V-Blank: SWAP_BUFFERS takes effect, rendering of the next frame may start).
void hds_gpu3d_vblank(HdsDs *ds);
// DISPCAPCNT enable set: the frame's render may start early (hds_ds_set_gx_spec)
void hds_gpu3d_capture_set(HdsDs *ds);
void hds_gpu3d_skip(HdsDs *ds);   // line 0 of a frame that is not drawn (hds_ds_set_skip_draw)
// Scheduler event HDS_EV_GX (geometry command execution timing).
void hds_gpu3d_event(HdsDs *ds);
// 1 when the geometry FIFO is less than half full (DMA start mode 7 condition).
int hds_gpu3d_fifo_below_half(HdsDs *ds);
// After an IF write on the ARM9: raises the GXFIFO IRQ again while its condition holds.
void hds_gpu3d_irq_check(HdsDs *ds);
// Threaded rendering (hds_ds_set_gx_thread): waits until the frame being
// rendered on the worker is complete. Called before anything the render reads
// changes outside the 3D unit (VRAM contents on reset / state load, the
// machine's destruction).
void hds_gpu3d_sync(HdsDs *ds);
// Geometry worker (hds_ds_set_gx_geom_thread): waits until the queued
// commands have executed and applies what they report (DISP3DCNT bit 13).
// hds_gpu3d_sync does it too.
void hds_gpu3d_geom_sync(HdsDs *ds);
// Before VRAMCNT of `bank` changes to `value` (texture VRAM: see hds_gpu3d.cpp).
void hds_gpu3d_vramcnt(HdsDs *ds, int bank, u8 value);

// VRAM as the video units see it (CPU-mapped regions: BG/OBJ of engines A/B,
// LCDC). Defined in hds_bus.cpp.
u32 hds_vram_read9(HdsDs *ds, u32 addr, int size);

#endif
