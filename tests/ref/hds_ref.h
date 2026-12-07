// HarissaDS - reference framework (phase 1): comparing our output with a
// reference (the melonDS oracle, test ROM data, later real hardware).
//
// Screens are compared in the DS's native colour depth: 6 bits per channel,
// stored as ".rgb6" files of 256 x 192 x 3 bytes (R, G, B, each 0-63), the
// format mdsoracle writes. Frame dumps in a folder are named
// f<frame, 6 digits>_top.rgb6 / f<frame>_bottom.rgb6.
//
// Rules (from HarissaDC / HarissaCube): exact by default; a case may allow
// some differing pixels, but thresholds are never raised to hide a
// difference.
#ifndef HDS_REF_H
#define HDS_REF_H

#include "../../core/common/hds_types.h"

#define HDS_SCREEN_W 256
#define HDS_SCREEN_H 192
#define HDS_RGB6_SIZE (HDS_SCREEN_W * HDS_SCREEN_H * 3)

// Per-pixel error = the largest channel difference (6-bit units).
// Histogram bins: 0, 1, 2-3, 4-15, 16-63.
#define HDS_REF_BINS 5

struct HdsImgStats
{
    u32 pixels;
    u32 differing;
    u32 maxError;
    double meanAbsError;    // over all channels of all pixels
    u32 hist[HDS_REF_BINS];
    int firstX, firstY;     // first differing pixel (row order), -1 if none
    u8 firstA[3], firstB[3];
};

// Compares two rgb6 images of w * h pixels. Returns the number of differing pixels.
u32 hds_ref_compare_rgb6(const u8 *a, const u8 *b, int w, int h, HdsImgStats *st);

// A difference picture (8-bit RGB, 2x scale, `w*2` x `h*2`): equal pixels are
// the reference dimmed to grey, differing pixels red (error 1) to yellow
// (error >= 16). `out` must hold w*2 * h*2 * 3 bytes.
void hds_ref_diff_picture(const u8 *ref, const u8 *got, int w, int h, u8 *out);

// rgb6 -> 8-bit RGB (c8 = c6 << 2 | c6 >> 4, the oracle's expansion).
void hds_ref_rgb6_to_rgb8(const u8 *in, u8 *out, u32 pixels);

// ---- Traces ----
// A trace line: "<frame> <top> <bottom> <mainram> [...]" (hex FNV-1a 64);
// lines starting with '#' are comments.
struct HdsTraceLine
{
    long frame;
    u64 top, bottom, ram;
};

// Loads a trace file; returns the number of lines (malloc'd array in *out), -1 on error.
int hds_ref_trace_load(const char *path, HdsTraceLine **out);

// ---- SalsaDS result block (RAM block "SDSR", see its sds.h) ----
#define HDS_SALSA_ARM9_ADDR 0x02380000u
#define HDS_SALSA_ARM7_ADDR 0x02390000u
#define HDS_SALSA_MAGIC 0x52534453u

struct HdsSalsaFail
{
    u32 group, id, got, want;
};

struct HdsSalsaResult
{
    int present;            // magic found
    u32 version, state, total, failed, groups;
    u32 firstGroup, firstId, firstGot, firstWant;
    u32 verdict;            // 1 OK, 2 FAIL (state == 1 only)
    u32 diverge, mark;
    u32 nFails;
    HdsSalsaFail fails[16];
    u32 nDiverge;
    HdsSalsaFail diverges[32]; // group = 0 (the diverge log has id, got, want, extra)
};

// Reads the block at guest address `addr` from a main RAM dump (base 0x02000000).
int hds_ref_salsa_read(const u8 *ram, u32 ramSize, u32 addr, HdsSalsaResult *r);

// The command-line entry (hdstest --ref-*). Returns the process exit code:
// 0 pass, 1 differences / failures, 2 no verdict, 3 bad arguments.
int hds_ref_main(int argc, char **argv);

#endif
