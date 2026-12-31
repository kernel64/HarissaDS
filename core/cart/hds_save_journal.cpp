// HarissaDS - the save journal (see hds_save_journal.h).
#include "hds_save_journal.h"

#include <string.h>

#include "../common/hds_endian.h"
#include "../common/hds_hash.h"

void hds_save_journal_tail(const u8 *data, u32 n, u8 *tail)
{
    memcpy(tail, "HDSJ", 4);
    hds_store_le32(tail + 4, n);
    hds_store_le64(tail + 8, hds_fnv1a64(HDS_FNV_BASIS, data, n));
}

u32 hds_save_journal_check(const u8 *file, u32 n)
{
    u8 tail[HDS_SAVE_JOURNAL_TAIL];
    if (!file || n <= HDS_SAVE_JOURNAL_TAIL) return 0;
    n -= HDS_SAVE_JOURNAL_TAIL;
    hds_save_journal_tail(file, n, tail);
    return memcmp(tail, file + n, HDS_SAVE_JOURNAL_TAIL) ? 0 : n;
}

u32 hds_save_retry_delay(int failures, u32 step)
{
    if (failures < 1) return 0;
    return step << (failures > 6 ? 5 : failures - 1);
}
