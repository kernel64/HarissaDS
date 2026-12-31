// HarissaDS - where the player's own files are (xb_files.h).
#include "xb_files.h"

#ifdef _XBOX
#include <xtl.h>
#else
#include <windows.h>
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../core/common/hds_log.h"

static char s_root[64] = "game:\\";
static char s_code[5];                                  // the game that runs ("": none, or a code that gets no folder)
static char s_new[HDS_GAMEDIR_SIZE];                    // its folder's name when it has none yet
static char s_dir[HDS_FILES_KINDS][MAX_PATH];           // its folders' names on the disk ("": none yet)
static const char *const s_base[HDS_FILES_KINDS] = { "saves", "states", "screenshots" };

static void fmt(char *out, int size, const char *a, const char *b, const char *c, const char *d)
{
    _snprintf(out, size - 1, "%s%s%s%s", a, b, c, d);
    out[size - 1] = 0;
}

static int is_dir(const char *path)
{
    DWORD a = GetFileAttributesA(path);
    return a != (DWORD)-1 && (a & FILE_ATTRIBUTE_DIRECTORY);
}

// A file's size, -1 when there is none.
static double file_size_of(const char *path)
{
    WIN32_FILE_ATTRIBUTE_DATA d;
    if (!GetFileAttributesExA(path, GetFileExInfoStandard, &d) || (d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) return -1;
    return d.nFileSizeHigh * 4294967296.0 + d.nFileSizeLow;
}

static int exists(const char *path) { return file_size_of(path) >= 0; }

static int make_dir(const char *path)
{
    if (is_dir(path)) return 1;
    CreateDirectoryA(path, NULL);
    return is_dir(path);
}

#define CHUNK 65536

// 1: both files have the same bytes.
static int same_file(const char *a, const char *b)
{
    FILE *f, *g;
    u8 *p;
    int ok = 0;
    if (file_size_of(a) < 0 || file_size_of(a) != file_size_of(b)) return 0;
    f = fopen(a, "rb");
    g = fopen(b, "rb");
    p = (u8 *)malloc(2 * CHUNK);
    if (f && g && p)
        for (;;)
        {
            size_t n = fread(p, 1, CHUNK, f), m = fread(p + CHUNK, 1, CHUNK, g);
            if (n != m || memcmp(p, p + CHUNK, n) || ferror(f) || ferror(g)) break;
            if (n < CHUNK) { ok = 1; break; }
        }
    free(p);
    if (f) fclose(f);
    if (g) fclose(g);
    return ok;
}

// Copies with the file's date and reads the copy back.
static int copy_file(const char *from, const char *to)
{
    WIN32_FILE_ATTRIBUTE_DATA d;
    FILE *f = fopen(from, "rb"), *g = f ? fopen(to, "wb") : 0;
    u8 *p = (u8 *)malloc(CHUNK);
    int ok = f && g && p;
    size_t n;
    while (ok && (n = fread(p, 1, CHUNK, f)) != 0)
        if (fwrite(p, 1, n, g) != n) ok = 0;
    if (f && ferror(f)) ok = 0;
    free(p);
    if (f) fclose(f);
    if (g && fclose(g)) ok = 0;
    if (ok) ok = same_file(from, to);
    if (ok && GetFileAttributesExA(from, GetFileExInfoStandard, &d))
    {
        HANDLE h = CreateFileA(to, GENERIC_WRITE, 0, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
        if (h != INVALID_HANDLE_VALUE)
        {
            SetFileTime(h, NULL, NULL, &d.ftLastWriteTime);
            CloseHandle(h);
        }
    }
    if (!ok && g) DeleteFileA(to);
    return ok;
}

// Moves a file over `to` (what matters there was set aside before). Whatever fails or is cut, `from` is whole or `to` is.
static int move_file(const char *from, const char *to)
{
    double n = file_size_of(from);
    if (n < 0) return 0;
    if (exists(to) && !DeleteFileA(to)) return 0;
    if (MoveFileA(from, to))
    {
        if (file_size_of(to) == n) return 1;
        MoveFileA(to, from);   // not found under its new name: back
        if (file_size_of(from) != n) HDS_ERROR("[files] %s moved to %s is not found there", from, to);
        return 0;
    }
    // some drives refuse to rename (issue #19)
    if (!copy_file(from, to)) return 0;
    if (DeleteFileA(from) && !exists(from)) return 1;
    DeleteFileA(to);   // two of them would not be told apart later
    return 0;
}

// Sets dir\name aside as dir\old\<stem>_N<ext>. 1: nothing is left there.
static int set_aside(const char *dir, const char *name)
{
    char path[XB_PATH], old[XB_PATH], num[16];
    const char *dot = strrchr(name, '.');
    char stem[64];
    int i;
    fmt(path, sizeof(path), dir, "\\", name, "");
    if (!exists(path)) return 1;
    fmt(old, sizeof(old), dir, "\\old", "", "");
    if (!dot || !make_dir(old)) return 0;
    _snprintf(stem, sizeof(stem) - 1, "%.*s", (int)(dot - name), name);
    stem[sizeof(stem) - 1] = 0;
    for (i = 1; i < 1000; i++)
    {
        _snprintf(num, sizeof(num) - 1, "_%d", i);
        num[sizeof(num) - 1] = 0;
        _snprintf(old, sizeof(old) - 1, "%s\\old\\%s%s%s", dir, stem, num, dot);
        old[sizeof(old) - 1] = 0;
        if (exists(old)) continue;
        if (!move_file(path, old)) return 0;
        HDS_WARN("[files] %s set aside as %s", path, old);
        return 1;
    }
    return 0;
}

// The game's folder of one kind: 1 with its name.
static int find_dir(int kind, const char *code, char *name, int size)
{
    char pat[XB_PATH];
    WIN32_FIND_DATAA fd;
    HANDLE h;
    int found = 0;
    fmt(pat, sizeof(pat), s_root, s_base[kind], "\\*", "");
    h = FindFirstFileA(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;
    do
    {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || !hds_gamedir_match(fd.cFileName, code)) continue;
        if (strlen(fd.cFileName) > 80) continue;   // (XB_PATH)
        fmt(name, size, fd.cFileName, "", "", "");
        found = 1;
    } while (!found && FindNextFileA(h, &fd));
    FindClose(h);
    return found;
}

// Finds or creates it. 0: it cannot be used.
static int need_dir(int kind, const char *code, const char *newName, char *name, int size)
{
    char path[XB_PATH];
    if (find_dir(kind, code, name, size)) return 1;
    fmt(path, sizeof(path), s_root, s_base[kind], "", "");
    if (!make_dir(path)) return 0;
    fmt(path, sizeof(path), s_root, s_base[kind], "\\", newName);
    if (!make_dir(path)) return 0;
    if (find_dir(kind, code, name, size)) return 1;   // the name the file system kept must be found at the next start
    RemoveDirectoryA(path);
    HDS_WARN("[files] %s: the folder is not listed under its name", path);
    return 0;
}

#define BATCH 64
static char s_list[BATCH][48];

// Up to BATCH files of the game still beside the folders.
static int list_old(int kind, const char *code)
{
    char pat[XB_PATH];
    WIN32_FIND_DATAA fd;
    HANDLE h;
    int n = 0;
    fmt(pat, sizeof(pat), s_root, s_base[kind], "\\*", "");
    h = FindFirstFileA(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;
    do
    {
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || !hds_gamedir_owns(kind, fd.cFileName, code)) continue;
        if (strlen(fd.cFileName) >= sizeof(s_list[0])) continue;
        strcpy(s_list[n++], fd.cFileName);
    } while (n < BATCH && FindNextFileA(h, &fd));
    FindClose(h);
    return n;
}

static int has_end(const char *name, const char *end)
{
    size_t n = strlen(name), e = strlen(end);
    return n > e && !_stricmp(name + n - e, end);
}

// The save and what goes with it. Files moved.
static int sort_save(const char *flat, const char *dir, const char *code)
{
    char from[XB_PATH], to[XB_PATH], chip[XB_PATH], name[16];
    int moved = 0, hasSave;
    fmt(name, sizeof(name), code, ".sav", "", "");
    fmt(from, sizeof(from), flat, "\\", name, "");
    fmt(to, sizeof(to), dir, "\\", name, "");
    fmt(chip, sizeof(chip), flat, "\\", code, ".chip");
    hasSave = exists(from);
    if (exists(chip))
    {
        // first a copy: until the save itself has moved, both are needed at the old place
        char chipTo[XB_PATH];
        fmt(chipTo, sizeof(chipTo), dir, "\\", code, ".chip");
        if ((hasSave || !exists(chipTo)) && !copy_file(chip, chipTo)) return 0;
    }
    if (hasSave)
    {
        char jnl[16];
        fmt(jnl, sizeof(jnl), code, ".jnl", "", "");
        // (a journal there would be taken for a newer save)
        if (!set_aside(dir, jnl) || (!same_file(from, to) && !set_aside(dir, name)) || !move_file(from, to)) return 0;
        moved++;
    }
    if (exists(chip) && DeleteFileA(chip)) moved++;
    fmt(from, sizeof(from), flat, "\\", code, ".bak");
    fmt(to, sizeof(to), dir, "\\", code, ".bak");
    if (exists(from) && move_file(from, to)) moved++;
    return moved;
}

// One game's files of one kind into its folder. Files moved.
static int sort_kind(int kind, const char *code, const char *newName)
{
    char flat[XB_PATH], dir[XB_PATH], from[XB_PATH], to[XB_PATH], name[MAX_PATH];
    int total = 0, n, i, moved;
    n = list_old(kind, code);
    if (!n) return 0;
    fmt(flat, sizeof(flat), s_root, s_base[kind], "", "");
    if (!need_dir(kind, code, newName, name, sizeof(name)))
    {
        HDS_WARN("[files] no folder for %s in %s: its files stay there", code, flat);
        return 0;
    }
    fmt(dir, sizeof(dir), flat, "\\", name, "");
    if (kind == HDS_FILES_SAVES) total = sort_save(flat, dir, code);
    else
        for (; n; n = list_old(kind, code))
        {
            for (i = moved = 0; i < n; i++)
            {
                fmt(from, sizeof(from), flat, "\\", s_list[i], "");
                fmt(to, sizeof(to), dir, "\\", s_list[i], "");
                // (a preview is only a picture of its state)
                if (!has_end(s_list[i], ".thm") && !same_file(from, to) && !set_aside(dir, s_list[i])) continue;
                moved += move_file(from, to);
            }
            total += moved;
            if (moved < n) break;   // the rest stays, and is used where it is
        }
    n = list_old(kind, code);
    HDS_INFO("[files] %s: %d files moved%s", dir, total, n ? ", others could not be" : "");
    return total;
}

void xb_files_root(const char *root)
{
    fmt(s_root, sizeof(s_root), root, "", "", "");
    s_code[0] = 0;
}

void xb_files_log(char *out, int size)
{
    char dir[XB_PATH];
    fmt(dir, sizeof(dir), s_root, "logs", "", "");
    fmt(out, size, s_root, make_dir(dir) ? "logs\\" : "", "harissads.log", "");
}

void xb_files_tidy(void)
{
    static const struct { const char *name, *dir; } old[] = {
        { "harissads_settings.ini", "system" }, { "harissads_controls.ini", "system" }, { "harissads_shaders.bin", "system" },
        { "harissads_mic.xex", "system" }, { "default_previous.xex", "system" },   // (written beside default.xex by the updater)
        { "harissads_trace.txt", "logs" }, { "mic_capture.wav", "logs" },
    };
    char from[XB_PATH], to[XB_PATH], dir[XB_PATH];
    int i;
    for (i = 0; i < (int)(sizeof(old) / sizeof(old[0])); i++)
    {
        fmt(from, sizeof(from), s_root, old[i].name, "", "");
        if (!exists(from)) continue;
        fmt(dir, sizeof(dir), s_root, old[i].dir, "", "");
        fmt(to, sizeof(to), dir, "\\", old[i].name, "");
        if (make_dir(dir) && move_file(from, to)) HDS_INFO("[files] %s moved to %s", from, dir);
        else HDS_WARN("[files] %s cannot be moved to %s: used where it is", from, dir);
    }
    // the last log of an older version (each start wrote a new one)
    fmt(from, sizeof(from), s_root, "harissads.log", "", "");
    fmt(to, sizeof(to), s_root, "logs\\harissads.log", "", "");
    if (exists(from) && exists(to)) DeleteFileA(from);
}

void xb_files_system(const char *name, char *out, int size)
{
    char dir[XB_PATH];
    fmt(out, size, s_root, name, "", "");
    if (exists(out)) return;
    fmt(dir, sizeof(dir), s_root, "system", "", "");
    if (make_dir(dir)) fmt(out, size, dir, "\\", name, "");
}

void xb_files_game(const char *code, const char *dirName)
{
    int k;
    s_code[0] = 0;
    memset(s_dir, 0, sizeof(s_dir));
    if (!hds_gamedir_code_ok(code)) return;
    memcpy(s_code, code, 4);
    s_code[4] = 0;
    fmt(s_new, sizeof(s_new), dirName, "", "", "");
    for (k = 0; k < HDS_FILES_KINDS; k++)
    {
        sort_kind(k, s_code, s_new);
        find_dir(k, s_code, s_dir[k], sizeof(s_dir[k]));
    }
}

void xb_files_path(int kind, const char *file, int write, char *out, int size)
{
    char flat[XB_PATH];
    fmt(flat, sizeof(flat), s_root, s_base[kind], "", "");
    fmt(out, size, flat, "\\", file, "");
    if (!s_code[0] || exists(out))   // still at its old place: this one is used
    {
        if (write) make_dir(flat);
        return;
    }
    if (kind == HDS_FILES_SAVES)
    {
        // a save's files stay together
        char sav[XB_PATH];
        fmt(sav, sizeof(sav), flat, "\\", s_code, ".sav");
        if (exists(sav)) return;
    }
    if (!s_dir[kind][0])
    {
        if (!write) return;   // nothing there yet, at either place
        if (!need_dir(kind, s_code, s_new, s_dir[kind], sizeof(s_dir[kind])))
        {
            s_dir[kind][0] = 0;
            return;
        }
    }
    _snprintf(out, size - 1, "%s\\%s\\%s", flat, s_dir[kind], file);
    out[size - 1] = 0;
}

int xb_files_sort(const XbFilesGame *g, int n, void (*progress)(int done, int total))
{
    int k, i, moved = 0;
    u8 *todo = (u8 *)malloc((size_t)(n > 0 ? n : 1));
    if (!todo) return 0;
    for (k = 0; k < HDS_FILES_KINDS; k++)
    {
        char pat[XB_PATH];
        WIN32_FIND_DATAA fd;
        HANDLE h;
        int total = 0, done = 0;
        memset(todo, 0, (size_t)n);
        fmt(pat, sizeof(pat), s_root, s_base[k], "\\*", "");
        h = FindFirstFileA(pat, &fd);
        if (h == INVALID_HANDLE_VALUE) continue;
        do
        {
            if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || strlen(fd.cFileName) < 5) continue;
            for (i = 0; i < n; i++)
            {
                if (_strnicmp(fd.cFileName, g[i].code, 4) || !hds_gamedir_code_ok(g[i].code)) continue;
                if (hds_gamedir_owns(k, fd.cFileName, g[i].code)) todo[i] |= 1;
                // a cut write, or what 0.2.0 left on FAT32: repaired when the game starts (main.cpp save_setup), moved then
                else if (k == HDS_FILES_SAVES && (has_end(fd.cFileName, ".jnl") || has_end(fd.cFileName, ".new"))) todo[i] |= 2;
                break;   // (a second ROM of the same code shares the files)
            }
        } while (FindNextFileA(h, &fd));
        FindClose(h);
        for (i = 0; i < n; i++) total += todo[i] == 1;
        for (i = 0; i < n; i++)
        {
            if (todo[i] != 1) continue;
            moved += sort_kind(k, g[i].code, g[i].dirName);
            if (progress) progress(++done, total);
        }
    }
    free(todo);
    return moved;
}
