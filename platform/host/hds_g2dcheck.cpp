// HarissaDS - hdstest --run with the GPU 2D path (hds_g2d.h):
//   --gpu2d-defer  frames deferred and rendered in software at line 191 (the
//                  deferral alone: traces must equal a plain run's)
//   --gpu2d-twin   the same, and each GPU frame rendered by the C++ twin of the
//                  shaders (hds_g2d_twin.h), compared with the software render
//   --gpu2d-gpu    GPU frames not rendered in software (screens stale; the
//                  emulation, main RAM hashes, must not change)
//   --gpu2d-log    the software frames' reasons, per frame
// Environment HDS_G2D_DUMP=FRAME,DIR (with --gpu2d-twin): the twin's layers of
// that frame to DIR/g2d_fFRAME_eE_L.rgba (256 x 192 R, G, B, A bytes; L 0-3 BG
// layers, 4 OBJ layer), the format of the console's gpu2ddump= files.
// A summary line "[gpu2d] ..." at the end.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../core/common/hds_log.h"
#include "../../core/ds/hds_g2d.h"
#include "../../core/ds/hds_g2d_twin.h"

struct G2dCheck
{
    int mode, twin, log;
    HdsG2dTwin *t;
    HdsG2dLine lines[2][192];      // the last GPU frame's records (for the reports)
    u64 frames, gpuFrames[2], diffFrames[2], diffPixels[2], maxQuads[2];
    int details;
};

static void sink(void *user, const HdsG2dFrame *f)
{
    G2dCheck *c = (G2dCheck *)user;
    int e;
    for (e = 0; e < 2; e++)
        if (f->e[e].gpu) memcpy(c->lines[e], f->e[e].lines, sizeof(c->lines[e]));
    if (c->t) hds_g2d_twin_render(c->t, f);
}

void *hds_g2dcheck_begin(HdsDs *ds, int mode, int twin, int log)
{
    G2dCheck *c = (G2dCheck *)calloc(1, sizeof(G2dCheck));
    if (!c) return 0;
    c->mode = mode;
    c->twin = twin;
    c->log = log;
    if (twin && !(c->t = hds_g2d_twin_create()))
    {
        free(c);
        return 0;
    }
    hds_ds_set_gpu2d(ds, mode, sink, c);
    return c;
}

static void report(G2dCheck *c, long frame, int e, int x, int y, const u8 *gpu, const u8 *cpu)
{
    const HdsG2dLine *r = &c->lines[e][y];
#define R16(off) ((r->regs[(off) >> 2] >> (((off) & 2) * 8)) & 0xFFFF)
    fprintf(stderr,
            "[gpu2d] frame %ld engine %c (%d,%d): gpu %02x %02x %02x cpu %02x %02x %02x | DISPCNT %08x BG0-3CNT %04x %04x %04x %04x "
            "BLDCNT %04x BLDALPHA %04x BLDY %04x WININ %04x WINOUT %04x WIN0H %04x WIN1H %04x MOSAIC %04x MASTER %04x winV %d%d\n",
            frame, e ? 'B' : 'A', x, y, gpu[0], gpu[1], gpu[2], cpu[0], cpu[1], cpu[2], r->regs[0], R16(8), R16(10), R16(12), R16(14),
            R16(0x50), R16(0x52), R16(0x54), R16(0x48), R16(0x4A), R16(0x40), R16(0x42), R16(0x4C), R16(0x6C), r->winV[0], r->winV[1]);
#undef R16
}

static void dump_layers(G2dCheck *c, long frame)
{
    const char *env = getenv("HDS_G2D_DUMP");
    char dir[900], path[1000];
    long want = -1;
    int e, l;
    if (!env || !c->t || sscanf(env, "%ld,%899s", &want, dir) != 2 || want != frame) return;
    for (e = 0; e < 2; e++)
    {
        if (!hds_g2d_twin_screen(c->t, e)) continue;
        for (l = 0; l < 5; l++)
        {
            FILE *f;
            sprintf(path, "%s/g2d_f%ld_e%d_%d.rgba", dir, frame, e, l);
            f = fopen(path, "wb");
            if (!f) continue;
            fwrite(hds_g2d_twin_layer(c->t, e, l), 1, 256 * 192 * 4, f);
            fclose(f);
        }
    }
}

void hds_g2dcheck_frame(void *ctx, HdsDs *ds, long frame)
{
    G2dCheck *c = (G2dCheck *)ctx;
    HdsG2dStats st;
    int e;
    if (!c) return;
    dump_layers(c, frame);
    c->frames++;
    hds_gpu2d_stats(ds, &st, 0);
    for (e = 0; e < 2; e++)
    {
        if (c->log && st.lastReason[e] != HDS_G2D_R_NONE)
            fprintf(stderr, "[gpu2d] frame %ld engine %c: software (%s, line %d)\n", frame, e ? 'B' : 'A',
                    hds_g2d_reason_name(st.lastReason[e]), st.lastLine[e]);
        if (st.lastReason[e] != HDS_G2D_R_NONE || !c->t) continue;
        {
            const u8 *g = hds_g2d_twin_screen(c->t, e), *s;
            int i, n = 0, q = hds_g2d_twin_quads(c->t, e);
            if (!g) continue;
            if ((u64)q > c->maxQuads[e]) c->maxQuads[e] = (u64)q;
            s = ds->screen[hds_g2d_twin_screen_index(c->t, e)];
            for (i = 0; i < 256 * 192; i++)
                if (g[i * 3] != s[i * 3] || g[i * 3 + 1] != s[i * 3 + 1] || g[i * 3 + 2] != s[i * 3 + 2])
                {
                    if (n < 3 && c->details < 40)
                    {
                        report(c, frame, e, i & 255, i >> 8, g + i * 3, s + i * 3);
                        c->details++;
                    }
                    n++;
                }
            if (n)
            {
                c->diffFrames[e]++;
                c->diffPixels[e] += (u64)n;
                if (c->details < 40) fprintf(stderr, "[gpu2d] frame %ld engine %c: %d pixels differ\n", frame, e ? 'B' : 'A', n);
            }
        }
    }
}

void hds_g2dcheck_end(void *ctx, HdsDs *ds)
{
    G2dCheck *c = (G2dCheck *)ctx;
    HdsG2dStats st;
    int e, r;
    if (!c) return;
    hds_gpu2d_stats(ds, &st, 0);
    for (e = 0; e < 2; e++)
    {
        char reasons[512];
        int n = 0;
        reasons[0] = 0;
        for (r = 1; r < HDS_G2D_R_COUNT; r++)
            if (st.reasons[e][r])
                n += sprintf(reasons + n, "%s%s %llu", n ? ", " : "", hds_g2d_reason_name(r), (unsigned long long)st.reasons[e][r]);
        fprintf(stderr, "[gpu2d] engine %c: %llu frames, gpu %llu (%.1f %%), software: %s | twin: %llu frames differ, %llu pixels, max quads %llu\n",
                e ? 'B' : 'A', (unsigned long long)st.frames, (unsigned long long)st.gpuFrames[e],
                st.frames ? 100.0 * (double)st.gpuFrames[e] / (double)st.frames : 0.0, n ? reasons : "none",
                (unsigned long long)c->diffFrames[e], (unsigned long long)c->diffPixels[e], (unsigned long long)c->maxQuads[e]);
    }
    hds_ds_set_gpu2d(ds, HDS_G2D_OFF, 0, 0);
    hds_g2d_twin_destroy(c->t);
    free(c);
}
