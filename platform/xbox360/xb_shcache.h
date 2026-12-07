// HarissaDS - shader microcode cache on disk, shared by the GPU 2D and 3D
// renderers (xb_gpu2d.cpp, xb_gpu3d.cpp). The console's HLSL compiler takes
// 20-500 ms a shader; a record is keyed by a hash of the source, entry point
// and profile, so a changed shader is compiled again and appended.
#ifndef XB_SHCACHE_H
#define XB_SHCACHE_H

#include "../../core/common/hds_types.h"

// The cache file ("" or NULL: no cache, every shader compiled).
void xb_shcache_set_path(const char *path);

// Microcode of `entry` in `src` (from the cache, else compiled, logged with
// its time under `tag` and appended); malloc'd, NULL if it does not compile.
u8 *xb_shcache_get(const char *src, const char *entry, const char *profile, u32 *size, const char *tag);

// Cache hits and compiles since start, and the time spent compiling (ms).
void xb_shcache_stats(u32 *hits, u32 *compiled, double *ms);

#endif
