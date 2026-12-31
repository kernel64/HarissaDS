// HarissaDS - the Nintendo DS system: memories, I/O, interrupts, timers,
// DMA, IPC, maths unit, cartridge, SPI devices, RTC, display timing, and the
// scheduler that interleaves the ARM9 and the ARM7.
//
// Hardware facts from GBATEK (Martin Korth); not derived from other emulators.
//
// Time base: "master" cycles at 67.03 MHz (the ARM9 clock, twice the
// 33.51 MHz bus clock). The ARM9's cycle counter is in master cycles, the
// ARM7's in bus cycles (master = 2 x ARM7 cycles). Timers, display and
// cartridge timings are in bus cycles, converted here.
#ifndef HDS_DS_H
#define HDS_DS_H

#include "../arm/hds_arm.h"
#include "../cart/hds_header.h"
#include "hds_wifi.h"
#include "hds_air.h"

// ---- Sizes ----
#define HDS_MAIN_RAM_SIZE (4u << 20)
#define HDS_SWRAM_SIZE 0x8000u
#define HDS_WRAM7_SIZE 0x10000u
#define HDS_ITCM_SIZE 0x8000u
#define HDS_DTCM_SIZE 0x4000u
#define HDS_BIOS9_SIZE 0x1000u
#define HDS_BIOS7_SIZE 0x4000u
#define HDS_FIRMWARE_SIZE 0x40000u
#define HDS_PALETTE_SIZE 0x800u
#define HDS_OAM_SIZE 0x800u
#define HDS_VRAM_SIZE 0xA4000u   // banks A-I, 656 KB

// ---- Display timing (bus cycles) ----
#define HDS_LINE_CYCLES 2130
#define HDS_LINES 263
#define HDS_HBLANK9_CYCLE 1606   // DISPSTAT H-Blank flag on the ARM9 side (GBATEK "DS Video Stuff")
#define HDS_HBLANK7_CYCLE 1613   // ... on the ARM7 side

// ---- Interrupt bits (IE / IF) ----
#define HDS_IRQ_VBLANK 0x00000001u
#define HDS_IRQ_HBLANK 0x00000002u
#define HDS_IRQ_VCOUNT 0x00000004u
#define HDS_IRQ_TIMER0 0x00000008u
#define HDS_IRQ_RTC 0x00000080u      // ARM7: SIO / RTC
#define HDS_IRQ_DMA0 0x00000100u
#define HDS_IRQ_KEYPAD 0x00001000u
#define HDS_IRQ_GBASLOT 0x00002000u
#define HDS_IRQ_IPCSYNC 0x00010000u
#define HDS_IRQ_IPCSEND 0x00020000u  // send FIFO empty
#define HDS_IRQ_IPCRECV 0x00040000u  // receive FIFO not empty
#define HDS_IRQ_CARTDONE 0x00080000u // cartridge data transfer completion
#define HDS_IRQ_CARTIREQ 0x00100000u
#define HDS_IRQ_GXFIFO 0x00200000u   // ARM9: geometry command FIFO
#define HDS_IRQ_LID 0x00400000u      // ARM7: screens unfolding
#define HDS_IRQ_SPI 0x00800000u      // ARM7: SPI bus
#define HDS_IRQ_WIFI 0x01000000u     // ARM7

// ---- Keys (KEYINPUT bits 0-9, EXTKEYIN bits 0-1 shifted to 10-11) ----
#define HDS_KEY_A 0x001u
#define HDS_KEY_B 0x002u
#define HDS_KEY_SELECT 0x004u
#define HDS_KEY_START 0x008u
#define HDS_KEY_RIGHT 0x010u
#define HDS_KEY_LEFT 0x020u
#define HDS_KEY_UP 0x040u
#define HDS_KEY_DOWN 0x080u
#define HDS_KEY_R 0x100u
#define HDS_KEY_L 0x200u
#define HDS_KEY_X 0x400u
#define HDS_KEY_Y 0x800u
// Not keys, carried in the same word (and so in save states and input scripts):
#define HDS_KEY_MIC 0x1000u   // sound into the microphone (white noise while set)
#define HDS_KEY_LID 0x2000u   // the lid closed (EXTKEYIN bit 7; opening it raises the ARM7 lid IRQ)

// ---- Scheduler ----
enum HdsEvent
{
    HDS_EV_LINE = 0,      // start of a scanline
    HDS_EV_HBLANK9,       // ARM9-side H-Blank start
    HDS_EV_HBLANK7,       // ARM7-side H-Blank start
    HDS_EV_TIMER9_0,      // timer overflows: 4 per CPU
    HDS_EV_TIMER9_1,
    HDS_EV_TIMER9_2,
    HDS_EV_TIMER9_3,
    HDS_EV_TIMER7_0,
    HDS_EV_TIMER7_1,
    HDS_EV_TIMER7_2,
    HDS_EV_TIMER7_3,
    HDS_EV_CART,          // cartridge: next data word ready / transfer end
    HDS_EV_SPI,           // SPI transfer end
    HDS_EV_AUXSPI,        // save chip transfer end
    HDS_EV_DIV,           // maths unit busy end
    HDS_EV_SQRT,
    HDS_EV_GX,            // geometry engine: command execution (hds_gpu3d.cpp)
    HDS_EV_SPU,           // sound: next output sample (hds_spu.cpp)
    HDS_EV_WIFI,          // Wi-Fi unit: its next timed moment (hds_wifi.cpp; only while it is powered)
    HDS_EV_COUNT
};

struct HdsTimer
{
    u16 reload;
    u16 control;          // TMxCNT_H
    u16 counter;          // value at `base` (when running)
    s64 base;             // bus cycle when `counter` was valid
    int running;          // started and not count-up
};

struct HdsDma
{
    u32 sad, dad;         // as written
    u32 cnt;              // control (high 16) + count (low 16 / 21 bits on ARM9)
    u32 fill;             // ARM9 DMA FILL register
    u32 curSrc, curDst;   // internal registers
    u32 curCount;
    int active;           // enabled and waiting for its trigger
};

struct HdsFifo
{
    u32 data[16];
    int head, count;
};

struct HdsCpuIo
{
    u32 ime, ie, iflags;
    HdsTimer timer[4];
    HdsDma dma[4];
    u16 ipcSync;          // this CPU's IPCSYNC as written (output bits 8-11, IRQ enable bit 14)
    u16 ipcFifoCnt;       // enable / IRQ bits as written
    int ipcFifoError;
    u32 ipcLastRecv;      // last word read (returned again when empty)
    HdsFifo sendFifo;     // words this CPU sent (the other one receives them)
    u16 dispstat;         // R/W bits (IRQ enables, LYC)
    u16 keycnt;
    u16 exmem;            // EXMEMCNT / EXMEMSTAT low bits (local)
    u8 postflg;
};

// A streamed ROM's reader: read() returns 0 when the bytes were read; close() when the machine drops it.
typedef int (*HdsRomReadFn)(void *user, u32 offset, void *dst, u32 size);
typedef void (*HdsRomCloseFn)(void *user);
struct HdsRomStream;   // page cache (hds_cart.cpp)

// Cartridge (NDS slot)
struct HdsCart
{
    u8 *rom;                   // the ROM's first romHead bytes (all of it, unless streamed)
    u32 romSize, romMask;
    u32 romHead;
    HdsRomStream *stream;      // a streamed ROM: bytes from romHead on, through a page cache
    HdsCartHeader header;
    u32 chipId;
    u16 auxSpiCnt;
    u32 romCtrl;
    u8 command[8];
    u32 dataPos, dataLen;      // bytes of the current transfer
    u8 data[0x4000];           // the current transfer's data
    u32 dataLatch;             // last word read from 4100010h
    int dataReady;
    int cmdMode;               // 0 raw (header/ID), 1 KEY1 (secure), 2 KEY2 (data)
    // Save chip on AUXSPI
    u8 *save;
    u32 saveSize;
    int saveType;              // 0 none, 1 EEPROM 0.5K, 2 EEPROM 8-64K, 3 FLASH, 4 FRAM
    int saveDirty;
    u8 saveCmd;
    u32 saveAddr;
    u32 savePos;
    u8 saveStatus;             // write enable latch etc.
    u8 auxData;
    u32 saveIdx;               // bytes into the current command
    // Save chip mode and auto-detection (hds_cart.cpp, API in hds_save.h)
    int saveMode;              // HDS_SAVE_MODE_*: 0 default (resolved at reset), 1 fixed, 2 auto
    int saveWidth;             // auto: address bytes (0 = not yet detected, 1-3)
    int saveFlashSure;         // auto, 3-byte chip: a FLASH-only command was seen
    int saveWrote02;           // auto, 3-byte chip: written with 02h (EEPROM 128K, or FLASH page program)
    u32 saveHigh;              // auto: highest written address + 1
    u32 saveMaxWrite;          // auto: longest write (data bytes)
    int detMask;               // undetected: address widths still possible (bit n = n bytes)
    int detContig[4];          // ... per width: transfers that continue the previous one's range
    int detTransfers;          // ... data transfers seen
    u32 detFirstN;             // ... byte count of the first read (0: none yet)
    u32 detPrevN;              // ... previous data transfer: byte count and first 4 bytes
    u8 detPrev[4];
    u32 detLen;                // ... bytes of the current transfer, kept (up to 4 KB) for a replay
    u8 detBuf[0x1000];
    // Infrared cartridges (game code I***): the IR controller in front of the save chip
    u8 irCmd;                  // first byte of the current transfer (00h: the rest goes to the save chip)
    u8 irBusy;                 // a transfer is open (its first byte was taken)
    // KEY1 (BIOS boot): key table, and the secure area as stored on a real cart
    u32 key1[0x1048 / 4];
    u32 keycode[3];
    u8 *secure;                // 16 KB at ROM 4000h, first 2 KB KEY1-encrypted (NULL: none)
};

struct HdsSpi
{
    u16 cnt;
    u8 data;
    int first;                 // next byte is the first since chip select
    // firmware flash
    u8 fwCmd;
    u32 fwAddr;
    u32 fwPos;
    u8 fwStatus;
    // touchscreen controller (TSC2046)
    u8 tscCmd;
    u16 tscValue;
    int tscPos;
    // power manager
    u8 pmIndex;
    int pmPos;
    u8 pmReg[8];
};

struct HdsRtc
{
    u8 io;                     // last value written to 4000138h
    int state;                 // serial protocol state
    u8 cmd;
    int bit;
    int byte;
    u8 buf[8];
    u8 status1, status2;
    u8 alarm[2][3];
    u8 clockAdjust, freeReg;
};

struct HdsDs
{
    HdsArm arm9, arm7;

    // memories
    u8 *mainRam;               // 4 MB
    u8 swram[HDS_SWRAM_SIZE];
    u8 wram7[HDS_WRAM7_SIZE];
    u8 itcm[HDS_ITCM_SIZE];
    u8 dtcm[HDS_DTCM_SIZE];
    u8 bios9[HDS_BIOS9_SIZE];
    u8 bios7[HDS_BIOS7_SIZE];
    u8 *firmware;              // 256 KB
    int firmwareWritten;       // the SPI flash was written since the firmware was set (save states then store it)
    // The touchscreen's choice of user settings copy: its offset + 1, 0 = not looked up (two CRCs). Not machine
    // state; forgotten by every change of the firmware inside the core and by a reset (a platform that edits
    // ds->firmware does so before the reset).
    u32 fwUserSel;
    u8 palette[HDS_PALETTE_SIZE];
    u8 oam[HDS_OAM_SIZE];
    u8 *vram;                  // banks A-I back to back
    HdsWifi wifi;              // Wi-Fi unit (hds_wifi.cpp)
    struct HdsWifiLink *wifiLink;   // its link to other consoles (hds_air.h); NULL: nobody around (the default)
    int haveBios;              // real BIOS dumps loaded
    int hleBios;               // the built-in BIOS instead (hds_ds_set_bios_hle; direct boot only)

    // memory control
    u8 wramcnt;
    u8 vramcnt[9];
    u16 exmemcnt9;             // ARM9 EXMEMCNT (bits 7-15 shared)
    u16 powcnt1, powcnt2;
    u16 wifiwaitcnt;           // ARM7 WIFIWAITCNT (4000206h): wait states of the Wi-Fi regions (hds_bus charge7)
    u16 biosprot;
    u16 haltcnt;
    u16 rcnt;                  // ARM7 RCNT (serial port mode, unused by games beyond its value)

    // VRAM mapping: per 16 KB page of each region, a mask of banks (bit 0 = A)
    u16 vramBgA[32], vramBgB[8], vramObjA[16], vramObjB[8], vramLcdc[64];
    u16 vramArm7[16];          // ARM7: 2 x 128 KB slots (8 pages each)
    u32 vramBankOffset[9];     // offset of each bank inside `vram`
    u32 vramBankSize[9];
    u32 vramGen;               // bumped by every hds_vram_remap (for caches of the mapping)

    // I/O
    HdsCpuIo io9, io7;
    u16 keys;                  // pressed keys (1 = pressed), HDS_KEY_*
    int touchDown, touchX, touchY;
    u32 divCnt, sqrtCnt;
    u64 divNumer, divDenom, divResult, divRem, sqrtParam;
    u32 sqrtResult;
    u32 io2dA[0x70 / 4], io2dB[0x70 / 4];   // 2D engine registers (phase 3)
    u8 io3d[0x400];            // 3D registers 4000320h-40006A3h (stored, phase 4)
    u8 sound[0x100 + 0x20];    // sound registers 4000400h-400051Fh (stored, phase 5)
    u16 vcount;                // a VCOUNT write + 1, taken at the next line's start (0: none; linked consoles keep step)
    int line;                  // current scanline (0-262)
    int inHblank9, inHblank7;
    s64 lineStart;             // bus cycle of the current line's start

    HdsCart cart;
    HdsSpi spi;
    HdsRtc rtc;
    u32 rtcBase[6];            // fixed date/time at power-on: y m d h min s

    // scheduler (master cycles)
    s64 evTime[HDS_EV_COUNT];
    s64 now;                   // master time the scheduler has reached
    // code fetch cache, per CPU: the current 16 KB page of directly mapped
    // memory (hds_bus.cpp); invalidated when a mapping changes
    u32 fcPage[2];
    const u8 *fcPtr[2];
    int fcRegion[2];
    s64 evNext;                // earliest evTime (valid when !evDirty)
    int evNextIdx;             // its event (the lowest index among equal times; -1: none)
    s64 evRunTime;             // while an event runs: its time (master), else -1 (hds_bus_time)
    int curCpu;                // the CPU running its slice (0 ARM9, 1 ARM7), -1 between
    int evDirty;               // an event time changed since evNext was computed
    u64 frames;
    int frameDone;
    int inFrame;               // hds_ds_run_frame is running its slices
    int tailDone;              // the slice's tail was run from the ARM9's run (hds_ds_arm9_slice_end)
    int tailDone7;             // ... from the ARM7's run (hds_ds_arm7_slice_end)

    // output: both screens, 256 x 192, 6-bit RGB (phase 3 fills them)
    u8 screen[2][256 * 192 * 3];

    // video and sound unit states (owned by hds_gpu2d*.cpp, hds_gpu3d*.cpp, hds_spu*.cpp)
    void *gpu2d;
    void *gpu3d;
    void *spu;

    // recompiler (core/jit, hds_ds_jit_enable): code domain, and the memory
    // map its fast pages were built for. Not machine state.
    struct HdsJitDomain *jitDomain;
    u32 jitMapKey[5];
    u32 jitOpts;               // HDS_DS_JIT_* (hds_ds_jit_set_options)
    int jitChain7Gate;         // ARM7 chaining only while the ARM9 is halted
    int jitChain7;             // the ARM7's chaining as last set (gate on)
    u8 *puMap9;                // ARM9 protection unit map (HDS_PU_PAGES bytes, arm9.puMap)

    // 3D rasterizer on a worker thread (hds_ds_set_gx_thread), on gxThreads
    // threads (hds_ds_set_gx_threads, 1-3). Not machine state.
    int gxThread, gxThreads;
    int gxSpec;   // early software render at V-Blank (hds_ds_set_gx_spec)
    int gxHelp;   // the main thread draws blocks while it waits for the rasterizer (hds_ds_set_gx_help)
    // Coarse 3D engine timing (hds_ds_set_gx_quantum): at most one geometry
    // event per gxQuantum master cycles (0: exact, the default). Not machine state.
    s64 gxQuantum;
    // Fast timing (results differ from the exact mode; off by default; not machine state).
    // gxInstant (hds_ds_set_gx_instant): geometry commands take no engine time and a GXFIFO DMA
    // runs to its end at once. sliceCap (hds_ds_set_slice_cap): the CPUs' slice length in master
    // cycles (128: the reference's); with a longer one, an IRQ the running ARM9 raises on the ARM7
    // ends the ARM9's slice there.
    int gxInstant;
    int skipDraw;              // hds_ds_set_skip_draw: the next frames are not drawn
    int drawSkipped;           // the last frame started was not drawn (hds_ds_draw_skipped)
    int gxWordFast;            // instant mode: CPU words to GXFIFO / ports through hds_gpu3d_fifo_word_instant (same results)
    s64 sliceCap;
    int spiInstant;            // fast timing: SPI bytes transfer at once (hds_ds_set_spi_instant)
    int cartInstant;           // fast timing: cartridge ROM words are there at once (hds_ds_set_cart_instant)
    // GBA slot device (hds_ds_set_gba_slot; a setting, not in save states): HDS_GBA_NONE / HDS_GBA_RUMBLE.
    // Rumble Pak: its ROM reads have bit 1 low (A1 pulled down: how games detect it); every write to
    // its ROM area that changes the last value moves the motor (rumbleToggles counts them).
    int gbaSlot;
    u16 rumbleVal;
    u32 rumbleToggles;
    // Microphone clip (hds_ds_set_mic_clip; a setting, not in save states): played from its start each time
    // HDS_KEY_MIC is pressed (micStart = the ARM7 bus time then), looped; none = white noise.
    s16 *micClip;
    u32 micClipLen, micClipRate;
    s64 micStart;
    // Live microphone stream (hds_ds_mic_stream; a setting, not in save states). Ring of HDS_MIC_RING samples
    // written by hds_ds_mic_push (micWr = samples ever written); a conversion reads the sample at
    // micPos0 + ((now - micT0) * micRate + micRem) / 33513982 (ARM7 bus time), re-anchored at each push.
    int micOn, micFresh, micUnderFlag;
    u32 micRate, micWr, micPos0;
    u64 micRem;
    s64 micT0;
    s16 *micRing;
    u32 micReads, micUnder, micSkips;   // channel 6 conversions (hds_ds_mic_take_reads), underruns, skips
    u32 gxIrqMode;             // GXSTAT bits 30-31 as the 3D unit holds them (for the recompiler's IF acknowledges)
    int mathInstant;           // fast timing: divider / square root results at once, never busy (hds_ds_set_math_instant)
    int spuBatch;              // fast timing: output samples mixed per sound event (hds_ds_set_spu_batch; 0 / 1: one, exact)
    // 2D engine B on a worker thread (hds_ds_set_gx2d_thread); gx2dPending: lines
    // queued to it and not known done (the bus waits before writing what they read).
    int gx2dThread, gx2dPending;
    int gx2dPalDirty, gx2dOamDirty;   // engine B's palette / OAM written since the last queued copy
    // engine A's lines on the same worker (hds_ds_set_gx2d_thread_a); gx2dPendingA: some of them queued and
    // not known done (also implies gx2dPending)
    int gx2dThreadA, gx2dPendingA;
    int gx2dPalDirtyA, gx2dOamDirtyA;   // engine A's palette / OAM written since the last queued copy
    // 3D geometry engine on a worker thread (hds_ds_set_gx_geom_thread); gxGeomPending:
    // commands queued to it and not known done (DISP3DCNT accesses wait for them).
    int gxGeomThread, gxGeomPending;
    int compose2dLayers;       // 2D compositing a layer at a time (hds_ds_set_compose2d). Not machine state.
    // 2D engines on a GPU (hds_g2d.h, hds_ds_set_gpu2d). Not machine state.
    int g2dMode;               // HDS_G2D_*
    int g2dDefer;              // engines whose frame is deferred now (bit 0 A, bit 1 B): the bus reports writes
    void (*g2dSink)(void *user, const struct HdsG2dFrame *frame);
    void *g2dUser;
    // 3D rendering on a GPU (hds_ds_set_gpu3d): the sink takes a frame's render
    // input at the render point and returns 1 when it renders it. Not machine state.
    int (*gpu3dSink)(void *user, const struct HdsGxRenderIn *in);
    void *gpu3dUser;
    int (*gpu3dJoin)(void *user);   // optional: the sink is done reading the render input (hds_ds_set_gpu3d_join)
    int (*gpu3dPixels)(void *user, u32 *frame);   // optional: a taken frame's pixels from the sink (hds_ds_set_gpu3d_pixels)
    int gpu3dCheck;            // a taken frame rendered in software at once too (hds_ds_set_gpu3d_check)
    u32 vramPageGen[41];       // per 16 KB page of VRAM banks A-I: bumped by every write (GPU upload caches)
    int longIdle;              // one slice to the next event while both CPUs are halted (hds_ds_set_long_idle)
    int fastSlice;             // the JIT's slice ends through arm9_slice_end_fast (hds_ds_set_fast_slice)
    int gxFifoFast;            // DMA words to the geometry FIFO through hds_gpu3d_fifo_fast (hds_ds_set_gx_fifo_fast)
    // Reference timing (hds_ds_set_ref_timing). Not machine state.
    int refTiming;
    // KEY1 table taken from a bios7.bin while the built-in BIOS runs (hds_ds_set_key1_source). Not machine state.
    int key1Ext;
    u8 key1Table[0x1048];
    u32 vramSubGen[HDS_VRAM_SIZE >> 10];   // the same per KB (3D textures: small ones share their 16 KB page)
};

// ---- API ----
HdsDs *hds_ds_create(void);
void hds_ds_destroy(HdsDs *ds);
// BIOS dumps (4 KB ARM9, 16 KB ARM7) and firmware (256 KB); any may be NULL.
// Without a firmware a default one is generated.
void hds_ds_set_bios(HdsDs *ds, const u8 *bios9, const u8 *bios7, const u8 *firmware, u32 firmwareSize);
// Without BIOS dumps: the built-in replacement BIOS (core/ds/hds_hle_bios.cpp,
// written from GBATEK): IRQ / SWI vectors and the SWI functions. Direct boot
// only (hds_ds_reset boots directly whatever it is asked); a later
// hds_ds_set_bios with both dumps replaces it. Cartridge dumps whose secure
// area is still encrypted need the real ARM7 BIOS's KEY1 table (hds_cart_needs_key1,
// hds_ds_set_key1_source).
void hds_ds_set_bios_hle(HdsDs *ds);
// The KEY1 table (bios7 + 30h, 1048h bytes) of a real ARM7 BIOS dump, used only to decrypt an
// encrypted secure area while the built-in BIOS runs (only bios7.bin needed then). NULL: none.
void hds_ds_set_key1_source(HdsDs *ds, const u8 *bios7);
// Images of the built-in BIOS (generated: core/ds/hds_hle_bios_img.cpp)
extern const u8 hds_hle_bios9_image[HDS_BIOS9_SIZE];
extern const u8 hds_hle_bios7_image[HDS_BIOS7_SIZE];
extern const u16 hds_hle_sine_table[64];      // ARM7 SWI 1Ah
extern const u16 hds_hle_pitch_table[0x300];  // ARM7 SWI 1Bh
extern const u8 hds_hle_volume_table[0x2D4];  // ARM7 SWI 1Ch
// The HLE trap handler (HdsArm.hleTrap) and the C++ body of SWI `n` on `cpu`
// (registers in, results out, memory through the CPU's bus), for unit tests.
int hds_hle_bios_trap(HdsArm *cpu, u32 op);
void hds_hle_bios_swi(HdsArm *cpu, u32 n);
// The ROM (copied). Returns 0, or -1 when it has no valid header.
int hds_ds_load_rom(HdsDs *ds, const u8 *rom, u32 size);
// A ROM too big to hold in memory, read from its file as the game asks: the first 32 KB
// (header, secure area) stay in memory, the rest goes through a cache of cacheBytes in
// 64 KB pages. Same results as hds_ds_load_rom. Returns 0, or -1 (bad header, no memory,
// read error); on success the machine owns the reader and calls close() when done.
int hds_ds_load_rom_stream(HdsDs *ds, u32 size, HdsRomReadFn read, HdsRomCloseFn close, void *user, u32 cacheBytes);
// Streamed ROM statistics: 64 KB pages read from the file, read errors (0 when not streamed).
void hds_ds_rom_stream_stats(const HdsDs *ds, u64 *pagesRead, u64 *readErrors);
// Power-on reset, then either the direct boot setup (as the BIOS and the
// firmware leave the machine when the cartridge starts) or the BIOS boot.
void hds_ds_reset(HdsDs *ds, int directBoot);
// Runs one frame: until the ARM9-side H-Blank of line 262 (the first frame
// from power-on: lines 0-262 too). Both screens are complete at that point.
void hds_ds_run_frame(HdsDs *ds);
// Sleep mode (HALTCNT C0h on the ARM7, the SDK's answer to a closed lid): hds_ds_run_frame
// returns at once, nothing runs, no sound; opening the lid (HDS_KEY_LID cleared) wakes it.
int hds_ds_sleeping(const HdsDs *ds);
void hds_ds_set_keys(HdsDs *ds, u16 keys);   // HDS_KEY_* (with HDS_KEY_MIC / HDS_KEY_LID)
void hds_ds_set_touch(HdsDs *ds, int down, int x, int y);
// Writes the machine state as "key value" lines (same keys as mdsoracle --dump-state).
int hds_ds_dump_state(HdsDs *ds, const char *path);
// Runs one scheduler slice (both CPUs up to the next event or HDS_SLICE
// master cycles, then the events due). Returns 1 when it ended a frame.
int hds_ds_run_slice(HdsDs *ds);
// The recompiler's slice end hook for the ARM9 (HdsJitConfig.sliceEnd, see
// hds_jit.h): the rest of the slice, then the following ones up to the next
// one the ARM9 runs in.
s64 hds_ds_arm9_slice_end(void *user, HdsArm *cpu);
// Its common case alone (HdsJitConfig.sliceEndFast): the next target, or 0.
s64 hds_ds_arm9_slice_end_fast(void *user);
// The general case when the fast one has just declined (HdsJitConfig.sliceEndSlow).
s64 hds_ds_arm9_slice_end_slow(void *user, HdsArm *cpu);
// The ARM7's: the rest of the slice, then the following ones while the ARM9
// does not run in them (halted).
s64 hds_ds_arm7_slice_end(void *user, HdsArm *cpu);
// Recompiler (hds_bus.cpp): attaches it to the ARM9 / ARM7 with that much
// code memory each (0: interpreter). Returns 0, or -1 (no PowerPC host or
// code memory: the interpreter stays). Call after hds_ds_create.
int hds_ds_jit_enable(HdsDs *ds, u32 codeBytes9, u32 codeBytes7);
// With HDS_DS_JIT_PROF: both CPUs' hottest blocks since the last report ("[jitprof]" lines).
void hds_ds_jit_prof_report(HdsDs *ds, int top);
void hds_ds_jit_disable(HdsDs *ds);
// Drops every compiled block (call after memory was replaced, e.g. a state load).
void hds_ds_jit_flush(HdsDs *ds);
// Recompiler options (host speed only: results are the same with any of
// them), one mask for the front end's ini (jitopts=):
#define HDS_DS_JIT_CHAIN9 0x01u      // ARM9 slice chaining (HDS_JIT_OPT_CHAIN)
#define HDS_DS_JIT_CHAIN7 0x02u      // ARM7 slice chaining
#define HDS_DS_JIT_JUMPCACHE 0x04u   // indirect jump cache (both CPUs)
#define HDS_DS_JIT_TRAMP2 0x08u      // 97224a8 trampoline (off: 08e7fa2's)
#define HDS_DS_JIT_CHAIN7HALT 0x10u  // with CHAIN7: only for ARM7 runs that start with the ARM9 halted
#define HDS_DS_JIT_DIRECTCALL 0x20u  // helpers called with bl instead of mtctr + bctrl
#define HDS_DS_JIT_JUMPEARLY 0x40u   // jump cache hit: mtctr before the state stores
#define HDS_DS_JIT_MFOCRF 0x80u      // ARM flags read with mfocrf per field instead of mfcr
#define HDS_DS_JIT_SHAREDJUMP 0x100u // jump cache lookups shared per kind instead of inline (smaller code)
#define HDS_DS_JIT_MEMTHUNK 0x200u   // memory slow paths shared per access kind (smaller code)
#define HDS_DS_JIT_COSTOV 0x400u     // ARM9 data time overlap from a precomputed cost table (shorter fast path)
#define HDS_DS_JIT_JMPHASH 0x800u    // jump cache slot hash from bits 1-24 of the target (fewer collisions)
#define HDS_DS_JIT_PROF 0x1000u      // diagnostic: per-block time of generated code (hds_ds_jit_prof_report)
#define HDS_DS_JIT_MSRC 0x2000u      // MSR CPSR_c compiled (QEMU fuzz lockstep and games; console traces exact x2, 2026-11-24)
#define HDS_DS_JIT_LITERAL 0x4000u   // literal loads (LDR [pc, #n]) from a host address fixed when compiled (JIT_PLAN step 1)
#define HDS_DS_JIT_ISEL 0x8000u      // instruction selection: results into the guest register, immediate forms (step 2)
#define HDS_DS_JIT_BLOCK 0x10000u    // LDM / STM / PUSH / POP with one page lookup and one cost (step 4)
#define HDS_DS_JIT_ALIGNED 0x20000u  // LDR word fast path for aligned addresses only, without the rotation (step 3)
#define HDS_DS_JIT_IRQREGS 0x40000u  // IME / IE / IF reads, IME writes and IF acknowledges in the memory thunk (step 9, part)
#define HDS_DS_JIT_SENDLOOP 0x80000u // ARM9 word copy loops to the 3D FIFO / command ports: next turns in the store's slow path (step 9)
#define HDS_DS_JIT_ENTRY 0x100000u   // entries without memory state: fall-throughs charged by the predecessor, jump cache to branch entries (step 5)
#define HDS_DS_JIT_STUBS 0x200000u   // shared boundary / unlinked / fallback stubs: smaller cold code (step 6)
#define HDS_DS_JIT_ARENA 0x400000u   // hot / cold arenas: hot code packed, cold code apart (step 7)
#define HDS_DS_JIT_INPLACE 0x800000u // ARM9 slice end in place: the fast hook from generated code, no state stores (step 10)
#define HDS_DS_JIT_INPLACEGEN 0x1000000u // ... and the general hook too (ARM7 runs, events) when the fast one declines (step-0 candidate 1)
#define HDS_DS_JIT_MATHREGS 0x2000000u // divider / square root registers in the memory thunks: reads there, stores without the bus (step-0 candidate 2)
#define HDS_DS_JIT_IODIRECT 0x4000000u // memory thunks: aligned I/O accesses to the I/O read / write without the bus call (step 9a)
#define HDS_DS_JIT_PSR 0x8000000u    // SPSR reads / writes and CPSR mode changes in generated code (HDS_JIT_OPT_PSR)
#define HDS_DS_JIT_DEFAULT 0xFF76F3Fu // 0xFF76F3F since PSR: exception paths, user-bank block transfers, CP15 reads, wait for interrupt and DSP multiplies in generated code (console exact; Zelda ST capture scene arm7 -0.8 ms, CoD BO arm9 -1 to -2 ms), 0x7F76F3F since the direct I/O path in the thunks (console exact; MKDS exact -0.1, NSMB exact -0.2 to -0.4 ms), 0x3F76F3F since the maths registers in the thunks (console exact; MKDS -0.3 ms), 0x1F76F3F the general slice end in place (console exact; MKDS exact timing -2.3 to -2.8 ms), 0xF76F3F step 10 (console exact; MKDS exact timing -0.5 to -0.8 ms), 0x776F3F step 7 (console exact; MKDS -0.1 to -0.8, NSMB -0.3 to -0.5 ms), 0x376F3F step 6 (-0.1 to -0.4 ms), 0x176F3F step 5 (-1.2 / -1.4 ms);  0x3F: fastest on the console (carga 16.9 ms/frame) before SHAREDJUMP / MEMTHUNK / COSTOV / JMPHASH; 0: as 08e7fa2
// Sets them (kept in ds: applied now to the CPUs attached, and by every
// later hds_ds_jit_enable). Call between frames, before or after
// hds_ds_jit_enable. A change drops the compiled blocks of the CPUs whose
// code depends on it (the CHAIN7HALT bit alone does not).
void hds_ds_jit_set_options(HdsDs *ds, u32 mask);
// The HDS_JIT_OPT_* options such a mask gives one CPU (for tests attaching a recompiler themselves).
u32 hds_ds_jit_cpu_options(u32 mask, int arm7);
// 3D rasterizer on another hardware thread (1) or on the calling one (0, the
// default). Results are identical either way (hds_gpu3d.cpp); without thread
// support on the platform it stays synchronous. The worker's hardware thread
// comes from hds_thread_set_cpu(HDS_THREAD_ROLE_GX3D, ...) (core/common/
// hds_thread.h), set before the first threaded frame. Takes effect from the
// next frame rendered; may be called at any time between frames.
void hds_ds_set_gx_thread(HdsDs *ds, int on);
// Threaded 3D rendering on n worker threads (1-3, default 1): the frame's
// line blocks shared out (hds_gx_mt_run), same results. Helpers' hardware
// threads: HDS_THREAD_ROLE_GX3D_B / _C. Takes effect from the next frame.
void hds_ds_set_gx_threads(HdsDs *ds, int n);
// Early 3D render (threaded rendering only; off by default): a frame rendered in software (no GPU sink, or
// engine A captures) starts on the worker at V-Blank with the inputs of then; the render point (the first
// line request) keeps it if the inputs it builds are identical, else waits for it and renders again. Same
// results. Statistics: renders started early, renders kept.
void hds_ds_set_gx_spec(HdsDs *ds, int on);
void hds_ds_gpu3d_spec_stats(HdsDs *ds, u32 *started, u32 *kept);
// Main-thread help (rendering on two threads or more only; off by default): when the emulation thread has to
// wait for lines of the software 3D frame, it draws the frame's next blocks itself until they are there. Same
// results. Statistics: waits, blocks drawn that way.
void hds_ds_set_gx_help(HdsDs *ds, int on);
void hds_ds_gpu3d_help_stats(HdsDs *ds, u32 *waits, u32 *blocks);
// 3D frames rendered by the platform's GPU (sink not NULL; NULL: off, the
// default). Same emulation results: a frame the sink takes is still rendered in
// software when something needs its pixels (a software-composited 2D line,
// display capture, a save state, a VRAMCNT change of its textures); the GPU 2D
// path (hds_g2d.h) composites the GPU's picture instead (HdsG2dFrame.gpu3d).
void hds_ds_set_gpu3d(HdsDs *ds, int (*sink)(void *user, const struct HdsGxRenderIn *in), void *user);
// Optional, with a sink that keeps reading the render input after it returns (work on other threads): called
// (with the sink's user) before that input or the texture memory it views can change (V-Blank, a VRAMCNT change
// of texture banks, hds_gpu3d_sync); it returns once the sink no longer reads them. NULL: none (the default).
// Returns 0, or 1 when the frame the sink took could not be drawn after all: it is then rendered in software.
void hds_ds_set_gpu3d_join(HdsDs *ds, int (*join)(void *user));
// Optional, with a sink: where a taken frame's pixels are needed (see hds_ds_set_gpu3d), pixels(user, frame) is
// asked first to fill frame (256 x 192, the hds_gpu3d_line format) with the picture the sink drew and return 0;
// any other value: the software render, as without it. The emulated state then follows the sink's picture: give one
// only when that picture is the software render's (the Xbox player's exact GPU mode). NULL: none (the default).
void hds_ds_set_gpu3d_pixels(HdsDs *ds, int (*pixels)(void *user, u32 *frame));
// Validation: frames the sink takes are rendered in software too, at once, so
// hds_ds_gpu3d_frame can give the software picture of the last frame.
void hds_ds_set_gpu3d_check(HdsDs *ds, int on);
// The 3D unit's last rendered frame (256 x 192 raw pixels, hds_gpu3d_line's
// format) once its render has ended, and whether the GPU sink took it; NULL
// when none was rendered (3D off). For checks between frames.
const u32 *hds_ds_gpu3d_frame(HdsDs *ds, int *gpu);
// Diagnostic: the 3D unit's current render job (the polygons and registers the
// last render used, until the next one starts); NULL without a 3D unit.
const struct HdsGxRenderIn *hds_ds_gpu3d_job(HdsDs *ds);
// Coarse 3D engine timing, a speed option that changes results (0, the
// default: exact). With q > 0, the geometry engine's scheduler event comes at
// most once per q master cycles (~67 MHz) instead of at each command's end;
// each one runs every command due by then. Polygon output and register reads
// (they bring the engine up to date first) are as before; DMA start mode 7
// (FIFO below half) and the GXFIFO IRQ can come up to q cycles later, and
// the slices the events cut change with them.
void hds_ds_set_gx_quantum(HdsDs *ds, int q);
// Fast timing, for speed on slow hosts (the picture and the game logic stay the same in the games
// checked, timing-dependent values such as main RAM contents differ from the exact mode):
//  - gx instant: a geometry command takes no engine time, so the FIFO only fills while a
//    SWAP_BUFFERS waits for V-Blank, the engine is never busy between commands, and a DMA in
//    start mode 7 moves all its words at once;
//  - slice cap: the two CPUs alternate every `cycles` master cycles instead of 128 (0 or 128:
//    exact). Events still cut slices at their times.
void hds_ds_set_gx_instant(HdsDs *ds, int on);
// Instant mode: the CPU's 32-bit writes to GXFIFO / the command ports take a short path for their common case
// (hds_gpu3d_fifo_word_instant; same results; off by default here, on in the player).
void hds_ds_set_gx_word_fast(HdsDs *ds, int on);
// Frame skip: the frames started while it is on are emulated in full (CPUs, sound, DMA, 3D geometry, timing: the
// machine's state is the same) but not drawn; ds->screen and the GPU's pictures stay the last drawn frame's. A frame with
// a display capture is drawn anyway: it writes to VRAM. hds_ds_draw_skipped: 1 when the last frame run was not drawn.
void hds_ds_set_skip_draw(HdsDs *ds, int on);
int hds_ds_draw_skipped(const HdsDs *ds);
// Diagnostics (log lines "[video] ..."): the 2D engines' registers and OBJs, the last 3D render job
void hds_gpu2d_debug_dump(HdsDs *ds);
// diagnostic (hdstest --mic-dump): called at every microphone conversion with the ARM7 bus time and the 12-bit value
extern void (*hds_mic_hook)(HdsDs *ds, s64 time, u32 value);
extern u32 *hds_io_stats;   // diagnostic: 0x1000 counters, [cpu * 0x800 + write * 0x400 + offset / 4], or NULL
void hds_gpu3d_debug_dump(HdsDs *ds);
void hds_ds_set_slice_cap(HdsDs *ds, int cycles);
//  - sound batch: the sound unit mixes `samples` output samples (1-64) per event instead of one
//    (one event per sample cuts 547 CPU slices a frame); register writes are heard up to
//    samples - 1 output samples (30 us each) early.
void hds_ds_set_spu_batch(HdsDs *ds, int samples);
//  - math instant: the divider and the square root unit are never busy (their completion events
//    each cut a CPU slice: ~200 a frame in New Super Mario Bros.).
void hds_ds_set_math_instant(HdsDs *ds, int on);
//  - SPI instant: a byte to the firmware / touch screen / power chip is through at once (the ARM7
//    polls SPICNT's busy bit some 40 times per byte otherwise).
void hds_ds_set_spi_instant(HdsDs *ds, int on);
// GBA slot device (HDS_GBA_*; default none). Changes what games read there: a per-game choice.
#define HDS_GBA_NONE 0
#define HDS_GBA_RUMBLE 1
void hds_ds_set_gba_slot(HdsDs *ds, int device);
// Rumble Pak motor pulses since the last call (0 without the pak).
u32 hds_ds_take_rumble(HdsDs *ds);
// What the microphone hears while HDS_KEY_MIC is held: a mono 16-bit clip at `rate` Hz (copied; played from
// its start at each press, looped), or white noise ("blowing", the default) with pcm NULL. A setting like a
// key binding: games see that sound. Returns 0, -1 when out of memory (noise then).
int hds_ds_set_mic_clip(HdsDs *ds, const s16 *pcm, u32 count, u32 rate);
// Live microphone stream (a real microphone; a setting like the clip, not in save states). The front end pushes
// what it captured since the last frame (mono s16, host order, `rate` Hz) before each hds_ds_run_frame; channel 6
// then reads it by emulated time, two frames behind the newest sample. HDS_KEY_MIC still gives the noise /
// the clip. Off (the default): exactly the behaviour without it. Returns 0, -1 when out of memory (stays off).
#define HDS_MIC_RING 8192u
int hds_ds_mic_stream(HdsDs *ds, int on, u32 rate);
void hds_ds_mic_push(HdsDs *ds, const s16 *pcm, u32 count);
// Channel 6 conversions since the last call (is the game listening?), stream or not.
u32 hds_ds_mic_take_reads(HdsDs *ds);
// Conversions past the newest sample (pushes too late) and re-anchors after the reader fell behind, so far.
void hds_ds_mic_stats(const HdsDs *ds, u32 *underruns, u32 *skips);
//  - cartridge instant: a ROM transfer's words are ready when the CPU asks (no leading gap, no time per
//    word): its ROMCTRL polling loop passes at the first read. Transfers a DMA waits for keep their timing.
void hds_ds_set_cart_instant(HdsDs *ds, int on);
// 2D engine B rendered on a worker thread (hardware thread of
// HDS_THREAD_ROLE_GX2D), with the same results as without it. Off by default.
void hds_ds_set_gx2d_thread(HdsDs *ds, int on);
// 2D engine A's software lines on the same worker (with their capture and display FIFO data, the 3D line
// waited for there), with the same results as without it. Off by default.
void hds_ds_set_gx2d_thread_a(HdsDs *ds, int on);
// 3D geometry commands executed on a worker thread (hardware thread of
// HDS_THREAD_ROLE_GXGEOM), with the same results as without it (timing and
// FIFO stay on the emulation thread; see hds_gpu3d.cpp). Off by default.
void hds_ds_set_gx_geom_thread(HdsDs *ds, int on);
// 2D compositing: 0 per pixel (default), 1 a layer at a time. Same results;
// for speed comparisons on the console.
void hds_ds_set_compose2d(HdsDs *ds, int layers);
// Both CPUs halted: one slice up to the next event instead of 128-cycle
// slices (same results; on by default, 0 for A/B comparisons).
void hds_ds_set_long_idle(HdsDs *ds, int on);
// The recompiler's common slice end handled without a call (same results; on
// by default, 0 for A/B comparisons).
void hds_ds_set_fast_slice(HdsDs *ds, int on);
// DMA parameter words to the geometry FIFO, their common case without a call
// (same results; on by default, 0 for A/B comparisons).
void hds_ds_set_gx_fifo_fast(HdsDs *ds, int on);
// One log line of the recompiler's dispatcher counts per frame since the last
// call (entries, turns, exits by kind, IRQs, interpreted instructions; zeros
// without the JIT). Returns the length.
int hds_ds_prof_jit_line(HdsDs *ds, char *buf, int size);
// prof=3: one line of scheduler counts per frame since the last call (slices,
// the share with each CPU halted, events by type, interpreter idle skips, the
// fast slice end's cost, the profiler's switch cost, the JIT's code bytes per
// guest instruction).
int hds_ds_prof_sched_line(HdsDs *ds, char *buf, int size);
// 2D micro-benchmark (log lines "[bench2d] ..."): each 2D stage of both engines
// re-run over lines 0-191 `reps` times on a copy of the 2D state as it is now
// (cache-warm, and after evicting the caches), in cycles per pixel at 3.2 GHz.
// Changes nothing in the machine. Needs the profiler clock (hds_prof_set_clock).
void hds_gpu2d_bench(HdsDs *ds, int reps);
// Rasterizer micro-benchmark ("[gxbench]" log line): _arm before a frame,
// whose render input is then copied; _run after it renders the copy `reps`
// times on 1, 2 and 3 threads (the worker roles' hardware threads) and logs
// the best times, checking the outputs are the same. The machine is unchanged.
void hds_gpu3d_bench_arm(HdsDs *ds);
void hds_gpu3d_bench_run(HdsDs *ds, int reps);
// Needs the profiler clock too.
// Reference timing, a diagnostic for comparing runs with the reference
// emulator (off by default): the ARM9's documented timings that the
// reference simplifies are replaced by its values (HdsArm.refTiming), and
// nonsequential main RAM data accesses cost the code fetch time (ARM9 18 /
// 16, ARM7 9 / 8 for 32 / 16 bits) instead of GBATEK's one bus cycle more.
// Set before the recompiler is attached.
void hds_ds_set_ref_timing(HdsDs *ds, int on);

// ---- Internal (between the core/ds files) ----
s64 hds_bus_time(HdsDs *ds, int cpu);                 // a CPU's current time in bus cycles
// The same, inline (hot paths)
static HDS_INLINE s64 hds_bus_time_now(const HdsDs *ds, int cpu)
{
    if (ds->evRunTime >= 0) return ds->evRunTime / 2;
    return cpu ? ds->arm7.cycles : ds->arm9.cycles / 2;
}
void hds_sched_set(HdsDs *ds, int ev, s64 masterTime);
void hds_sched_cancel(HdsDs *ds, int ev);
// hds_sched_set inline (hot paths): see hds_ds.cpp
static HDS_INLINE void hds_sched_set_now(HdsDs *ds, int ev, s64 masterTime)
{
    if (ds->evTime[ev] != masterTime)
    {
        ds->evTime[ev] = masterTime;
        if (!ds->evDirty)
        {
            if (masterTime < ds->evNext || (masterTime == ds->evNext && ev < ds->evNextIdx))
            {
                ds->evNext = masterTime;
                ds->evNextIdx = ev;
            }
            else if (ev == ds->evNextIdx)
                ds->evDirty = 1;
        }
    }
    // scheduled by the running ARM9 for before its target: it stops there
    // (the ARM7's catch-up target is not lowered: the reference only splits
    // its run there, with no visible effect)
    if (ds->curCpu == 0 && masterTime < ds->arm9.runTarget) ds->arm9.runTarget = masterTime;
}
void hds_irq_raise(HdsDs *ds, int cpu, u32 bits);
void hds_irq_update(HdsDs *ds, int cpu);
void hds_mem_init(HdsDs *ds);
void hds_vram_remap(HdsDs *ds);
void hds_fetch_invalidate(HdsDs *ds);   // after a change of WRAMCNT, TCM or CP15 mapping
u32 hds_io_read(HdsDs *ds, int cpu, u32 addr, int size);
void hds_io_write(HdsDs *ds, int cpu, u32 addr, u32 value, int size);
void hds_timer_write(HdsDs *ds, int cpu, int n, u32 value, int part);   // part: 0 reload, 1 control
u16 hds_timer_read(HdsDs *ds, int cpu, int n);
void hds_timer_event(HdsDs *ds, int cpu, int n);
void hds_dma_write(HdsDs *ds, int cpu, int n, u32 reg, u32 value);
void hds_dma_trigger(HdsDs *ds, int cpu, int mode);   // mode as in the control register
void hds_bus_jit_irq_regs(HdsDs *ds);                 // the recompiler's IME / IE / IF view (after a map or timing change)
void hds_bus_jit_math_regs(HdsDs *ds);                // ... and its maths unit view (HDS_JIT_OPT_MATHREGS; called by hds_bus_jit_irq_regs)
int hds_dma_armed(HdsDs *ds, int cpu, int mode);      // 1: an enabled channel waits for that start mode
void hds_ipc_sync_write(HdsDs *ds, int cpu, u16 value);
u16 hds_ipc_sync_read(HdsDs *ds, int cpu);
void hds_ipc_fifocnt_write(HdsDs *ds, int cpu, u16 value);
u16 hds_ipc_fifocnt_read(HdsDs *ds, int cpu);
void hds_ipc_send(HdsDs *ds, int cpu, u32 value);
u32 hds_ipc_recv(HdsDs *ds, int cpu);
void hds_math_write(HdsDs *ds, u32 addr, u32 value, int size);
u32 hds_math_read(HdsDs *ds, u32 addr, int size);
void hds_math_event(HdsDs *ds, int ev);
void hds_cart_reset(HdsDs *ds, int directBoot);
void hds_cart_boot_secure_area(HdsDs *ds, u8 *out);   // 2 KB, as the BIOS leaves them
// 1 when the cartridge's secure area is still encrypted (a retail dump that was
// not decrypted): the direct boot then needs the real ARM7 BIOS's KEY1 table.
int hds_cart_needs_key1(const HdsDs *ds);
u8 hds_cart_rom_byte(HdsCart *c, u32 a);              // a < romSize (memory or streamed)
void hds_cart_rom_free(HdsCart *c);
void hds_cart_write(HdsDs *ds, int cpu, u32 addr, u32 value, int size);
u32 hds_cart_read(HdsDs *ds, int cpu, u32 addr, int size);
u32 hds_cart_read_data(HdsDs *ds, int cpu);
void hds_cart_event(HdsDs *ds, int ev);
void hds_spi_reset(HdsDs *ds);
void hds_spi_write_cnt(HdsDs *ds, u16 value);
void hds_spi_write_data(HdsDs *ds, u8 value);
void hds_spi_event(HdsDs *ds);
void hds_rtc_reset(HdsDs *ds);
// The clock's date and time now (y m d h min s).
void hds_rtc_now(HdsDs *ds, u32 *ymdhms);
// Moves the power-on date so that the clock shows ymdhms now, when it is off by more than a second (called every
// frame by a player that follows the host's clock; within a second the two just tick at another moment, and the
// game's clock must not step back). aheadOk: a clock that is ahead (fast forward) is left alone. Returns 1 when moved.
int hds_rtc_sync(HdsDs *ds, const u32 *ymdhms, int aheadOk);
void hds_rtc_write(HdsDs *ds, u8 value);
u8 hds_rtc_read(HdsDs *ds);
void hds_firmware_default(u8 *fw);
// User settings override (both copies, CRCs updated): language 0-5 (< 0 keeps), nickname up to
// 10 ASCII characters (NULL / "" keeps). Takes effect at the next boot. Returns copies changed.
int hds_firmware_set_user(u8 *fw, int language, const char *nick);
int hds_firmware_set_mac(u8 *fw, const u8 *mac);   // Wi-Fi address (6 bytes); 1 done, 0 no valid Wi-Fi area
void hds_boot_direct(HdsDs *ds);

#endif
