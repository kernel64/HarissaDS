// HarissaDS - the DS cartridge header (the first 0x200 bytes of a ROM).
//
// Layout from GBATEK, "DS Cartridge Header". Only the fields the emulator
// uses are decoded; the raw bytes stay available to the boot code, which
// copies the header to main RAM as the BIOS does.
#ifndef HDS_HEADER_H
#define HDS_HEADER_H

#include "../common/hds_types.h"

#define HDS_HEADER_SIZE 0x200
#define HDS_LOGO_CRC 0xCF56

struct HdsCartBinary
{
    u32 romOffset;   // in the ROM
    u32 entry;       // entry point
    u32 ramAddress;  // load address
    u32 size;
};

struct HdsCartHeader
{
    char title[13];          // 12 characters, zero-terminated here
    char gameCode[5];        // e.g. "AMCE"; zero-terminated here
    char makerCode[3];
    u8 unitCode;             // 0 NDS, 2 NDS + DSi, 3 DSi only
    u8 seedSelect;           // KEY2 seed (0-7)
    u8 capacity;             // chip size: 128 KB << capacity
    u8 romVersion;
    u8 autostart;
    HdsCartBinary arm9, arm7;
    u32 fntOffset, fntSize, fatOffset, fatSize;
    u32 arm9OverlayOffset, arm9OverlaySize, arm7OverlayOffset, arm7OverlaySize;
    u32 romCtrlNormal, romCtrlKey1;   // values for port 40001A4h
    u32 iconOffset;
    u16 secureAreaCrc;
    u16 secureAreaDelay;
    u32 usedRomSize;
    u32 headerSize;
    u16 logoCrc;             // stored value (0xCF56 on a valid header)
    u16 headerCrc;           // stored value
    // Computed at parse time
    u16 logoCrcComputed;
    u16 headerCrcComputed;
};

// Parses the first HDS_HEADER_SIZE bytes of a ROM (`size` may be smaller
// for a truncated file: then -1). Returns 0 when the bytes were decoded,
// even if a CRC is wrong (see hds_header_valid).
int hds_header_parse(HdsCartHeader *h, const u8 *rom, u32 size);
// 1 when the stored header CRC matches the header bytes.
int hds_header_valid(const HdsCartHeader *h);
// 1 when the logo CRC field is 0xCF56. The BIOS refuses to boot a cartridge
// without it; direct boot does not care (some homebrew, e.g. rockwrestler,
// ships another value).
int hds_header_logo_ok(const HdsCartHeader *h);

#endif
