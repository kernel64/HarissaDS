// Controller mapping (hds_padmap.h).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "hds_padmap.h"
#include <stdarg.h>

// snprintf that always terminates and returns the characters written (0 when full)
static int sfmt(char *out, int size, const char *fmt, ...)
{
    va_list ap;
    int n;
    if (size <= 0) return 0;
    va_start(ap, fmt);
#if defined(_MSC_VER) && _MSC_VER < 1900
    n = _vsnprintf(out, (size_t)size, fmt, ap);   // VS2010: no C99 vsnprintf (-1 when full)
#else
    n = vsnprintf(out, (size_t)size, fmt, ap);
#endif
    va_end(ap);
    if (n < 0 || n >= size)
    {
        out[size - 1] = 0;
        return size - 1;
    }
    return n;
}

static int ieq(const char *a, const char *b, int n)
{
    int i;
    for (i = 0; i < n; i++)
    {
        int x = (unsigned char)a[i], y = (unsigned char)b[i];
        if (x >= 'A' && x <= 'Z') x += 32;
        if (y >= 'A' && y <= 'Z') y += 32;
        if (x != y || !y) return 0;
    }
    return 1;
}

static const char *const s_srcName[HDS_PAD_COUNT] = {
    "none", "A", "B", "X", "Y", "LB", "RB", "LT", "RT", "START", "BACK", "L3", "R3",
    "DUP", "DDOWN", "DLEFT", "DRIGHT", "LSUP", "LSDOWN", "LSLEFT", "LSRIGHT", "RSUP", "RSDOWN", "RSLEFT", "RSRIGHT",
};
static const char *const s_srcLabel[HDS_PAD_COUNT] = {
    "None", "A", "B", "X", "Y", "LB", "RB", "LT", "RT", "START", "BACK", "Left stick click", "Right stick click",
    "D-pad up", "D-pad down", "D-pad left", "D-pad right", "Left stick up", "Left stick down", "Left stick left",
    "Left stick right", "Right stick up", "Right stick down", "Right stick left", "Right stick right",
};
static const char *const s_actKey[HDS_ACT_COUNT] = {
    "a", "b", "x", "y", "l", "r", "start", "select", "up", "down", "left", "right", "mic",
    "touch", "menu", "ffwd", "ffwdhold", "qsave", "qload", "swap", "layout", "shot", "rewind", "pause", "step", "slowmo",
    "lid", "tap1", "tap2", "tap3", "tap4", "talk", "quit",
};
static const char *const s_actLabel[HDS_ACT_COUNT] = {
    "DS A", "DS B", "DS X", "DS Y", "DS L", "DS R", "DS START", "DS SELECT", "DS Up", "DS Down", "DS Left", "DS Right",
    "Microphone (blow)",
    "Touch the screen", "Menu", "Fast forward on / off", "Fast forward (hold)", "Quick save", "Quick load", "Swap screens",
    "Next screen layout", "Screenshot", "Rewind (hold)", "Pause", "Frame advance (paused)", "Slow motion on / off",
    "Close / open the lid", "Tap point 1", "Tap point 2", "Tap point 3", "Tap point 4", "Talk (microphone, hold)", "Quit",
};
static const u16 s_keyBit[HDS_ACT_DS_COUNT] = {
    0x001, 0x002, 0x400, 0x800, 0x200, 0x100, 0x008, 0x004, 0x040, 0x080, 0x020, 0x010, 0x1000,
};

const char *hds_padmap_source_name(int src) { return src >= 0 && src < HDS_PAD_COUNT ? s_srcName[src] : "none"; }
const char *hds_padmap_source_label(int src) { return src >= 0 && src < HDS_PAD_COUNT ? s_srcLabel[src] : "None"; }
const char *hds_padmap_action_key(int act) { return act >= 0 && act < HDS_ACT_COUNT ? s_actKey[act] : ""; }
const char *hds_padmap_action_label(int act) { return act >= 0 && act < HDS_ACT_COUNT ? s_actLabel[act] : ""; }
u16 hds_padmap_key_bit(int act) { return act >= 0 && act < HDS_ACT_DS_COUNT ? s_keyBit[act] : 0; }
int hds_padmap_on_release(int act) { return act == HDS_ACT_MENU; }

static void bind1(HdsPadMap *m, int act, int a, int b, int a2)
{
    m->bind[act][0].a = (u8)a;
    m->bind[act][0].b = (u8)b;
    m->bind[act][1].a = (u8)a2;
    m->bind[act][1].b = 0;
}

void hds_padmap_default(HdsPadMap *m, int byLabel)
{
    int i;
    memset(m, 0, sizeof(*m));
    if (byLabel)
    {
        bind1(m, HDS_ACT_A, HDS_PAD_A, 0, 0);
        bind1(m, HDS_ACT_B, HDS_PAD_B, 0, 0);
        bind1(m, HDS_ACT_X, HDS_PAD_X, 0, 0);
        bind1(m, HDS_ACT_Y, HDS_PAD_Y, 0, 0);
    }
    else
    {
        // by position: the pad's bottom button is the DS's bottom one (B), and so on
        bind1(m, HDS_ACT_A, HDS_PAD_B, 0, 0);
        bind1(m, HDS_ACT_B, HDS_PAD_A, 0, 0);
        bind1(m, HDS_ACT_X, HDS_PAD_Y, 0, 0);
        bind1(m, HDS_ACT_Y, HDS_PAD_X, 0, 0);
    }
    bind1(m, HDS_ACT_L, HDS_PAD_LB, 0, 0);
    bind1(m, HDS_ACT_R, HDS_PAD_RB, 0, 0);
    bind1(m, HDS_ACT_START, HDS_PAD_START, 0, 0);
    bind1(m, HDS_ACT_SELECT, HDS_PAD_LT, 0, 0);
    bind1(m, HDS_ACT_UP, HDS_PAD_DUP, 0, HDS_PAD_LSUP);
    bind1(m, HDS_ACT_DOWN, HDS_PAD_DDOWN, 0, HDS_PAD_LSDOWN);
    bind1(m, HDS_ACT_LEFT, HDS_PAD_DLEFT, 0, HDS_PAD_LSLEFT);
    bind1(m, HDS_ACT_RIGHT, HDS_PAD_DRIGHT, 0, HDS_PAD_LSRIGHT);
    bind1(m, HDS_ACT_MIC, HDS_PAD_R3, 0, 0);
    bind1(m, HDS_ACT_TOUCH, HDS_PAD_RT, 0, 0);
    bind1(m, HDS_ACT_MENU, HDS_PAD_BACK, 0, 0);
    bind1(m, HDS_ACT_FFWD, HDS_PAD_L3, 0, 0);
    bind1(m, HDS_ACT_QSAVE, HDS_PAD_BACK, HDS_PAD_RB, 0);
    bind1(m, HDS_ACT_QLOAD, HDS_PAD_BACK, HDS_PAD_LB, 0);
    bind1(m, HDS_ACT_SWAP, HDS_PAD_BACK, HDS_PAD_RT, 0);
    bind1(m, HDS_ACT_LAYOUT, HDS_PAD_BACK, HDS_PAD_LT, 0);
    bind1(m, HDS_ACT_SHOT, HDS_PAD_BACK, HDS_PAD_Y, 0);
    bind1(m, HDS_ACT_REWIND, HDS_PAD_BACK, HDS_PAD_X, 0);
    bind1(m, HDS_ACT_PAUSE, HDS_PAD_BACK, HDS_PAD_A, 0);
    bind1(m, HDS_ACT_STEP, HDS_PAD_BACK, HDS_PAD_B, 0);
    bind1(m, HDS_ACT_SLOWMO, HDS_PAD_BACK, HDS_PAD_DDOWN, 0);
    bind1(m, HDS_ACT_LID, HDS_PAD_BACK, HDS_PAD_DUP, 0);
    bind1(m, HDS_ACT_QUIT, HDS_PAD_BACK, HDS_PAD_START, 0);
    m->turboRate = 2;
    m->cursor = HDS_CURSOR_RIGHT;
    m->cursorSpeed = 5;
    for (i = 0; i < HDS_PADMAP_TAPS; i++)
    {
        m->tapX[i] = 128;
        m->tapY[i] = 96;
    }
}

void hds_padmap_reset(HdsPadState *s)
{
    memset(s, 0, sizeof(*s));
}

void hds_padmap_resume(HdsPadState *s)
{
    u32 frame = s->frame;
    memset(s, 0, sizeof(*s));
    s->prevActive = ~(u64)0;
    s->spoiled = ~(u64)0;
    s->frame = frame;
}

static u32 chord_mask(const HdsPadChord *c)
{
    u32 m = 0;
    if (c->a) m |= 1u << c->a;
    if (c->b) m |= 1u << c->b;
    return m;
}

void hds_padmap_step(const HdsPadMap *m, HdsPadState *s, u32 held, HdsPadOut *out)
{
    u32 consumed = 0;
    u64 active = 0, fire = 0;
    int act, k, holdOff = 0;
    // chords first: their sources are taken from the single bindings
    for (act = 0; act < HDS_ACT_COUNT; act++)
        for (k = 0; k < HDS_PADMAP_ALTS; k++)
        {
            const HdsPadChord *c = &m->bind[act][k];
            u32 cm = chord_mask(c);
            if (c->a && c->b && (held & cm) == cm)
            {
                consumed |= cm;
                active |= (u64)1 << act;
            }
        }
    for (act = 0; act < HDS_ACT_COUNT; act++)
    {
        u64 bit = (u64)1 << act;
        for (k = 0; k < HDS_PADMAP_ALTS; k++)
        {
            const HdsPadChord *c = &m->bind[act][k];
            if (!c->a || c->b) continue;
            if (!(held & (1u << c->a))) continue;
            if (hds_padmap_on_release(act))
            {
                // held, whatever chords do; a chord on its control spoils the release
                active |= bit;
                holdOff = 1;
                if (consumed & (1u << c->a)) s->spoiled |= bit;
            }
            else if (!(consumed & (1u << c->a)))
                active |= bit;
        }
        if (hds_padmap_on_release(act))
        {
            if (!(active & bit))
            {
                if ((s->prevActive & bit) && !(s->spoiled & bit)) fire |= bit;
                s->spoiled &= ~bit;
            }
        }
    }
    out->keys = 0;
    for (act = 0; act < HDS_ACT_DS_COUNT; act++)
    {
        u64 bit = (u64)1 << act;
        if (!(active & bit) || holdOff) continue;
        if ((m->turbo >> act) & 1)
        {
            int rate = m->turboRate < 1 ? 1 : m->turboRate;
            if ((s->frame / (u32)rate) & 1) continue;
        }
        out->keys |= s_keyBit[act];
    }
    if (holdOff) active &= ~((u64)1 << HDS_ACT_TOUCH);
    out->active = active;
    out->pressed = fire;
    for (act = 0; act < HDS_ACT_COUNT; act++)
    {
        u64 bit = (u64)1 << act;
        if (!hds_padmap_on_release(act) && (active & bit) && !(s->prevActive & bit)) out->pressed |= bit;
    }
    s->prevActive = active;
    s->prevHeld = held;
    s->frame++;
}

// ---- profile text

static int find_source(const char *t, int n)
{
    int i;
    for (i = 0; i < HDS_PAD_COUNT; i++)
        if ((int)strlen(s_srcName[i]) == n && ieq(t, s_srcName[i], n)) return i;
    return -1;
}

// "BACK+RB|DUP" -> up to HDS_PADMAP_ALTS chords; returns 0 if a token is unknown.
static int parse_binding(const char *v, int n, HdsPadChord *out)
{
    HdsPadChord c[HDS_PADMAP_ALTS];
    int alt = 0, part = 0, i = 0;
    memset(c, 0, sizeof(c));
    while (i < n)
    {
        int j = i, src;
        while (j < n && v[j] != '+' && v[j] != '|') j++;
        while (i < j && (v[i] == ' ' || v[i] == '\t')) i++;
        {
            int e = j;
            while (e > i && (v[e - 1] == ' ' || v[e - 1] == '\t')) e--;
            src = find_source(v + i, e - i);
            if (src < 0) return 0;
            if (alt < HDS_PADMAP_ALTS && src)
            {
                if (part == 0) c[alt].a = (u8)src;
                else if (part == 1) c[alt].b = (u8)src;
            }
        }
        if (j < n && v[j] == '+') part++;
        else if (j < n && v[j] == '|') { if (c[alt].a) alt++; part = 0; }
        i = j + 1;
    }
    for (i = 0; i < HDS_PADMAP_ALTS; i++)
        if (!c[i].a) c[i].b = 0;
    memcpy(out, c, sizeof(c));
    return 1;
}

int hds_padmap_parse(HdsPadMap *m, const char *text, u32 len)
{
    u32 p = 0;
    int applied = 0;
    while (p < len)
    {
        u32 e = p, eq, ke, vs, ve, kn, k, vn;
        int act;
        char key[24], v[64];
        while (e < len && text[e] != '\n') e++;
        for (eq = p; eq < e && text[eq] != '=' && text[eq] != '#'; eq++) {}
        if (eq >= e || text[eq] != '=') { p = e + 1; continue; }
        ke = eq;
        while (p < ke && (text[p] == ' ' || text[p] == '\t')) p++;
        while (ke > p && (text[ke - 1] == ' ' || text[ke - 1] == '\t')) ke--;
        kn = ke - p;
        vs = eq + 1;
        ve = vs;
        while (ve < e && text[ve] != '#' && text[ve] != '\r') ve++;
        while (vs < ve && (text[vs] == ' ' || text[vs] == '\t')) vs++;
        while (ve > vs && (text[ve - 1] == ' ' || text[ve - 1] == '\t')) ve--;
        if (kn >= sizeof(key)) { p = e + 1; continue; }
        for (k = 0; k < kn; k++) key[k] = (char)(text[p + k] >= 'A' && text[p + k] <= 'Z' ? text[p + k] + 32 : text[p + k]);
        key[kn] = 0;
        vn = ve - vs < sizeof(v) - 1 ? ve - vs : (u32)sizeof(v) - 1;
        memcpy(v, text + vs, vn);
        v[vn] = 0;
        p = e + 1;
        for (act = 0; act < HDS_ACT_COUNT; act++)
            if (!strcmp(key, s_actKey[act])) break;
        if (act < HDS_ACT_COUNT)
        {
            if (parse_binding(v, (int)vn, m->bind[act])) applied++;
        }
        else if (kn == 7 && !strncmp(key, "tap", 3) && !strcmp(key + 4, "pos") && key[3] >= '1' && key[3] < '1' + HDS_PADMAP_TAPS)
        {
            // tapNpos=X,Y: the point tap action N touches
            char *c;
            int t = key[3] - '1', x = (int)strtol(v, &c, 10), y = *c == ',' ? (int)strtol(c + 1, 0, 10) : -1;
            if (c != v && x >= 0 && x < 256 && y >= 0 && y < 192)
            {
                m->tapX[t] = x;
                m->tapY[t] = y;
                applied++;
            }
        }
        else if (!strcmp(key, "turbo"))
        {
            const char *q = v;
            m->turbo = 0;
            while (*q)
            {
                const char *s0 = q;
                int n;
                while (*q && *q != ',') q++;
                n = (int)(q - s0);
                for (act = 0; act < HDS_ACT_DS_COUNT; act++)
                    if ((int)strlen(s_actKey[act]) == n && ieq(s0, s_actKey[act], n)) m->turbo |= 1u << act;
                if (*q) q++;
            }
            applied++;
        }
        else if (!strcmp(key, "turborate"))
        {
            int r = (int)strtol(v, 0, 10);
            m->turboRate = r < 1 ? 1 : r > 30 ? 30 : r;
            applied++;
        }
        else if (!strcmp(key, "cursor"))
        {
            m->cursor = v[0] == 'l' || v[0] == 'L' ? HDS_CURSOR_LEFT : v[0] == 'n' || v[0] == 'N' ? HDS_CURSOR_NONE : HDS_CURSOR_RIGHT;
            applied++;
        }
        else if (!strcmp(key, "cursorspeed"))
        {
            int r = (int)strtol(v, 0, 10);
            m->cursorSpeed = r < 1 ? 1 : r > 10 ? 10 : r;
            applied++;
        }
    }
    return applied;
}

static int chord_text(const HdsPadChord *c, char *out, int size, int label)
{
    const char *a = label ? s_srcLabel[c->a] : s_srcName[c->a];
    if (!c->b) return sfmt(out, size, "%s", a);
    return sfmt(out, size, label ? "%s + %s" : "%s+%s", a, label ? s_srcLabel[c->b] : s_srcName[c->b]);
}

int hds_padmap_format(const HdsPadMap *m, char *out, int size)
{
    int n = 0, act, k;
    if (size <= 0) return 0;
    out[0] = 0;
    for (act = 0; act < HDS_ACT_COUNT; act++)
    {
        int first = 1;
        n += sfmt(out + n, size - n, "%s=", s_actKey[act]);
        for (k = 0; k < HDS_PADMAP_ALTS; k++)
            if (m->bind[act][k].a)
            {
                if (!first) n += sfmt(out + n, size - n, "|");
                n += chord_text(&m->bind[act][k], out + n, size - n, 0);
                first = 0;
            }
        if (first) n += sfmt(out + n, size - n, "none");
        n += sfmt(out + n, size - n, "\n");
    }
    n += sfmt(out + n, size - n, "turbo=");
    for (act = k = 0; act < HDS_ACT_DS_COUNT; act++)
        if ((m->turbo >> act) & 1) n += sfmt(out + n, size - n, "%s%s", k++ ? "," : "", s_actKey[act]);
    n += sfmt(out + n, size - n, "\nturborate=%d\ncursor=%s\ncursorspeed=%d\n", m->turboRate,
                       m->cursor == HDS_CURSOR_LEFT ? "left" : m->cursor == HDS_CURSOR_NONE ? "none" : "right", m->cursorSpeed);
    for (k = 0; k < HDS_PADMAP_TAPS; k++) n += sfmt(out + n, size - n, "tap%dpos=%d,%d\n", k + 1, m->tapX[k], m->tapY[k]);
    return n;
}

void hds_padmap_binding_label(const HdsPadMap *m, int act, char *out, int size)
{
    int n = 0, k, first = 1;
    if (size <= 0) return;
    out[0] = 0;
    for (k = 0; k < HDS_PADMAP_ALTS; k++)
        if (m->bind[act][k].a)
        {
            if (!first) n += sfmt(out + n, size - n, ", ");
            n += chord_text(&m->bind[act][k], out + n, size - n, 1);
            first = 0;
        }
    if (first) sfmt(out, size, "None");
}
