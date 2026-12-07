// HarissaDS - memory barriers for data shared between two threads (the 3D
// rasterizer's worker, hds_gpu3d.cpp).
//
// hds_lwsync: orders loads and stores among themselves, except a store
// followed by a load (PowerPC lwsync). Publish data with it before the
// index that announces it, and after reading an index before the data.
// hds_sync: a full barrier (a store then a load, as in "set a flag, then
// read the other thread's flag").
#ifndef HDS_ATOMIC_H
#define HDS_ATOMIC_H

#if defined(_XBOX)
#include <ppcintrinsics.h>
#define hds_lwsync() __lwsync()
#define hds_sync() __sync()
#elif defined(_MSC_VER)
#include <intrin.h>
// x86 keeps loads and stores in order except a store then a load
#define hds_lwsync() _ReadWriteBarrier()
#define hds_sync() _mm_mfence()
#else
#define hds_lwsync() __sync_synchronize()
#define hds_sync() __sync_synchronize()
#endif


// A 128-byte aligned line about to be overwritten whole: made zero in the
// cache without reading memory (Xenon dcbz128; elsewhere a plain clear).
#if defined(_XBOX)
#define hds_zero_line128(p) __dcbz128(0, (void *)(p))
#else
#include <string.h>
#define hds_zero_line128(p) memset((void *)(p), 0, 128)
#endif

// Data about to be read soon (sequential streams): asks the cache for its line (Xenon dcbt; a no-op where
// there is no such hint)
#if defined(_XBOX)
#define hds_prefetch(p) __dcbt(0, (const void *)(p))
#elif defined(__GNUC__)
#define hds_prefetch(p) __builtin_prefetch((const void *)(p))
#else
#define hds_prefetch(p) ((void)0)
#endif

#endif
