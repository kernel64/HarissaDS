// HarissaDS - the DS Wi-Fi hardware (ARM7, 4800000h-480FFFFh), as a console
// that finds nobody: the MAC's registers, Wi-Fi RAM, the baseband (BB) and RF
// serial ports, power-down logic, the microsecond counter with its beacon /
// compare / pre- and post-beacon interrupts, and the transmitter (LOC1-3,
// multiplay CMD, beacon slots) with its air times. Nothing is ever received.
//
// Hardware facts from GBATEK "DS Wireless Communications" (Martin Korth).
// Where GBATEK leaves a behaviour open, hds_wifi.cpp follows the model
// melonDS 1.1 (src/Wifi.cpp) observed on hardware; that code was studied,
// not copied, and every such place says so.
//
// Time: the Wi-Fi unit counts microseconds of its own 22 MHz oscillator,
// which runs while POWCNT2 bit 1 is set and W_POWER_US bit 0 is clear. Here
// that clock is derived from the emulated bus clock (33513982 Hz) only, so
// the whole unit is deterministic. Counters are computed from that clock
// when read; a scheduler event (HDS_EV_WIFI) runs only at the moments that
// change the visible state on their own (millisecond boundaries while the
// counter is enabled, the pre-beacon point, transmit phase ends, the
// power-up delay), and never while the unit is powered down.
#ifndef HDS_WIFI_H
#define HDS_WIFI_H

#include "../common/hds_types.h"

struct HdsDs;
struct HdsStateIO;

// The frame being transmitted (or waiting for its retry)
struct HdsWifiTx
{
    int slot;                  // -1 none, 0 LOC1, 1 CMD, 2 LOC2, 3 LOC3, 4 BEACON
    int phase;                 // hds_wifi.cpp TXP_*
    u64 end;                   // Wi-Fi clock (us) at which the phase ends
    u32 addr;                  // byte offset of its TX header in Wi-Fi RAM
    u32 len;                   // IEEE header + body + FCS length (bytes)
    int rate2;                 // 2 Mbit/s (else 1 Mbit/s)
    int failed;                // the last attempt got no ACK (unicast LOCn)
    int error;                 // TX header [04h] out of range: W_TXSTAT bit 1
    u16 clients, clientFail;   // CMD: slaves addressed / not answering
};

struct HdsWifi
{
    u16 io[0x800];             // register file 000h-FFFh (halfwords; computed ones aside)
    u8 ram[0x2000];            // Wi-Fi RAM (4804000h-4805FFFh), little-endian
    u8 bb[0x100];              // baseband chip registers
    u32 rf[0x40];              // RF chip registers
    int on;                    // POWCNT2 bit 1 and W_POWER_US bit 0 clear: the oscillator runs
    u64 clk;                   // Wi-Fi clock (us) at global microsecond clkTick (frozen while off)
    s64 clkTick;
    u64 syncW;                 // Wi-Fi clock up to which the timed state was brought
    u64 usCount, usAt;         // W_US_COUNT was usCount at Wi-Fi clock usAt (counts while W_US_COUNTCNT)
    u64 usCompare;             // W_US_COMPARE (bits 10-63)
    int blockBeacon;           // W_US_COMPARE0 bit 0 written: beacon IRQ14s blocked until a compare match
    u64 preFired;              // the IRQ14 time whose pre-beacon IRQ15 was raised (+1; 0 none)
    u32 cmdUs;                 // W_CMD_COUNT in microseconds at cmdAt (decrements while W_CMD_COUNTCNT)
    u64 cmdAt;
    u32 contentFree;           // W_CONTENTFREE at cfAt (always decrements, stops at 0)
    u64 cfAt;
    int powerUp;               // RF wake-up in progress, done at powerUpEnd
    u64 powerUpEnd;
    int preambleTx;            // W_PREAMBLE bit 2 (write-only: short preamble at 2 Mbit/s)
    u16 randX, randLatch;      // W_RANDOM: generator at bus cycle randTime, latched value
    s64 randTime;
    u16 ramLast;               // last halfword read from Wi-Fi RAM (passive mirror at 2000h-3FFFh)
    HdsWifiTx tx;
};

// Power-on state (hds_ds_reset), and what the firmware's boot code leaves (direct boot: BB registers).
void hds_wifi_reset(HdsDs *ds);
void hds_wifi_direct_boot(HdsDs *ds);
// ARM7 accesses to 4800000h-480FFFFh (8-bit writes are ignored, 32-bit ones are two halfwords).
u32 hds_wifi_read(HdsDs *ds, u32 addr, int size);
void hds_wifi_write(HdsDs *ds, u32 addr, u32 value, int size);
// POWCNT2 was written (bit 1 powers the unit).
void hds_wifi_powcnt(HdsDs *ds);
// HDS_EV_WIFI
void hds_wifi_event(HdsDs *ds);
// Save states (section "WIFI", format 4); hds_wifi_state_v3 converts the byte storage of formats 1-3.
void hds_wifi_state(HdsStateIO *io, HdsDs *ds);
void hds_wifi_state_v3(HdsDs *ds, const u8 *old);

#endif
