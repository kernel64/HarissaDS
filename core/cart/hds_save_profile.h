// HarissaDS - per-game save chip overrides: a small text file, one game per
// line, for the games whose save chip auto-detection guesses wrong.
//
//   # comment (also after an entry)
//   AMCE save=flash 256K
//   ASM  save=eeprom 8192      a 3-character code matches every region
//   ABCD save=none
//
// GAMECODE: the 4-character header gamecode, or its first 3 characters (any
// region); an exact entry wins over a 3-character one, and the first of
// equal entries wins. TYPE: none | eeprom | fram | flash (case ignored).
// SIZE: bytes, decimal or 0x hex, optional K / KB / M / MB suffix (x 1024);
// required except for none. Valid sizes: eeprom 512, 8K, 64K, 128K; fram 8K,
// 32K; flash a power of two from 256K to 8M. Lines that do not parse are
// skipped (the first one is reported).
#ifndef HDS_SAVE_PROFILE_H
#define HDS_SAVE_PROFILE_H

#include "../common/hds_types.h"

// Save chip kinds (also hds_ds_set_save_chip, core/ds/hds_save.h)
#define HDS_SAVE_NONE 0
#define HDS_SAVE_EEPROM 1
#define HDS_SAVE_FLASH 2
#define HDS_SAVE_FRAM 3
#define HDS_SAVE_AUTO 4

// 1 when that kind and size exist (NONE: size 0; AUTO: any size).
int hds_save_kind_valid(int kind, u32 size);
// "none" / "eeprom" / "flash" / "fram" / "auto" (case ignored) -> HDS_SAVE_*, or -1.
int hds_save_kind_parse(const char *name);
const char *hds_save_kind_name(int kind);
// Sizes as in the profile file ("8192", "0x2000", "8K", "1MB"). Returns 0 and
// *size, or -1.
int hds_save_size_parse(const char *text, u32 *size);

// Looks gameCode (4 characters) up in a profile text (zero-terminated).
// Returns 1 with *kind / *size set, 0 when the game has no valid entry.
// *badLine (may be NULL): the first line that does not parse (1-based), 0 if none.
int hds_save_profile_find(const char *text, const char *gameCode, int *kind, u32 *size, int *badLine);

// What the front end knows about a game's chip before it starts, best first:
// the user's profiles, an earlier detection (the .chip file, same syntax),
// then the size of the save file (a save copied from a flash cartridge or
// another emulator has no .chip). NULL / 0: not there.
#define HDS_SAVE_FROM_NOTHING 0   // auto-detection; the save file cannot be used
#define HDS_SAVE_FROM_PROFILE 1   // exact chip
#define HDS_SAVE_FROM_CHIP 2      // detected earlier
#define HDS_SAVE_FROM_SIZE 3      // a standard size, or one with a footer under 256 bytes (DeSmuME's .dsv)
int hds_save_choose(const char *profiles, const char *chip, u32 savSize, const char *gameCode, int *kind, u32 *size);

#endif
