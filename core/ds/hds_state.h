// HarissaDS - save states: the whole machine in one portable buffer.
//
// Model and code from Harissa64 V2's save states (core/savestate/h64_state,
// same author): one visitor per module walks every field for the three
// passes (save, verify, load), so the field lists cannot drift apart; each
// section opens with a 4-character tag; large memories are run-length coded;
// a format version is bumped with every field change (older versions stay
// loadable through version tests in the visitors, or are refused cleanly).
//
// Every field is written explicitly in little-endian order (no raw struct
// dumps), so a state made on the PC loads on the Xbox 360 / ppc64 and the
// other way round. The ROM and the BIOS are not saved: the header records a
// hash of the ROM header with the ROM size, and a hash of the two BIOS
// images, and a state is refused by another game or other BIOS files. The
// firmware is saved as it is in memory once the game wrote to the SPI flash
// (user settings); until then only its hash is, checked like the BIOS'.
//
// A state is taken between two hds_ds_run_frame() calls (the only points
// where the front end and hdstest call it). Loading first checks the whole
// file (header, checksum, then a full verify pass that decodes every
// section without touching the machine): a bad file leaves the machine as
// it was. Saving at frame N, loading into a freshly created machine (same
// ROM, BIOS, set up with hds_ds_reset) and running on gives a bit-identical
// continuation (tools/state_check.py).
//
// File layout: "HDSS", u32 version, u32 ROM size, u64 ROM header hash, u64
// BIOS hash, u64 frame count (information), the sections ("CPU9", "CPU7",
// "MEM ", "SYS ", "IO9 ", "IO7 ", "CART", "SPI ", "RTC ", "SCHD", "2D  ",
// "3D  ", "SPU ", "END "), then the FNV-1a 64 of all the preceding bytes.
#ifndef HDS_STATE_H
#define HDS_STATE_H

#include "../common/hds_types.h"

struct HdsDs;

#define HDS_STATE_VERSION 5   // 2: save chip mode and auto-detection (CART); 3: infrared cartridge controller;
                              // 4: Wi-Fi unit (section "WIFI", replaces the 32 KB byte storage in "MEM ", scheduler event);
                              // 5: WIFIWAITCNT (end of "SYS ")

// Error codes (hds_state_load / hds_state_save)
#define HDS_STATE_OK 0
#define HDS_STATE_ERR_NOMEM (-1)     // out of memory
#define HDS_STATE_ERR_FORMAT (-2)    // not a HarissaDS save state
#define HDS_STATE_ERR_VERSION (-3)   // made by a newer (or unknown) format version
#define HDS_STATE_ERR_ROM (-4)       // made with another ROM (or no ROM loaded)
#define HDS_STATE_ERR_BIOS (-5)      // made with other BIOS files (or another firmware, see below)
#define HDS_STATE_ERR_CHECKSUM (-6)  // damaged file
#define HDS_STATE_ERR_DATA (-7)      // truncated, or a section does not decode

// Saves the machine: *data is allocated with malloc (the caller frees it
// with free()), *size its length. Returns HDS_STATE_OK or an error code.
int hds_state_save(HdsDs *ds, u8 **data, u32 *size);
// Restores a state. Returns HDS_STATE_OK, or an error code with the machine
// unchanged. The machine must have its ROM and BIOS loaded (same as when
// the state was made); hds_ds_reset need not have been called. After a
// load the save chip is marked dirty (its contents are the state's).
int hds_state_load(HdsDs *ds, const u8 *data, u32 size);
// Raw states, for copies kept in memory (the player's rewind): large blocks stored as they are
// (no run-length coding: consecutive states then differ only where the machine did), a checksum
// of 0 that is not checked, no log line. Load them with the same flag; never written to files.
#define HDS_STATE_RAW 1
int hds_state_save_ex(HdsDs *ds, u8 **data, u32 *size, int flags);
int hds_state_load_ex(HdsDs *ds, const u8 *data, u32 size, int flags);
// The same into a buffer the caller keeps (*buf malloc'd, *cap bytes; NULL / 0 for a new one): it is
// grown with realloc when too small (*buf / *cap updated, also after an error). Saves the
// allocation and the growth copies when states are taken often (rewind).
int hds_state_save_buf(HdsDs *ds, u8 **buf, u32 *cap, u32 *size, int flags);
// A short reason for an error code ("made with another ROM"...).
const char *hds_state_error(int code);

// ---- Visitor interface (used by the module visitors next to their modules) ----
#define HDS_SIO_SAVE 0
#define HDS_SIO_VERIFY 1   // reads and checks everything, changes nothing
#define HDS_SIO_LOAD 2

struct HdsStateIO
{
    int mode;
    u8 *out;               // save: the growing buffer
    u32 outSize, outCap;
    const u8 *in;          // verify / load
    u32 size, pos;
    int error;             // an HDS_STATE_ERR_* code once something failed (sticky)
    const char *reason;    // the first failure, for the log
    u32 version;           // format version being read or written
    u8 *scratch;           // decode buffer (verify pass, word blocks)
    u32 scratchSize;
    int raw;               // HDS_STATE_RAW: blocks as they are (coded length with bit 31 set)
};

static HDS_INLINE int hds_sio_loading(const HdsStateIO *io) { return io->mode == HDS_SIO_LOAD && !io->error; }

void hds_sio_fail(HdsStateIO *io, const char *reason);
void hds_sio_raw(HdsStateIO *io, void *bytes, u32 n);   // bytes as they are (byte arrays)
void hds_sio_u8(HdsStateIO *io, u8 *v);
void hds_sio_u16(HdsStateIO *io, u16 *v);
void hds_sio_u32(HdsStateIO *io, u32 *v);
void hds_sio_u64(HdsStateIO *io, u64 *v);
void hds_sio_s16(HdsStateIO *io, s16 *v);
void hds_sio_s32(HdsStateIO *io, s32 *v);
void hds_sio_s64(HdsStateIO *io, s64 *v);
void hds_sio_int(HdsStateIO *io, int *v);
void hds_sio_u16s(HdsStateIO *io, u16 *v, u32 n);
void hds_sio_u32s(HdsStateIO *io, u32 *v, u32 n);
void hds_sio_s32s(HdsStateIO *io, s32 *v, u32 n);
void hds_sio_ints(HdsStateIO *io, int *v, u32 n);
// An int that indexes something: out of [lo, hi] fails the state.
void hds_sio_range(HdsStateIO *io, int *v, int lo, int hi);
// A count that shapes what follows: read in the verify pass too (pass a
// local copy and assign it when hds_sio_loading()); above `max` fails.
void hds_sio_count(HdsStateIO *io, u32 *v, u32 max);
// Section tag (4 characters).
void hds_sio_marker(HdsStateIO *io, const char *tag);
// A large block of bytes, run-length coded.
void hds_sio_block(HdsStateIO *io, u8 *data, u32 size);
// A large array of 32-bit words (little-endian), run-length coded.
void hds_sio_words(HdsStateIO *io, u32 *data, u32 count);

// ---- Run-length coding (exposed for the unit tests) ----
// Control byte c: c < 128: c + 1 literal bytes follow; 128..254: the next
// byte repeated c - 125 times (3..129); 255: a u32 count (little-endian,
// >= 130) then the byte (long runs: zero-filled memories).
u32 hds_rle_bound(u32 size);                                    // worst-case coded size
u32 hds_rle_encode(const u8 *in, u32 size, u8 *out);            // returns the coded size
u32 hds_rle_decode(const u8 *in, u32 inSize, u8 *out, u32 outSize);   // bytes consumed, 0 on bad data

// ---- Module visitors ----
void hds_gpu2d_state(HdsStateIO *io, HdsDs *ds);   // hds_gpu2d.cpp
void hds_gpu3d_state(HdsStateIO *io, HdsDs *ds);   // hds_gpu3d.cpp
void hds_spu_state(HdsStateIO *io, HdsDs *ds);     // hds_spu.cpp

#endif
