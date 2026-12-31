// HarissaDS - overlap levels of translucent polygons (see hds_gx_levels.h).
#include "hds_gx_levels.h"

#include <string.h>

void hds_gx_lv_reset(HdsGxLevels *lv) { memset(lv->count, 0, sizeof(lv->count)); }

void hds_gx_lv_top(const HdsGxLevels *lv, const u32 *spans, int y0, int lines, int id, int *m, int *s)
{
    int hm = *m, hs = *s, l;
    for (l = 0; l < lines; l++)
    {
        int a = (int)(spans[l] & 0xFFFF), b = (int)(spans[l] >> 16), n, i;
        const HdsGxLvRun *r;
        if (b > 256) b = 256;
        if (a >= b || y0 + l < 0 || y0 + l >= 192) continue;
        r = lv->run[y0 + l];
        n = lv->count[y0 + l];
        for (i = 0; i < n && r[i].x1 < a; i++) {}
        for (; i < n && r[i].x0 < b; i++)
        {
            int vm = r[i].m - (r[i].id == id), vs = r[i].s;
            if (vm > hm) hm = vm;
            if (vs > hs) hs = vs;
        }
    }
    *m = hm;
    *s = hs;
}

void hds_gx_lv_draw(HdsGxLevels *lv, const u32 *spans, int y0, int lines, int id, int m, int s)
{
    int l;
    for (l = 0; l < lines; l++)
    {
        int a = (int)(spans[l] & 0xFFFF), b = (int)(spans[l] >> 16), n, i, j, k = 0, d;
        HdsGxLvRun *r, put[3];
        if (b > 256) b = 256;
        if (a >= b || y0 + l < 0 || y0 + l >= 192) continue;
        r = lv->run[y0 + l];
        n = lv->count[y0 + l];
        for (i = 0; i < n && r[i].x1 < a; i++) {}
        for (j = i; j < n && r[j].x0 < b; j++) {}
        // runs i to j - 1 are met: what they keep on each side, and the new one between
        if (i < j && r[i].x0 < a)
        {
            put[k] = r[i];
            put[k++].x1 = (u8)(a - 1);
        }
        put[k].x0 = (u8)a;
        put[k].x1 = (u8)(b - 1);
        put[k].id = (u8)id;
        put[k].pad = 0;
        put[k].m = (u16)m;
        put[k++].s = (u16)s;
        if (i < j && r[j - 1].x1 >= b)
        {
            put[k] = r[j - 1];
            put[k++].x0 = (u8)b;
        }
        d = k - (j - i);
        if (d && j < n) memmove(r + j + d, r + j, (size_t)(n - j) * sizeof(*r));
        lv->count[y0 + l] = (u16)(n + d);
        for (j = 0; j < k; j++) r[i + j] = put[j];
    }
}
