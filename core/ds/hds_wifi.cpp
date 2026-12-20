// HarissaDS - the DS Wi-Fi hardware as a console that finds nobody (see hds_wifi.h).
//
// GBATEK "DS Wireless Communications": register map (read/write masks and
// power-on values), W_RANDOM, the timers and their IRQ14/IRQ15/IRQ13 rules,
// the transmit slots, W_TXSTAT values, TX header fields, the multiplay CMD
// sequence, BB / RF serial ports, the DS-Lite read-back of unused and
// write-only ports. Places where this file follows the model melonDS 1.1
// (src/Wifi.cpp, GPL-3, studied only) observed on hardware are marked
// "(melonDS model)": the transceiver power logic (UpdatePowerStatus), the
// 2048 us wake-up, IRQ01 for beacons / CMDs only when W_TXSTATCNT asks,
// W_CMD_STAT cleared when read, and passive (side-effect free) port mirrors.
#include "hds_wifi.h"
#include "hds_ds.h"
#include "hds_state.h"

#include <stdlib.h>
#include <string.h>

#include "../common/hds_endian.h"
#include "../common/hds_log.h"

#define BUS_HZ 33513982
#define NONE 0xFFFFFFFFFFFFFFFFull

// ---------------------------------------------------------------------------
// Register map

enum { K_UNUSED = 0, K_RW, K_RO, K_WO, K_ZERO };

struct RegDef
{
    u16 addr, mask, init;
    u8 kind;
};

// GBATEK "DS Wifi I/O Map": address, writable bits, power-on value. K_RO:
// read-only (hardware-held), K_WO: write-only (reads see other ports, DS-Lite
// column of "Known (W) Mirrors"). Registers with side effects are handled in
// wifi_read / wifi_write first; their entries only give the stored bits.
static const RegDef s_regs[] = {
    { 0x000, 0x0000, 0xC340, K_RO }, { 0x004, 0x9FFF, 0x0000, K_RW }, { 0x006, 0x007F, 0x0000, K_RW },
    { 0x008, 0xFFFF, 0x0000, K_RW }, { 0x00A, 0xFFFF, 0x0000, K_RW }, { 0x010, 0x0000, 0x0000, K_RO },
    { 0x012, 0xFFFF, 0x0000, K_RW }, { 0x018, 0xFFFF, 0x0000, K_RW }, { 0x01A, 0xFFFF, 0x0000, K_RW },
    { 0x01C, 0xFFFF, 0x0000, K_RW }, { 0x020, 0xFFFF, 0x0000, K_RW }, { 0x022, 0xFFFF, 0x0000, K_RW },
    { 0x024, 0xFFFF, 0x0000, K_RW }, { 0x028, 0x000F, 0x0000, K_RW }, { 0x02A, 0x07FF, 0x0000, K_RW },
    { 0x02C, 0xFFFF, 0x0707, K_RW }, { 0x02E, 0x0001, 0x0000, K_RW }, { 0x030, 0xFF0E, 0x0000, K_RW },
    { 0x032, 0xFFFF, 0x0000, K_RW }, { 0x034, 0x0000, 0x0000, K_RO }, { 0x036, 0x0003, 0x0001, K_RW },
    { 0x038, 0x0007, 0x0003, K_RW }, { 0x03C, 0x0000, 0x0200, K_RO }, { 0x040, 0x8001, 0x0000, K_RW },
    { 0x044, 0x0000, 0x0000, K_RO }, { 0x048, 0x0003, 0x0000, K_RW }, { 0x050, 0xFFFF, 0x4000, K_RW },
    { 0x052, 0xFFFF, 0x4800, K_RW }, { 0x054, 0x0000, 0x0000, K_RO }, { 0x056, 0x0FFF, 0x0000, K_RW },
    { 0x058, 0x1FFE, 0x0000, K_RW }, { 0x05A, 0x0FFF, 0x0000, K_RW }, { 0x05C, 0x0FFF, 0x0000, K_RW },
    { 0x060, 0x0000, 0x0000, K_RO }, { 0x062, 0x1FFE, 0x0000, K_RW }, { 0x064, 0x0FFF, 0x0000, K_RW },
    { 0x068, 0x1FFE, 0x0000, K_RW }, { 0x06C, 0x0FFF, 0x0000, K_RW }, { 0x070, 0x0000, 0x0000, K_WO },
    { 0x074, 0x1FFE, 0x0000, K_RW }, { 0x076, 0x0FFF, 0x0000, K_RW }, { 0x078, 0x0000, 0x0000, K_WO },
    { 0x080, 0xFFFF, 0x0000, K_RW }, { 0x084, 0x00FF, 0x0000, K_RW }, { 0x088, 0x00FF, 0x0000, K_RW },
    { 0x08C, 0x03FF, 0x0064, K_RW }, { 0x08E, 0x00FF, 0x0000, K_RW }, { 0x090, 0xFFFF, 0x0000, K_RW },
    { 0x094, 0xFFFF, 0x0000, K_RW }, { 0x098, 0x0000, 0x0000, K_RO }, { 0x09C, 0xFFFF, 0x0050, K_RW },
    { 0x0A0, 0xFFFF, 0x0000, K_RW }, { 0x0A4, 0xFFFF, 0x0000, K_RW }, { 0x0A8, 0xFFFF, 0x0000, K_RW },
    { 0x0AC, 0x0000, 0x0000, K_WO }, { 0x0AE, 0x0000, 0x0000, K_WO }, { 0x0B0, 0x0000, 0x0010, K_RO },
    { 0x0B4, 0x0000, 0x0000, K_WO }, { 0x0B6, 0x0000, 0x0000, K_RO }, { 0x0B8, 0x0000, 0x0000, K_RO },
    { 0x0BA, 0x0000, 0x0000, K_RO }, { 0x0BC, 0x0003, 0x0001, K_RW }, { 0x0C0, 0xFFFF, 0x0000, K_RW },
    { 0x0C4, 0xFFFF, 0x0000, K_RW }, { 0x0C8, 0x0000, 0x0000, K_RO }, { 0x0D0, 0x1FFF, 0x0401, K_RW },
    { 0x0D4, 0x0003, 0x0001, K_RW }, { 0x0D8, 0x0FFF, 0x0004, K_RW }, { 0x0DA, 0xFFFF, 0x0602, K_RW },
    { 0x0E0, 0x000F, 0x0008, K_RW }, { 0x0E8, 0x0001, 0x0000, K_RW }, { 0x0EA, 0x0001, 0x0000, K_RW },
    { 0x0EC, 0x3F1F, 0x3F03, K_RW }, { 0x0EE, 0x0001, 0x0001, K_RW }, { 0x0F0, 0x0000, 0x0000, K_RO },
    { 0x0F2, 0x0000, 0x0000, K_RO }, { 0x0F4, 0x0000, 0x0000, K_RO }, { 0x0F6, 0x0000, 0x0000, K_RO },
    { 0x0F8, 0x0000, 0x0000, K_RO }, { 0x0FA, 0x0000, 0x0000, K_RO }, { 0x0FC, 0x0000, 0x0000, K_RO },
    { 0x0FE, 0x0000, 0x0000, K_RO }, { 0x100, 0x0000, 0x0000, K_RO }, { 0x102, 0x0000, 0x0000, K_RO },
    { 0x104, 0x0000, 0x0000, K_RO }, { 0x106, 0x0000, 0x0000, K_RO }, { 0x10C, 0x0000, 0x0000, K_RO },
    { 0x110, 0xFFFF, 0x0000, K_RW }, { 0x118, 0x0000, 0x0000, K_RO }, { 0x11C, 0xFFFF, 0x0000, K_RW },
    { 0x120, 0x81FF, 0x0048, K_RW }, { 0x122, 0xFFFF, 0x4840, K_RW }, { 0x124, 0xFFFF, 0x0000, K_RW },
    { 0x126, 0x0000, 0x0080, K_RO }, { 0x128, 0xFFFF, 0x0000, K_RW }, { 0x12A, 0x0000, 0x1000, K_RO },
    { 0x130, 0x0FFF, 0x0142, K_RW }, { 0x132, 0x8FFF, 0x8064, K_RW }, { 0x134, 0xFFFF, 0xFFFF, K_RW },
    { 0x140, 0xFFFF, 0x0000, K_RW }, { 0x142, 0xFFFF, 0x2443, K_RW }, { 0x144, 0x00FF, 0x0042, K_RW },
    { 0x146, 0x00FF, 0x0016, K_RW }, { 0x148, 0x00FF, 0x0016, K_RW }, { 0x14A, 0x00FF, 0x0016, K_RW },
    { 0x14C, 0xFFFF, 0x162C, K_RW }, { 0x150, 0xFF3F, 0x0204, K_RW }, { 0x154, 0x7A7F, 0x0058, K_RW },
    { 0x158, 0xFFFF, 0x00B5, K_WO }, { 0x15A, 0xFFFF, 0x0000, K_WO }, { 0x15C, 0x0000, 0x00B5, K_RO },
    { 0x15E, 0x0000, 0x0000, K_RO }, { 0x160, 0x4100, 0x0100, K_RW }, { 0x168, 0x800F, 0x800D, K_RW },
    { 0x16A, 0x0000, 0x0001, K_RO }, { 0x170, 0x0000, 0x0000, K_RO }, { 0x172, 0x0000, 0x0000, K_RO },
    { 0x174, 0x0000, 0x0000, K_RO }, { 0x176, 0x0000, 0x0000, K_RO }, { 0x178, 0x0000, 0x0000, K_WO },
    { 0x17C, 0xFFFF, 0x0800, K_RW }, { 0x17E, 0xFFFF, 0xC008, K_RW }, { 0x180, 0x0000, 0x0000, K_RO },
    { 0x184, 0x413F, 0x0018, K_RW }, { 0x188, 0x0000, 0x0000, K_ZERO }, { 0x190, 0xFFFF, 0x0000, K_RW },
    { 0x194, 0x0007, 0x0000, K_RW }, { 0x198, 0x000F, 0x0000, K_RW }, { 0x19C, 0x0000, 0x0004, K_RO },
    { 0x1A0, 0x0933, 0x0000, K_RW }, { 0x1A2, 0x0003, 0x0001, K_RW }, { 0x1A4, 0xFFFF, 0x0000, K_RW },
    { 0x1A8, 0x0000, 0x0000, K_RO }, { 0x1AA, 0xFFFF, 0x0000, K_RW }, { 0x1AC, 0x0000, 0x0000, K_RO },
    { 0x1AE, 0xFFFF, 0x0000, K_RW }, { 0x1B0, 0x00FF, 0x0000, K_RW }, { 0x1B2, 0xFFFF, 0x0000, K_RW },
    { 0x1B4, 0xFFFF, 0x0000, K_RW }, { 0x1B6, 0xFFFF, 0x0000, K_RW }, { 0x1B8, 0x00FF, 0x0000, K_RW },
    { 0x1BA, 0x00FF, 0x0000, K_RW }, { 0x1BC, 0xFFFF, 0x0000, K_RW }, { 0x1BE, 0xFFFF, 0x0000, K_RW },
    { 0x1C0, 0x00FF, 0x0000, K_RW }, { 0x1C4, 0x0000, 0x0000, K_RO }, { 0x1D0, 0xFF00, 0x0000, K_RW },
    { 0x1D2, 0xFFFF, 0x0000, K_RW }, { 0x1D4, 0xFFFF, 0x0000, K_RW }, { 0x1D6, 0xFFFF, 0x0000, K_RW },
    { 0x1D8, 0xFFFF, 0x0000, K_RW }, { 0x1DA, 0xFFFF, 0x0000, K_RW }, { 0x1DC, 0xFFFF, 0x0000, K_RW },
    { 0x1DE, 0xFFFF, 0x0000, K_RW }, { 0x1F0, 0x0003, 0x0000, K_RW }, { 0x204, 0x0000, 0x0000, K_RO },
    { 0x208, 0x0000, 0x0000, K_RO }, { 0x20C, 0x0000, 0x0000, K_WO }, { 0x210, 0x0000, 0x0000, K_RO },
    { 0x214, 0x0000, 0x0009, K_RO }, { 0x21C, 0x0000, 0x0000, K_WO }, { 0x220, 0xFFFF, 0x0000, K_RW },
    { 0x224, 0x0003, 0x0003, K_RW }, { 0x228, 0x0000, 0x0000, K_WO }, { 0x230, 0x00FF, 0x0047, K_RW },
    { 0x234, 0x0EFF, 0x0EFF, K_RW }, { 0x238, 0xFFFF, 0x0000, K_RW }, { 0x23C, 0x0000, 0x0000, K_RO },
    { 0x244, 0xFFFF, 0x0000, K_RW }, { 0x248, 0xFFFF, 0x0000, K_RW }, { 0x24C, 0x0000, 0x0000, K_RO },
    { 0x24E, 0x0000, 0x0000, K_RO }, { 0x250, 0x0000, 0x0000, K_RO }, { 0x254, 0x0000, 0xEEEE, K_RO },
    { 0x258, 0x0000, 0x0000, K_RO }, { 0x25C, 0x0000, 0x0000, K_RO }, { 0x260, 0x0000, 0x0FEF, K_RO },
    { 0x264, 0x0000, 0x0000, K_RO }, { 0x268, 0x0000, 0x0005, K_RO }, { 0x270, 0x0000, 0x0000, K_RO },
    { 0x274, 0x0000, 0x0001, K_RO }, { 0x278, 0xFFFF, 0x000F, K_RW }, { 0x27C, 0x0000, 0x000A, K_RO },
    { 0x290, 0xFFFF, 0xFFFF, K_RW }, { 0x298, 0x0000, 0x0000, K_WO }, { 0x2A0, 0xFFFF, 0x0000, K_RW },
    { 0x2A2, 0x0000, 0x7FFF, K_RO }, { 0x2A4, 0x0000, 0x0000, K_RO }, { 0x2A8, 0x0000, 0x0000, K_WO },
    { 0x2AC, 0x0000, 0x0038, K_RO }, { 0x2B0, 0x0000, 0x0000, K_WO }, { 0x2B4, 0x0103, 0x0000, K_RW },
    { 0x2B8, 0x0000, 0x0000, K_RO }, { 0x2C0, 0x0001, 0x0000, K_RW }, { 0x2C4, 0x0000, 0x000A, K_RO },
    { 0x2C8, 0x0000, 0x0000, K_RO }, { 0x2CC, 0x0000, 0x0000, K_RO }, { 0x2D8, 0x0000, 0x0000, K_ZERO },
    { 0x2DA, 0x0000, 0x0000, K_ZERO }, { 0x2DC, 0x0000, 0x0000, K_ZERO }, { 0x2DE, 0x0000, 0x0000, K_ZERO },
    { 0x2E0, 0x0000, 0x0000, K_ZERO }, { 0x2E2, 0x0000, 0x0000, K_ZERO }, { 0x2E4, 0x0000, 0x0000, K_ZERO },
    { 0x2E6, 0x0000, 0x0000, K_ZERO }, { 0x2F0, 0xFFFF, 0x0000, K_RW }, { 0x2F2, 0xFFFF, 0x0000, K_RW },
    { 0x2F4, 0xFFFF, 0x0000, K_RW }, { 0x2F6, 0xFFFF, 0x0000, K_RW },
};

// Per halfword of the register file: kind and writable bits (built once from s_regs)
static u8 s_kind[0x800];
static u16 s_mask[0x800];
static int s_built;

static void build_map(void)
{
    u32 i;
    if (s_built) return;
    for (i = 0; i < sizeof(s_regs) / sizeof(s_regs[0]); i++)
    {
        s_kind[s_regs[i].addr >> 1] = s_regs[i].kind;
        s_mask[s_regs[i].addr >> 1] = s_regs[i].mask;
    }
    s_built = 1;
}

#define IO(r) (w->io[(r) >> 1])

// W_RF_STATUS -> W_RF_PINS (GBATEK "DS Wifi Status": RX.ON bit 7, TX.ON bit 6, bit 2 always high)
static const u16 s_pins[10] = { 0x04, 0x84, 0x04, 0x46, 0x04, 0x84, 0x87, 0x04, 0x46, 0x46 };

// ---------------------------------------------------------------------------
// Time: global microseconds of the bus clock, and the unit's own clock

static s64 us_tick(s64 bus)
{
    s64 q = bus / BUS_HZ, r = bus % BUS_HZ;
    return q * 1000000 + r * 1000000 / BUS_HZ;
}

// First bus cycle of global microsecond t
static s64 bus_of_tick(s64 t)
{
    s64 q = t / 1000000, r = t % 1000000;
    return q * BUS_HZ + (r * BUS_HZ + 999999) / 1000000;
}

static s64 bus_now(HdsDs *ds) { return hds_bus_time(ds, 1); }

// ---- The link to other consoles (hds_air.h; NULL without one) ----

#define TICK_US 1024       // a host with clients says at least this often that it is still silent
#define POLL_US 512        // how often a listening console looks for a frame (melonDS model)
#define GAPS 8
#define HEARD 16

enum { RX_NONE = 0, RX_PENDING, RX_DATA };

struct HdsWifiLink
{
    HdsAir air;
    s64 off;               // air time - global microseconds of the bus clock
    int client;            // follows a host, up to:
    u64 horizon;           // (air time)
    u8 aid;
    u8 host[6];            // its address
    u16 clients, expect;   // host: associated clients that follow / were accepted (they need its ticks)
    u64 promise;           // host: air time up to which the clients were let go
    u64 lastAckEnd;        // host: end of the last ACK, for the gaps to what came next
    u32 gap[GAPS];
    int gaps;
    u64 poll;              // next look for a frame (Wi-Fi clock)
    int rxState;
    u64 rxAt;              // Wi-Fi clock: start (RX_PENDING), end (RX_DATA)
    HdsAirFrame rx;
    u32 rxLen;             // length written to the RX buffer (cropped)
    u16 got;               // replies to the running CMD, one per client in its slot
    int replyNext;
    u64 replyAt[16];
    HdsAirFrame reply[16];
    int seqSeen;           // last CMD's sequence number
    u8 heard[HEARD][6];    // addresses frames came from: a frame sent to one of them is acknowledged
    int nHeard;
    u64 armAt, armHash;    // W_TXBUF_REPLY1 armed (Wi-Fi clock)
    HdsAirFrame tx;
    HdsAirStats stats;
};

static u64 wclock(const HdsWifi *w, s64 bus)
{
    return w->on ? w->clk + (u64)(us_tick(bus) - w->clkTick) : w->clk;
}

static u16 ram16(const HdsWifi *w, u32 off) { return hds_load_le16(w->ram + (off & 0x1FFE)); }
static void ram16w(HdsWifi *w, u32 off, u16 v) { hds_store_le16(w->ram + (off & 0x1FFE), v); }

// ---- Counters computed from the clock ----

static int counting(const HdsWifi *w) { return w->on && (IO(0x0E8) & 1); }

static u64 us_count(const HdsWifi *w, u64 now) { return (IO(0x0E8) & 1) ? w->usCount + (now - w->usAt) : w->usCount; }

static void us_freeze(HdsWifi *w, u64 now)
{
    w->usCount = us_count(w, now);
    w->usAt = now;
}

static u32 cmd_left(const HdsWifi *w, u64 now)
{
    u64 d;
    if (!(IO(0x0EE) & 1)) return w->cmdUs;
    d = now - w->cmdAt;
    return d >= w->cmdUs ? 0 : w->cmdUs - (u32)d;
}

static void cmd_freeze(HdsWifi *w, u64 now)
{
    w->cmdUs = cmd_left(w, now);
    w->cmdAt = now;
}

static u32 content_free(const HdsWifi *w, u64 now)
{
    u64 d = now - w->cfAt;
    return d >= w->contentFree ? 0 : w->contentFree - (u32)d;
}

// ---------------------------------------------------------------------------
// Interrupts

static void set_irq(HdsDs *ds, u16 bits)
{
    HdsWifi *w = &ds->wifi;
    u16 old = IO(0x010) & IO(0x012);
    IO(0x010) |= bits & 0xFBFF;   // no IRQ10
    // ARM7 IF bit 24 only on a 0 -> non-zero change of W_IF AND W_IE (GBATEK "DS Wifi Interrupts")
    if (!old && (IO(0x010) & IO(0x012))) hds_irq_raise(ds, 1, HDS_IRQ_WIFI);
}

// Wi-Fi clock -> air time and back (while the unit is on)
static u64 air_of(const HdsWifi *w, const HdsWifiLink *l, u64 m) { return (u64)(w->clkTick + (s64)(m - w->clk) + l->off); }
static u64 clock_of(const HdsWifi *w, const HdsWifiLink *l, u64 air) { return w->clk + (u64)((s64)air - l->off - w->clkTick); }

static void set_status(HdsWifi *w, int s)
{
    IO(0x214) = (u16)s;
    IO(0x19C) = s_pins[s];
}

// ---------------------------------------------------------------------------
// Transceiver power (melonDS model of W_POWERSTATE / W_POWERFORCE /
// W_MODE_RST bit 0 / W_POWER_TX / W_POWERDOWNCTRL; GBATEK documents the
// registers but not how they combine)

static void fire_tx(HdsDs *ds, u64 now);

static void power_update(HdsDs *ds, u64 now, int req)   // req: 1 wake up, -1 power down, 0 re-evaluate
{
    HdsWifi *w = &ds->wifi;
    int cur = 0, want;
    if (IO(0x034) == 1) cur |= 1;                // transceiver on
    if (!(IO(0x03C) & 0x0200)) cur |= 2;         // awake
    want = cur;
    if (IO(0x040) & 0x8000) want = (IO(0x040) & 1) ? 0 : 3;
    else if (!(IO(0x004) & 1)) want = 0;
    else
    {
        if (req == 0)
        {
            if ((IO(0x03C) & 0x0202) == 0x0202) req = 1;          // enable requested while disabled
            else if ((IO(0x03C) & 0x0201) == 0x0001) req = -1;
        }
        if (req == -1 && (IO(0x048) & 1)) req = 0;              // power-down inhibited
        if (req == 1) want = 3;
        else if (req == -1) want = IO(0x048) ? 3 : 0;
        else if (IO(0x048) & 2) want = 3;
    }
    if (want == cur) return;
    if (want & 1)
    {
        if (!(cur & 1))
        {
            IO(0x034) = 1;
            set_status(w, 1);
        }
    }
    else
    {
        IO(0x034) = 2;   // going off once the current frame is out
        if (w->tx.slot < 0)
        {
            IO(0x034) = 0;
            set_status(w, 9);
        }
    }
    if (want & 2)
    {
        IO(0x03C) |= 0x0100;
        if (!(cur & 2) && !w->powerUp)
        {
            w->powerUp = 1;
            w->powerUpEnd = now + 2048;   // (melonDS model: wake-up delay, IRQ11 at the request)
            set_irq(ds, 1 << 11);
        }
    }
    else
    {
        IO(0x03C) = (u16)((IO(0x03C) & ~0x0101) | 0x0200);
        w->powerUp = 0;
    }
}

static void power_up_done(HdsDs *ds, u64 now)
{
    HdsWifi *w = &ds->wifi;
    w->powerUp = 0;
    IO(0x03C) = 0;
    set_status(w, 1);
    power_update(ds, now, 0);
    fire_tx(ds, now);
}

// The PDC side effects of W_MODE_WEP / W_POWER_TX / W_POWERDOWNCTRL (melonDS model)
static void power_tx_mode(HdsWifi *w)
{
    if (!(IO(0x038) & 2)) return;
    if ((IO(0x006) & 7) == 1) IO(0x048) |= 2;
    else if ((IO(0x006) & 7) == 2) IO(0x048) = 3;
}

// ---------------------------------------------------------------------------
// Transmitter

enum { TXP_PREAMBLE = 0, TXP_DATA, TXP_ACKWAIT, TXP_REPLY, TXP_ACKPRE, TXP_ACKDATA, TXP_CMDWAIT,
       TXP_SLOTWAIT, TXP_SLOTDATA };   // slot 5 only: a client's reply (its turn, then the data)
#define SLOT_REPLY 5
#define SLOT_EMPTY 6   // ... with no reply armed: the MAC answers with an empty frame

#define ACK_TIMEOUT 314   // SIFS 10 + an ACK at 1 Mbit/s with a long preamble (192 + 14 x 8): retry after it

// The carrier's side of the transmitter (below)
static void link_send_tx(HdsDs *ds, u64 now);
static void link_send_ack(HdsDs *ds, u64 now);
static void link_collect(HdsDs *ds, u64 now);
static int link_heard(const HdsWifiLink *l, const u8 *mac);

static const u16 s_slotReg[5] = { 0x0A0, 0x090, 0x0A4, 0x0A8, 0x080 };

static u32 preamble_us(const HdsWifi *w, int rate2) { return rate2 && w->preambleTx ? 96 : 192; }
static u32 bytes_us(int rate2, u32 n) { return n * (rate2 ? 4u : 8u); }

static int popcount16(u16 v)
{
    int n = 0;
    while (v) { n += v & 1; v >>= 1; }
    return n;
}

// W_TXBUSY bits 0-3: requested (slot bit 15 and W_TXREQ_READ bit) or in progress; bit 4: the beacon's
static void update_busy(HdsWifi *w)
{
    u16 busy = IO(0x0B6) & 0x10;
    int s;
    for (s = 0; s < 4; s++)
        if ((IO(s_slotReg[s]) & 0x8000) && (IO(0x0B0) & (1 << s))) busy |= (u16)(1 << s);
    if (w->tx.slot >= 0 && w->tx.slot < 4) busy |= (u16)(1 << w->tx.slot);
    IO(0x0B6) = busy;
}

static u32 cmd_exchange_us(const HdsWifi *w)
{
    const HdsWifiTx *t = &w->tx;
    return preamble_us(w, t->rate2) + bytes_us(t->rate2, t->len) + 16 + (10 + IO(0x0C4)) * (u32)popcount16(t->clients) +
           preamble_us(w, t->rate2) + bytes_us(t->rate2, 32);
}

static void start_attempt(HdsWifi *w, u64 now)
{
    w->tx.phase = TXP_PREAMBLE;
    w->tx.end = now + preamble_us(w, w->tx.rate2);
    w->tx.failed = 0;
    w->tx.clientFail = 0;
    set_status(w, 3);
}

static void finish_tx(HdsDs *ds, u64 now)
{
    HdsWifi *w = &ds->wifi;
    w->tx.slot = -1;
    update_busy(w);
    if (IO(0x034) == 2 || (IO(0x03C) & 0x0200))
    {
        IO(0x034) = 0;   // the power-down waited for this frame
        set_status(w, 9);
    }
    else
        set_status(w, 1);
    fire_tx(ds, now);
}

static void start_tx(HdsDs *ds, int slot, u64 now)
{
    HdsWifi *w = &ds->wifi;
    HdsWifiTx *t = &w->tx;
    u32 a = (u32)(IO(s_slotReg[slot]) & 0x0FFF) << 1;
    t->slot = slot;
    t->addr = a;
    t->len = ram16(w, a + 0x0A) & 0x3FFF;
    t->rate2 = w->ram[(a + 8) & 0x1FFF] == 0x14;
    t->error = w->ram[(a + 4) & 0x1FFF] > 2;
    t->clients = 0;
    if (slot == 1)
    {
        // multiplay CMD: the slaves addressed are in the frame body's second halfword (GBATEK)
        t->clients = ram16(w, a + 0x0C + 24 + 2) & 0xFFFE;
        if (cmd_left(w, now) < cmd_exchange_us(w))
        {
            // not enough W_CMD_COUNT time for one exchange: fails when it runs out
            ram16w(w, a, 0x0005);
            t->phase = TXP_CMDWAIT;
            t->end = now + cmd_left(w, now);
            update_busy(w);
            return;
        }
    }
    start_attempt(w, now);
    update_busy(w);
}

static void fire_tx(HdsDs *ds, u64 now)
{
    HdsWifi *w = &ds->wifi;
    u16 req;
    update_busy(w);
    if (w->tx.slot >= 0) return;
    if (ds->wifiLink && ds->wifiLink->rxState == RX_DATA) return;   // a frame is coming in: after it
    req = IO(0x0B6);
    if ((req & 2) && (IO(0x03C) & 0x0200)) power_update(ds, now, 1);   // a CMD wakes the transceiver up (melonDS model)
    if (IO(0x03C) & 0x0200) return;                                     // asleep: waits
    if (w->powerUp) return;
    // consoles that follow this one run until the time it promised them silence: until then the air is taken (as by
    // another station's frame); link_moment comes back then
    if (ds->wifiLink && ds->wifiLink->expect && (s64)(now - clock_of(w, ds->wifiLink, ds->wifiLink->promise)) < 0) return;
    if (req & 0x10) { start_tx(ds, 4, now); return; }
    if (IO(0x004) & 1)   // TX master enable for LOC1-3 (GBATEK W_MODE_RST bit 0)
    {
        if (req & 8) { start_tx(ds, 3, now); return; }
        if (req & 4) { start_tx(ds, 2, now); return; }
    }
    if (req & 2) { start_tx(ds, 1, now); return; }
    if ((IO(0x004) & 1) && (req & 1)) start_tx(ds, 0, now);
}

// IRQ07: the preamble is out, the data starts
static void tx_data_start(HdsDs *ds, u64 now)
{
    HdsWifi *w = &ds->wifi;
    HdsWifiTx *t = &w->tx;
    u16 reg = IO(s_slotReg[t->slot]);
    int seq = !(IO(0x194) & 4) && w->ram[(t->addr + 4) & 0x1FFF] == 0 && (t->slot == 4 || !(reg & 0x2000));
    if (seq)
    {
        ram16w(w, t->addr + 0x0C + 22, (u16)(IO(0x210) << 4));
        IO(0x210) = (IO(0x210) + 1) & 0x0FFF;
    }
    IO(0x268) = (u16)(((t->addr + 0x0C) >> 1) & 0x0FFF);
    IO(0x19C) |= 2;
    if (ds->wifiLink) link_send_tx(ds, now);
    set_irq(ds, 1 << 7);
    t->phase = TXP_DATA;
    t->end = now + bytes_us(t->rate2, t->len);
}

static void tx_loc_done(HdsDs *ds, u64 now)
{
    HdsWifi *w = &ds->wifi;
    HdsWifiTx *t = &w->tx;
    int idx = t->slot == 0 ? 0 : t->slot - 1;   // LOC1 / LOC2 / LOC3
    u16 reg = IO(s_slotReg[t->slot]);
    // only group addresses (first DA byte bit 0) pass without an ACK; nobody answers anything else
    int group = w->ram[(t->addr + 0x0C + 4) & 0x1FFF] & 1;
    IO(0x19C) &= ~2;
    if (!group && ds->wifiLink && link_heard(ds->wifiLink, w->ram + ((t->addr + 0x0C + 4) & 0x1FFE))) group = 1;   // acknowledged
    if (!group)
    {
        u16 n = (u16)((IO(0x1C0) & 0xFF) < 0xFF ? (IO(0x1C0) & 0xFF) + 1 : 0xFF);
        IO(0x1C0) = n;
        set_irq(ds, (u16)((1 << 1) | (1 << 3) | (n > 0x7F ? 1 << 5 : 0)));   // IRQ01 / IRQ03 after every attempt
        if (IO(0x02C) & 0xFF)
        {
            IO(0x02C) = (u16)((IO(0x02C) & 0xFF00) | ((IO(0x02C) - 1) & 0xFF));
            t->phase = TXP_ACKWAIT;
            t->end = now + ACK_TIMEOUT;
            return;
        }
        t->failed = 1;
    }
    ram16w(w, t->addr, t->failed ? 0x0003 : 0x0001);
    w->ram[(t->addr + 5) & 0x1FFF] = 0;
    IO(0x0B8) = (u16)(1 | ((t->failed || t->error) ? 2 : 0) | ((reg & 0x1000) ? 0x0700 : 0) | (idx << 12));
    set_irq(ds, 1 << 1);
    IO(s_slotReg[t->slot]) &= 0x7FFF;
    finish_tx(ds, now);
}

static void tx_cmd_finish(HdsDs *ds, u64 now)
{
    HdsWifi *w = &ds->wifi;
    IO(0x090) &= 0x7FFF;
    set_irq(ds, 1 << 12);
    finish_tx(ds, now);
}

static void tx_phase_end(HdsDs *ds, u64 now)
{
    HdsWifi *w = &ds->wifi;
    HdsWifiTx *t = &w->tx;
    switch (t->phase)
    {
    case TXP_PREAMBLE: tx_data_start(ds, now); return;
    case TXP_ACKWAIT: start_attempt(w, now); return;
    case TXP_DATA:
        if (t->slot == 4)
        {
            IO(0x19C) &= ~2;
            ram16w(w, t->addr, 0x0001);
            w->ram[(t->addr + 5) & 0x1FFF] = 0;
            if (IO(0x008) & 0x8000)
            {
                IO(0x0B8) = 0x0301;
                set_irq(ds, 1 << 1);
            }
            IO(0x0B6) &= ~0x10;
            finish_tx(ds, now);
            return;
        }
        if (t->slot != 1) { tx_loc_done(ds, now); return; }
        // CMD data out: wait for the slaves' replies (16 + (10 + W_CMD_REPLYTIME) per slave, GBATEK)
        if (IO(0x008) & 0x4000)
        {
            IO(0x0B8) = 0x0800;
            set_irq(ds, 1 << 1);
        }
        IO(0x19C) &= ~2;
        set_status(w, 5);
        t->phase = TXP_REPLY;
        t->end = now + 16 + (10 + IO(0x0C4)) * (u32)popcount16(t->clients);
        if (ds->wifiLink) link_collect(ds, now);
        return;
    case TXP_REPLY:
        t->clientFail = t->clients;   // without a link no slave ever answers
        if (ds->wifiLink) t->clientFail &= (u16)~ds->wifiLink->got;
        set_status(w, 8);
        IO(0x268) = 0x0FC0;
        t->phase = TXP_ACKPRE;
        t->end = now + preamble_us(w, t->rate2);
        return;
    case TXP_ACKPRE:
        if (ds->wifiLink) link_send_ack(ds, now);
        set_irq(ds, 1 << 7);
        t->phase = TXP_ACKDATA;
        t->end = now + bytes_us(t->rate2, 32);
        return;
    case TXP_ACKDATA:
        {
            int i;
            if (IO(0x008) & 0x2000)
            {
                IO(0x0B8) = 0x0B01;
                set_irq(ds, 1 << 1);
            }
            for (i = 1; i < 16; i++)
                if (t->clientFail & (1 << i))
                {
                    // W_CMD_STAT 1D0h-1DFh: one error count byte per slave
                    u32 r = 0x1D0 + i;
                    u16 v = IO(r & ~1u);
                    u32 sh = (r & 1) * 8;
                    u32 b = ((v >> sh) & 0xFF) + 1;
                    if (b > 0xFF) b = 0xFF;
                    IO(r & ~1u) = (u16)((v & ~(0xFF << sh)) | (b << sh));
                }
            ram16w(w, t->addr, t->clientFail ? 0x0005 : 0x0001);
            ram16w(w, t->addr + 2, t->clientFail);
            IO(0x210) = (IO(0x210) + 1) & 0x0FFF;
            if (ds->wifiLink && !t->clientFail) w->ram[(t->addr + 4) & 0x1FFF] += w->ram[(t->addr + 4) & 0x1FFF] < 0xFF;
            if (!t->clientFail) { tx_cmd_finish(ds, now); return; }
            if (ds->wifiLink) t->clients = t->clientFail;   // only the missing ones are asked again
            // missing replies: the CMD goes again while W_CMD_COUNT leaves time for an exchange,
            // else IRQ12 when it reaches zero (GBATEK "DS Wifi Multiplay Master")
            if ((IO(0x0EE) & 1) && cmd_left(w, now) >= cmd_exchange_us(w))
            {
                start_attempt(w, now);
                return;
            }
            if ((IO(0x0EE) & 1) && cmd_left(w, now) > 0)
            {
                set_status(w, 1);
                t->phase = TXP_CMDWAIT;
                t->end = now + cmd_left(w, now);
                return;
            }
            tx_cmd_finish(ds, now);
        }
        return;
    case TXP_CMDWAIT: tx_cmd_finish(ds, now); return;
    case TXP_SLOTWAIT:
        set_irq(ds, 1 << 7);
        set_status(w, 8);
        t->phase = TXP_SLOTDATA;
        t->end = now + bytes_us(t->rate2, t->len);
        return;
    case TXP_SLOTDATA:
        if (t->slot == SLOT_EMPTY) IO(0x210) = (IO(0x210) + 1) & 0x0FFF;
        else if (IO(0x008) & 0x1000)
        {
            IO(0x0B8) = 0x0401;
            set_irq(ds, 1 << 1);
        }
        finish_tx(ds, now);
        return;
    }
}

// ---------------------------------------------------------------------------
// Timers: millisecond (1024 us) boundaries, IRQ14 / IRQ15 / IRQ13

static void irq14(HdsDs *ds, u64 now, int source)   // 0 compare match, 1 W_BEACON_COUNT, 2 forced
{
    HdsWifi *w = &ds->wifi;
    if (source != 2) IO(0x11C) = IO(0x08C);   // done even without W_US_COMPARECNT, not when forced
    if (source == 1 && w->blockBeacon) return;
    if (!(IO(0x0EA) & 1)) return;
    set_irq(ds, 1 << 14);
    IO(0x134) = 0xFFFF;
    IO(0x0B0) &= 0xFFF2;
    if (IO(0x080) & 0x8000) IO(0x0B6) |= 0x10;
    if (IO(0x088) == 0) IO(0x088) = IO(0x08E);
    IO(0x088) = (IO(0x088) - 1) & 0xFF;
    fire_tx(ds, now);
}

static void irq13(HdsDs *ds, u64 now)
{
    HdsWifi *w = &ds->wifi;
    set_irq(ds, 1 << 13);
    // auto sleep (GBATEK: W_POWER_TX bit 1 clear; melonDS model: not in W_MODE_WEP mode 3)
    if ((IO(0x006) & 7) != 3 && !(IO(0x038) & 2)) power_update(ds, now, -1);
}

static void tu_boundary(HdsDs *ds, u64 now)
{
    HdsWifi *w = &ds->wifi;
    u64 c = us_count(w, now);
    if ((IO(0x0EA) & 1) && (c & ~0x3FFull) == w->usCompare)
    {
        w->blockBeacon = 0;
        irq14(ds, now, 0);
    }
    if (IO(0x11C))
    {
        IO(0x11C)--;
        if (!IO(0x11C)) irq14(ds, now, 1);   // (reloads W_BEACON_COUNT)
    }
    if (IO(0x134))
    {
        IO(0x134)--;
        if (!IO(0x134)) irq13(ds, now);
    }
}

static u64 tu_next(const HdsWifi *w)
{
    return w->usAt + (0x400 - (w->usCount & 0x3FF));
}

// The IRQ14 that W_BEACON_COUNT will give (Wi-Fi clock), or NONE
static u64 beacon_time(const HdsWifi *w)
{
    if (!counting(w) || !IO(0x11C)) return NONE;
    return tu_next(w) + (u64)(IO(0x11C) - 1) * 0x400;
}

// The pre-beacon IRQ15 moment at or after `from`, or NONE
static u64 pre_time(const HdsWifi *w, u64 from)
{
    u64 b = beacon_time(w), p;
    if (b == NONE || w->preFired == b + 1) return NONE;
    if (!(IO(0x0EA) & 1) && !(IO(0x038) & 1)) return NONE;   // nothing would happen
    if (IO(0x110) > b) return NONE;
    p = b - IO(0x110);
    return p >= from ? p : NONE;
}

#include "hds_wifi_link.inc"

// The next moment (Wi-Fi clock) at or after `from` that changes the state on its own
static u64 next_moment(const HdsWifi *w, const HdsWifiLink *link, u64 from, int *kind)
{
    u64 m = NONE, t;
    *kind = -1;
    if (!w->on) return NONE;
    if (w->powerUp && w->powerUpEnd < m) { m = w->powerUpEnd; *kind = 0; }
    t = pre_time(w, from);
    if (t < m) { m = t; *kind = 1; }
    if (counting(w))
    {
        t = tu_next(w);
        if (t < m) { m = t; *kind = 2; }
    }
    if (w->tx.slot >= 0 && w->tx.end < m) { m = w->tx.end; *kind = 3; }
    if (link) link_moment(w, link, from, &m, kind);
    return m;
}

static void reschedule(HdsDs *ds)
{
    HdsWifi *w = &ds->wifi;
    int kind;
    u64 m = next_moment(w, ds->wifiLink, w->syncW + 1, &kind);
    if (m == NONE)
    {
        hds_sched_cancel(ds, HDS_EV_WIFI);
        return;
    }
    hds_sched_set(ds, HDS_EV_WIFI, 2 * bus_of_tick(w->clkTick + (s64)(m - w->clk)));
}

// Brings the timed state to the current bus time (moments in time order)
static u64 sync(HdsDs *ds)
{
    HdsWifi *w = &ds->wifi;
    u64 now = wclock(w, bus_now(ds)), from = w->syncW + 1;
    for (;;)
    {
        int kind;
        u64 m = next_moment(w, ds->wifiLink, from, &kind);
        if (m == NONE || m > now) break;
        switch (kind)
        {
        case 0: power_up_done(ds, m); break;
        case 1:
            // IRQ15: W_PRE_BEACON us before the beacon IRQ14 (GBATEK)
            w->preFired = beacon_time(w) + 1;
            if (IO(0x0EA) & 1) set_irq(ds, 1 << 15);
            if (IO(0x038) & 1) power_update(ds, m, 1);   // auto wake-up
            break;
        case 2:
            us_freeze(w, m);   // (low 10 bits now 0)
            tu_boundary(ds, m);
            break;
        case 3: tx_phase_end(ds, m); break;
        default: link_event(ds, m, kind); break;
        }
        from = m;
    }
    w->syncW = now;
    return now;
}

// ---------------------------------------------------------------------------
// Power of the whole unit (POWCNT2 bit 1, W_POWER_US bit 0)

static void set_on(HdsDs *ds)
{
    HdsWifi *w = &ds->wifi;
    int on = (ds->powcnt2 & 2) && !(IO(0x036) & 1);
    s64 t;
    if (on == w->on) return;
    t = us_tick(bus_now(ds));
    if (w->on) w->clk += (u64)(t - w->clkTick);
    if (ds->wifiLink && !on) link_stop(ds);
    w->clkTick = t;
    w->on = on;
}

void hds_wifi_powcnt(HdsDs *ds)
{
    sync(ds);
    set_on(ds);
    reschedule(ds);
}

void hds_wifi_event(HdsDs *ds)
{
    sync(ds);
    reschedule(ds);
}

// ---------------------------------------------------------------------------
// W_RANDOM (GBATEK): X = (X AND 1) XOR (X ROL 1) in 11 bits, once per bus
// cycle; a read returns the value latched by the previous read and latches
// the current one. The step is a permutation (cycles of 1533, 511, 3, 1).

static u16 rand_step(u16 x) { return (u16)((x & 1) ^ (((x << 1) | (x >> 10)) & 0x7FF)); }

static u16 rand_read(HdsDs *ds)
{
    HdsWifi *w = &ds->wifi;
    s64 now = bus_now(ds);
    u16 ret = w->randLatch, x = w->randX;
    u64 n = now > w->randTime ? (u64)(now - w->randTime) : 0;
    if (n > 2048)
    {
        u32 len = 1;
        u16 y = rand_step(x);
        while (y != x) { y = rand_step(y); len++; }
        n %= len;
    }
    while (n--) x = rand_step(x);
    w->randX = x;
    w->randTime = now;
    w->randLatch = x;
    return ret;
}

// ---------------------------------------------------------------------------
// BB / RF serial ports

static void bb_transfer(HdsWifi *w)
{
    u32 idx = IO(0x158) & 0xFF;
    // writable baseband registers (GBATEK "DS Wifi Baseband Chip (BB)")
    int rw = (idx >= 0x01 && idx <= 0x0C) || (idx >= 0x13 && idx <= 0x15) || (idx >= 0x1B && idx <= 0x26) ||
             (idx >= 0x28 && idx <= 0x4C) || (idx >= 0x4E && idx <= 0x5C) || idx == 0x62 || idx == 0x63 ||
             idx == 0x65 || idx == 0x67 || idx == 0x68;
    switch (IO(0x158) >> 12)
    {
    case 5: if (rw) w->bb[idx] = (u8)IO(0x15A); break;
    case 6: IO(0x15C) = w->bb[idx]; break;
    }
}

static void rf_transfer(HdsDs *ds)
{
    HdsWifi *w = &ds->wifi;
    int type3 = ds->firmware && ds->firmware[0x40] == 3;   // firmware[040h]: RF chip type
    if (type3)
    {
        u32 idx = (IO(0x17E) >> 8) & 0x3F;
        switch (IO(0x17C) & 0xF)
        {
        case 5: w->rf[idx] = IO(0x17E) & 0xFF; break;
        case 6: IO(0x17E) = (u16)((IO(0x17E) & 0xFF00) | (w->rf[idx] & 0xFF)); break;
        }
    }
    else
    {
        u32 idx = (IO(0x17C) >> 2) & 0x1F;
        if (IO(0x17C) & 0x80)
        {
            IO(0x17E) = (u16)w->rf[idx];
            IO(0x17C) = (u16)((IO(0x17C) & ~3) | ((w->rf[idx] >> 16) & 3));
        }
        else
            w->rf[idx] = IO(0x17E) | ((u32)(IO(0x17C) & 3) << 16);
    }
}

// ---------------------------------------------------------------------------
// Register reads and writes

static u16 rxbuf_read(HdsDs *ds)
{
    HdsWifi *w = &ds->wifi;
    u32 a = IO(0x058) & 0x1FFE, begin = IO(0x050) & 0x1FFE, end = IO(0x052) & 0x1FFE;
    u16 v = ram16(w, a);
    a += 2;
    if (a == end) a = begin;
    if (a == IO(0x062))
    {
        a += (u32)IO(0x064) << 1;
        if (a >= end) a = a + begin - end;
        IO(0x064) = 0;   // DS-Lite clears W_RXBUF_GAPDISP once used (GBATEK)
    }
    IO(0x058) = (u16)(a & 0x1FFE);
    IO(0x060) = v;
    if (IO(0x05C))
    {
        IO(0x05C)--;
        if (!IO(0x05C)) set_irq(ds, 1 << 9);
    }
    return v;
}

static u16 reg_read(HdsDs *ds, u32 r, int active, u64 now)
{
    HdsWifi *w = &ds->wifi;
    switch (r)
    {
    case 0x044: return rand_read(ds);   // (active mirrors too)
    case 0x060: return active ? rxbuf_read(ds) : IO(0x060);
    case 0x070: case 0x078: return IO(0x074);   // DS-Lite read-back of write-only ports
    case 0x21C: return IO(0x010) | IO(0x05C);
    case 0x298: case 0x2B0: return IO(0x084);
    case 0x2A8: return IO(0x238);
    case 0x0B6: return (u16)((IO(0x0B6) & 0x1F) | (w->tx.slot >= SLOT_REPLY ? 0x80 : 0));
    case 0x0F0: return (u16)(w->usCompare & 0xFC00);
    case 0x0F2: return (u16)(w->usCompare >> 16);
    case 0x0F4: return (u16)(w->usCompare >> 32);
    case 0x0F6: return (u16)(w->usCompare >> 48);
    case 0x0F8: return (u16)us_count(w, now);
    case 0x0FA: return (u16)(us_count(w, now) >> 16);
    case 0x0FC: return (u16)(us_count(w, now) >> 32);
    case 0x0FE: return (u16)(us_count(w, now) >> 48);
    case 0x10C: return (u16)content_free(w, now);
    case 0x118: return (u16)((cmd_left(w, now) + 9) / 10);
    case 0x1C0:
        {
            u16 v = IO(0x1C0);
            if (active) IO(0x1C0) = 0;   // reset when read (GBATEK)
            return v;
        }
    }
    if (r >= 0x1D0 && r <= 0x1DE)
    {
        u16 v = IO(r);
        if (active) IO(r) = 0;   // (melonDS model: cleared when read)
        return v;
    }
    switch (s_kind[r >> 1])
    {
    case K_RW: case K_RO: return IO(r);
    case K_WO: case K_ZERO: return 0;
    }
    return IO(0x060);   // DS-Lite: unused ports are a passive mirror of W_RXBUF_RD_DATA
}

static void reg_write(HdsDs *ds, u32 r, u16 v, u64 now)
{
    HdsWifi *w = &ds->wifi;
    switch (r)
    {
    case 0x004:
        {
            u16 old = IO(0x004);
            IO(0x004) = v & 0x9FFF;
            if (!(old & 1) && (v & 1))
            {
                IO(0x034) = 2;
                IO(0x27C) = 5;
                set_status(w, 9);
                IO(0x19C) = 0x46;
            }
            else if ((old & 1) && !(v & 1))
                IO(0x27C) = 0x0A;
            if (v & 0x2000)
            {
                IO(0x056) = 0;
                IO(0x0C0) = 0;
                IO(0x0C4) = 0;
                IO(0x1A4) = 0;
                IO(0x278) = 0x000F;
            }
            if (v & 0x4000)
            {
                static const u16 z[] = { 0x006, 0x008, 0x00A, 0x018, 0x01A, 0x01C, 0x020, 0x022, 0x024,
                                         0x028, 0x02A, 0x02E, 0x084, 0x194, 0x198 };
                u32 i;
                for (i = 0; i < sizeof(z) / sizeof(z[0]); i++) IO(z[i]) = 0;
                IO(0x02C) = 0x0707;
                IO(0x050) = 0x4000;
                IO(0x052) = 0x4800;
                IO(0x0BC) = 0x0001;
                w->preambleTx = 0;
                IO(0x0D0) = 0x0401;
                IO(0x0D4) = 0x0001;
                IO(0x0E0) = 0x0008;
                IO(0x0EC) = 0x3F03;
                IO(0x1A2) = 0x0001;
                IO(0x224) = 0x0003;
                IO(0x230) = 0x0047;
            }
            power_update(ds, now, 0);
            fire_tx(ds, now);
        }
        return;
    case 0x006:
        IO(0x006) = v & 0x7F;
        if (IO(0x038) & 2)
        {
            power_tx_mode(w);
            if ((v & 7) != 3) IO(0x03C) &= 0x0300;
            power_update(ds, now, 0);
        }
        return;
    case 0x010: IO(0x010) &= ~v; return;
    case 0x012:
        {
            u16 old = IO(0x010) & IO(0x012);
            IO(0x012) = v;
            if (!old && (IO(0x010) & IO(0x012))) hds_irq_raise(ds, 1, HDS_IRQ_WIFI);
        }
        return;
    case 0x21C: set_irq(ds, v); return;
    case 0x030:
        if (v & 0x0001) IO(0x054) = IO(0x056);
        if (v & 0x0080)
        {
            IO(0x098) = IO(0x094);
            IO(0x094) = 0;
        }
        IO(0x030) = v & 0xFF0E;
        fire_tx(ds, now);
        return;
    case 0x036:
        IO(0x036) = v & 3;
        set_on(ds);
        return;
    case 0x038:
        IO(0x038) = v & 7;
        if (v & 2)
        {
            power_tx_mode(w);
            power_update(ds, now, 0);
        }
        return;
    case 0x03C:
        // (melonDS model) the request bits only take in W_MODE_WEP mode 3
        if ((IO(0x006) & 7) != 3) return;
        v = (u16)((IO(0x03C) & 0x0300) | (v & 3));
        if ((v & 0x0300) == 0x0200) v &= ~1;
        else v &= ~2;
        if (!(v & 0x0200)) v &= ~0x0100;
        IO(0x03C) = v;
        power_update(ds, now, 0);
        fire_tx(ds, now);
        return;
    case 0x040:
        IO(0x040) = v & 0x8001;
        power_update(ds, now, 0);
        fire_tx(ds, now);
        return;
    case 0x048:
        IO(0x048) = v & 3;
        power_tx_mode(w);
        power_update(ds, now, 0);
        fire_tx(ds, now);
        return;
    case 0x070:
        {
            u32 a = IO(0x068);
            ram16w(w, a, v);
            a += 2;
            if (a == IO(0x074))
            {
                a += (u32)IO(0x076) << 1;
                IO(0x076) = 0;   // DS-Lite clears W_TXBUF_GAPDISP once used (GBATEK)
            }
            IO(0x068) = (u16)(a & 0x1FFE);
            if (IO(0x06C))
            {
                IO(0x06C)--;
                if (!IO(0x06C)) set_irq(ds, 1 << 8);
            }
        }
        return;
    case 0x090:
        // bit 15 can be set only while W_CMD_COUNT is non-zero (GBATEK)
        if (!cmd_left(w, now)) v = (u16)((v & 0x7FFF) | (IO(0x090) & 0x8000));
        IO(0x090) = v;
        fire_tx(ds, now);
        return;
    case 0x094:
        IO(0x094) = v;
        if (ds->wifiLink && (v & 0x8000)) link_armed(w, ds->wifiLink, now);
        return;
    case 0x0A0: case 0x0A4: case 0x0A8:
        IO(r) = v;
        fire_tx(ds, now);
        return;
    case 0x0AC: IO(0x0B0) &= ~(v & 0x000F); update_busy(w); return;
    case 0x0AE: IO(0x0B0) |= v & 0x000F; fire_tx(ds, now); return;
    case 0x0B4:
        if (v & 0x01) IO(0x0A0) &= 0x7FFF;
        if (v & 0x02) IO(0x090) &= 0x7FFF;
        if (v & 0x04) IO(0x0A4) &= 0x7FFF;
        if (v & 0x08) IO(0x0A8) &= 0x7FFF;
        if (v & 0x40) IO(0x098) &= 0x7FFF;
        if (v & 0x80) IO(0x094) &= 0x7FFF;
        update_busy(w);
        return;
    case 0x0BC:
        IO(0x0BC) = v & 3;
        w->preambleTx = (v >> 2) & 1;
        return;
    case 0x0E8:
        us_freeze(w, now);
        IO(0x0E8) = v & 1;
        return;
    case 0x0EA:
        IO(0x0EA) = v & 1;
        if (v & 2) irq14(ds, now, 2);   // forced IRQ14
        return;
    case 0x0EE:
        cmd_freeze(w, now);
        IO(0x0EE) = v & 1;
        return;
    case 0x0F0:
        w->usCompare = (w->usCompare & ~0xFFFFull) | (v & 0xFC00);
        if (v & 1) w->blockBeacon = 1;
        return;
    case 0x0F2: w->usCompare = (w->usCompare & ~0xFFFF0000ull) | ((u64)v << 16); return;
    case 0x0F4: w->usCompare = (w->usCompare & ~0xFFFF00000000ull) | ((u64)v << 32); return;
    case 0x0F6: w->usCompare = (w->usCompare & 0x0000FFFFFFFFFFFFull) | ((u64)v << 48); return;
    case 0x0F8: case 0x0FA: case 0x0FC: case 0x0FE:
        {
            u32 sh = (r - 0x0F8) * 8;
            us_freeze(w, now);
            w->usCount = (w->usCount & ~(0xFFFFull << sh)) | ((u64)v << sh);
        }
        return;
    case 0x10C: w->contentFree = v; w->cfAt = now; return;
    case 0x118: w->cmdUs = (u32)v * 10; w->cmdAt = now; return;
    case 0x158: IO(0x158) = v; bb_transfer(w); return;
    case 0x15A: IO(0x15A) = v; return;
    case 0x17C: IO(0x17C) = v; rf_transfer(ds); return;
    }
    if (s_kind[r >> 1] == K_RW) IO(r) = (u16)((IO(r) & ~s_mask[r >> 1]) | (v & s_mask[r >> 1]));
}

u32 hds_wifi_read(HdsDs *ds, u32 addr, int size)
{
    HdsWifi *w = &ds->wifi;
    u32 a, v;
    u64 now;
    if (size == 4) return hds_wifi_read(ds, addr, 2) | (hds_wifi_read(ds, addr + 2, 2) << 16);
    if (addr >= 0x04810000u || !(ds->powcnt2 & 2)) return 0;   // POWCNT2 bit 1 disables the ports
    a = addr & 0x7FFE;
    if (a >= 0x4000 && a < 0x6000)
    {
        v = ram16(w, a);
        w->ramLast = (u16)v;
    }
    else if (a >= 0x2000 && a < 0x4000)
        v = w->ramLast;   // DS-Lite: passive mirror of the last Wi-Fi RAM read
    else
    {
        now = sync(ds);
        v = reg_read(ds, a & 0xFFF, a < 0x1000, now);
        reschedule(ds);
    }
    return size == 1 ? (v >> ((addr & 1) * 8)) & 0xFF : v;
}

void hds_wifi_write(HdsDs *ds, u32 addr, u32 value, int size)
{
    HdsWifi *w = &ds->wifi;
    u32 a;
    u64 now;
    if (size == 4)
    {
        hds_wifi_write(ds, addr, value & 0xFFFF, 2);
        hds_wifi_write(ds, addr + 2, value >> 16, 2);
        return;
    }
    // 8-bit writes are ignored (GBATEK "DS Wifi I/O Map")
    if (size == 1 || addr >= 0x04810000u || !(ds->powcnt2 & 2)) return;
    a = addr & 0x7FFE;
    if (a >= 0x4000 && a < 0x6000)
    {
        ram16w(w, a, (u16)value);
        return;
    }
    if (a >= 0x2000 && a < 0x4000) return;
    now = sync(ds);
    reg_write(ds, a & 0xFFF, (u16)value, now);   // (writes through the mirrors act as on the main ports)
    reschedule(ds);
}

// ---------------------------------------------------------------------------

static void reset_regs(HdsWifi *w)
{
    u32 i;
    build_map();
    memset(w->io, 0, sizeof(w->io));
    for (i = 0; i < sizeof(s_regs) / sizeof(s_regs[0]); i++) w->io[s_regs[i].addr >> 1] = s_regs[i].init;
    w->usCompare = 0xFFFFFFFFFFFFFC00ull;
    w->usCount = 0;
    w->cmdUs = 0;
    w->contentFree = 0;
    w->preambleTx = 0;
}

void hds_wifi_reset(HdsDs *ds)
{
    HdsWifi *w = &ds->wifi;
    if (ds->wifiLink) link_stop(ds);
    memset(w, 0, sizeof(*w));
    reset_regs(w);
    // baseband read-only registers (GBATEK; DS-Lite reads [5Dh] = 00h)
    w->bb[0x00] = 0x6D;
    w->bb[0x64] = 0xFF;
    w->randX = 1;   // (power-on value unknown)
    w->randLatch = 1;
    w->randTime = 0;
    w->tx.slot = -1;
    w->clkTick = us_tick(bus_now(ds));
    set_on(ds);
    hds_sched_cancel(ds, HDS_EV_WIFI);
}

void hds_wifi_direct_boot(HdsDs *ds)
{
    // the firmware's boot code initialises the baseband from firmware[064h..0CCh] (GBATEK
    // "DS Wifi Initialization", "Init the BaseBand System") and leaves W_BB_MODE = 0100h
    HdsWifi *w = &ds->wifi;
    u32 i;
    if (!ds->firmware) return;
    for (i = 0; i <= 0x68; i++)
    {
        u16 save = IO(0x158), d = IO(0x15A);
        IO(0x15A) = ds->firmware[0x64 + i];
        IO(0x158) = (u16)(0x5000 | i);
        bb_transfer(w);
        IO(0x158) = save;
        IO(0x15A) = d;
    }
}

// ---------------------------------------------------------------------------
// Save states

void hds_wifi_state(HdsStateIO *io, HdsDs *ds)
{
    HdsWifi *w = &ds->wifi;
    HdsWifiTx *t = &w->tx;
    HdsWifiTx keep = *t;
    if (hds_sio_loading(io)) { if (ds->wifiLink) link_stop(ds); }
    else if (t->slot >= SLOT_REPLY)
    {
        // a client's reply on its way belongs to a link, which no state holds
        memset(t, 0, sizeof(*t));
        t->slot = -1;
    }
    hds_sio_marker(io, "WIFI");
    hds_sio_u16s(io, w->io, 0x800);
    hds_sio_block(io, w->ram, sizeof(w->ram));
    hds_sio_raw(io, w->bb, sizeof(w->bb));
    hds_sio_u32s(io, w->rf, 0x40);
    hds_sio_range(io, &w->on, 0, 1);
    hds_sio_u64(io, &w->clk);
    hds_sio_s64(io, &w->clkTick);
    hds_sio_u64(io, &w->syncW);
    hds_sio_u64(io, &w->usCount);
    hds_sio_u64(io, &w->usAt);
    hds_sio_u64(io, &w->usCompare);
    hds_sio_range(io, &w->blockBeacon, 0, 1);
    hds_sio_u64(io, &w->preFired);
    hds_sio_u32(io, &w->cmdUs);
    hds_sio_u64(io, &w->cmdAt);
    hds_sio_u32(io, &w->contentFree);
    hds_sio_u64(io, &w->cfAt);
    hds_sio_range(io, &w->powerUp, 0, 1);
    hds_sio_u64(io, &w->powerUpEnd);
    hds_sio_range(io, &w->preambleTx, 0, 1);
    hds_sio_u16(io, &w->randX);
    hds_sio_u16(io, &w->randLatch);
    hds_sio_s64(io, &w->randTime);
    hds_sio_u16(io, &w->ramLast);
    hds_sio_range(io, &t->slot, -1, 4);
    hds_sio_range(io, &t->phase, TXP_PREAMBLE, TXP_CMDWAIT);
    hds_sio_u64(io, &t->end);
    hds_sio_u32(io, &t->addr);
    hds_sio_u32(io, &t->len);
    hds_sio_range(io, &t->rate2, 0, 1);
    hds_sio_range(io, &t->failed, 0, 1);
    hds_sio_range(io, &t->error, 0, 1);
    hds_sio_u16(io, &t->clients);
    hds_sio_u16(io, &t->clientFail);
    if (hds_sio_loading(io))
    {
        w->randX &= 0x7FF;
        t->addr &= 0x1FFE;
        build_map();
    }
    else
        *t = keep;
}

// Formats 1-3 stored the 32 KB region as plain bytes (the last value written to each
// halfword): its Wi-Fi RAM, and its plainly stored registers, carry over; the
// rest starts from the power-on state, with the timers stopped.
void hds_wifi_state_v3(HdsDs *ds, const u8 *old)
{
    HdsWifi *w = &ds->wifi;
    u32 r;
    s64 tick = us_tick(bus_now(ds));
    memset(w, 0, sizeof(*w));
    reset_regs(w);
    w->bb[0x00] = 0x6D;
    w->bb[0x64] = 0xFF;
    w->randX = w->randLatch = 1;
    w->randTime = bus_now(ds);
    w->tx.slot = -1;
    w->clkTick = tick;
    memcpy(w->ram, old + 0x4000, sizeof(w->ram));
    for (r = 0; r < 0x1000; r += 2)
        if (s_kind[r >> 1] == K_RW)
        {
            u16 m = s_mask[r >> 1], v = hds_load_le16(old + r);
            w->io[r >> 1] = (u16)((w->io[r >> 1] & ~m) | (v & m));
        }
    w->usCompare = ((u64)hds_load_le16(old + 0x0F6) << 48) | ((u64)hds_load_le16(old + 0x0F4) << 32) |
                   ((u64)hds_load_le16(old + 0x0F2) << 16) | (hds_load_le16(old + 0x0F0) & 0xFC00);
    w->usCount = ((u64)hds_load_le16(old + 0x0FE) << 48) | ((u64)hds_load_le16(old + 0x0FC) << 32) |
                 ((u64)hds_load_le16(old + 0x0FA) << 16) | hds_load_le16(old + 0x0F8);
    w->io[0x0E8 >> 1] = 0;   // stopped (nothing scheduled for it)
    w->io[0x0EA >> 1] = 0;
    w->on = (ds->powcnt2 & 2) && !(w->io[0x036 >> 1] & 1);
}

// ---------------------------------------------------------------------------
// The carrier (hds_air.h)

int hds_ds_set_air(HdsDs *ds, const HdsAir *air)
{
    HdsWifiLink *l = ds->wifiLink;
    if (!l && !air) return 0;
    sync(ds);
    if (l)
    {
        link_stop(ds);
        free(l);
        ds->wifiLink = 0;
    }
    if (air)
    {
        l = (HdsWifiLink *)calloc(1, sizeof(*l));
        if (!l) return -1;
        l->air = *air;
        l->seqSeen = -1;
        l->stats.armedMinUs = 0xFFFFFFFFu;
        ds->wifiLink = l;
    }
    reschedule(ds);
    return 0;
}

int hds_ds_air_linked(const HdsDs *ds) { return ds->wifiLink && (ds->wifiLink->client || ds->wifiLink->expect); }

u64 hds_ds_air_time(HdsDs *ds) { return (u64)(us_tick(bus_now(ds)) + (ds->wifiLink ? ds->wifiLink->off : 0)); }

void hds_ds_air_stats(const HdsDs *ds, HdsAirStats *s)
{
    if (ds->wifiLink) *s = ds->wifiLink->stats;
    else memset(s, 0, sizeof(*s));
}
