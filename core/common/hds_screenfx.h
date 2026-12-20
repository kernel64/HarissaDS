// HarissaDS - the player's screen look: a filter (how the DS picture is scaled to the TV) and a
// screen effect drawn over it (scanlines, LCD grid), as two independent settings (after
// Harissa64's Graphics page, where scanlines go over the smoothed picture).
//
// Portable (no platform headers): the settings file values, their older forms, the menu's
// cycling and which pixel shader of platform/xbox360/xb_screen.cpp draws a combination.
// tools/screen_shaders.py checks that every shader named here exists and compiles.
#ifndef HDS_SCREENFX_H
#define HDS_SCREENFX_H

enum { HDS_SCREEN_SHARP, HDS_SCREEN_SMOOTH, HDS_SCREEN_SHARPSMOOTH, HDS_SCREEN_XBR, HDS_SCREEN_FILTERS };
enum { HDS_SCREEN_FX_OFF, HDS_SCREEN_FX_SCANLINES, HDS_SCREEN_FX_LCD, HDS_SCREEN_EFFECTS };

struct HdsScreenFx
{
    int filter;   // HDS_SCREEN_SHARP ...
    int effect;   // HDS_SCREEN_FX_OFF ...
};

// Defaults: sharp smooth, no effect.
void hds_screenfx_default(HdsScreenFx *fx);

// From the settings file's values (NULL: the key is absent), applied in this order:
//   screen=sharp|smooth   oldest form (sharp pixels / smooth)
//   filter=N              0-3 a filter; 4 / 5 the old single setting's "LCD grid" / "Scanlines"
//                         = sharp pixels with that effect; anything else sharp smooth
//   effect=N              0-2; anything else off
// Numbers as strtol(v, 0, 0).
void hds_screenfx_load(HdsScreenFx *fx, const char *screen, const char *filter, const char *effect);

// The menu's step (+1 / -1) through the filters or the effects, wrapping.
int hds_screenfx_next_filter(int filter, int step);
int hds_screenfx_next_effect(int effect, int step);

// English names (the player translates them).
const char *hds_screenfx_filter_name(int filter);
const char *hds_screenfx_effect_name(int effect);

// How a combination is drawn: the pixel shader's entry point, the sampler's filtering (1 bilinear,
// 0 point) and whether the shader reads xBR's per-pixel edge decisions (sampler 2). edges: the
// decisions were made for this picture (xb_screen_prepare). Out-of-range values draw sharp pixels.
struct HdsScreenPass
{
    const char *entry;
    int linear;
    int edges;
};
void hds_screenfx_pass(int filter, int effect, int edges, HdsScreenPass *p);

#endif
