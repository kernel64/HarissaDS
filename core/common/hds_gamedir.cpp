// HarissaDS - the folder of one game (hds_gamedir.h).
#include "hds_gamedir.h"

#include <string.h>

#include "hds_endian.h"

static int alnum(int c)
{
    return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
}

static int lower(int c)
{
    return c >= 'A' && c <= 'Z' ? c + 32 : c;
}

int hds_gamedir_code_ok(const char *code)
{
    int i;
    for (i = 0; i < 4; i++)
        if (!((code[i] >= 'A' && code[i] <= 'Z') || (code[i] >= '0' && code[i] <= '9'))) return 0;
    return 1;
}

// One UTF-16 unit as ASCII (0: nothing kept)
static char fold(u32 c)
{
    // C0h-FFh without their accents
    static const char latin[] = "AAAAAAACEEEEIIIIDNOOOOOxOUUUUYTsaaaaaaaceeeeiiiidnooooo/ouuuuyty";
    if (c >= 0xC0 && c <= 0xFF) return c == 0xD7 || c == 0xF7 ? ' ' : latin[c - 0xC0];
    if (c == 0x2019) return '\'';
    if (c >= 0x2010 && c <= 0x2015) return '-';
    if (c >= 0x80) return 0;   // (TM, (R), kana...)
    if (alnum((int)c) || c == '\'' || c == '&' || c == '!' || c == '-' || c == '_') return (char)c;
    return c == '.' ? 0 : ' ';
}

// Appends one character, spaces never first nor doubled.
static int put(char *s, int n, int max, char c)
{
    if (!c || n >= max || (c == ' ' && (!n || s[n - 1] == ' '))) return n;
    s[n] = c;
    return n + 1;
}

void hds_gamedir_name(const u8 *rom, u32 size, char out[HDS_GAMEDIR_SIZE])
{
    enum { ROOM = HDS_GAMEDIR_SIZE - 1 - 7 };   // " (CODE)"
    char s[128];
    u32 off = size >= 0x6C ? hds_load_le32(rom + 0x68) : 0;
    int n = 0, i, any = 0;
    if (off && off < size && size - off >= 0x440)
    {
        // the English title: its last line is the publisher (GBATEK "DS Cartridge Icon/Title")
        const u8 *t = rom + off + 0x340;
        int end = 0, last = -1;
        while (end < 128 && hds_load_le16(t + end * 2)) end++;
        while (end && hds_load_le16(t + (end - 1) * 2) == 0x0A) end--;
        for (i = 0; i < end; i++)
            if (hds_load_le16(t + i * 2) == 0x0A) last = i;
        if (last > 0) end = last;
        for (i = 0; i < end; i++) n = put(s, n, (int)sizeof(s) - 1, fold(hds_load_le16(t + i * 2)));
    }
    for (i = 0; i < n; i++) any |= alnum(s[i]);
    if (!any)   // no banner, or a title without Latin letters: the header's
        for (n = 0, i = 0; i < 12 && size >= 12 && rom[i]; i++) n = put(s, n, (int)sizeof(s) - 1, fold(rom[i]));
    if (n > ROOM)
    {
        // cut between two words when that leaves enough of it
        i = ROOM;
        while (i > 0 && s[i] != ' ') i--;
        n = i >= ROOM / 2 ? i : ROOM;
    }
    while (n && (s[n - 1] == ' ' || s[n - 1] == '-')) n--;
    memcpy(out, s, (size_t)n);
    if (n) out[n++] = ' ';
    out[n++] = '(';
    for (i = 0; i < 4; i++) out[n++] = size >= 16 && alnum(rom[12 + i]) ? (char)rom[12 + i] : '_';
    out[n++] = ')';
    out[n] = 0;
}

int hds_gamedir_match(const char *dir, const char *code)
{
    size_t n = strlen(dir);
    int i;
    if (n < 6 || dir[n - 6] != '(' || dir[n - 1] != ')') return 0;
    for (i = 0; i < 4; i++)
        if (lower(dir[n - 5 + i]) != lower(code[i])) return 0;
    return 1;
}

static int same(const char *a, const char *b)
{
    while (*a && lower(*a) == lower(*b)) a++, b++;
    return !*a && !*b;
}

int hds_gamedir_owns(int kind, const char *file, const char *code)
{
    int i;
    for (i = 0; i < 4; i++)
        if (!file[i] || lower(file[i]) != lower(code[i])) return 0;
    file += 4;
    if (kind == HDS_FILES_SAVES) return same(file, ".sav") || same(file, ".chip") || same(file, ".bak");
    if (*file++ != '_') return 0;
    if (kind == HDS_FILES_SHOTS)
    {
        size_t n = strlen(file);
        return n > 4 && same(file + n - 4, ".png");
    }
    if (*file < '0' || *file > '9') return 0;
    while (*file >= '0' && *file <= '9') file++;
    return same(file, ".hds") || same(file, ".thm");
}
