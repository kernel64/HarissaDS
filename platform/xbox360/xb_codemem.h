// HarissaDS - (from HarissaDC / Harissa64 V2) memory for generated code (Xbox 360).
//
// Measured on the console by Harissa64 (M0.3): dynamically allocated memory
// never runs generated code (VirtualAlloc RWX, XPhysicalAlloc, NtAllocate...
// all fault with C0000005); an image section linked writable + executable
// (/SECTION:.jitc,ERW) does. After writing code: dcbst each line, sync,
// KeSweepIcacheRange, isync (a hand-written dcbst/sync/icbi loop kills the
// title).
#ifndef XB_CODEMEM_H
#define XB_CODEMEM_H

#include "../../core/common/hds_types.h"

// The recompiler's code memory: 16 MB for the ARM9, 6 MB for the ARM7, plus
// room. The section is initialised (not zero-fill) so the XEX loader maps it:
// the .xex grows by this size; the whole image must stay under 48 MB (the
// dashboard cannot launch larger ones).
#define XB_CODEMEM_BYTES (24u * 1024u * 1024u)

u32 *xb_codemem_base(void);
// Makes freshly written code visible to instruction fetch.
void xb_codemem_flush(void *p, u32 size);

#endif
