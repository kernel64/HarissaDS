// HarissaDS - front-end menus (Xbox 360): the list panel, pages, cards, dialogs and the language list
// of Harissa64 V2 / HarissaDC's front end (same author), so the three emulators look and work alike.
//
// Everything draws between UiBegin and UiEnd (xb_ui.h); the screens' loops stay in main.cpp.
#ifndef XB_MENU_H
#define XB_MENU_H

#include <xtl.h>

#define UI_MENU_MAX 16

// A centred panel (over the dimmed game, or the backdrop): a title with the accent mark, one row per
// item (label on the left, value on the right; values written "< x >" get chevrons: the D-pad changes
// them), the button prompts at its foot. Right to left (Arabic): mirrored.
struct UiMenu
{
    char title[128];
    char label[UI_MENU_MAX][96];   // UTF-8
    char value[UI_MENU_MAX][96];   // "" for actions
    int id[UI_MENU_MAX];           // what the item does (the caller's codes)
    int off[UI_MENU_MAX];          // shown greyed (not available here)
    int count, sel;
    char footer[192];
    float x, w;                    // left edge (0: centred) and width (0: 660)
    // A picture before each row (NULL: none, or an empty frame while a row's picture is not there).
    IDirect3DTexture9 *(*icon)(int row);
};

void UiMenuClear(UiMenu *m, const char *title, const char *footer);
int UiMenuAdd(UiMenu *m, int id, const char *label, const char *value);   // the item's index, -1 when full
int UiMenuSelected(const UiMenu *m);                                       // id of the selected item (-1: none)
void UiMenuDraw(const UiMenu *m);
void UiMenuNavigate(UiMenu *m, WORD down);                                 // up / down, wrapping
// The panel UiMenuDraw draws for m (to place something next to it).
void UiMenuRect(const UiMenu *m, float *x, float *y, float *w, float *h);

// Values: "< text >" (the D-pad changes it) and "text  >" (A opens a page). Rings of 8 buffers.
const char *UiChev(const char *text);
const char *UiOpens(const char *summary);

// ---- Pieces of the screens ----
// An animated value: moves towards its target (~70 ms), or jumps there when restart is set.
struct UiAnim
{
    float value, last;
    int live;
};
float UiAnimStep(UiAnim *a, float target, int restart);
float UiSmooth01(float t);
// The highlight of a list row: an accent-tinted pill with a bar on its left (right: on its right).
void UiSelectionBar(float x, float y, float w, float h, int right);
// A rounded tag ("USA", "Homebrew") at (x, cy); returns its width. a: opacity.
float UiChip(float x, float cy, const char *text, float a);
// A small capitalised label over a value (the card's details row).
void UiDetail(float x, float y, float w, const char *label, const char *value, float a);
// A paragraph wrapped to w (top at y; right to left: aligned on x + w); returns its height.
float UiParagraph(int font, float size, float x, float y, float w, int maxLines, D3DCOLOR color, const char *text);
// A section heading in the accent colour.
void UiHeading(float x, float cy, const char *text);
// A dialog: the veil (dim: over a frozen game), a panel w x h centred, its title with the accent mark
// and the prompts at its foot. Returns the y where its content starts (under the title).
float UiDialog(float w, float h, int dim, const char *title, const char *footer);
// The colours drawn for a game without a picture (from its name) and its initials.
void UiNameColors(const char *name, D3DCOLOR *top, D3DCOLOR *bottom);
void UiInitials(const char *name, char *out);

// ---- Language list ----
// Eight cards with their flags and each language's own name; the title and the prompts follow the
// card under the cursor. Returns the language chosen with A (XB_LANG_*), -1 when B leaves it.
// background (NULL: the backdrop) draws behind it each frame.
int UiLanguageScreen(IDirect3DDevice9 *dev, int initial, void (*background)(void *user), void *user);
// Checks (ini uilangtour=): the list confirms its selection by itself after `ms` (0: never).
void UiLanguageScreenAuto(int ms);

#endif
