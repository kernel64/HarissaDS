// HarissaDS - hdstest --run: runs a ROM headless with the same options and
// outputs as the reference oracle (mdsoracle), so tools/ref.py can compare
// them directly: frame dumps (.rgb6 + .png), FNV-1a trace, RAM and state dumps,
// scripted input.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../core/common/hds_endian.h"
#include "../../core/common/hds_hash.h"
#include "../../core/common/hds_input_script.h"
#include "../../core/common/hds_log.h"
#include "../../core/common/hds_mem.h"
#include "../../core/jit/hds_jit.h"
#include "../../core/common/hds_prof.h"
#include "../../core/common/hds_rewind.h"
#include "../../core/common/hds_wav.h"
#include "../../core/ds/hds_ds.h"
#include "../../core/ds/hds_spu.h"
#include "../../core/ds/hds_gx.h"
#include "../../core/ds/hds_state.h"
#include "../../core/ds/hds_save.h"
#include "../../core/cheat/hds_ards.h"
#include "../../tests/ref/hds_ref.h"
#include "png_write.h"
#include "../../tests/unit/test_gxspan.h"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
static u64 prof_clock(void)
{
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return (u64)t.QuadPart;
}
static u64 prof_freq(void)
{
    LARGE_INTEGER f;
    QueryPerformanceFrequency(&f);
    return (u64)f.QuadPart;
}
#else
#include <time.h>
static u64 prof_clock(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (u64)t.tv_sec * 1000000000ull + (u64)t.tv_nsec;
}
static u64 prof_freq(void) { return 1000000000ull; }
#endif
static double now_ms(void) { return (double)prof_clock() * 1000.0 / (double)prof_freq(); }


void hds_ds_set_rtc(HdsDs *ds, const u32 *ymdhms);
void hds_host_jit_init(void);              // hds_jittest.cpp
int hds_host_jit_enable(HdsDs *ds);
void hds_host_jit_stats(HdsDs *ds);
int hds_ds_set_save(HdsDs *ds, u32 size, const u8 *data, u32 dataSize);
void *hds_g2dcheck_begin(HdsDs *ds, int mode, int twin, int log);   // hds_g2dcheck.cpp
void hds_g2dcheck_frame(void *ctx, HdsDs *ds, long frame);
void hds_g2dcheck_end(void *ctx, HdsDs *ds);

// --rom-stream: the ROM file read as the cartridge asks
static int rom_file_read(void *user, u32 offset, void *dst, u32 size)
{
    FILE *f = (FILE *)user;
    if (fseek(f, (long)offset, SEEK_SET)) return -1;
    return fread(dst, 1, size, f) == size ? 0 : -1;
}

static void rom_file_close(void *user) { fclose((FILE *)user); }

static u8 *load_file(const char *path, u32 *size)
{
    FILE *f = fopen(path, "rb");
    long n;
    u8 *p;
    if (!f) return 0;
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (n <= 0) { fclose(f); return 0; }
    p = (u8 *)malloc((size_t)n);
    if (p && fread(p, 1, (size_t)n, f) != (size_t)n) { free(p); p = 0; }
    fclose(f);
    *size = (u32)n;
    return p;
}

// ---- frame sets: "all", "last", "N", "A-B", comma lists ----
static int in_set(const char *spec, long f, long last)
{
    const char *p = spec;
    if (!spec) return 0;
    while (*p)
    {
        long a, b;
        if (!strncmp(p, "all", 3)) return 1;
        if (!strncmp(p, "last", 4)) { if (f == last) return 1; p += 4; }
        else
        {
            a = strtol(p, (char **)&p, 10);
            b = a;
            if (*p == '-') b = strtol(p + 1, (char **)&p, 10);
            if (f >= a && f <= b) return 1;
        }
        while (*p == ',' || *p == ' ') p++;
    }
    return 0;
}

// ---- input script (mdsoracle format): core/common/hds_input_script ----
static int load_input(const char *path, HdsInputScript *script)
{
    u32 size = 0;
    int line = 0;
    u8 *text = load_file(path, &size);
    if (!text) { HDS_ERROR("input: cannot read %s", path); return -1; }
    if (hds_input_parse(script, (const char *)text, size, &line))
    {
        HDS_ERROR("input: %s line %d: bad frame range or unknown key", path, line);
        free(text);
        return -1;
    }
    free(text);
    return 0;
}

// --sample: both CPUs' time, PC, CPSR and r0-r14 every PERIOD bus cycles, as
// mdsoracle --sample writes them (times in master cycles). Checked after each
// scheduler slice (at most 144 master cycles), so a sample is the first slice
// end at or after its time.
static void sample_cpu(FILE *f, const HdsArm *a, s64 t)
{
    int i;
    fprintf(f, " %lld %08x %08x", (long long)t, a->r[15] - ((a->cpsr & HDS_PSR_T) ? 4 : 8), a->cpsr);
    for (i = 0; i < 15; i++) fprintf(f, " %08x", a->r[i]);
}

// --span-check: the frame's 3D job through the GPU exact path's span records and shader math (twin),
// against the rasterizer's pixel loop, with each model of the GPU's reciprocal
static void span_check(HdsDs *ds, long frame)
{
    static const int modes[5] = { 0, 1, -1, 2, -2 };
    const HdsGxRenderIn *in = hds_ds_gpu3d_job(ds);
    int m;
    if (!in) { HDS_WARN("[spancheck] frame %ld: no 3D job", frame); return; }
    for (m = 0; m < 5; m++)
    {
        GxSpanCheckStats st;
        char name[64];
        memset(&st, 0, sizeof(st));
        hds_gx_span_rcp_mode = modes[m];
        gx_span_check(in, &st);
        sprintf(name, "frame %ld rcp %d", frame, modes[m]);
        gx_span_report(name, &st);
    }
    hds_gx_span_rcp_mode = 0;
    {
        // the CPU cost of the records (what the Xbox sink does per frame), best of 20
        u32 *rec = (u32 *)malloc(32768 * HDS_GX_SPAN_WORDS * 4);
        u64 best = ~0ull, freq = hds_prof_frequency();
        int r, i, nrec = 0;
        for (r = 0; rec && r < 20; r++)
        {
            u64 t0 = hds_prof_clock();
            nrec = 0;
            for (i = 0; i < in->npolys; i++)
            {
                HdsGxSpanInfo si;
                int got = hds_gx_span_records(in, i, rec + nrec * HDS_GX_SPAN_WORDS, 32768 - nrec, &si, 0);
                if (got > 0) nrec += got;
            }
            t0 = hds_prof_clock() - t0;
            if (t0 < best) best = t0;
        }
        if (rec && freq)
            HDS_INFO("[spancheck] frame %ld: %d records (%d KB) built in %.3f ms", frame, nrec, nrec * 64 / 1024,
                     (double)best * 1000.0 / (double)freq);
        free(rec);
    }
}

// --pc-hist FRAME: the ARM9 instructions run most often from that frame on (main RAM and ITCM addresses,
// the interpreter's per-instruction hook), the 60 busiest with their count a frame
static u32 *s_pch;
static u64 s_pchOther;
static FILE *s_pcTrace;   // --pc-trace: every instruction's address of one CPU during one frame
static int s_pcTraceCpu;
static void pchist_fn(HdsArm *cpu)
{
    u32 pc = cpu->r[15];
    if (s_pcTrace && (cpu->id & 1) == s_pcTraceCpu)
    {
        u32 w = pc | ((cpu->cpsr >> 5) & 1);   // bit 0: Thumb
        fwrite(&w, 4, 1, s_pcTrace);
    }
    if (!s_pch || (cpu->id & 1)) return;
    if ((pc >> 22) == (0x02000000u >> 22)) s_pch[(pc & 0x3FFFFF) >> 1]++;
    else if (pc >= 0x01FF8000u && pc < 0x02000000u) s_pch[(0x400000u + (pc & 0x7FFF)) >> 1]++;
    else s_pchOther++;
}
static int pch_cmp(const void *a, const void *b)
{
    u32 x = *(const u32 *)a, y = *(const u32 *)b;
    return x < y ? 1 : x > y ? -1 : 0;
}

static void pchist_dump(u64 frames)
{
    u32 i, k;
    {
        // footprint: distinct instructions run, and how many cover 50 / 90 / 99 % of the instructions run
        u32 n = 0, *c = (u32 *)malloc(sizeof(u32) * (0x408000u >> 1));
        u64 tot = 0, cum = 0;
        u32 at[3] = { 0, 0, 0 }, m = 0;
        static const u32 pct[3] = { 50, 90, 99 };
        if (c)
        {
            for (i = 0; i < (0x408000u >> 1); i++) if (s_pch[i]) { c[n++] = s_pch[i]; tot += s_pch[i]; }
            qsort(c, n, sizeof(u32), pch_cmp);
            for (i = 0; i < n && m < 3; i++)
            {
                cum += c[i];
                while (m < 3 && cum * 100 >= tot * pct[m]) at[m++] = i + 1;
            }
            fprintf(stderr, "[pchist] %u distinct instructions, %.0f run a frame; 50 %% of them by %u instructions, 90 %% by %u, 99 %% by %u\n",
                    n, tot / (double)frames, at[0], at[1], at[2]);
            free(c);
        }
    }
    for (k = 0; k < 60; k++)
    {
        u32 best = 0, bi = 0;
        for (i = 0; i < (0x408000u >> 1); i++) if (s_pch[i] > best) { best = s_pch[i]; bi = i; }
        if (!best) break;
        fprintf(stderr, "[pchist] %08X %.1f a frame\n", bi < (0x400000u >> 1) ? 0x02000000u + bi * 2 : 0x01FF8000u + bi * 2 - 0x400000u, best / (double)frames);
        s_pch[bi] = 0;
    }
    fprintf(stderr, "[pchist] other %.1f a frame\n", s_pchOther / (double)frames);
}

// --dump-3d: the last software 3D layer, its polygon map and the job's polygons
static void dump_3d(HdsDs *ds, long frame, const char *dir)
{
    char path[1024];
    const u32 *layer = hds_ds_gpu3d_frame(ds, 0);
    const HdsGxRenderIn *in = hds_ds_gpu3d_job(ds);
    u8 *rgb = (u8 *)malloc(256 * 192 * 3);
    FILE *f;
    int i;
    if (!layer || !in || !rgb || !hds_gx_dbg_polymap)
    {
        HDS_WARN("[dump3d] frame %ld: no 3D frame", frame);
        free(rgb);
        return;
    }
    sprintf(path, "%.990s/soft3d.bin", dir);
    f = fopen(path, "wb");
    if (f)
    {
        for (i = 0; i < 256 * 192; i++)
        {
            u8 b[4];
            hds_store_le32(b, layer[i]);
            fwrite(b, 1, 4, f);
        }
        fclose(f);
    }
    for (i = 0; i < 256 * 192; i++)
    {
        u32 v = layer[i];
        int a = (int)((v >> 18) & 31);
        rgb[i * 3 + 0] = (u8)(a ? (v & 63) << 2 : 0);
        rgb[i * 3 + 1] = (u8)(a ? ((v >> 6) & 63) << 2 : 0);
        rgb[i * 3 + 2] = (u8)(a ? ((v >> 12) & 63) << 2 : 0);
    }
    sprintf(path, "%.990s/soft3d.png", dir);
    hds_png_write_rgb(path, rgb, 256, 192);
    free(rgb);
    sprintf(path, "%.990s/polymap.bin", dir);
    f = fopen(path, "wb");
    if (f)
    {
        for (i = 0; i < 256 * 192; i++)
        {
            u8 b[2];
            b[0] = (u8)hds_gx_dbg_polymap[i];
            b[1] = (u8)(hds_gx_dbg_polymap[i] >> 8);
            fwrite(b, 1, 2, f);
        }
        fclose(f);
    }
    if (hds_gx_dbg_shade)
    {
        sprintf(path, "%.990s/shade.bin", dir);
        f = fopen(path, "wb");
        if (f)
        {
            for (i = 0; i < 256 * 192 * 3; i++)
            {
                u8 b[4];
                hds_store_le32(b, hds_gx_dbg_shade[i]);
                fwrite(b, 1, 4, f);
            }
            fclose(f);
        }
    }
    sprintf(path, "%.990s/polys.txt", dir);
    f = fopen(path, "w");
    if (f)
    {
        fprintf(f, "# frame %ld disp3dcnt %04x alphaRef %d clearColor %08x clearDepth %04x manualSort %d npolys %d\n", frame,
                in->regs.disp3dcnt, in->regs.alphaRef, (unsigned)in->regs.clearColor, in->regs.clearDepth, in->manualSort, in->npolys);
        fprintf(f, "# index attr tex pltt nv front wbuffer translucent ytop ybot\n");
        for (i = 0; i < in->npolys; i++)
        {
            const HdsGxPoly *p = &in->polys[i];
            fprintf(f, "%d %08x %08x %04x %d %d %d %d %d %d\n", i, (unsigned)p->attr, (unsigned)p->tex, (unsigned)p->pltt, p->nv, p->front,
                    p->wbuffer, hds_gx_poly_translucent(p, in->regs.disp3dcnt), (int)p->ytop, (int)p->ybot);
        }
        fclose(f);
    }
    HDS_INFO("[dump3d] frame %ld: %d polygons written to %s", frame, in->npolys, dir);
}

static void run_frame_sampled(HdsDs *ds, FILE *f, long frame, s64 period, s64 *next)
{
    while (!hds_ds_run_slice(ds))
        if (ds->now >= *next)
        {
            fprintf(f, "%ld %lld", frame, (long long)*next);
            sample_cpu(f, &ds->arm9, ds->arm9.cycles);
            sample_cpu(f, &ds->arm7, ds->arm7.cycles * 2);
            fputc('\n', f);
            while (*next <= ds->now) *next += period;
        }
}

static FILE *s_itrace;
static long s_itraceLeft;
static int s_itrace7;
static HdsDs *s_itraceDs;
// --watch ADDR: after each interpreted instruction, a change of the main RAM
// word at ADDR is printed with the CPU and the instruction (a DMA's write
// shows at the next instruction)
static u32 s_watchAddr, s_watchOld;
static int s_watch;
static u32 s_ring[2][32], s_ringPos[2];   // each CPU's last instruction addresses

static void watch_dump(HdsArm *cpu, int c)
{
    u32 k;
    for (k = 0; k < 32; k++)
    {
        u32 a = s_ring[c][(s_ringPos[c] + k) & 31];
        s64 t = cpu->cycles;
        u32 lf = cpu->lastFetchAddr;
        u32 op = (a & 1) ? cpu->bus.fetch16(cpu, a & ~1u, 0) : cpu->bus.fetch32(cpu, a, 0);
        cpu->cycles = t;
        cpu->lastFetchAddr = lf;
        fprintf(stderr, "[watch]   %08x %s %08x\n", a & ~1u, (a & 1) ? "T" : "A", op);
    }
}

static void itrace_fn(HdsArm *cpu)
{
    HdsDs *ds = s_itraceDs;
    if (s_watch)
    {
        u32 v = hds_load_le32(ds->mainRam + (s_watchAddr & (HDS_MAIN_RAM_SIZE - 1) & ~3u));
        int c = cpu == &ds->arm9 ? 0 : 1;
        if (v != s_watchOld)
            fprintf(stderr, "[watch] frame %llu %s next pc %08x cycles %lld: %08x -> %08x\n", (unsigned long long)ds->frames,
                    cpu == &ds->arm9 ? "arm9" : "arm7", cpu->r[15] - ((cpu->cpsr & HDS_PSR_T) ? 4 : 8), (long long)cpu->cycles, s_watchOld, v);
        if (v != s_watchOld) watch_dump(cpu, c);
        s_watchOld = v;
        s_ring[c][s_ringPos[c]++ & 31] = (cpu->r[15] - ((cpu->cpsr & HDS_PSR_T) ? 4 : 8)) | ((cpu->cpsr & HDS_PSR_T) ? 1 : 0);
    }
    if (!s_itraceLeft) return;
    if (cpu == &ds->arm9 && !s_itrace7)
        fprintf(s_itrace, "%lld %08x %08x %lld %08x\n",(long long)cpu->cycles, cpu->r[15] - ((cpu->cpsr & HDS_PSR_T) ? 4 : 8),
                cpu->cpsr, (long long)ds->arm7.cycles * 2, ds->arm7.r[15] - ((ds->arm7.cpsr & HDS_PSR_T) ? 4 : 8));
    else if (cpu == &ds->arm7 && s_itrace7)   // ARM7 lines: "time7 pc7 cpsr7" (time in master cycles)
        fprintf(s_itrace, "%lld %08x %08x\n", (long long)cpu->cycles * 2, cpu->r[15] - ((cpu->cpsr & HDS_PSR_T) ? 4 : 8), cpu->cpsr);
    else return;
    if (!--s_itraceLeft) fclose(s_itrace);
}

// --rewind N: the player's rewind buffer under test. A state every N frames into an hds_rewind
// buffer, with the main RAM hash and frame count of the machine then; at the end every state is
// taken back off (newest first), loaded, and checked against those. "[rewind]" lines.
struct RewindCheck
{
    HdsRewind *buf;
    int every;
    u64 *hash, *frame;
    u32 n, cap;
    u64 stateBytes;
    double saveMs, pushMs;
};

static void rewind_push(RewindCheck *rc, HdsDs *ds)
{
    u8 *st;
    u32 size = 0, cap;
    double t0 = now_ms(), t1;
    if (!rc->buf && !(rc->buf = hds_rewind_create(256u << 20))) return;
    st = hds_rewind_spare(rc->buf, &cap);   // a buffer used before (the player's way: no worker here)
    if (hds_state_save_buf(ds, &st, &cap, &size, HDS_STATE_RAW) != HDS_STATE_OK)
    {
        free(st);
        return;
    }
    t1 = now_ms();
    if (rc->n == rc->cap)
    {
        rc->cap = rc->cap ? rc->cap * 2 : 256;
        rc->hash = (u64 *)realloc(rc->hash, rc->cap * sizeof(u64));
        rc->frame = (u64 *)realloc(rc->frame, rc->cap * sizeof(u64));
    }
    hds_rewind_push_buf(rc->buf, st, size, cap);   // the buffer owns it now
    rc->pushMs += now_ms() - t1;
    rc->saveMs += t1 - t0;
    rc->stateBytes += size;
    rc->hash[rc->n] = hds_fnv1a64(HDS_FNV_BASIS, ds->mainRam, HDS_MAIN_RAM_SIZE);
    rc->frame[rc->n] = ds->frames;
    rc->n++;
}

static void rewind_finish(RewindCheck *rc, HdsDs *ds)
{
    u32 held = hds_rewind_count(rc->buf), bytes = hds_rewind_bytes(rc->buf), ok = 0, bad = 0, k = rc->n;
    const u8 *st;
    u32 size;
    double t0 = now_ms(), loadMs = 0;
    HDS_INFO("[rewind] %u states pushed (every %d frames), %u held in %u KB (whole states average %u KB); save %.2f ms, delta %.2f ms a state",
             rc->n, rc->every, held, bytes >> 10, rc->n ? (u32)(rc->stateBytes / rc->n) >> 10 : 0, rc->n ? rc->saveMs / rc->n : 0.0,
             rc->n ? rc->pushMs / rc->n : 0.0);
    while (hds_rewind_pop(rc->buf, &st, &size) == 0)
    {
        double t1 = now_ms();
        int err = hds_state_load_ex(ds, st, size, HDS_STATE_RAW);
        loadMs += now_ms() - t1;
        k--;
        if (!err && ds->frames == rc->frame[k] && hds_fnv1a64(HDS_FNV_BASIS, ds->mainRam, HDS_MAIN_RAM_SIZE) == rc->hash[k]) ok++;
        else
        {
            if (bad < 4) HDS_WARN("[rewind] state %u (frame %llu): %s", k, (unsigned long long)rc->frame[k], err ? hds_state_error(err) : "differs");
            bad++;
        }
    }
    HDS_INFO("[rewind] taken back: %u exact, %u wrong (%s); pop + load %.2f ms a state", ok, bad, ok == held && !bad ? "OK" : "FAILED",
             ok + bad ? (now_ms() - t0) / (ok + bad) : 0.0);
    (void)loadMs;
    hds_rewind_destroy(rc->buf);
    free(rc->hash);
    free(rc->frame);
}

static int write_bin(const char *path, const void *p, u32 n)
{
    FILE *f = fopen(path, "wb");
    int ok;
    if (!f) return -1;
    ok = fwrite(p, 1, n, f) == n;
    return (fclose(f) == 0 && ok) ? 0 : -1;
}

// --gpu3d-dummy: takes every frame, draws nothing (the software render then runs on demand)
static int gpu3d_dummy_sink(void *user, const struct HdsGxRenderIn *in) { (void)user; (void)in; return 1; }

// --gpu3d-pixels N: the dummy sink also gives the taken frames' pixels (hds_ds_set_gpu3d_pixels), rendered in software
// from the frame's job, so results stay identical; N = 2: every other request fails (the core's software render then)
struct Gpu3dPixels
{
    HdsDs *ds;
    HdsGxRaster *raster;
    int mode;
    u32 asked, given;
};

static int gpu3d_pixels_fn(void *user, u32 *frame)
{
    Gpu3dPixels *p = (Gpu3dPixels *)user;
    const struct HdsGxRenderIn *job;
    p->asked++;
    if (p->mode == 2 && (p->asked & 1)) return -1;
    job = hds_ds_gpu3d_job(p->ds);
    if (!job || !p->raster) return -1;
    hds_gx_render(p->raster, job, frame);
    p->given++;
    return 0;
}

// --jit-weights: one line per block (hds_jit_prof_blocks), its first guest
// opcodes last (read through a copy of the CPU after the run: no effect)
struct WeightsOut
{
    FILE *f;
    HdsArm *cpu;
    int n;
};

static void write_weights(void *user, const HdsJitBlockProf *p)
{
    WeightsOut *w = (WeightsOut *)user;
    HdsArm t = *w->cpu;
    u32 i, a = p->key & ~1u;
    int k;
    fprintf(w->f, "%d %08x %d %u %u %u %u %u %u %u |", w->n, p->key, p->latch, p->guestInsns, p->entries, p->ticks, p->midEntries,
            p->midInsns, p->hotWords, p->coldWords);
    for (k = 0; k < HDS_JIT_PART_COUNT; k++) fprintf(w->f, " %u", p->hot[k]);
    fprintf(w->f, " |");
    for (k = 0; k < HDS_JIT_PART_COUNT; k++) fprintf(w->f, " %u", p->cold[k]);
    fprintf(w->f, " |");
    for (i = 0; i < p->guestInsns && i < 8; i++)
    {
        if (p->key & 1) fprintf(w->f, " %04x", t.bus.read16(&t, a + 2 * i, 0) & 0xFFFF);
        else fprintf(w->f, " %08x", t.bus.read32(&t, a + 4 * i, 0));
    }
    fprintf(w->f, "\n");
}

int hds_run_main(int argc, char **argv)
{
    const char *rom = 0, *outDir = ".", *dumpSpec = 0, *traceOut = 0, *inputPath = 0, *biosDir = 0, *audioOut = 0;
    FILE *audioF = 0;
    HdsArdsList *cheats = 0;
    const char *micWav = 0;
    long frames = 60, f;
    int hleBios = 0;
    u8 *key7 = 0;   // --hle-bios with a bios7.bin in --bios-dir: its KEY1 table
    int fwLanguage = -1;
    const char *fwNick = 0;
    int pcTraceCpu = 0, pcTraceFrame = -1;
    const char *pcTraceOut = 0;
    int bootBios = 0, i, useJit = 0, jitStats = 0, gxThread = 0, gxThreads = 1, gxSpec = 0, gxHelp = 0, gxQuantum = 0, gxInstant = 0, sliceCap = 0, spuBatch = 0, mathInstant = 0, spiInstant = 0, cartInstant = 0, romStreamKb = 0, ioStats = -1, pcHist = -1, dumpVideo = -1, dump3d = -1, gpu3dDummy = 0, gpu3dPixels = 0, gx2dThread = 0, gx2dThreadA = 0, gxGeomThread = 0, refTiming = 0, prof = 0;
    long bench2dFrame = -1, benchSpuFrame = -1, benchGxFrame = -1, weightsFrom = 0;
    const char *weightsOut = 0, *dump3dDir = 0, *spanCheck = 0;
    int gxFeatures = 0;
    long gxFeat[5][3];   // --gx-features: per feature, frames with it, the first and the last one

    u64 weightsInsns[2] = { 0, 0 };
    int benchGxReps = 0;
    u32 drainSeed = 0;
    int spuCheck = 0, spuCheckBad = 0;
    RewindCheck rewind;
    memset(&rewind, 0, sizeof(rewind));
    int bench2dReps = 0, benchSpuReps = 0, composeLayers = 0, longIdle = 1, fastSlice = 1, gxFifoFast = 1, gxWordFast = 0, spuFast = 1;
    int g2dMode = 0, g2dTwin = 0, g2dLog = 0;   // --gpu2d-*
    void *g2d = 0;
    HdsProfStats profAll;
    u64 profInsns[2] = { 0, 0 };   // instruction counts at the last --prof line
    static HdsInputScript script;
    const char *ramPath[16], *statePath[16];
    long ramFrame[16], stateFrame[16];
    int nram = 0, nstate = 0;
    const char *saveStatePath[16], *loadStatePath = 0;
    long saveStateFrame[16], startFrame = 0;
    int nsave = 0;
    u32 rtc[6] = { 2000, 1, 1, 0, 0, 0 };
    u32 saveSize = 0;
    int saveKind = -1;                 // --save-type (-1: by --save-size, or the default)
    const char *saveProfile = 0;
    u32 size = 0;
    u8 *data;
    HdsDs *ds;
    FILE *trace = 0;
    const char *samplePath = 0;
    FILE *sampleF = 0;
    long sampleFirst = 0, sampleLast = 0;
    s64 samplePeriod = 0, sampleNext = 0;

    for (i = 2; i < argc; i++)
    {
        const char *a = argv[i];
        int more = i + 1 < argc;
        if (i == 2 && a[0] != '-') rom = a;
        else if (!strcmp(a, "--rom") && more) rom = argv[++i];
        else if (!strcmp(a, "--frames") && more) frames = strtol(argv[++i], 0, 10);
        else if (!strcmp(a, "--dump-frames") && more) dumpSpec = argv[++i];
        else if (!strcmp(a, "--out") && more) outDir = argv[++i];
        else if (!strcmp(a, "--trace-out") && more) traceOut = argv[++i];
        else if (!strcmp(a, "--hash") && more) i++;   // always FNV-1a
        else if (!strcmp(a, "--input") && more) inputPath = argv[++i];
        else if (!strcmp(a, "--bios-dir") && more) biosDir = argv[++i];
        else if (!strcmp(a, "--save-size") && more)
        {
            if (hds_save_size_parse(argv[++i], &saveSize)) { HDS_ERROR("bad --save-size '%s'", argv[i]); return 3; }
        }
        else if (!strcmp(a, "--save-type") && more)
        {
            if ((saveKind = hds_save_kind_parse(argv[++i])) < 0) { HDS_ERROR("bad --save-type '%s'", argv[i]); return 3; }
        }
        else if (!strcmp(a, "--save-profile") && more) saveProfile = argv[++i];
        else if (!strcmp(a, "--audio-out") && more) audioOut = argv[++i];
        else if (!strcmp(a, "--mic-wav") && more) micWav = argv[++i];   // what the microphone hears while MIC is held
        else if (!strcmp(a, "--cheats") && more)
        {
            u32 n = 0;
            char *text = (char *)load_file(argv[++i], &n);
            if (!text) { HDS_ERROR("cannot read %s", argv[i]); return 3; }
            text = (char *)realloc(text, n + 1);
            text[n] = 0;
            if (!cheats) cheats = (HdsArdsList *)calloc(1, sizeof(HdsArdsList));
            if (cheats) HDS_INFO("[cheats] %d code lines from %s", hds_ards_parse(cheats, text), argv[i]);
            free(text);
        }
        else if (!strcmp(a, "--bios-boot")) bootBios = 1;
        else if (!strcmp(a, "--language") && more) fwLanguage = atoi(argv[++i]);   // firmware user language 0-5 (player setting)
        else if (!strcmp(a, "--nickname") && more) fwNick = argv[++i];             // firmware user nickname (player setting)
        else if (!strcmp(a, "--hle-bios")) hleBios = 1;   // the built-in BIOS (no dumps; firmware.bin from --bios-dir if given)
        else if (!strcmp(a, "--direct-boot")) bootBios = 0;
        else if (!strcmp(a, "--jit")) useJit = 1;                  // recompiler (64-bit PowerPC hosts)
        else if (!strcmp(a, "--jit-early")) useJit = 2;            // the JIT attached before the reset (as the Xbox player did)
        else if (!strcmp(a, "--jit-stats")) useJit = jitStats = 1;
        else if (!strcmp(a, "--gx-thread")) gxThread = 1;           // 3D rasterizer on a worker thread (same results)
        else if (!strcmp(a, "--gx-quantum") && more)                // coarse 3D engine timing (changes results)
            gxQuantum = (int)strtol(argv[++i], 0, 10);
        else if (!strcmp(a, "--dump-3d") && i + 2 < argc)
        {
            // the software 3D layer after that frame (raw .bin + .png), which polygon drew each pixel
            // (polymap.bin, u16 LE: job index, bit 15 translucent, FFFF rear plane) and the job's
            // polygons (polys.txt): attribution of GPU renderer differences (tools/gpu3d_attrib.py)
            dump3d = (int)strtol(argv[++i], 0, 10);
            dump3dDir = argv[++i];
        }
        else if (!strcmp(a, "--gx-features")) gxFeatures = 1;   // which frames' 3D uses fog, edge marking, anti-aliasing, a rear bitmap
        else if (!strcmp(a, "--span-check") && more) spanCheck = argv[++i];   // frames F,F,...: GPU exact 3D path check (test_gxspan.cpp)
        else if (!strcmp(a, "--rewind") && more)   // the rewind buffer: a state every N frames, all loaded back at the end
        {
            rewind.every = (int)strtol(argv[++i], 0, 10);
            if (rewind.every < 1) rewind.every = 1;
        }
        else if (!strcmp(a, "--dump-video") && more) dumpVideo = (int)strtol(argv[++i], 0, 10);   // 2D registers, OBJs, 3D polygons after that frame
        else if (!strcmp(a, "--spu-batch") && more) spuBatch = (int)strtol(argv[++i], 0, 10);   // fast timing: samples per sound event (changes results)
        else if (!strcmp(a, "--io-stats") && more) ioStats = (int)strtol(argv[++i], 0, 10);   // I/O accesses per register from that frame on
        else if (!strcmp(a, "--pc-hist") && more) pcHist = (int)strtol(argv[++i], 0, 10);   // ARM9 PC histogram (interpreter)
        else if (!strcmp(a, "--pc-trace") && i + 3 < argc)         // CPU (9 | 7) FRAME FILE: that frame's instruction addresses
        {                                                           // (interpreter; host-endian words, bit 0 = Thumb)
            pcTraceCpu = (int)strtol(argv[++i], 0, 10) == 7;
            pcTraceFrame = (int)strtol(argv[++i], 0, 10);
            pcTraceOut = argv[++i];
        }
        else if (!strcmp(a, "--rom-stream") && i + 1 < argc) romStreamKb = atoi(argv[++i]);   // read the ROM from its file through a page cache of KB (same results)
        else if (!strcmp(a, "--cart-instant")) cartInstant = 1;     // fast timing: cartridge ROM words at once (changes results)
        else if (!strcmp(a, "--spi-instant")) spiInstant = 1;       // fast timing: SPI bytes at once (changes results)
        else if (!strcmp(a, "--math-instant")) mathInstant = 1;     // fast timing: divider / square root never busy (changes results)
        else if (!strcmp(a, "--gx-instant")) gxInstant = 1;         // fast timing: geometry commands take no time (changes results)
        else if (!strcmp(a, "--slice-cap") && more)                 // fast timing: CPU slice length in master cycles (changes results)
            sliceCap = (int)strtol(argv[++i], 0, 10);
        else if (!strcmp(a, "--gx-threads") && more)                // ... on N threads (1-3; implies --gx-thread)
        {
            gxThreads = (int)strtol(argv[++i], 0, 10);
            gxThread = 1;
        }
        else if (!strcmp(a, "--no-raster-fast")) hds_gx_raster_fast = 0;   // rasterizer: general pixel loop only (same results)
        else if (!strcmp(a, "--raster-fast") && more)               // ... its fast paths as a mask (hds_gx.h; same results)
            hds_gx_raster_fast = (int)strtol(argv[++i], 0, 0);
        else if (!strcmp(a, "--gx-help")) gxHelp = gxThread = 1;   // the main thread draws 3D blocks while it waits (same results)
        else if (!strcmp(a, "--gx-spec")) gxSpec = gxThread = 1;   // early 3D render at V-Blank (implies --gx-thread; same results)
        else if (!strcmp(a, "--gx2d-thread")) gx2dThread = 1;       // 2D engine B on a worker thread (same results)
        else if (!strcmp(a, "--gx2d-thread-a")) gx2dThreadA = 1;    // 2D engine A's software lines on that worker (same results)
        else if (!strcmp(a, "--gx-geom-thread")) gxGeomThread = 1;  // 3D geometry engine on a worker thread (same results)
        else if (!strcmp(a, "--ref-timing")) refTiming = 1;         // the reference's CPU timings (hds_ds_set_ref_timing)
        else if (!strcmp(a, "--prof")) prof = 1;                    // section profiler (hds_prof.h), stderr
        else if (!strcmp(a, "--prof-detail")) prof = 2;             // the same with its detail sections
        else if (!strcmp(a, "--prof3")) prof = 3;                   // and the finer 2D / scheduler sections
        else if (!strcmp(a, "--jit-weights") && i + 2 < argc)      // with HDS_DS_JIT_PROF: every block's entries and parts from FRAME on, to FILE
        {
            weightsFrom = strtol(argv[++i], 0, 10);
            weightsOut = argv[++i];
        }
        else if (!strcmp(a, "--bench2d") && i + 2 < argc)           // 2D micro-benchmark after frame F, R runs
        {
            bench2dFrame = strtol(argv[++i], 0, 10);
            bench2dReps = (int)strtol(argv[++i], 0, 10);
        }
        else if (!strcmp(a, "--bench-spu") && i + 2 < argc)         // sound micro-benchmark after frame F, R runs
        {
            benchSpuFrame = strtol(argv[++i], 0, 10);
            benchSpuReps = (int)strtol(argv[++i], 0, 10);
        }
        else if (!strcmp(a, "--bench-gx") && i + 2 < argc)          // rasterizer micro-benchmark of frame F, R runs
        {
            benchGxFrame = strtol(argv[++i], 0, 10);
            benchGxReps = (int)strtol(argv[++i], 0, 10);
        }
        else if (!strcmp(a, "--compose-layers")) composeLayers = 1; // 2D compositing a layer at a time (same results)
        else if (!strcmp(a, "--no-long-idle")) longIdle = 0;        // 128-cycle slices while both CPUs are halted
        else if (!strcmp(a, "--big-at") && more) hds_mem_set_big_address((uintptr_t)strtoull(argv[++i], 0, 0));   // guest memories at an address (Linux)
        else if (!strcmp(a, "--jit-layout") && more) hds_jit_set_layout_seed((u32)strtoul(argv[++i], 0, 0));   // JIT code placement seed
        else if (!strcmp(a, "--poison") && more)                    // allocation poisoning: MODE[,SEED] (hds_mem.h)
        {
            char *e;
            int mode = (int)strtol(argv[++i], &e, 10);
            hds_mem_set_poison(mode, *e == ',' ? (u32)strtoul(e + 1, 0, 0) : 0);
        }
        else if (!strcmp(a, "--no-fast-slice")) fastSlice = 0;      // the JIT's slice ends all through the general hook
        else if (!strcmp(a, "--no-gx-fifo-fast")) gxFifoFast = 0;
        else if (!strcmp(a, "--gx-word-fast")) gxWordFast = 1;   // instant mode: CPU GXFIFO words' short path (same results)   // geometry FIFO DMA words all through the general path
        else if (!strcmp(a, "--spu-drain-test") && more)            // the output ring drained irregularly: 0 to 2048
            drainSeed = (u32)strtoul(argv[++i], 0, 0) | 1;          // samples a frame (seed); screens and RAM unchanged
        else if (!strcmp(a, "--spu-check")) spuCheck = 1;           // the sound fast path's cache checked every frame
        else if (!strcmp(a, "--no-spu-fast")) spuFast = 0;          // sound: the reference mixer and channel steps (hds_spu_set_fast)
        else if (!strcmp(a, "--no-spu-batch-path")) hds_spu_set_batch_path(0);   // sound batches a period at a time (A/B)
        else if (!strcmp(a, "--spu-interp") && more) hds_spu_set_interp((int)strtol(argv[++i], 0, 10));   // speaker output interpolation 1 linear, 2 cosine (audio only)
        else if (!strcmp(a, "--gpu2d-defer")) g2dMode = 2;          // GPU 2D path: deferred frames, rendered in software (hds_g2dcheck.cpp)
        else if (!strcmp(a, "--gpu2d-twin")) { g2dMode = 2; g2dTwin = 1; }   // ... and by the shaders' C++ twin, compared
        else if (!strcmp(a, "--gpu2d-gpu")) g2dMode = 1;            // ... GPU frames not rendered in software
        else if (!strcmp(a, "--gpu3d-pixels") && i + 1 < argc) gpu3dDummy = 1, gpu3dPixels = atoi(argv[++i]);   // test: the dummy sink gives the pixels too (N = 2: every other request fails)
        else if (!strcmp(a, "--gpu3d-dummy")) gpu3dDummy = 1;       // test: a GPU 3D sink taking every frame (same results)
        else if (!strcmp(a, "--gpu2d-log")) g2dLog = 1;
        else if (!strcmp(a, "--dump-ram") && i + 2 < argc && nram < 16)
        {
            ramFrame[nram] = strtol(argv[++i], 0, 10);
            ramPath[nram++] = argv[++i];
        }
        else if (!strcmp(a, "--dump-state") && i + 2 < argc && nstate < 16)
        {
            stateFrame[nstate] = strtol(argv[++i], 0, 10);
            statePath[nstate++] = argv[++i];
        }
        else if (!strcmp(a, "--save-state") && i + 2 < argc && nsave < 16)
        {
            saveStateFrame[nsave] = strtol(argv[++i], 0, 10);
            saveStatePath[nsave++] = argv[++i];
        }
        else if (!strcmp(a, "--sample") && i + 2 < argc)
        {
            samplePeriod = 2 * (s64)strtol(argv[++i], 0, 10);   // bus cycles -> master
            samplePath = argv[++i];
        }
        else if (!strcmp(a, "--itrace9") && i + 2 < argc)   // EXPERIMENT: first N ARM9 instructions
        {
            s_itraceLeft = strtol(argv[++i], 0, 10);
            s_itrace = fopen(argv[++i], "w");
            hds_arm_trace_hook = itrace_fn;
        }
        else if (!strcmp(a, "--itrace7") && i + 2 < argc)   // EXPERIMENT: first N ARM7 instructions
        {
            s_itraceLeft = strtol(argv[++i], 0, 10);
            s_itrace = fopen(argv[++i], "w");
            s_itrace7 = 1;
            hds_arm_trace_hook = itrace_fn;
        }
        else if (!strcmp(a, "--watch") && more)   // main RAM word changes (diagnostic)
        {
            s_watchAddr = (u32)strtoul(argv[++i], 0, 16);
            s_watch = 1;
            hds_arm_trace_hook = itrace_fn;
        }
        else if (!strcmp(a, "--sample-frames") && more)
        {
            char *e;
            sampleFirst = strtol(argv[++i], &e, 10);
            sampleLast = *e == '-' ? strtol(e + 1, 0, 10) : sampleFirst;
        }
        else if (!strcmp(a, "--load-state") && more) loadStatePath = argv[++i];
        else if (!strcmp(a, "--rtc") && more)
        {
            if (sscanf(argv[++i], "%u-%u-%u %u:%u:%u", &rtc[0], &rtc[1], &rtc[2], &rtc[3], &rtc[4], &rtc[5]) != 6)
            {
                HDS_ERROR("bad --rtc value");
                return 3;
            }
        }
        else
        {
            HDS_ERROR("--run: unknown option '%s'", a);
            return 3;
        }
    }
    if (!rom)
    {
        printf("hdstest --run ROM [--frames N] [--dump-frames SPEC --out DIR] [--trace-out FILE]\n"
               "        [--dump-ram FRAME PATH] [--dump-state FRAME PATH] [--input FILE]\n"
               "        [--bios-dir DIR (bios9.bin bios7.bin firmware.bin)] [--bios-boot|--direct-boot] [--hle-bios]\n"
               "        [--rtc 'YYYY-MM-DD HH:MM:SS'] [--save-size BYTES] [--gx-thread] [--gx-threads N] [--gx-spec] [--gx-help] [--gx-quantum CYCLES] [--gx-instant] [--spu-batch N] [--math-instant] [--spi-instant] [--cart-instant] [--rom-stream KB] [--io-stats FRAME] [--pc-hist FRAME] [--pc-trace 9|7 FRAME FILE] [--dump-video FRAME] [--rewind N] [--slice-cap CYCLES] [--gx2d-thread] [--gx2d-thread-a] [--ref-timing] [--prof|--prof-detail|--prof3] [--bench2d FRAME RUNS] [--bench-spu FRAME RUNS] [--bench-gx FRAME RUNS] [--no-raster-fast] [--raster-fast MASK] [--compose-layers] [--no-long-idle] [--no-fast-slice] [--no-gx-fifo-fast] [--gx-word-fast] [--no-spu-fast] [--no-spu-batch-path] [--spu-interp 0|1|2] [--mic-wav FILE] [--spu-drain-test SEED] [--spu-check]\n"
               "        [--poison 0-4[,SEED] (allocations filled: 1 zeros, 2 FF, 3 CD, 4 random)]\n"
               "        [--gpu2d-defer|--gpu2d-twin|--gpu2d-gpu] [--gpu2d-log] (GPU 2D path checks: hds_g2dcheck.cpp)\n"
               "        [--save-type auto|none|eeprom|fram|flash (with --save-size)] [--save-profile FILE]\n"
               "        [--save-state FRAME PATH (after that frame)]\n"
               "        [--load-state PATH (frame numbers continue from the state's; --frames is the last + 1)]\n");
        return 3;
    }
    if (inputPath && load_input(inputPath, &script) < 0) return 3;

    ds = hds_ds_create();
    if (!ds) { HDS_ERROR("out of memory"); return 1; }
    if (dump3d >= 0)
    {
        hds_gx_dbg_polymap = (u16 *)malloc(256 * 192 * sizeof(u16));
        if (hds_gx_dbg_polymap) memset(hds_gx_dbg_polymap, 0xFF, 256 * 192 * sizeof(u16));
        if (gxThreads <= 1) hds_gx_dbg_shade = (u32 *)calloc(256 * 192 * 3, sizeof(u32));   // (one rasterizer thread)
    }
    s_itraceDs = ds;
    hds_ds_set_gx_thread(ds, gxThread);
    hds_ds_set_gx_threads(ds, gxThreads);
    hds_ds_set_gx_spec(ds, gxSpec);
    hds_ds_set_gx_help(ds, gxHelp);
    hds_ds_set_gx_quantum(ds, gxQuantum);
    hds_ds_set_gx_instant(ds, gxInstant);
    hds_ds_set_spu_batch(ds, spuBatch);
    hds_ds_set_math_instant(ds, mathInstant);
    hds_ds_set_spi_instant(ds, spiInstant);
    hds_ds_set_cart_instant(ds, cartInstant);
    if (sliceCap) hds_ds_set_slice_cap(ds, sliceCap);
    static Gpu3dPixels pix;
    if (gpu3dDummy && gpu3dPixels)
    {
        pix.ds = ds;
        pix.raster = hds_gx_raster_create();
        pix.mode = gpu3dPixels;
        hds_ds_set_gpu3d(ds, gpu3d_dummy_sink, &pix);
        hds_ds_set_gpu3d_pixels(ds, gpu3d_pixels_fn);
    }
    else if (gpu3dDummy) hds_ds_set_gpu3d(ds, gpu3d_dummy_sink, 0);
    hds_ds_set_gx2d_thread(ds, gx2dThread);
    hds_ds_set_gx2d_thread_a(ds, gx2dThreadA);
    hds_ds_set_gx_geom_thread(ds, gxGeomThread);
    hds_ds_set_compose2d(ds, composeLayers);
    hds_ds_set_long_idle(ds, longIdle);
    hds_ds_set_fast_slice(ds, fastSlice);
    hds_ds_set_gx_fifo_fast(ds, gxFifoFast);
    hds_ds_set_gx_word_fast(ds, gxWordFast);
    hds_spu_set_fast(ds, spuFast);
    hds_ds_set_ref_timing(ds, refTiming);
    if (biosDir)
    {
        char p[1024];
        u32 n9 = 0, n7 = 0, nf = 0;
        u8 *b9, *b7, *fw;
        sprintf(p, "%.1000s/bios9.bin", biosDir);
        b9 = load_file(p, &n9);
        sprintf(p, "%.1000s/bios7.bin", biosDir);
        b7 = load_file(p, &n7);
        sprintf(p, "%.1000s/firmware.bin", biosDir);
        fw = load_file(p, &nf);
        if (hleBios)
        {
            hds_ds_set_bios(ds, 0, 0, fw, nf);
            // a bios7.bin there: its KEY1 table for encrypted secure areas (set after hds_ds_set_bios_hle)
            if (b7 && n7 == HDS_BIOS7_SIZE)
            {
                key7 = (u8 *)malloc(HDS_BIOS7_SIZE);
                if (key7) memcpy(key7, b7, HDS_BIOS7_SIZE);
            }
        }
        else if (!b9 || !b7 || n9 != HDS_BIOS9_SIZE || n7 != HDS_BIOS7_SIZE)
        {
            HDS_ERROR("--bios-dir: bios9.bin (4 KB) and bios7.bin (16 KB) needed");
            return 1;
        }
        else hds_ds_set_bios(ds, b9, b7, fw, nf);
        free(b9);
        free(b7);
        free(fw);
    }
    if (fwLanguage >= 0 || fwNick)
        HDS_INFO("[fw] user settings: %d copies changed", hds_firmware_set_user(ds->firmware, fwLanguage, fwNick));
    if (hleBios)
    {
        hds_ds_set_bios_hle(ds);
        if (key7) hds_ds_set_key1_source(ds, key7);
        if (bootBios) HDS_WARN("--hle-bios: the built-in BIOS boots directly (--bios-boot ignored)");
        bootBios = 0;
    }
    if (romStreamKb > 0)
    {
        FILE *rf = fopen(rom, "rb");
        long rn = -1;
        if (rf && !fseek(rf, 0, SEEK_END)) rn = ftell(rf);
        if (!rf || rn <= 0 || hds_ds_load_rom_stream(ds, (u32)rn, rom_file_read, rom_file_close, rf, (u32)romStreamKb << 10))
        {
            if (rf) fclose(rf);
            HDS_ERROR("cannot load ROM %s", rom);
            return 1;
        }
    }
    else
    {
        data = load_file(rom, &size);
        if (!data || hds_ds_load_rom(ds, data, size))
        {
            HDS_ERROR("cannot load ROM %s", rom);
            return 1;
        }
        free(data);
    }
    if (hleBios && hds_cart_needs_key1(ds))
    {
        HDS_ERROR("%s: its secure area is encrypted; the built-in BIOS needs a decrypted dump (or use --bios-dir)", rom);
        return 1;
    }
    hds_ds_set_rtc(ds, rtc);
    if (micWav)
    {
        u32 n = 0, count, rate;
        u8 *w = load_file(micWav, &n);
        s16 *pcm;
        const char *why = "cannot read it";
        if (!w || hds_wav_decode(w, n, &pcm, &count, &rate, &why) != 0) { HDS_ERROR("--mic-wav %s: %s", micWav, why); free(w); return 3; }
        hds_ds_set_mic_clip(ds, pcm, count, rate);
        free(pcm);
        free(w);
    }
    // save chip: --save-type, else --save-size alone (by size), else the profile, else
    // the default (auto-detected on retail carts)
    if (saveKind < 0 && !saveSize && saveProfile)
    {
        u32 n = 0, sz = 0;
        int bad = 0, k = 0;
        char *text = (char *)load_file(saveProfile, &n);
        if (!text) { HDS_ERROR("cannot read %s", saveProfile); return 3; }
        text = (char *)realloc(text, n + 1);
        text[n] = 0;
        if (hds_save_profile_find(text, ds->cart.header.gameCode, &k, &sz, &bad))
        {
            HDS_INFO("[save] profile %s: %s save=%s %u", saveProfile, ds->cart.header.gameCode, hds_save_kind_name(k), sz);
            saveKind = k;
            saveSize = sz;
        }
        if (bad) HDS_WARN("[save] profile %s: line %d does not parse (skipped)", saveProfile, bad);
        free(text);
    }
    if (saveKind >= 0)
    {
        if (hds_ds_set_save_chip(ds, saveKind, saveSize, 0, 0, 0))
        {
            HDS_ERROR("bad save chip: %s %u bytes", hds_save_kind_name(saveKind), saveSize);
            return 3;
        }
    }
    else if (saveSize && hds_ds_set_save(ds, saveSize, 0, 0)) { HDS_ERROR("bad --save-size"); return 3; }
    if (useJit == 2)
    {
        hds_host_jit_init();
        if (hds_host_jit_enable(ds)) return 1;
    }
    hds_ds_reset(ds, !bootBios);
    if (loadStatePath)
    {
        u32 n = 0;
        u8 *st = load_file(loadStatePath, &n);
        int err = st ? hds_state_load(ds, st, n) : HDS_STATE_ERR_DATA;
        if (err)
        {
            HDS_ERROR("cannot load state %s: %s", loadStatePath, st ? hds_state_error(err) : "cannot read the file");
            free(st);
            return 1;
        }
        free(st);
        startFrame = (long)ds->frames;
    }
    for (i = 0; i < nstate; i++)
        if (stateFrame[i] == -1) hds_ds_dump_state(ds, statePath[i]);

    if (audioOut && !(audioF = fopen(audioOut, "wb"))) { HDS_ERROR("cannot write %s", audioOut); return 1; }
    if (traceOut)
    {
        trace = fopen(traceOut, "w");
        if (!trace) { HDS_ERROR("cannot write %s", traceOut); return 1; }
        fprintf(trace, "# frame top_rgb6 bottom_rgb6 mainram audio nsamples (FNV-1a-64)\n");
    }
    if (samplePath)
    {
        if (samplePeriod <= 0 || !(sampleF = fopen(samplePath, "w"))) { HDS_ERROR("bad --sample"); return 1; }
        fprintf(sampleF, "# frame time | arm9: time pc cpsr r0-r14 | arm7: time pc cpsr r0-r14 (master cycles)\n");
        sampleNext = ds->now + samplePeriod;
    }
    if (useJit == 1)
    {
        hds_host_jit_init();
        if (hds_host_jit_enable(ds)) return 1;   // after the reset / state load: nothing compiled yet
    }
    if (g2dMode && !(g2d = hds_g2dcheck_begin(ds, g2dMode, g2dTwin, g2dLog))) { HDS_ERROR("--gpu2d: out of memory"); return 1; }
    memset(&profAll, 0, sizeof(profAll));
    if (prof)
    {
        hds_prof_set_clock(prof_clock, prof_freq());
        hds_prof_enable(prof);
    }
    for (f = startFrame; f < frames; f++)
    {
        if (weightsOut && f == weightsFrom)
        {
            hds_jit_prof_clear(&ds->arm9);
            hds_jit_prof_clear(&ds->arm7);
            weightsInsns[0] = ds->arm9.instructions;
            weightsInsns[1] = ds->arm7.instructions;
        }
        u16 keys = 0;
        int touch = 0, tx = 0, ty = 0;
        hds_input_at(&script, f, &keys, &touch, &tx, &ty);
        hds_ds_set_keys(ds, keys);
        hds_ds_set_touch(ds, touch, tx, ty);
        if (sampleF && f >= sampleFirst && f <= sampleLast) run_frame_sampled(ds, sampleF, f, samplePeriod, &sampleNext);
        else
        {
            hds_ds_run_frame(ds);
            while (sampleF && sampleNext <= ds->now) sampleNext += samplePeriod;
        }
        if (sampleF && f >= sampleLast) { fclose(sampleF); sampleF = 0; }
        if (g2d) hds_g2dcheck_frame(g2d, ds, f);
        if (f == ioStats) hds_io_stats = (u32 *)calloc(0x1000, sizeof(u32));
        if (pcHist >= 0 && f == pcHist) { s_pch = (u32 *)calloc(0x408000 >> 1, 4); hds_arm_trace_hook = pchist_fn; }
        if (s_pcTrace) { fclose(s_pcTrace); s_pcTrace = 0; if (!s_pch) hds_arm_trace_hook = 0; }
        if (pcTraceOut && f == pcTraceFrame)
        {
            s_pcTraceCpu = pcTraceCpu;
            s_pcTrace = fopen(pcTraceOut, "wb");
            if (s_pcTrace) hds_arm_trace_hook = pchist_fn;
            else HDS_ERROR("--pc-trace: cannot write %s", pcTraceOut);
        }
        if (f == dump3d) dump_3d(ds, f, dump3dDir);
        if (gxFeatures)
        {
            // DISP3DCNT bits 7 (fog), 5 (edge marking), 4 (anti-aliasing), 14 (rear-plane bitmap) of frames with polygons
            static const u16 bit[5] = { 0x80, 0x20, 0x10, 0x4000, 0 };
            const HdsGxRenderIn *job = hds_ds_gpu3d_job(ds);
            int k;
            if (gxFeatures == 1)
            {
                memset(gxFeat, 0, sizeof(gxFeat));
                gxFeatures = 2;
            }
            for (k = 0; job && job->npolys > 0 && k < 5; k++)
                if (!bit[k] || (job->regs.disp3dcnt & bit[k]))
                {
                    if (!gxFeat[k][0]++) gxFeat[k][1] = f;
                    gxFeat[k][2] = f;
                }
        }
        if (spanCheck)
        {
            const char *q = spanCheck;
            while (*q)
            {
                char *end;
                long v = strtol(q, &end, 10);
                if (end == q) break;
                if (v == f) span_check(ds, f);
                q = *end ? end + 1 : end;
            }
        }
        if (f == dumpVideo)
        {
            hds_gpu2d_debug_dump(ds);
            hds_gpu3d_debug_dump(ds);
        }
        if (cheats) hds_ards_run(ds, cheats);
        if (rewind.every && (f + 1) % rewind.every == 0) rewind_push(&rewind, ds);
        if (spuCheck)
        {
            int bad = hds_spu_check(ds);
            if (bad && !spuCheckBad) HDS_WARN("[spucheck] frame %ld: %d cached fields differ", f, bad);
            spuCheckBad += bad;
        }
        {
            static s16 audio[2048 * 2];
            static u8 audioLe[2048 * 4];
            u32 n, k, max = 2048;
            if (drainSeed)
            {
                // diagnostic: a random number of samples taken (the trace's audio column then
                // hashes what was taken; screens and RAM must not change)
                drainSeed ^= drainSeed << 13;
                drainSeed ^= drainSeed >> 17;
                drainSeed ^= drainSeed << 5;
                max = drainSeed % 2049;
            }
            n = hds_spu_take(ds, audio, max);
            if (audioF) fwrite(audio, 4, n, audioF);   // host byte order (little-endian on PC)
            // the trace hashes the samples little-endian on every host (as on the PC and the oracle)
            for (k = 0; k < n * 2; k++) hds_store_le16(audioLe + k * 2, (u16)audio[k]);
            if (trace)
                fprintf(trace, "%ld %016llx %016llx %016llx %016llx %u\n", f,
                        (unsigned long long)hds_fnv1a64(HDS_FNV_BASIS, ds->screen[0], HDS_RGB6_SIZE),
                        (unsigned long long)hds_fnv1a64(HDS_FNV_BASIS, ds->screen[1], HDS_RGB6_SIZE),
                        (unsigned long long)hds_fnv1a64(HDS_FNV_BASIS, ds->mainRam, HDS_MAIN_RAM_SIZE),
                        (unsigned long long)hds_fnv1a64(HDS_FNV_BASIS, audioLe, n * 4), n);
        }
        if (in_set(dumpSpec, f, frames - 1))
        {
            static u8 rgb8[256 * 192 * 3];
            int s;
            const char *scr[2] = { "top", "bottom" };
            for (s = 0; s < 2; s++)
            {
                char p[1024];
                sprintf(p, "%.990s/f%06ld_%s.rgb6", outDir, f, scr[s]);
                if (write_bin(p, ds->screen[s], HDS_RGB6_SIZE)) { HDS_ERROR("cannot write %s", p); return 1; }
                hds_ref_rgb6_to_rgb8(ds->screen[s], rgb8, 256 * 192);
                sprintf(p, "%.990s/f%06ld_%s.png", outDir, f, scr[s]);
                hds_png_write_rgb(p, rgb8, 256, 192);
            }
        }
        for (i = 0; i < nram; i++)
            if (ramFrame[i] == f && write_bin(ramPath[i], ds->mainRam, HDS_MAIN_RAM_SIZE))
            {
                HDS_ERROR("cannot write %s", ramPath[i]);
                return 1;
            }
        for (i = 0; i < nstate; i++)
            if (stateFrame[i] == f) hds_ds_dump_state(ds, statePath[i]);
        if (f == bench2dFrame)
        {
            if (!prof) hds_prof_set_clock(prof_clock, prof_freq());
            hds_gpu2d_bench(ds, bench2dReps);
        }
        if (f == benchSpuFrame)
        {
            if (!prof) hds_prof_set_clock(prof_clock, prof_freq());
            hds_spu_bench(ds, benchSpuReps);
        }
        if (f + 1 == benchGxFrame) hds_gpu3d_bench_arm(ds);   // the next frame's render input is copied
        if (f == benchGxFrame)
        {
            if (!prof) hds_prof_set_clock(prof_clock, prof_freq());
            hds_gpu3d_bench_run(ds, benchGxReps);
        }
        if (prof)
        {
            hds_prof_frame();
            if ((f + 1) % 60 == 0)
            {
                HdsProfStats st;
                char line[1024];
                int k;
                hds_prof_get(&st, 1);
                profAll.frames += st.frames;
                profAll.ticksPerSecond = st.ticksPerSecond;
                for (k = 0; k < HDS_PROF_COUNT; k++)
                {
                    profAll.ticks[k] += st.ticks[k];
                    profAll.entries[k] += st.entries[k];
                }
                hds_prof_format(&st, line, sizeof(line));
                fprintf(stderr, "[prof] frame %ld: %s | insns/frame arm9 %llu arm7 %llu\n", f, line,
                        (unsigned long long)((ds->arm9.instructions - profInsns[0]) / (st.frames ? st.frames : 1)),
                        (unsigned long long)((ds->arm7.instructions - profInsns[1]) / (st.frames ? st.frames : 1)));
                if (prof >= 3)
                {
                    hds_ds_prof_jit_line(ds, line, sizeof(line));
                    fprintf(stderr, "[prof] jit per frame: %s\n", line);
                    hds_ds_prof_sched_line(ds, line, sizeof(line));
                    fprintf(stderr, "[prof] sched per frame: %s\n", line);
                }
                profInsns[0] = ds->arm9.instructions;
                profInsns[1] = ds->arm7.instructions;
            }
        }
        for (i = 0; i < nsave; i++)
            if (saveStateFrame[i] == f)
            {
                u8 *st = 0;
                u32 n = 0;
                int err = hds_state_save(ds, &st, &n);
                if (err || write_bin(saveStatePath[i], st, n))
                {
                    HDS_ERROR("cannot save state %s: %s", saveStatePath[i], err ? hds_state_error(err) : "write failed");
                    free(st);
                    return 1;
                }
                free(st);
            }
    }
    if (rewind.every) rewind_finish(&rewind, ds);
    if (prof)
    {
        char line[1024];
        int k;
        hds_prof_format(&profAll, line, sizeof(line));
        fprintf(stderr, "[prof] run: %s\n[prof] entries per frame:", line);
        for (k = 0; k < HDS_PROF_COUNT; k++)
            if (profAll.entries[k] && profAll.frames)
                fprintf(stderr, " %s %u", hds_prof_name(k), profAll.entries[k] / profAll.frames);
        fputc('\n', stderr);
        hds_prof_enable(0);
    }
    if (trace) fclose(trace);
    if (audioF) fclose(audioF);
    if (g2d) hds_g2dcheck_end(g2d, ds);
    if (spuCheck) fprintf(stderr, "[spucheck] %d cached fields differed in the run\n", spuCheckBad);
    if (weightsOut && (ds->jitOpts & HDS_DS_JIT_PROF))
    {
        // (before the report below clears the counts)
        FILE *wf = fopen(weightsOut, "w");
        if (wf)
        {
            fprintf(wf, "# frames %ld, instructions arm9 %llu arm7 %llu\n", frames - weightsFrom,
                    (unsigned long long)(ds->arm9.instructions - weightsInsns[0]), (unsigned long long)(ds->arm7.instructions - weightsInsns[1]));
            WeightsOut w9 = { wf, &ds->arm9, 9 }, w7 = { wf, &ds->arm7, 7 };
            fprintf(wf, "# cpu key latch insns entries ticks midEntries midInsns hot cold | hot by part | cold by part (HDS_JIT_PART_*) | opcodes\n");
            hds_jit_prof_blocks(&ds->arm9, write_weights, &w9);
            hds_jit_prof_blocks(&ds->arm7, write_weights, &w7);
            fclose(wf);
        }
        else HDS_ERROR("--jit-weights: cannot write %s", weightsOut);
    }
    if (ds->jitOpts & HDS_DS_JIT_PROF) hds_ds_jit_prof_report(ds, 8);
    if (s_pch) pchist_dump((u64)(frames - pcHist));
    if (hds_io_stats && ioStats >= 0 && frames > ioStats)
    {
        // all accesses, then the 24 most used registers, per frame
        int k;
        u64 tot[4] = { 0, 0, 0, 0 };
        u32 q0;
        for (q0 = 0; q0 < 0x1000; q0++) tot[q0 >> 10] += hds_io_stats[q0];
        fprintf(stderr, "[io] all: ARM9 %.1f reads + %.1f writes, ARM7 %.1f + %.1f a frame\n", tot[0] / (double)(frames - ioStats),
                tot[1] / (double)(frames - ioStats), tot[2] / (double)(frames - ioStats), tot[3] / (double)(frames - ioStats));
        for (k = 0; k < 24; k++)
        {
            u32 best = 0, bi = 0, q;
            for (q = 0; q < 0x1000; q++)
                if (hds_io_stats[q] > best) { best = hds_io_stats[q]; bi = q; }
            if (!best) break;
            fprintf(stderr, "[io] ARM%c %s 4000%03Xh: %.1f a frame\n", bi & 0x800 ? '7' : '9', bi & 0x400 ? "write" : "read ", (bi & 0x3FF) << 2,
                    best / (double)(frames - ioStats));
            hds_io_stats[bi] = 0;
        }
    }
    fprintf(stderr, "[hdstest] %ld frames, ARM9 %llu instructions, ARM7 %llu\n", frames,
            (unsigned long long)ds->arm9.instructions, (unsigned long long)ds->arm7.instructions);
    if (jitStats) hds_host_jit_stats(ds);
    if (gxFeatures == 2)
    {
        static const char *const name[5] = { "fog", "edge marking", "anti-aliasing", "rear bitmap", "3D" };
        int k;
        for (k = 0; k < 5; k++)
            fprintf(stderr, "[gxfeat] %s: %ld frames (%ld .. %ld)\n", name[k], gxFeat[k][0], gxFeat[k][1], gxFeat[k][2]);
    }
    {
        HdsSaveInfo si;
        static const char *const state[3] = { "fixed", "auto, not detected", "auto-detected" };
        hds_ds_get_save_chip(ds, &si);
        fprintf(stderr, "[hdstest] save chip: %s %u bytes (%s, %d address bytes)%s\n", hds_save_kind_name(si.kind), si.size,
                state[si.state], si.width, si.dirty ? ", written" : "");
    }
    if (pix.raster) fprintf(stderr, "[gpu3d] pixels from the sink: %u asked, %u given\n", pix.asked, pix.given);
    if (gxHelp)
    {
        u32 waits, blocks;
        hds_ds_gpu3d_help_stats(ds, &waits, &blocks);
        fprintf(stderr, "[gx] main thread: %u waits for the rasterizer, %u blocks drawn meanwhile\n", waits, blocks);
    }
    if (gxSpec)
    {
        u32 st, kept;
        hds_ds_gpu3d_spec_stats(ds, &st, &kept);
        fprintf(stderr, "[gx] early renders: %u started, %u kept\n", st, kept);
    }
    hds_ds_destroy(ds);
    return 0;
}
