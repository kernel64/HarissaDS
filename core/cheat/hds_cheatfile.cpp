// HarissaDS - cheat files (see hds_cheatfile.h).
#include "hds_cheatfile.h"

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
    static const char *const textExt[] = { ".txt", ".cht", 0 };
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

int hds_cheat_parse(const char *text, HdsArdsList *all, HdsCheat *out, int max)
{
    int n = 0;
    if ((u8)text[0] == 0xEF && (u8)text[1] == 0xBB && (u8)text[2] == 0xBF) text += 3;
    while (*text)
    {
        char line[160];
        int k = 0, before = all->count;
        while (*text && *text != '\n' && *text != '\r')
        {
            if (k < (int)sizeof(line) - 1) line[k++] = *text;
            text++;
        }
        if (*text) text++;
        line[k] = 0;
        hds_ards_parse(all, line);
        if (all->count > before)
        {
            if (!n || out[n - 1].first + out[n - 1].count != before)
            {
                // codes without a name line before them
                if (n == max) break;
                memset(&out[n], 0, sizeof(out[0]));
                out[n].first = before;
                n++;
            }
            out[n - 1].count += all->count - before;
        }
        else
        {
            // a name: trimmed of spaces, brackets and comment marks
            const char *b = line;
            while (*b == ' ' || *b == '\t' || *b == '[' || *b == '#' || *b == ';') b++;
            k = (int)strlen(b);
            while (k > 0 && (b[k - 1] == ' ' || b[k - 1] == '\t' || b[k - 1] == ']')) k--;
            if (!k) continue;
            if (n && !out[n - 1].count) n--;   // a name without codes: replaced
            if (n == max) break;
            memset(&out[n], 0, sizeof(out[0]));
            if (k > HDS_CHEAT_NAME - 1) k = HDS_CHEAT_NAME - 1;
            memcpy(out[n].name, b, (size_t)k);
            out[n].first = all->count;
            n++;
        }
    }
    if (n && !out[n - 1].count) n--;
    return n;
}
