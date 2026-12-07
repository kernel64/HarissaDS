// HarissaDS - reference framework: comparisons and the hdstest --ref-* commands.
// See hds_ref.h.
#include "hds_ref.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../core/common/hds_endian.h"
#include "../../core/common/hds_log.h"
#include "../../platform/host/png_write.h"

// ---------------------------------------------------------------------------
// Images

static int bin_of(u32 err)
{
    if (err == 0) return 0;
    if (err == 1) return 1;
    if (err <= 3) return 2;
    if (err <= 15) return 3;
    return 4;
}

u32 hds_ref_compare_rgb6(const u8 *a, const u8 *b, int w, int h, HdsImgStats *st)
{
    u32 i, n = (u32)w * (u32)h;
    double sum = 0;
    memset(st, 0, sizeof(*st));
    st->pixels = n;
    st->firstX = st->firstY = -1;
    for (i = 0; i < n; i++)
    {
        const u8 *pa = a + i * 3, *pb = b + i * 3;
        u32 e = 0;
        int c;
        for (c = 0; c < 3; c++)
        {
            u32 d = pa[c] > pb[c] ? (u32)(pa[c] - pb[c]) : (u32)(pb[c] - pa[c]);
            sum += d;
            if (d > e) e = d;
        }
        st->hist[bin_of(e)]++;
        if (e)
        {
            if (!st->differing)
            {
                st->firstX = (int)(i % (u32)w);
                st->firstY = (int)(i / (u32)w);
                memcpy(st->firstA, pa, 3);
                memcpy(st->firstB, pb, 3);
            }
            st->differing++;
            if (e > st->maxError) st->maxError = e;
        }
    }
    st->meanAbsError = n ? sum / (3.0 * n) : 0;
    return st->differing;
}

void hds_ref_rgb6_to_rgb8(const u8 *in, u8 *out, u32 pixels)
{
    u32 i;
    for (i = 0; i < pixels * 3; i++)
    {
        u8 c = (u8)(in[i] & 63);
        out[i] = (u8)((c << 2) | (c >> 4));
    }
}

void hds_ref_diff_picture(const u8 *ref, const u8 *got, int w, int h, u8 *out)
{
    int x, y, dx, dy;
    for (y = 0; y < h; y++)
        for (x = 0; x < w; x++)
        {
            const u8 *pa = ref + (y * w + x) * 3, *pb = got + (y * w + x) * 3;
            u32 e = 0;
            int c;
            u8 px[3];
            for (c = 0; c < 3; c++)
            {
                u32 d = pa[c] > pb[c] ? (u32)(pa[c] - pb[c]) : (u32)(pb[c] - pa[c]);
                if (d > e) e = d;
            }
            if (!e)
            {
                // reference luminance, dimmed to 25-50 % grey
                u32 l = (u32)(pa[0] * 2 + pa[1] * 5 + pa[2]) / 8;   // 0-63
                px[0] = px[1] = px[2] = (u8)(64 + l * 2);
            }
            else
            {
                u32 g = e >= 16 ? 255 : e * 16;   // red (small) to yellow (large)
                px[0] = 255;
                px[1] = (u8)g;
                px[2] = 0;
            }
            for (dy = 0; dy < 2; dy++)
                for (dx = 0; dx < 2; dx++)
                    memcpy(out + (((y * 2 + dy) * (w * 2)) + x * 2 + dx) * 3, px, 3);
        }
}

// ---------------------------------------------------------------------------
// Files

static u8 *read_all(const char *path, u32 *size)
{
    FILE *f = fopen(path, "rb");
    long n;
    u8 *p;
    if (!f) return 0;
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (n < 0) { fclose(f); return 0; }
    p = (u8 *)malloc((size_t)n + 1);
    if (p && fread(p, 1, (size_t)n, f) != (size_t)n) { free(p); p = 0; }
    fclose(f);
    if (p) p[n] = 0;
    *size = (u32)n;
    return p;
}

static int path_join(char *out, size_t cap, const char *dir, const char *name)
{
    size_t a = strlen(dir), b = strlen(name);
    if (a + b + 2 > cap) return -1;
    memcpy(out, dir, a);
    out[a] = '/';
    memcpy(out + a + 1, name, b + 1);
    return 0;
}

// ---------------------------------------------------------------------------
// Traces

static int parse_hex64(const char **s, u64 *v)
{
    const char *p = *s;
    u64 r = 0;
    int n = 0;
    while (*p == ' ' || *p == '\t') p++;
    for (;; p++, n++)
    {
        char c = *p;
        int d;
        if (c >= '0' && c <= '9') d = c - '0';
        else if (c >= 'a' && c <= 'f') d = c - 'a' + 10;
        else if (c >= 'A' && c <= 'F') d = c - 'A' + 10;
        else break;
        r = (r << 4) | (u64)d;
    }
    *s = p;
    *v = r;
    return n > 0 ? 0 : -1;
}

int hds_ref_trace_load(const char *path, HdsTraceLine **out)
{
    u32 size = 0;
    char *text = (char *)read_all(path, &size), *line;
    int count = 0, cap = 256;
    HdsTraceLine *v;
    *out = 0;
    if (!text) return -1;
    v = (HdsTraceLine *)malloc(sizeof(HdsTraceLine) * cap);
    line = text;
    while (v && *line)
    {
        char *end = strchr(line, '\n');
        if (end) *end = 0;
        if (*line && *line != '#')
        {
            const char *p = line;
            HdsTraceLine t;
            t.frame = strtol(p, (char **)&p, 10);
            if (parse_hex64(&p, &t.top) == 0 && parse_hex64(&p, &t.bottom) == 0 && parse_hex64(&p, &t.ram) == 0)
            {
                if (count == cap)
                {
                    HdsTraceLine *nv = (HdsTraceLine *)realloc(v, sizeof(HdsTraceLine) * cap * 2);
                    if (!nv) { free(v); v = 0; break; }
                    v = nv;
                    cap *= 2;
                }
                v[count++] = t;
            }
        }
        if (!end) break;
        line = end + 1;
    }
    free(text);
    if (!v) return -1;
    *out = v;
    return count;
}

// ---------------------------------------------------------------------------
// SalsaDS

int hds_ref_salsa_read(const u8 *ram, u32 ramSize, u32 addr, HdsSalsaResult *r)
{
    u32 off = addr - 0x02000000u, i;
    const u8 *b;
    memset(r, 0, sizeof(*r));
    if (addr < 0x02000000u || off + 0x140 + 32 * 16 > ramSize) return -1;
    b = ram + off;
    if (hds_load_le32(b) != HDS_SALSA_MAGIC) return 0;
    r->present = 1;
    r->version = hds_load_le32(b + 0x04);
    r->state = hds_load_le32(b + 0x08);
    r->total = hds_load_le32(b + 0x0C);
    r->failed = hds_load_le32(b + 0x10);
    r->groups = hds_load_le32(b + 0x14);
    r->firstGroup = hds_load_le32(b + 0x18);
    r->firstId = hds_load_le32(b + 0x1C);
    r->firstGot = hds_load_le32(b + 0x20);
    r->firstWant = hds_load_le32(b + 0x24);
    r->verdict = hds_load_le32(b + 0x28);
    r->diverge = hds_load_le32(b + 0x2C);
    r->mark = hds_load_le32(b + 0x30);
    r->nFails = r->failed < 16 ? r->failed : 16;
    for (i = 0; i < r->nFails; i++)
    {
        const u8 *e = b + 0x40 + i * 16;
        r->fails[i].group = hds_load_le32(e);
        r->fails[i].id = hds_load_le32(e + 4);
        r->fails[i].got = hds_load_le32(e + 8);
        r->fails[i].want = hds_load_le32(e + 12);
    }
    for (i = 0; i < 32; i++)
    {
        const u8 *e = b + 0x140 + i * 16;
        HdsSalsaFail f;
        f.group = hds_load_le32(e);
        f.id = hds_load_le32(e + 4);
        f.got = hds_load_le32(e + 8);
        f.want = hds_load_le32(e + 12);
        if (!f.group && !f.id && !f.got && !f.want) break;
        r->diverges[r->nDiverge++] = f;
    }
    return 1;
}

// ---------------------------------------------------------------------------
// Commands

static void json_stats(FILE *f, const char *name, const HdsImgStats *st, int last)
{
    fprintf(f,
            "    \"%s\": {\"pixels\": %u, \"differing\": %u, \"exact_pct\": %.4f, \"mae\": %.6f, \"max_error\": %u, "
            "\"hist\": [%u, %u, %u, %u, %u], \"first\": [%d, %d]}%s\n",
            name, st->pixels, st->differing, st->pixels ? 100.0 * (st->pixels - st->differing) / st->pixels : 100.0,
            st->meanAbsError, st->maxError, st->hist[0], st->hist[1], st->hist[2], st->hist[3], st->hist[4],
            st->firstX, st->firstY, last ? "" : ",");
}

// Compares frame dumps: every f<frame>_{top,bottom}.rgb6 of `refDir` that
// `gotDir` also has. Frames listed by `frames` ("10,20,399").
static int cmd_compare(const char *refDir, const char *gotDir, const char *frames, const char *outDir, u32 allow)
{
    const char *p = frames;
    int bad = 0, done = 0;
    FILE *summary = 0;
    char path[1024];
    if (outDir)
    {
        if (path_join(path, sizeof(path), outDir, "summary.json")) return 3;
        summary = fopen(path, "w");
        if (!summary) { HDS_ERROR("cannot write %s (does the folder exist?)", path); return 3; }
        fprintf(summary, "{\n  \"allow\": %u,\n  \"frames\": [\n", allow);
    }
    while (*p)
    {
        long frame = strtol(p, (char **)&p, 10);
        const char *scr[2] = { "top", "bottom" };
        HdsImgStats st[2];
        int s, frameBad = 0, missing = 0;
        u8 *ref[2] = { 0, 0 }, *got[2] = { 0, 0 };
        while (*p == ',' || *p == ' ') p++;
        for (s = 0; s < 2; s++)
        {
            char name[64];
            u32 na = 0, nb = 0;
            sprintf(name, "f%06ld_%s.rgb6", frame, scr[s]);
            if (path_join(path, sizeof(path), refDir, name) == 0) ref[s] = read_all(path, &na);
            if (path_join(path, sizeof(path), gotDir, name) == 0) got[s] = read_all(path, &nb);
            if (!ref[s] || !got[s] || na != HDS_RGB6_SIZE || nb != HDS_RGB6_SIZE)
            {
                HDS_ERROR("frame %ld %s: missing or wrong-sized dump", frame, scr[s]);
                missing = 1;
                continue;
            }
            hds_ref_compare_rgb6(ref[s], got[s], HDS_SCREEN_W, HDS_SCREEN_H, &st[s]);
            if (st[s].differing > allow) frameBad = 1;
        }
        done++;
        if (missing)
        {
            bad++;
            printf("frame %6ld  MISSING\n", frame);
        }
        else
        {
            printf("frame %6ld  %s  top %u px (max %u)  bottom %u px (max %u)\n", frame, frameBad ? "DIFF" : "PASS",
                   st[0].differing, st[0].maxError, st[1].differing, st[1].maxError);
            if (st[0].differing)
                printf("              top first (%d,%d) ref %u,%u,%u got %u,%u,%u\n", st[0].firstX, st[0].firstY,
                       st[0].firstA[0], st[0].firstA[1], st[0].firstA[2], st[0].firstB[0], st[0].firstB[1],
                       st[0].firstB[2]);
            if (st[1].differing)
                printf("              bottom first (%d,%d) ref %u,%u,%u got %u,%u,%u\n", st[1].firstX, st[1].firstY,
                       st[1].firstA[0], st[1].firstA[1], st[1].firstA[2], st[1].firstB[0], st[1].firstB[1],
                       st[1].firstB[2]);
            if (frameBad) bad++;
            if (outDir)
            {
                // both screens stacked, 2x: diff picture, then the reference and ours at 1x
                static u8 diff[512 * 768 * 3], pic[256 * 384 * 3];
                char name[64];
                for (s = 0; s < 2; s++)
                    hds_ref_diff_picture(ref[s], got[s], HDS_SCREEN_W, HDS_SCREEN_H, diff + s * 512 * 384 * 3);
                sprintf(name, "f%06ld_diff.png", frame);
                if (path_join(path, sizeof(path), outDir, name) == 0) hds_png_write_rgb(path, diff, 512, 768);
                for (s = 0; s < 2; s++) hds_ref_rgb6_to_rgb8(ref[s], pic + s * 256 * 192 * 3, 256 * 192);
                sprintf(name, "f%06ld_ref.png", frame);
                if (path_join(path, sizeof(path), outDir, name) == 0) hds_png_write_rgb(path, pic, 256, 384);
                for (s = 0; s < 2; s++) hds_ref_rgb6_to_rgb8(got[s], pic + s * 256 * 192 * 3, 256 * 192);
                sprintf(name, "f%06ld_got.png", frame);
                if (path_join(path, sizeof(path), outDir, name) == 0) hds_png_write_rgb(path, pic, 256, 384);
            }
        }
        if (summary)
        {
            fprintf(summary, "%s  {\"frame\": %ld, \"verdict\": \"%s\"", done > 1 ? ",\n" : "", frame,
                    missing ? "MISSING" : frameBad ? "DIFF" : "PASS");
            if (!missing)
            {
                fprintf(summary, ",\n");
                json_stats(summary, "top", &st[0], 0);
                json_stats(summary, "bottom", &st[1], 1);
                fprintf(summary, "  }");
            }
            else
                fprintf(summary, "}");
        }
        for (s = 0; s < 2; s++)
        {
            free(ref[s]);
            free(got[s]);
        }
    }
    if (summary)
    {
        fprintf(summary, "\n  ],\n  \"verdict\": \"%s\"\n}\n", bad ? "DIFF" : "PASS");
        fclose(summary);
    }
    printf("RESULT %s: %d frames, %d differ\n", bad ? "DIFF" : "PASS", done, bad);
    return bad ? 1 : 0;
}

static int cmd_trace(const char *refPath, const char *gotPath)
{
    HdsTraceLine *a = 0, *b = 0;
    int na = hds_ref_trace_load(refPath, &a), nb = hds_ref_trace_load(gotPath, &b), i, j = 0;
    long first[3] = { -1, -1, -1 };
    int count[3] = { 0, 0, 0 }, compared = 0;
    const char *col[3] = { "top", "bottom", "mainram" };
    if (na < 0 || nb < 0)
    {
        HDS_ERROR("cannot read the traces");
        free(a);
        free(b);
        return 3;
    }
    for (i = 0; i < na; i++)
    {
        u64 va[3], vb[3];
        int c;
        while (j < nb && b[j].frame < a[i].frame) j++;
        if (j >= nb || b[j].frame != a[i].frame) continue;
        compared++;
        va[0] = a[i].top; va[1] = a[i].bottom; va[2] = a[i].ram;
        vb[0] = b[j].top; vb[1] = b[j].bottom; vb[2] = b[j].ram;
        for (c = 0; c < 3; c++)
            if (va[c] != vb[c])
            {
                if (first[c] < 0) first[c] = a[i].frame;
                count[c]++;
            }
    }
    for (i = 0; i < 3; i++)
        if (first[i] >= 0) printf("%-8s differs on %d of %d frames, first at frame %ld\n", col[i], count[i], compared, first[i]);
        else printf("%-8s identical on %d frames\n", col[i], compared);
    free(a);
    free(b);
    if (!compared) { printf("RESULT NO_COMMON_FRAMES\n"); return 2; }
    printf("RESULT %s\n", (count[0] | count[1] | count[2]) ? "DIFF" : "PASS");
    return (count[0] | count[1] | count[2]) ? 1 : 0;
}

static int print_salsa(const char *who, const HdsSalsaResult *r)
{
    u32 i;
    if (!r->present)
    {
        printf("%s: no SDSR block\n", who);
        return 2;
    }
    printf("%s: state %u, %u checks, %u failed, %u groups, verdict %s, mark %u, %u divergences\n", who, r->state,
           r->total, r->failed, r->groups, r->state != 1 ? "NONE (not finished)" : r->verdict == 1 ? "OK" : "FAIL",
           r->mark, r->diverge);
    for (i = 0; i < r->nFails; i++)
        printf("  fail  group %u id %u got 0x%08X want 0x%08X\n", r->fails[i].group, r->fails[i].id, r->fails[i].got,
               r->fails[i].want);
    for (i = 0; i < r->nDiverge; i++)
        printf("  diverge id %u got 0x%08X want 0x%08X (%u)\n", r->diverges[i].id, r->diverges[i].got,
               r->diverges[i].want, r->diverges[i].group);
    if (r->state != 1) return 2;
    return r->verdict == 1 ? 0 : 1;
}

static int cmd_salsa(const char *ramPath)
{
    u32 size = 0;
    u8 *ram = read_all(ramPath, &size);
    HdsSalsaResult r9, r7;
    int c9, c7;
    if (!ram) { HDS_ERROR("cannot read %s", ramPath); return 3; }
    hds_ref_salsa_read(ram, size, HDS_SALSA_ARM9_ADDR, &r9);
    hds_ref_salsa_read(ram, size, HDS_SALSA_ARM7_ADDR, &r7);
    free(ram);
    c9 = print_salsa("ARM9", &r9);
    c7 = r7.present ? print_salsa("ARM7", &r7) : 0;
    if (c9 == 2) { printf("RESULT NONE\n"); return 2; }
    printf("RESULT %s\n", (c9 || c7) ? "FAIL" : "OK");
    return (c9 || c7) ? 1 : 0;
}

int hds_ref_main(int argc, char **argv)
{
    const char *cmd = argv[1], *outDir = 0;
    u32 allow = 0;
    int i;
    for (i = 2; i < argc; i++)
    {
        if (!strcmp(argv[i], "--out") && i + 1 < argc) outDir = argv[++i];
        else if (!strcmp(argv[i], "--allow") && i + 1 < argc) allow = (u32)strtoul(argv[++i], 0, 10);
    }
    if (!strcmp(cmd, "--ref-compare") && argc >= 5) return cmd_compare(argv[2], argv[3], argv[4], outDir, allow);
    if (!strcmp(cmd, "--ref-trace") && argc >= 4) return cmd_trace(argv[2], argv[3]);
    if (!strcmp(cmd, "--ref-salsa") && argc >= 3) return cmd_salsa(argv[2]);
    printf("  --ref-compare REFDIR GOTDIR FRAMES [--out DIR] [--allow N]\n"
           "                      compare rgb6 frame dumps (FRAMES: 10,20,399)\n"
           "  --ref-trace REF GOT compare per-frame hash traces\n"
           "  --ref-salsa RAMDUMP read a SalsaDS result block from a main RAM dump\n");
    return 3;
}
