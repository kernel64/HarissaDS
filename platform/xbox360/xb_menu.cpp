// HarissaDS - front-end menus (see xb_menu.h). Layout and look from HarissaDC's xb_menu.cpp, itself after
// Harissa64 V2's front end (same author).
#include "xb_menu.h"
#include "xb_ui.h"
#include "xb_lang.h"
#include "xb_flags.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../core/common/hds_log.h"
#include "../../core/common/hds_png.h"

// ---- Small drawing helpers ----
float UiAnimStep(UiAnim *a, float target, int restart)
{
    float now = UiTime(), dt = now - a->last;
    a->last = now;
    if (restart || !a->live || dt > 0.3f || dt < 0.0f)
    {
        a->value = target;
        a->live = 1;
        return target;
    }
    {
        float k = dt * 16.0f;
        if (k > 1.0f) k = 1.0f;
        a->value += (target - a->value) * k;
        if (fabsf(target - a->value) < 0.25f) a->value = target;
    }
    return a->value;
}

float UiSmooth01(float t)
{
    if (t <= 0) return 0;
    if (t >= 1) return 1;
    return t * t * (3.0f - 2.0f * t);
}

void UiSelectionBar(float x, float y, float w, float h, int right)
{
    UiRoundRect(x, y, w, h, 12, D3DCOLOR_ARGB(78, 240, 112, 32), D3DCOLOR_ARGB(54, 240, 112, 32));
    UiRoundRing(x, y, w, h, 12, 1.0f, D3DCOLOR_ARGB(60, 255, 150, 70));
    UiRoundRect(right ? x + w - 11 : x + 7, y + h * 0.25f, 4, h * 0.5f, 2, UI_COL_ACCENT_HI, UI_COL_ACCENT);
}

float UiParagraph(int font, float size, float x, float y, float w, int maxLines, D3DCOLOR color, const char *text)
{
    char buf[1024];
    int lines = UiTextWrap(font, size, w, maxLines, text, buf, sizeof(buf));
    float lineH = size * 1.35f;
    // right to left: the paragraph's right edge is x + w
    if (xb_lang_rtl()) UiText(font, size, x + w, y + lineH * 0.5f, color, buf, UI_RIGHT);
    else UiText(font, size, x, y + lineH * 0.5f, color, buf, UI_LEFT);
    return lines * lineH;
}

void UiHeading(float x, float cy, const char *text)
{
    UiText(UI_BOLD, 15, x, cy, UI_COL_ACCENT_HI, text, UI_LEFT);
}

float UiChip(float x, float cy, const char *text, float a)
{
    float w = UiTextWidth(UI_BOLD, 15, text) + 26, h = 28;
    UiRoundRect(x, cy - h * 0.5f, w, h, h * 0.5f, UiAlpha(D3DCOLOR_ARGB(255, 50, 53, 68), a), UiAlpha(D3DCOLOR_ARGB(255, 42, 45, 58), a));
    UiRoundRing(x, cy - h * 0.5f, w, h, h * 0.5f, 1.0f, UiAlpha(D3DCOLOR_ARGB(34, 255, 255, 255), a));
    UiText(UI_BOLD, 15, x + w * 0.5f, cy, UiAlpha(UI_COL_TEXT2, a), text, UI_CENTER);
    return w;
}

void UiDetail(float x, float y, float w, const char *label, const char *value, float a)
{
    char fit[128];
    UiText(UI_BOLD, 13, x, y, UiAlpha(UI_COL_TEXT3, a), label, UI_LEFT);
    UiTextFit(UI_REGULAR, 19, w, value[0] ? value : "-", fit, sizeof(fit));
    UiText(UI_REGULAR, 19, x, y + 25, UiAlpha(UI_COL_TEXT, a), fit, UI_LEFT);
}

void UiInitials(const char *name, char *out)
{
    int n = 0, start = 1;
    for (; *name && n < 2; name++)
    {
        char c = *name;
        if (c == '(' || c == '[') break;
        if (start && ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')))
            out[n++] = (c >= 'a' && c <= 'z') ? (char)(c - 32) : c;
        start = c == ' ' || c == '-' || c == '_';
    }
    if (!n) out[n++] = '?';
    out[n] = 0;
}

void UiNameColors(const char *name, D3DCOLOR *top, D3DCOLOR *bottom)
{
    static const D3DCOLOR tops[6] = { D3DCOLOR_ARGB(255, 240, 112, 32), D3DCOLOR_ARGB(255, 245, 150, 60), D3DCOLOR_ARGB(255, 150, 100, 235),
                                      D3DCOLOR_ARGB(255, 70, 140, 240), D3DCOLOR_ARGB(255, 40, 180, 170), D3DCOLOR_ARGB(255, 110, 190, 80) };
    static const D3DCOLOR bottoms[6] = { D3DCOLOR_ARGB(255, 150, 50, 20), D3DCOLOR_ARGB(255, 180, 70, 20), D3DCOLOR_ARGB(255, 80, 40, 150),
                                         D3DCOLOR_ARGB(255, 30, 70, 160), D3DCOLOR_ARGB(255, 16, 100, 110), D3DCOLOR_ARGB(255, 40, 110, 50) };
    unsigned int h = 2166136261u;
    const char *p;
    for (p = name; *p; p++) h = (h ^ (unsigned char)*p) * 16777619u;
    *top = tops[h % 6];
    *bottom = bottoms[h % 6];
}

float UiDialog(float w, float h, int dim, const char *title, const char *footer)
{
    const float x = (UI_WIDTH - w) * 0.5f, y = (UI_HEIGHT - h) * 0.5f, foot = footer && footer[0] ? 78.0f : 0.0f;
    int rtl = xb_lang_rtl();
    if (dim) UiDim();
    UiPanel(x, y, w, h, 22);
    UiText(UI_BOLD, 30, rtl ? x + w - 40 : x + 40, y + 50, UI_COL_TEXT, title, rtl ? UI_RIGHT : UI_LEFT);
    UiRoundRect(rtl ? x + w - 70 : x + 40, y + 74, 30, 4, 2, UI_COL_ACCENT_HI, UI_COL_ACCENT);
    if (foot)
    {
        UiRect(x + 24, y + h - foot, w - 48, 1, UI_COL_LINE);
        UiFooter(rtl ? x + w - 40 - UiFooterWidth(footer) : x + 40, y + h - foot * 0.5f, footer);
    }
    return y + 100;
}

// ---- Generic list panel ----
void UiMenuClear(UiMenu *m, const char *title, const char *footer)
{
    memset(m, 0, sizeof(*m));
    strncpy(m->title, title, sizeof(m->title) - 1);
    strncpy(m->footer, footer, sizeof(m->footer) - 1);
}

int UiMenuAdd(UiMenu *m, int id, const char *label, const char *value)
{
    if (m->count >= UI_MENU_MAX) return -1;
    m->id[m->count] = id;
    strncpy(m->label[m->count], label, sizeof(m->label[0]) - 1);
    strncpy(m->value[m->count], value ? value : "", sizeof(m->value[0]) - 1);
    return m->count++;
}

int UiMenuSelected(const UiMenu *m)
{
    return m->count ? m->id[m->sel] : -1;
}

const char *UiChev(const char *text)
{
    static char bufs[8][96];
    static int next;
    char *b = bufs[next];
    next = (next + 1) & 7;
    _snprintf(b, 96, "< %s >", text);
    b[95] = 0;
    return b;
}

const char *UiOpens(const char *summary)
{
    static char bufs[8][96];
    static int next;
    char *b = bufs[next];
    next = (next + 1) & 7;
    _snprintf(b, 96, xb_lang_rtl() ? "<  %s" : "%s  >", summary);
    b[95] = 0;
    return b;
}

static int is_chev(const char *value, size_t n)
{
    return n >= 4 && value[0] == '<' && value[1] == ' ' && value[n - 1] == '>' && value[n - 2] == ' ';
}

// A value shown "< On >" (the D-pad changes it): the text between two chevrons. Returns the left end.
static float draw_value(float right, float cy, const char *value, int selected, int off)
{
    size_t n = strlen(value);
    D3DCOLOR text = off ? UI_COL_TEXT3 : selected ? UI_COL_TEXT : UI_COL_TEXT2;
    if (is_chev(value, n))
    {
        char inner[96];
        float cw = UiTextWidth(UI_BOLD, 30, UI_CH_RCHEVRON), x = right;
        D3DCOLOR chev = selected && !off ? UI_COL_ACCENT_HI : UI_COL_TEXT3;
        size_t k = n - 4 < sizeof(inner) - 1 ? n - 4 : sizeof(inner) - 1;
        memcpy(inner, value + 2, k);
        inner[k] = 0;
        UiText(UI_BOLD, 30, x, cy - 1, chev, UI_CH_RCHEVRON, UI_RIGHT);
        x -= cw + 10;
        x -= UiText(selected ? UI_BOLD : UI_REGULAR, 21, x, cy, text, inner, UI_RIGHT);
        x -= 10;
        UiText(UI_BOLD, 30, x, cy - 1, chev, UI_CH_LCHEVRON, UI_RIGHT);
        return x - cw;
    }
    return right - UiText(UI_REGULAR, 21, right, cy, text, value, UI_RIGHT);
}

static float value_width(const char *value, int selected)
{
    size_t n = strlen(value);
    if (is_chev(value, n))
    {
        char inner[96];
        size_t k = n - 4 < sizeof(inner) - 1 ? n - 4 : sizeof(inner) - 1;
        memcpy(inner, value + 2, k);
        inner[k] = 0;
        return 2 * (UiTextWidth(UI_BOLD, 30, UI_CH_RCHEVRON) + 10) + UiTextWidth(selected ? UI_BOLD : UI_REGULAR, 21, inner);
    }
    return UiTextWidth(UI_REGULAR, 21, value);
}

#define MENU_HEAD 100.0f
#define MENU_FOOT 78.0f

static float menu_row_h(const UiMenu *m)
{
    float avail = UI_HEIGHT - 40 - MENU_HEAD - 18 - MENU_FOOT;
    return m->count > 0 && avail / m->count < 48 ? avail / m->count : 48;
}

void UiMenuRect(const UiMenu *m, float *x, float *y, float *w, float *h)
{
    *w = m->w > 0 ? m->w : 660;
    *h = MENU_HEAD + m->count * menu_row_h(m) + 18 + MENU_FOOT;
    *x = m->x > 0 ? m->x : (UI_WIDTH - *w) * 0.5f;
    *y = (UI_HEIGHT - *h) * 0.5f;
}

void UiMenuDraw(const UiMenu *m)
{
    static UiAnim sel;
    static char lastTitle[128];
    static int lastCount;
    float x, y, w, h, sy, rowH = menu_row_h(m);
    int i, restart = strcmp(lastTitle, m->title) != 0 || lastCount != m->count, rtl = xb_lang_rtl();
    strncpy(lastTitle, m->title, sizeof(lastTitle) - 1);
    lastCount = m->count;
    UiMenuRect(m, &x, &y, &w, &h);
    UiPanel(x, y, w, h, 22);
    // Right to left (Arabic): title and labels on the right, values on the left.
    UiText(UI_BOLD, 30, rtl ? x + w - 40 : x + 40, y + 50, UI_COL_TEXT, m->title, rtl ? UI_RIGHT : UI_LEFT);
    UiRoundRect(rtl ? x + w - 70 : x + 40, y + 74, 30, 4, 2, UI_COL_ACCENT_HI, UI_COL_ACCENT);
    sy = UiAnimStep(&sel, y + MENU_HEAD + m->sel * rowH, restart);
    if (m->count) UiSelectionBar(x + 18, sy + 3, w - 36, rowH - 6, rtl);
    for (i = 0; i < m->count; i++)
    {
        float cy = y + MENU_HEAD + i * rowH + rowH * 0.5f, ic = rowH - 12, shift = m->icon ? ic + 12 : 0, vw, room;
        int s = i == m->sel;
        char fit[128];
        D3DCOLOR col = m->off[i] ? UI_COL_TEXT3 : s ? UI_COL_TEXT : UI_COL_TEXT2;
        if (m->icon)
        {
            IDirect3DTexture9 *t = m->icon(i);
            float ix = rtl ? x + w - 44 - ic : x + 44;
            UiRoundRect(ix, cy - ic * 0.5f, ic, ic, 7, D3DCOLOR_ARGB(255, 22, 23, 30), D3DCOLOR_ARGB(255, 22, 23, 30));
            if (t) UiImage(t, ix, cy - ic * 0.5f, ic, ic, 7, D3DCOLOR_ARGB(255, 255, 255, 255));
        }
        // The label takes the room the value leaves.
        vw = m->value[i][0] ? value_width(m->value[i], s) + 24 : 0;
        room = w - 84 - shift - vw;
        UiTextFit(s ? UI_BOLD : UI_REGULAR, 22, room > 80 ? room : 80, m->label[i], fit, sizeof(fit));
        if (rtl)
        {
            UiText(s ? UI_BOLD : UI_REGULAR, 22, x + w - 44 - shift, cy, col, fit, UI_RIGHT);
            if (m->value[i][0]) draw_value(x + 40 + value_width(m->value[i], s), cy, m->value[i], s, m->off[i]);
            continue;
        }
        UiText(s ? UI_BOLD : UI_REGULAR, 22, x + 44 + shift, cy, col, fit, UI_LEFT);
        if (m->value[i][0]) draw_value(x + w - 40, cy, m->value[i], s, m->off[i]);
    }
    UiRect(x + 24, y + h - MENU_FOOT, w - 48, 1, UI_COL_LINE);
    UiFooter(rtl ? x + w - 40 - UiFooterWidth(m->footer) : x + 40, y + h - MENU_FOOT * 0.5f, m->footer);
}

void UiMenuNavigate(UiMenu *m, WORD down)
{
    if (!m->count) return;
    if (down & XINPUT_GAMEPAD_DPAD_UP) m->sel = (m->sel + m->count - 1) % m->count;
    if (down & XINPUT_GAMEPAD_DPAD_DOWN) m->sel = (m->sel + 1) % m->count;
}

// ---- Language list ----
// Eight cards (two rows of four), each with its flag and the language's own name.
#define LANG_CARD_W 220.0f
#define LANG_CARD_H 196.0f
#define LANG_GAP 24.0f

static int s_langAutoMs;

void UiLanguageScreenAuto(int ms) { s_langAutoMs = ms; }

// Card order on screen (slot -> language): English, Arabic, French, German / Italian, Spanish,
// Portuguese, Japanese.
static const int s_langSlot[XB_LANG_COUNT] = { XB_LANG_EN, XB_LANG_AR, XB_LANG_FR, XB_LANG_DE,
                                               XB_LANG_IT, XB_LANG_ES, XB_LANG_PT, XB_LANG_JA };

static int lang_slot_of(int lang)
{
    int i;
    for (i = 0; i < XB_LANG_COUNT; i++)
        if (s_langSlot[i] == lang) return i;
    return 0;
}

// Position of the card of language `lang`.
static void lang_card_pos(int lang, float *x, float *y)
{
    int i = lang_slot_of(lang);
    int row = i < 4 ? 0 : 1, col = i & 3;
    float total = 4 * LANG_CARD_W + 3 * LANG_GAP;
    *x = (UI_WIDTH - total) * 0.5f + col * (LANG_CARD_W + LANG_GAP);
    *y = row ? 408.0f : 188.0f;
}

int UiLanguageScreen(IDirect3DDevice9 *dev, int initial, void (*background)(void *user), void *user)
{
    IDirect3DTexture9 *flags[XB_LANG_COUNT];
    UiInput in;
    UiAnim ax, ay;
    DWORD t0 = GetTickCount();
    int sel = initial >= 0 && initial < XB_LANG_COUNT ? initial : XB_LANG_EN, i, result = -2;
    memset(&ax, 0, sizeof(ax));
    memset(&ay, 0, sizeof(ay));
    for (i = 0; i < XB_LANG_COUNT; i++)
    {
        int w = 0, h = 0;
        u8 *px = hds_png_decode(s_flagPng[i], s_flagPngSize[i], &w, &h, FLAG_W * FLAG_H);
        flags[i] = px ? UiImageCreate(dev, px, w, h) : NULL;
        free(px);
    }
    UiInputInit(&in);
    while (result == -2)
    {
        WORD down = UiInputPoll(&in);
        float cx, cy, now = UiTime();
        // (the language's layout: right to left for Arabic, mirrored as the rest of the menus)
        {
            int slot = lang_slot_of(sel);
            if (down & XINPUT_GAMEPAD_DPAD_LEFT) slot = (slot & 4) | ((slot + 3) & 3);
            if (down & XINPUT_GAMEPAD_DPAD_RIGHT) slot = (slot & 4) | ((slot + 1) & 3);
            if (down & (XINPUT_GAMEPAD_DPAD_UP | XINPUT_GAMEPAD_DPAD_DOWN)) slot ^= 4;
            sel = s_langSlot[slot];
        }
        if (down & (XINPUT_GAMEPAD_A | XINPUT_GAMEPAD_START)) result = sel;
        else if (down & (XINPUT_GAMEPAD_B | XINPUT_GAMEPAD_BACK)) result = -1;
        else if (s_langAutoMs && GetTickCount() - t0 >= (DWORD)s_langAutoMs) result = sel;

        dev->Clear(0, NULL, D3DCLEAR_TARGET, UI_COL_BG_BOTTOM, 1.0f, 0);
        UiBegin(dev);
        if (background)
        {
            background(user);
            UiDim();
        }
        else UiBackdrop();
        UiBrand(UI_SAFE_X, 72, 34);
        UiText(UI_BOLD, 34, UI_WIDTH * 0.5f, 134, UI_COL_TEXT, TR_IN(sel, "Choose your language"), UI_CENTER);
        lang_card_pos(sel, &cx, &cy);
        cx = UiAnimStep(&ax, cx, 0);
        cy = UiAnimStep(&ay, cy, 0);
        UiShadow(cx - 4, cy - 4, LANG_CARD_W + 8, LANG_CARD_H + 8, 24, 26, D3DCOLOR_ARGB(150, 240, 112, 32));
        for (i = 0; i < XB_LANG_COUNT; i++)
        {
            float x, y;
            int s = i == sel;
            lang_card_pos(i, &x, &y);
            UiShadow(x, y + 8, LANG_CARD_W, LANG_CARD_H, 20, 24, UI_COL_SHADOW);
            UiRoundRect(x, y, LANG_CARD_W, LANG_CARD_H, 20, s ? D3DCOLOR_ARGB(255, 52, 42, 38) : UI_COL_PANEL_TOP,
                        s ? D3DCOLOR_ARGB(255, 40, 33, 30) : UI_COL_PANEL);
            UiRoundRing(x, y, LANG_CARD_W, LANG_CARD_H, 20, 1.0f, UI_COL_LINE);
            if (flags[i])
            {
                const float fw = 176, fh = 117, fx = x + (LANG_CARD_W - fw) * 0.5f, fy = y + 20;
                UiShadow(fx, fy + 4, fw, fh, 8, 12, D3DCOLOR_ARGB(140, 0, 0, 0));
                UiImage(flags[i], fx, fy, fw, fh, 8, s ? D3DCOLOR_ARGB(255, 255, 255, 255) : D3DCOLOR_ARGB(255, 200, 200, 200));
                UiRoundRing(fx, fy, fw, fh, 8, 1.0f, D3DCOLOR_ARGB(50, 255, 255, 255));
            }
            UiText(s ? UI_BOLD : UI_REGULAR, 22, x + LANG_CARD_W * 0.5f, y + 166, s ? UI_COL_TEXT : UI_COL_TEXT2, xb_lang_name(i), UI_CENTER);
        }
        {
            // The selected card's outline, pulsing gently.
            float on = 0.75f + 0.25f * sinf(now * 4.0f);
            UiRoundRing(cx - 3, cy - 3, LANG_CARD_W + 6, LANG_CARD_H + 6, 23, 3.0f, D3DCOLOR_ARGB((int)(255 * on), 255, 150, 70));
        }
        UiScreenFooter(TR_IN(sel, "A:Select|B:Back"));
        UiEnd();
        dev->Present(NULL, NULL, NULL, NULL);
    }
    for (i = 0; i < XB_LANG_COUNT; i++)
        if (flags[i]) UiImageRelease(dev, flags[i]);
    HDS_INFO("[lang] language list: %s", result >= 0 ? xb_lang_code(result) : "left");
    return result;
}
