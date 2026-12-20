// HarissaDS - per-game save chip overrides (see hds_save_profile.h).
#include "hds_save_profile.h"

#include <stdlib.h>
#include <string.h>

static int lower(int ch) { return ch >= 'A' && ch <= 'Z' ? ch + 32 : ch; }

static int pow2(u32 v) { return v && !(v & (v - 1)); }

int hds_save_kind_valid(int kind, u32 size)
{
    switch (kind)
    {
    case HDS_SAVE_NONE: return size == 0;
    case HDS_SAVE_EEPROM: return size == 512 || size == 0x2000 || size == 0x10000 || size == 0x20000;
    case HDS_SAVE_FRAM: return size == 0x2000 || size == 0x8000;
    case HDS_SAVE_FLASH: return pow2(size) && size >= 0x40000 && size <= 0x800000;
    case HDS_SAVE_AUTO: return 1;
    }
    return 0;
}

static const char *const kKindNames[5] = { "none", "eeprom", "flash", "fram", "auto" };

const char *hds_save_kind_name(int kind)
{
    return kind >= 0 && kind < 5 ? kKindNames[kind] : "?";
}

// Compares the n characters at s with a lower-case name (case ignored).
static int word_is(const char *s, u32 n, const char *name)
{
    u32 i;
    if (strlen(name) != n) return 0;
    for (i = 0; i < n; i++)
        if (lower((u8)s[i]) != name[i]) return 0;
    return 1;
}

static int kind_from(const char *s, u32 n)
{
    int k;
    for (k = 0; k < 5; k++)
        if (word_is(s, n, kKindNames[k])) return k;
    return -1;
}

int hds_save_kind_parse(const char *name)
{
    return name ? kind_from(name, (u32)strlen(name)) : -1;
}

static int size_from(const char *s, u32 n, u32 *size)
{
    u32 i = 0, v = 0, base = 10, mul = 1, digits = 0;
    if (n >= 2 && s[0] == '0' && lower((u8)s[1]) == 'x') { base = 16; i = 2; }
    for (; i < n; i++)
    {
        int ch = lower((u8)s[i]), d;
        if (ch >= '0' && ch <= '9') d = ch - '0';
        else if (base == 16 && ch >= 'a' && ch <= 'f') d = ch - 'a' + 10;
        else break;
        if (v > (0xFFFFFFFFu - (u32)d) / base) return -1;
        v = v * base + (u32)d;
        digits++;
    }
    if (!digits) return -1;
    if (i < n)
    {
        const char *t = s + i;
        u32 m = n - i;
        if (word_is(t, m, "k") || word_is(t, m, "kb")) mul = 1024;
        else if (word_is(t, m, "m") || word_is(t, m, "mb")) mul = 1024 * 1024;
        else return -1;
    }
    if (v > 0xFFFFFFFFu / mul) return -1;
    *size = v * mul;
    return 0;
}

int hds_save_size_parse(const char *text, u32 *size)
{
    return text ? size_from(text, (u32)strlen(text), size) : -1;
}

static int is_space(int ch) { return ch == ' ' || ch == '\t' || ch == '\r'; }

// One line [s, e): 0 blank / comment, 1 entry (code, kind, size), -1 malformed.
static int parse_line(const char *s, const char *e, char *code, int *kind, u32 *size)
{
    const char *w[3];
    u32 wn[3], n = 0, i;
    const char *hash = s;
    while (hash < e && *hash != '#') hash++;
    e = hash;
    while (s < e)
    {
        while (s < e && is_space((u8)*s)) s++;
        if (s >= e) break;
        if (n == 3) return -1;   // too many words
        w[n] = s;
        while (s < e && !is_space((u8)*s)) s++;
        wn[n] = (u32)(s - w[n]);
        n++;
    }
    if (n == 0) return 0;
    if (n < 2 || (wn[0] != 3 && wn[0] != 4)) return -1;
    for (i = 0; i < wn[0]; i++)
    {
        int ch = (u8)w[0][i];
        if (ch <= ' ' || ch >= 0x7F) return -1;
        code[i] = (char)ch;
    }
    code[wn[0]] = 0;
    if (wn[1] < 6 || !word_is(w[1], 5, "save=")) return -1;
    *kind = kind_from(w[1] + 5, wn[1] - 5);
    if (*kind < 0 || *kind == HDS_SAVE_AUTO) return -1;
    *size = 0;
    if (n == 3 && size_from(w[2], wn[2], size)) return -1;
    if (n == 2 && *kind != HDS_SAVE_NONE) return -1;
    if (!hds_save_kind_valid(*kind, *size)) return -1;
    return 1;
}

int hds_save_profile_find(const char *text, const char *gameCode, int *kind, u32 *size, int *badLine)
{
    int line = 0, found = 0;   // 0 none, 1 prefix match, 2 exact match
    if (badLine) *badLine = 0;
    if (!text || !gameCode) return 0;
    while (*text)
    {
        const char *e = text;
        char code[5];
        int k = 0, r;
        u32 sz = 0;
        while (*e && *e != '\n') e++;
        line++;
        r = parse_line(text, e, code, &k, &sz);
        if (r < 0 && badLine && !*badLine) *badLine = line;
        if (r > 0)
        {
            u32 len = (u32)strlen(code);
            int match = !strncmp(code, gameCode, len) ? (len == 4 ? 2 : 1) : 0;
            if (len == 4 && (strlen(gameCode) < 4)) match = 0;
            if (match > found)
            {
                found = match;
                *kind = k;
                *size = sz;
            }
        }
        text = *e ? e + 1 : e;
    }
    return found != 0;
}

int hds_save_choose(const char *profiles, const char *chip, u32 savSize, const char *gameCode, int *kind, u32 *size)
{
    static const u32 eeprom[3] = { 512, 0x2000, 0x10000 };
    u32 s;
    int i;
    *kind = HDS_SAVE_AUTO;
    *size = 0;
    if (hds_save_profile_find(profiles, gameCode, kind, size, 0)) return HDS_SAVE_FROM_PROFILE;
    if (hds_save_profile_find(chip, gameCode, kind, size, 0)) return HDS_SAVE_FROM_CHIP;
    for (i = 0; i < 3; i++)
        if (savSize >= eeprom[i] && savSize - eeprom[i] < 256)
        {
            *kind = HDS_SAVE_EEPROM;
            *size = eeprom[i];
            return HDS_SAVE_FROM_SIZE;
        }
    for (s = 0x8000; s <= 0x800000; s <<= 1)
        if (s != 0x10000 && savSize >= s && savSize - s < 256)
        {
            *kind = s == 0x8000 ? HDS_SAVE_FRAM : s == 0x20000 ? HDS_SAVE_EEPROM : HDS_SAVE_FLASH;
            *size = s;
            return HDS_SAVE_FROM_SIZE;
        }
    return HDS_SAVE_FROM_NOTHING;
}
