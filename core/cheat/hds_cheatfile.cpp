// HarissaDS - cheat files (see hds_cheatfile.h).
#include "hds_cheatfile.h"

#include <stdlib.h>
#include <string.h>

static int lower(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }

static int same(const char *a, int an, const char *b, int bn)
{
    int i;
    if (an != bn) return 0;
    for (i = 0; i < an; i++)
        if (lower((u8)a[i]) != lower((u8)b[i])) return 0;
    return 1;
}

// The length of `s` without the extensions of `ext` (a zero-terminated list), however many there are.
static int strip(const char *s, const char *const *ext)
{
    int n = (int)strlen(s), i, again = 1;
    while (again)
    {
        again = 0;
        for (i = 0; ext[i]; i++)
        {
            int e = (int)strlen(ext[i]);
            if (n > e && same(s + n - e, e, ext[i], e)) { n -= e; again = 1; }
        }
    }
    return n;
}

// Letters and digits only, lower case, without (...) and [...] groups. Bytes past 7Fh are kept.
static int plain(const char *s, int n, char *out, int size)
{
    int i, k = 0, depth = 0;
    for (i = 0; i < n; i++)
    {
        int c = lower((u8)s[i]);
        if (c == '(' || c == '[') depth++;
        else if (c == ')' || c == ']') { if (depth) depth--; }
        else if (!depth && k < size && ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c >= 0x80)) out[k++] = (char)c;
    }
    return k;
}

int hds_cheat_file_rank(const char *name, const char *gameCode, const char *romFile)
{
    static const char *const textExt[] = { ".txt", ".cht", ".dct", ".mch", 0 };
    static const char *const romExt[] = { ".nds", ".zip", ".srl", 0 };
    int n, rn, a, b;
    char pa[256], pb[256];
    if (!name) return 0;
    n = strip(name, textExt);
    if (gameCode && strlen(gameCode) == 4 && same(name, n, gameCode, 4)) return same(name + n, (int)strlen(name + n), ".txt", 4) ? 4 : 3;
    if (!romFile) return 0;
    rn = strip(romFile, romExt);
    if (same(name, n, romFile, rn) || same(name, n, romFile, (int)strlen(romFile))) return 2;
    n = strip(name, romExt) < n ? strip(name, romExt) : n;
    a = plain(name, n, pa, (int)sizeof(pa));
    b = plain(romFile, rn, pb, (int)sizeof(pb));
    return a && a == b && !memcmp(pa, pb, (size_t)a) ? 1 : 0;
}

static u32 utf16(const u8 *p, int be) { return be ? (u32)p[0] << 8 | p[1] : (u32)p[1] << 8 | p[0]; }

char *hds_cheat_text(const u8 *data, u32 n)
{
    int be = n >= 2 && data[0] == 0xFE && data[1] == 0xFF;
    char *out, *o;
    u32 i;
    if (!be && !(n >= 2 && data[0] == 0xFF && data[1] == 0xFE))
    {
        u32 skip = n >= 3 && data[0] == 0xEF && data[1] == 0xBB && data[2] == 0xBF ? 3 : 0;
        if (!(out = (char *)malloc(n - skip + 1))) return 0;
        memcpy(out, data + skip, n - skip);
        out[n - skip] = 0;
        return out;
    }
    // at most three bytes a unit (a surrogate pair: four for two)
    if (!(out = (char *)malloc(n / 2 * 3 + 1))) return 0;
    o = out;
    for (i = 2; i + 1 < n; i += 2)
    {
        u32 c = utf16(data + i, be);
        if (c >= 0xD800 && c < 0xDC00 && i + 3 < n)
        {
            u32 d = utf16(data + i + 2, be);
            if (d >= 0xDC00 && d < 0xE000)
            {
                c = 0x10000 + ((c - 0xD800) << 10) + (d - 0xDC00);
                i += 2;
            }
        }
        if (!c) continue;
        if (c < 0x80) *o++ = (char)c;
        else if (c < 0x800)
        {
            *o++ = (char)(0xC0 | c >> 6);
            *o++ = (char)(0x80 | (c & 63));
        }
        else if (c < 0x10000)
        {
            *o++ = (char)(0xE0 | c >> 12);
            *o++ = (char)(0x80 | (c >> 6 & 63));
            *o++ = (char)(0x80 | (c & 63));
        }
        else
        {
            *o++ = (char)(0xF0 | c >> 18);
            *o++ = (char)(0x80 | (c >> 12 & 63));
            *o++ = (char)(0x80 | (c >> 6 & 63));
            *o++ = (char)(0x80 | (c & 63));
        }
    }
    *o = 0;
    return out;
}

// A DeSmuME cheat line, "AR 1 XXXXXXXXYYYYYYYY,XXXXXXXXYYYYYYYY ;name": its codes are appended and *name
// points at the name (in `line`). 0 when it is not one, or when a code in it is damaged.
static int dct_line(char *line, HdsArdsList *all, char **name, int *on)
{
    char *semi, *p;
    int added;
    if (lower((u8)line[0]) != 'a' || lower((u8)line[1]) != 'r' || line[2] != ' ' || line[3] < '0' || line[3] > '9' || line[4] != ' ') return 0;
    semi = strchr(line, ';');
    if (semi) *semi = 0;
    for (p = line + 5; *p; p++)
        if (*p == ',') *p = ' ';
    added = hds_ards_parse(all, line + 5);
    if (semi) *semi = ';';
    *name = semi ? semi + 1 : line + strlen(line);
    *on = line[3] != '0';
    return added;
}

static void set_name(HdsCheat *c, const char *s)
{
    size_t k = strlen(s);
    if (k > HDS_CHEAT_NAME - 1)
    {
        k = HDS_CHEAT_NAME - 1;
        while (k && ((u8)s[k] & 0xC0) == 0x80) k--;   // not in the middle of a UTF-8 character
    }
    memcpy(c->name, s, k);
    c->name[k] = 0;
}

// A RetroArch cheat file's line: "cheats = 340" (*index -1), or "cheat12_desc = "Infinite lives"" (*index 12,
// *key "desc", *value without its quotes, both in `line`). 0 when it is not one.
static int cht_line(char *line, int *index, const char **key, char **value)
{
    char *p = line, *e;
    int n = 0;
    while (*p == ' ' || *p == '\t') p++;
    if (strncmp(p, "cheat", 5)) return 0;
    p += 5;
    *index = -1;
    *key = p;
    if (*p >= '0' && *p <= '9')
    {
        while (*p >= '0' && *p <= '9' && n < 100000) n = n * 10 + (*p++ - '0');
        if (*p != '_') return 0;
        *index = n;
        *key = ++p;
        while ((*p >= 'a' && *p <= 'z') || *p == '_') p++;
    }
    else if (*p == 's') p++;
    else return 0;
    e = p;
    while (*p == ' ' || *p == '\t') p++;
    if (*p != '=') return 0;
    *e = 0;
    p++;
    while (*p == ' ' || *p == '\t') p++;
    if (*p == '"')
    {
        char *q = strrchr(++p, '"');
        if (q) *q = 0;
    }
    *value = p;
    return 1;
}

int hds_cheat_parse(const char *text, HdsArdsList *all, HdsCheat *out, int max)
{
    int n = 0, cht = -1, mch = 0;   // RetroArch: the cheat being read; melonDS: the last name came from a CODE line
    if ((u8)text[0] == 0xEF && (u8)text[1] == 0xBB && (u8)text[2] == 0xBF) text += 3;
    while (*text)
    {
        static char line[16384];   // (a whole cheat on one line)
        char *name = 0, *value;
        const char *key;
        int k = 0, before = all->count, on = 1, index;
        while (*text && *text != '\n' && *text != '\r')
        {
            if (k < (int)sizeof(line) - 1) line[k++] = *text;
            text++;
        }
        if (*text) text++;
        line[k] = 0;
        if (cht_line(line, &index, &key, &value))
        {
            if (index < 0) continue;
            if (index != cht)
            {
                // the keys of a cheat come together, in any order
                if (n && !out[n - 1].count) n--;
                if (n == max) break;
                memset(&out[n], 0, sizeof(out[0]));
                out[n].first = all->count;
                out[n].on = 1;
                n++;
                cht = index;
            }
            if (!strcmp(key, "desc")) set_name(&out[n - 1], value);
            else if (!strcmp(key, "enable")) out[n - 1].on = lower((u8)value[0]) == 't' || value[0] == '1';
            else if (!strcmp(key, "code"))
            {
                char *p;
                for (p = value; *p; p++)
                    if (*p == '+') *p = ' ';
                out[n - 1].count += hds_ards_parse(all, value);
            }
            continue;
        }
        if (!line[0]) continue;   // (also the \n of a \r\n)
        cht = -1;
        if (dct_line(line, all, &name, &on))
        {
            // its own name comes with it
            if (n && !out[n - 1].count) n--;
            if (n == max) break;
            memset(&out[n], 0, sizeof(out[0]));
            while (*name == ' ') name++;
            set_name(&out[n], name);
            out[n].on = on;
            out[n].first = before;
            out[n].count = all->count - before;
            n++;
            continue;
        }
        hds_ards_parse(all, line);
        if (all->count > before)
        {
            if (!n || out[n - 1].first + out[n - 1].count != before)
            {
                // codes without a name line before them
                if (n == max) break;
                memset(&out[n], 0, sizeof(out[0]));
                out[n].first = before;
                out[n].on = 1;
                n++;
            }
            out[n - 1].count += all->count - before;
        }
        else
        {
            // a name: trimmed of spaces, brackets and comment marks
            char *b = line;
            if (mch && !strncmp(b, "DESC ", 5)) continue;   // the text under a melonDS name
            mch = !strncmp(b, "CODE ", 5) && (b[5] == '0' || b[5] == '1') && b[6] == ' ';
            if (mch)
            {
                on = b[5] == '1';
                b += 7;
            }
            while (*b == ' ' || *b == '\t' || *b == '[' || *b == '#' || *b == ';') b++;
            k = (int)strlen(b);
            while (k > 0 && (b[k - 1] == ' ' || b[k - 1] == '\t' || b[k - 1] == ']')) k--;
            if (!k) continue;
            if (n && !out[n - 1].count) n--;   // a name without codes: replaced
            if (n == max) break;
            memset(&out[n], 0, sizeof(out[0]));
            b[k] = 0;
            set_name(&out[n], b);
            out[n].on = on;
            out[n].first = all->count;
            n++;
        }
    }
    if (n && !out[n - 1].count) n--;
    return n;
}
