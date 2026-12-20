// HarissaDS - screen filter + screen effect settings (hds_screenfx.h).
#include <stdlib.h>

#include "hds_screenfx.h"

static const char *const s_filterName[HDS_SCREEN_FILTERS] = { "Sharp pixels", "Smooth", "Sharp smooth", "xBR" };
static const char *const s_effectName[HDS_SCREEN_EFFECTS] = { "Off", "Scanlines", "LCD grid" };

// [filter][effect]; xBR has a second row for the pass with its edge decisions
static const char *const s_entry[HDS_SCREEN_FILTERS][HDS_SCREEN_EFFECTS] = {
    { "ps_plain", "ps_scan", "ps_lcd" },
    { "ps_plain", "ps_smooth_scan", "ps_smooth_lcd" },
    { "ps_sharpsmooth", "ps_sharpsmooth_scan", "ps_sharpsmooth_lcd" },
    { "ps_xbr", "ps_xbr_scan", "ps_xbr_lcd" },
};
static const char *const s_entryXbrEdges[HDS_SCREEN_EFFECTS] = { "ps_xbr_fast", "ps_xbr_fast_scan", "ps_xbr_fast_lcd" };

void hds_screenfx_default(HdsScreenFx *fx)
{
    fx->filter = HDS_SCREEN_SHARPSMOOTH;
    fx->effect = HDS_SCREEN_FX_OFF;
}

void hds_screenfx_load(HdsScreenFx *fx, const char *screen, const char *filter, const char *effect)
{
    if (screen) fx->filter = screen[0] == 's' && screen[1] == 'h' ? HDS_SCREEN_SHARP : HDS_SCREEN_SMOOTH;
    if (filter)
    {
        long v = strtol(filter, 0, 0);
        if (v >= 0 && v < HDS_SCREEN_FILTERS) fx->filter = (int)v;
        else if (v == 4 || v == 5)
        {
            // the single setting of 0.1.x: 4 LCD grid, 5 scanlines, both on sharp pixels
            fx->filter = HDS_SCREEN_SHARP;
            fx->effect = v == 4 ? HDS_SCREEN_FX_LCD : HDS_SCREEN_FX_SCANLINES;
        }
        else fx->filter = HDS_SCREEN_SHARPSMOOTH;
    }
    if (effect)
    {
        long v = strtol(effect, 0, 0);
        fx->effect = v >= 0 && v < HDS_SCREEN_EFFECTS ? (int)v : HDS_SCREEN_FX_OFF;
    }
}

static int wrap(int v, int n, int step)
{
    v = v < 0 || v >= n ? 0 : v;
    return ((v + step) % n + n) % n;
}

int hds_screenfx_next_filter(int filter, int step) { return wrap(filter, HDS_SCREEN_FILTERS, step); }
int hds_screenfx_next_effect(int effect, int step) { return wrap(effect, HDS_SCREEN_EFFECTS, step); }

const char *hds_screenfx_filter_name(int filter)
{
    return filter >= 0 && filter < HDS_SCREEN_FILTERS ? s_filterName[filter] : "";
}

const char *hds_screenfx_effect_name(int effect)
{
    return effect >= 0 && effect < HDS_SCREEN_EFFECTS ? s_effectName[effect] : "";
}

void hds_screenfx_pass(int filter, int effect, int edges, HdsScreenPass *p)
{
    if (filter < 0 || filter >= HDS_SCREEN_FILTERS) filter = HDS_SCREEN_SHARP;
    if (effect < 0 || effect >= HDS_SCREEN_EFFECTS) effect = HDS_SCREEN_FX_OFF;
    p->edges = filter == HDS_SCREEN_XBR && edges;
    p->entry = p->edges ? s_entryXbrEdges[effect] : s_entry[filter][effect];
    p->linear = filter == HDS_SCREEN_SMOOTH || filter == HDS_SCREEN_SHARPSMOOTH;
}
