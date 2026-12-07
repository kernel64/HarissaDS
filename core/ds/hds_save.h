// HarissaDS - cartridge save chip (AUXSPI backup memory): choice of the chip,
// auto-detection, and what the front end stores per game. Implementation in
// hds_cart.cpp; the profile file parser is core/cart/hds_save_profile.
//
// Without any setting, a retail cartridge (ARM9 binary at or above the 4000h
// secure area, gamecode not "####") gets an auto-detected chip; homebrew gets
// none. hds_ds_set_save (hds_ds.cpp, by size) and hds_ds_set_save_chip below
// choose a chip explicitly. Call them before hds_ds_reset.
//
// Auto-detection (GBATEK "DS Cartridge Backup", own design; DeSmuME's
// BackupDevice was studied: it counts the bytes of the first read command):
//   The chip starts undetected: status reads (05h) report ready with the write
//   enable latch, every other read returns FFh (an erased chip). Each read or
//   write command is kept and checked against the three address widths (1 byte:
//   EEPROM 0.5K, 2: EEPROM 8-64K / FRAM, 3: EEPROM 128K / FLASH):
//   - impossible widths are dropped: no data byte left after the address, 0Ah /
//     0Bh with 2 address bytes, a write crossing its page (16 bytes on the 0.5K
//     EEPROM, 256 on 3-byte chips), a 0.5K read longer than the chip;
//   - FLASH-only opcodes (D8h/DBh erase, 9Fh RDID, 0Bh fast read with 3 bytes)
//     select width 3 at once;
//   - a transfer whose address continues the previous one's range (address =
//     previous address + previous data length) under one width counts for it.
//   It decides when one width is left, or one alone has continuing transfers;
//   at the first write (or after 16 data transfers) it takes the best score
//   (continuations, then a first read of 1 data byte, then a write aligned to
//   its power-of-two length, then the preference 2 > 3 > 1 bytes). The write
//   that triggers the decision is then replayed into the chip, so no data is
//   lost.
// Size rule ("auto" chips: detected now, or stored by the front end from an
// earlier detection): the chip acts as the largest one of its width (64 KB
// for 2 address bytes, 8 MB for 3), without mirrors, erased (FFh) where it was
// never written; its reported size is the smallest standard size holding every
// address written (reads do not count, so mirror probes do not inflate it):
//   1 byte : EEPROM 512 bytes.
//   2 bytes: EEPROM 8 KB while the longest write is <= 32 bytes (its page) and
//            the writes stay below 8 KB; FRAM 32 KB if a write was longer than
//            128 bytes (only FRAM has no page limit) and they stay below 32 KB;
//            EEPROM 64 KB otherwise.
//   3 bytes: FLASH, a power of two from 256 KB up to 8 MB; EEPROM 128 KB if it
//            was only written with 02h (no erase / 0Ah / RDID) below 128 KB.
// The size only grows. Limits: a game that probes its size through mirrors
// sees the largest chip of the width; RDID reports the current size; the
// 0.5K EEPROM's status bits 4-7 read 0 until detection.
#ifndef HDS_SAVE_H
#define HDS_SAVE_H

#include "hds_ds.h"
#include "../cart/hds_save_profile.h"   // HDS_SAVE_NONE / EEPROM / FLASH / FRAM / AUTO

// HdsCart.saveMode
#define HDS_SAVE_MODE_DEFAULT 0   // nothing chosen: auto on retail carts, none on homebrew (at reset)
#define HDS_SAVE_MODE_FIXED 1     // exact chip (hds_ds_set_save, overrides): mirrors at its size
#define HDS_SAVE_MODE_AUTO 2      // auto: detected during the run, or restored as detected

// HdsSaveInfo.state
#define HDS_SAVE_STATE_FIXED 0        // chosen by the front end / an override (or none)
#define HDS_SAVE_STATE_UNDETECTED 1   // auto, no decision yet (nothing written)
#define HDS_SAVE_STATE_DETECTED 2     // auto, decided: kind / size worth storing for the game

struct HdsSaveInfo
{
    int kind;            // HDS_SAVE_NONE / EEPROM / FLASH / FRAM (AUTO while undetected)
    u32 size;            // bytes (0 while undetected or none)
    int state;           // HDS_SAVE_STATE_*
    int width;           // address bytes (0: unknown)
    const u8 *data;      // the chip's contents (size bytes), to write the save file
    int dirty;           // written since the last hds_ds_clear_save_dirty
};

// Chooses the chip (before hds_ds_reset; the contents survive resets):
//   HDS_SAVE_AUTO: auto-detected, erased (size, data ignored);
//   HDS_SAVE_NONE: no chip;
//   EEPROM (512, 8K, 64K, 128K), FRAM (8K, 32K), FLASH (256K..8M, power of two):
//     with detected = 0 the exact chip (mirrors at its size), with detected = 1
//     an auto chip restored from an earlier detection (grows as above).
//   data / dataSize: initial contents (the rest erased), may be NULL.
// Returns 0, or -1 (bad kind / size, out of memory: the chip is then none).
int hds_ds_set_save_chip(HdsDs *ds, int kind, u32 size, const u8 *data, u32 dataSize, int detected);
// What the chip is now (after detection: what to store for the game).
void hds_ds_get_save_chip(HdsDs *ds, HdsSaveInfo *info);
void hds_ds_clear_save_dirty(HdsDs *ds);

#endif
