// HarissaDS - the save journal: a copy of the game's save, written before the save file itself is
// overwritten, that proves by itself that it is complete. The save file is never deleted nor renamed
// (0.2.0 did both; on some storage the rename failed, issue #19), so a cut or an error at any point
// leaves one good copy: the old save file, or a complete journal.
//
// File: the save's bytes, then 16 bytes "HDSJ", size (u32), FNV-1a 64 of the bytes (little-endian).
#ifndef HDS_SAVE_JOURNAL_H
#define HDS_SAVE_JOURNAL_H

#include "../common/hds_types.h"

#define HDS_SAVE_JOURNAL_TAIL 16

// The 16 bytes to write after the n bytes of `data`.
void hds_save_journal_tail(const u8 *data, u32 n, u8 *tail);
// The save's size when `file` (n bytes) is a complete journal, else 0.
u32 hds_save_journal_check(const u8 *file, u32 n);

// Ticks to wait before trying again after `failures` failed writes in a row (1, 2, 4... up to 32 times `step`).
u32 hds_save_retry_delay(int failures, u32 step);

#endif
