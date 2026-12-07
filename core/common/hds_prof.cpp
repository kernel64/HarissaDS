// HarissaDS - section profiler (hds_prof.h).
#include "hds_prof.h"

#include <stdio.h>
#include <string.h>

int hds_prof_active;

static HdsProfClock s_clock;
static const u64 *s_manual;   // a clock read from memory (tests), else s_clock

// The time now. On the Xbox 360 the timebase is read directly (mftb): the
// switch below stays a leaf function, without the register saves and their
// reloads (load-hit-stores) of a call through the platform's callback.
#if defined(_XBOX)
#include <ppcintrinsics.h>
static HDS_INLINE u64 clock_now(void) { return s_manual ? *s_manual : (u64)__mftb(); }
#else
static HDS_INLINE u64 clock_now(void) { return s_manual ? *s_manual : s_clock(); }
#endif
static u64 s_freq;
static u64 s_last;          // clock at the last boundary
static u64 s_cost16;        // clock ticks between two boundaries with nothing between (calibrated, 16.16)
static u64 s_costAcc;       // its fraction carried from switch to switch
static int s_cur;           // current section
static u32 s_frames;
static u64 s_ticks[HDS_PROF_COUNT];
static u32 s_entries[HDS_PROF_COUNT];

static const char *const s_names[HDS_PROF_COUNT] = {
    "other", "sched", "arm9", "arm7", "2dA", "2dB", "gxGeom", "gxRaster", "spu", "dma",
    "texture", "present", "audio", "wait", "gpu2d", "gpu3d", "gxFifo", "2dBg", "2dObj", "2dBthr", "gxGthr",
    "2dVram", "2dText", "2dAff", "2dExt", "2dBmp", "2d3d", "2dWin", "2dComp", "2dOut",
    "evLine", "evTimer", "evOther", "arm9io", "arm9mem", "gxEvent", "gxBurst", "gxWsync", "gxWfull", "prof"
};

// sections measured on another thread: shown, not added to the total
static int other_thread(int section) { return section == HDS_PROF_2D_B_THREAD || section == HDS_PROF_GX_GEOM_THREAD; }

void hds_prof_set_manual_clock(const u64 *time, u64 ticksPerSecond)
{
    s_clock = 0;
    s_manual = time;
    s_freq = ticksPerSecond;
}

void hds_prof_set_clock(HdsProfClock clock, u64 ticksPerSecond)
{
    s_clock = clock;
    s_manual = 0;
    s_freq = ticksPerSecond;
}

static void clear(void)
{
    memset(s_ticks, 0, sizeof(s_ticks));
    memset(s_entries, 0, sizeof(s_entries));
    s_frames = 0;
}

void hds_prof_enable(int level)
{
    hds_prof_active = (s_clock || s_manual) && s_freq ? (level > 3 ? 3 : level < 0 ? 0 : level) : 0;
    s_cur = HDS_PROF_OTHER;
    s_cost16 = s_costAcc = 0;
    if (hds_prof_active)
    {
        // calibration: the clock-to-clock time of back-to-back switches, the
        // profiler's own cost in every section interval (each one holds one
        // switch's tail and the next one's head); taken out of the sections and
        // shown as "prof"
        int i;
        u64 t0;
        s_last = clock_now();
        t0 = s_last;
        for (i = 0; i < 4096; i++) hds_prof_switch(HDS_PROF_OTHER);
        s_cost16 = ((s_last - t0) << 16) / 4096;
    }
    clear();
    if (hds_prof_active) s_last = clock_now();
}

int hds_prof_switch(int section)
{
    int prev = s_cur;
    if (hds_prof_active)
    {
        u64 t = clock_now(), d = t - s_last, oh;
        s_costAcc += s_cost16;
        oh = s_costAcc >> 16;
        s_costAcc &= 0xFFFF;
        if (oh > d) oh = d;
        s_ticks[prev] += d - oh;
        s_ticks[HDS_PROF_SELF] += oh;
        s_last = t;
        s_entries[section]++;
    }
    s_cur = section;
    return prev;
}

void hds_prof_frame(void)
{
    if (hds_prof_active) s_frames++;
}

u64 hds_prof_now(void) { return hds_prof_active ? clock_now() : 0; }
u64 hds_prof_clock(void) { return s_clock || s_manual ? clock_now() : 0; }
u64 hds_prof_frequency(void) { return s_freq; }
u64 hds_prof_switch_cost16(void) { return s_cost16; }

void hds_prof_add(int section, u64 ticks)
{
    if (hds_prof_active && section >= 0 && section < HDS_PROF_COUNT) s_ticks[section] += ticks;
}

void hds_prof_get(HdsProfStats *out, int reset)
{
    if (hds_prof_active)
    {
        u64 t = clock_now();
        s_ticks[s_cur] += t - s_last;
        s_last = t;
    }
    out->frames = s_frames;
    memcpy(out->ticks, s_ticks, sizeof(s_ticks));
    memcpy(out->entries, s_entries, sizeof(s_entries));
    out->ticksPerSecond = s_freq;
    if (reset) clear();
}

const char *hds_prof_name(int section)
{
    return section >= 0 && section < HDS_PROF_COUNT ? s_names[section] : "?";
}

int hds_prof_format(const HdsProfStats *s, char *buf, int size)
{
    // sprintf into a buffer that always fits (VS2010 has no C99 snprintf):
    // 31 sections of at most ~40 characters
    char line[1536];
    double perFrame = s->frames && s->ticksPerSecond ? 1000.0 / ((double)s->ticksPerSecond * (double)s->frames) : 0.0;
    u64 total = 0;
    int i, n;
    if (size <= 0) return 0;
    for (i = 0; i < HDS_PROF_COUNT; i++)
        if (!other_thread(i)) total += s->ticks[i];
    n = sprintf(line, "%u frames, %.2f ms/frame", s->frames, (double)total * perFrame);
    for (i = 0; i < HDS_PROF_COUNT; i++)
    {
        double ms = (double)s->ticks[i] * perFrame;
        if (ms < 0.005) continue;
        if (ms > 1e9) ms = 1e9;
        n += sprintf(line + n, " | %s %.2f", s_names[i], ms);
    }
    if (n >= size) n = size - 1;
    memcpy(buf, line, (size_t)n);
    buf[n] = 0;
    return n;
}
