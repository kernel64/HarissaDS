// HarissaDS - Xbox 360 front end.
//
// Start: a ROM browser over game:\roms\ (.nds, .zip), each game with its
// banner title and icon. In a game: both screens on the TV, sound through
// XAudio2, the pad mapped to the DS keys, the right stick moving a stylus
// cursor on the bottom screen (the right trigger touches), the right stick click
// held = sound into the microphone, the left stick click toggling fast forward, the
// menu's "Lid" closing / opening the DS; BACK opens the menu (save / load states with
// previews, layout, statistics, timing, cheats, auto state, controls, reset, games
// list, quit; Y in the games list shows the controls). BACK + START quits at once.
// The menu's choices are kept in game:\system\harissads_settings.ini (settings=0 in
// harissads.ini: not read nor written; never in runs with frames= or trace=). Auto
// state (default on): a state in slot 0 when leaving a game, offered at its next start. The BIOS and firmware dumps come from game:\bios\
// (bios9.bin, bios7.bin, firmware.bin); without the two BIOS dumps the built-in BIOS runs the games
// (direct boot only; a cartridge dump with an encrypted secure area then needs bios7.bin alone, for
// its KEY1 table). Updates (xb_update.h): at start the games list asks GitHub for a newer release
// and offers to install it (Settings "Check for updates"; ini updatecheck=, updaterepo=, updatedry=).
//
// ini keys (game:\harissads.ini): rom=NAME (start that game directly, for
// unattended tests), boot=bios|direct, layout=0 (stacked) | 1 (side by side)
// | 2 (top large) ... 6 (top screen only) | 7 (bottom screen only), frames=N (quit after N frames), input=FILE (scripted pad: the hdstest --input /
// mdsoracle format, "FRAME[-LAST] KEY[+KEY] [touch X,Y]" per line, frames from the game's first;
// replaces the pad while loaded, BACK still opens the menu; a name in game:\ or a full path),
// unittests=1, perf=1 (log
// the speed every 60 frames), savesize=BYTES, audioms=N, audiostretch=1|0 (below full
// speed: the sound stretched with its pitch kept, default; 0: played slower), vsync=1|0|2 (pictures
// change between two TV refreshes while the game holds full speed, default; 0 never: torn pictures
// when the screen scrolls; 2 always, even when that slows the game; perf=1 counts them in "[swap]" lines), jit=1|0 (recompiler, default on),
// trace=1 (per-frame hashes to game:\logs\harissads_trace.txt), gxthread=1|0 (3D on its own
// hardware thread, default on), gxcpu=N (that thread, default 2), gxthreads=1-3 (rasterizer
// threads, default 3, same results; helpers on gxcpub=, default 5, gxcpuc=, default 3), gx2dthread=1|0 (2D engine B
// on its own hardware thread, default on), gx2dthreada=1|0 (engine A's software lines there too, default on),
// gx2dcpu=N (that thread, default 1), gxgeomthread=0|1
// (3D geometry commands on their own hardware thread, default on), gxgeomcpu=N (default 4), jitopts=MASK,
// prof=1 (section profiler: a "[prof]" line every 60 frames, core/common/hds_prof.h; prof=2 with
// the detail sections; prof=3 with the finer 2D / scheduler sections and a "[prof] jit" line),
// bench2d=N (2D micro-benchmark after frame N, "[bench2d]" lines), bench2druns=R (default 20),
// benchspu=N (sound micro-benchmark after frame N, "[benchspu]" line), benchspuruns=R (default 20),
// spucheck=1 (with spufast=1: the sound cache checked every frame, "[spucheck]" lines),
// gxbench=N (3D rasterizer micro-benchmark of frame N on 1-3 threads, "[gxbench]" line), gxbenchruns=R (default 10),
// compose2d=0|1 (2D compositing per pixel / a layer at a time; same results), longidle=1|0 (one
// slice to the next event while both CPUs are halted; same results), fastslice=1|0 (the JIT's
// common slice end without a call; same results), gxfifofast=1|0 (DMA words to the geometry FIFO
// without a call in the common case; same results), spufast=1|0 (sound: cached mixer and per-format
// channel loops, 0 the reference path; same results; the Nov 22 console divergence was not
// reproduced in 15 runs on 2026-11-24). Exactness diagnostics: poison=0-4 (+ poisonseed=)
// fills new allocations (1 zeros, 2 FF, 3 CD, 4 random), bigphys=0 puts the guest memories on the
// heap instead of XPhysicalAlloc (default; bigphys=1 for physical memory, bigguard=1 adds 64 KB of a
// checked pattern around each block, 2 a random one: "[mem]" in the log), jitlayout=SEED moves the generated code around.
// gpu2d=1|0 (the 2D engines on the GPU, default 1:
// xb_gpu2d.h; frames it does not cover stay in software), gpu2dcheck=1 (the GPU path on, and every GPU
// frame read back and compared with the software render, which then runs too: "[gpu2dcheck]" lines),
// gpu2dlog=1 (why frames went to software: "[gpu2d]" lines), gpu2ddump=N (with gpu2dcheck: the
// passes' layers of the first N differing frames as gpu2d_f*.rgba files next to the log),
// gpu2dfullupload=1 (diagnostic: no GPU upload cache), gpu3d=1|0 (the 3D layer on the GPU, default 1
// since 2026-12-04: its exact mode, results unchanged; 0 software 3D). Shader microcode cache:
// game:\system\harissads_shaders.bin (cache:\ when game:\ is read-only).
// Saves, states and screenshots: one folder per game, "<Game Name> (<GAMECODE>)", and the files of versions up to 0.2.0
// moved there (xb_files.h). Saves: <GAMECODE>.sav (+ .chip for an auto-detected chip, .jnl while it is written); per-game
// overrides in game:\saves\profiles.txt ("GAMECODE save=TYPE SIZE").
//
// Controls (core/common/hds_padmap.h; the menu's Controls screen, Y in the games list): every DS key and
// player action on one or two pad controls or BACK chords, turbo, the stylus stick and speed, four tap points;
// every game's profile game:\system\harissads_controls.ini, a game's own game:\config\<GAMECODE>.ini (profile=game,
// gbaslot=rumble: the Rumble Pak in the GBA slot drives the pad's motors; ini gbaslot= in scripted runs).
// Default chords with BACK: RB / LB quick save / load, RT swap screens, LT layout, Y screenshot
// (game:\screenshots\<game>\), X rewind (held), A pause, B frame advance, D-pad down slow motion, D-pad up lid, START quit.
// Screen (xb_screen.h, Settings): filter (sharp, smooth, sharp-bilinear, xBR) and, over it, an effect (scanlines, LCD
// grid; settings file filter= / effect=, the old filter=4 / 5 read as sharp pixels with that effect), DS colours,
// LCD ghosting (Auto: flickering pixels only, for Mario Kart DS; or Off / All pixels / Flickering pixels), gap, whole-number scale, swapped screens; "High-resolution 3D" (at once, ini gpu3dscale=2):
// the approximate GPU 3D mode at 2x with engine A composited at 512 x 384. Rewind (Settings, off by default):
// a state every rewindframes= (6) frames in rewindmb= (48) MB. Audio interpolation (Settings, ini audiointerp=
// 0|1|2): speaker output only. Microphone (Settings): noise, or a clip game:\mic\<GAMECODE>.wav / game:\mic.wav
// (ini micwav=FILE).
//
// Never OutputDebugString (about 9 ms a line on the console): the log goes to
// game:\harissads.log only.
#include <xtl.h>
#include <xgraphics.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../core/cheat/hds_ards.h"
#include "../../core/cart/hds_save_journal.h"
#include "../../core/cheat/hds_cheatfile.h"
#include "../../core/common/hds_frameskip.h"
#include "../../core/common/hds_endian.h"
#include "../../core/common/hds_hash.h"
#include "../../core/common/hds_input_script.h"
#include "../../core/common/hds_padmap.h"
#include "../../core/common/hds_rewind.h"
#include "../../core/common/hds_wav.h"
#include "../host/png_write.h"
#include "../../core/common/hds_log.h"
#include "../../core/common/hds_prof.h"
#include "../../core/common/hds_version.h"
#include "../../core/ds/hds_gx.h"
#include "../../core/ds/hds_ds.h"
#include "../../core/ds/hds_spu.h"
#include "../../core/ds/hds_state.h"
#include "../../core/ds/hds_save.h"
#include "../../core/common/hds_thread.h"
#include "../../core/ds/hds_jit_lockstep.h"
#include "../../core/file/hds_zip.h"
#ifdef HDS_TEST_BUILD
#include "../../tests/unit/unit_tests.h"
#endif
#include "../../core/jit/hds_jit.h"
#include "../../core/common/hds_mem.h"
#include "xb_audio.h"
#include "xb_mic.h"
#include "xb_lan.h"
#include "xb_codemem.h"
#include "xb_gpu2d.h"
#include "xb_gpu3d.h"
#include "xb_screen.h"
#include "xb_shcache.h"
#include "xb_ui.h"
#include "xb_lang.h"
#include "xb_log.h"
#include "xb_files.h"
#include "xb_art.h"
#include "xb_menu.h"
#include "xb_update.h"
#include "xb_net.h"

static void log_mem(const char *name, const void *p)
{
    MEMORY_BASIC_INFORMATION mbi;
    memset(&mbi, 0, sizeof(mbi));
    if (p && VirtualQuery(p, &mbi, sizeof(mbi)))
        HDS_INFO("[mem] %-9s %p: region %p + %u KB, allocation %p, protect %08x / %08x, state %08x, type %08x", name, p, mbi.BaseAddress,
                 (unsigned)(mbi.RegionSize >> 10), mbi.AllocationBase, (unsigned)mbi.Protect, (unsigned)mbi.AllocationProtect, (unsigned)mbi.State, (unsigned)mbi.Type);
    else HDS_INFO("[mem] %-9s %p: VirtualQuery failed", name, p);
}

int hds_ds_set_save(HdsDs *ds, u32 size, const u8 *data, u32 dataSize);

static IDirect3DDevice9 *s_dev = 0;
static HdsArdsList *s_cheats = 0;
static HdsInputScript s_script;   // ini input=: scripted pad (count 0: the real pad)

// ---------------------------------------------------------------------------
// ini

static char s_ini[4096];

static void ini_load(const char *path)
{
    FILE *f = fopen(path, "rb");
    size_t n = 0;
    if (f)
    {
        n = fread(s_ini, 1, sizeof(s_ini) - 1, f);
        fclose(f);
    }
    s_ini[n] = 0;
}

static int ini_str_in(const char *buf, const char *key, char *out, int size)
{
    const char *p = buf;
    size_t kl = strlen(key);
    while (*p)
    {
        while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
        if (!strncmp(p, key, kl) && p[kl] == '=')
        {
            int i = 0;
            p += kl + 1;
            while (*p && *p != '\r' && *p != '\n' && i < size - 1) out[i++] = *p++;
            while (i > 0 && (out[i - 1] == ' ' || out[i - 1] == '\t')) i--;
            out[i] = 0;
            return 1;
        }
        while (*p && *p != '\n') p++;
    }
    out[0] = 0;
    return 0;
}

static int ini_str(const char *key, char *out, int size) { return ini_str_in(s_ini, key, out, size); }

static int ini_int(const char *key, int def)
{
    char v[32];
    return ini_str(key, v, sizeof(v)) ? (int)strtol(v, 0, 0) : def;
}

static u8 *load_file(const char *path, u32 *size)
{
    FILE *f = fopen(path, "rb");
    long n;
    u8 *p;
    if (!f) return 0;
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (n <= 0) { fclose(f); return 0; }
    p = (u8 *)malloc((size_t)n);
    if (p && fread(p, 1, (size_t)n, f) != (size_t)n) { free(p); p = 0; }
    fclose(f);
    *size = (u32)n;
    return p;
}

// A text file as a zero-terminated string (malloc'd), or NULL.
static char *load_text(const char *path)
{
    u32 n = 0;
    char *text = (char *)load_file(path, &n), *t;
    if (!text) return 0;
    t = (char *)realloc(text, n + 1);
    if (!t) { free(text); return 0; }
    t[n] = 0;
    return t;
}

static int has_ext(const char *name, const char *ext)
{
    size_t n = strlen(name), e = strlen(ext);
    return n > e && !_stricmp(name + n - e, ext);
}

// A .zip read from its file as the inflater asks: never whole in memory (zipped DS ROMs reach
// 512 MB inflated, ~150 MB packed: both together do not fit next to the emulator).
static u32 zip_file_read(void *user, u32 offset, void *buf, u32 len)
{
    FILE *f = (FILE *)user;
    if (fseek(f, (long)offset, SEEK_SET)) return 0;
    return (u32)fread(buf, 1, len, f);
}

// Opens a .zip and finds its DS ROM; the FILE to close, or 0.
static FILE *zip_open(const char *path, HdsZipReader *r, HdsZipEntry *e)
{
    FILE *f = fopen(path, "rb");
    long n;
    if (!f) return 0;
    setvbuf(f, 0, _IOFBF, 64 << 10);
    if (fseek(f, 0, SEEK_END) || (n = ftell(f)) <= 0 || fseek(f, 0, SEEK_SET)) { fclose(f); return 0; }
    r->user = f;
    r->size = (u32)n;
    r->read = zip_file_read;
    if (hds_zip_find_rom(r, e)) { fclose(f); return 0; }
    return f;
}

// A ROM from a .nds file or the first DS ROM inside a .zip (malloc'd).
static u8 *load_rom(const char *path, u32 *size)
{
    if (has_ext(path, ".zip"))
    {
        HdsZipReader r;
        HdsZipEntry e;
        u8 *rom = 0;
        FILE *f = zip_open(path, &r, &e);
        if (!f) return 0;
        if ((rom = (u8 *)malloc(e.size)) != 0 && hds_zip_extract(&r, &e, rom, e.size) == 0)
        {
            fclose(f);
            *size = e.size;
            return rom;
        }
        HDS_ERROR("[main] %s: %s (%u bytes inflated)", path, rom ? "cannot inflate" : "out of memory", e.size);
        free(rom);
        fclose(f);
        return 0;
    }
    return load_file(path, size);
}

// The games list's header + banner of a zipped ROM: inflated from the start up to the banner's end
// only (the banner sits after the ARM binaries, a few MB in), copied out on the way.
struct ZipBanner
{
    u8 *p;        // 0x200 header + 0x840 banner
    u32 pos;      // bytes inflated so far
    u32 off;      // banner offset (0 until the header is in)
    u32 got;      // banner bytes copied
};

static int zip_banner_write(void *user, const u8 *d, u32 n)
{
    ZipBanner *b = (ZipBanner *)user;
    u32 start = b->pos, end = b->pos + n, a, z;
    b->pos = end;
    if (start < 0x200) memcpy(b->p + start, d, (end < 0x200 ? end : 0x200) - start);
    if (end < 0x200) return 0;
    if (!b->off) b->off = hds_load_le32(b->p + 0x68);
    if (b->off < 0x200) return 1;   // no banner
    a = start > b->off ? start : b->off;
    z = end < b->off + 0x840 ? end : b->off + 0x840;
    if (z > a)
    {
        memcpy(b->p + 0x200 + (a - b->off), d + (a - start), z - a);
        b->got += z - a;
    }
    return end >= b->off + 0x840;   // nonzero: stop inflating
}

// A big .nds read from its file as the cartridge asks (hds_ds_load_rom_stream)
static int rom_file_read(void *user, u32 offset, void *dst, u32 size)
{
    FILE *f = (FILE *)user;
    if (fseek(f, (long)offset, SEEK_SET)) return -1;
    return fread(dst, 1, size, f) == size ? 0 : -1;
}

static void rom_file_close(void *user) { fclose((FILE *)user); }

// What the games list needs of a .nds: its header and banner only (the banner
// moved right after the header, offset field updated); a .zip whole.
static u8 *load_rom_banner(const char *path, u32 *size)
{
    FILE *f;
    u8 *p;
    u32 off;
    if (has_ext(path, ".zip"))
    {
        HdsZipReader r;
        HdsZipEntry e;
        ZipBanner b;
        FILE *zf = zip_open(path, &r, &e);
        if (!zf) return 0;
        memset(&b, 0, sizeof(b));
        b.p = (u8 *)calloc(1, 0x200 + 0x840);
        if (b.p) hds_zip_extract_stream(&r, &e, zip_banner_write, 0, &b);   // (-1 when stopped early)
        fclose(zf);
        if (!b.p || b.pos < 0x200) { free(b.p); return 0; }
        hds_store_le32(b.p + 0x68, b.got >= 0x440 ? 0x200 : 0);
        *size = b.got >= 0x440 ? 0x200 + 0x840 : 0x200;
        return b.p;
    }
    f = fopen(path, "rb");
    if (!f) return 0;
    p = (u8 *)calloc(1, 0x200 + 0x840);
    if (!p || fread(p, 1, 0x200, f) != 0x200) { fclose(f); free(p); return 0; }
    off = hds_load_le32(p + 0x68);
    *size = 0x200;
    if (off && !fseek(f, (long)off, SEEK_SET) && fread(p + 0x200, 1, 0x840, f) >= 0x440)
    {
        hds_store_le32(p + 0x68, 0x200);
        *size = 0x200 + 0x840;   // (a banner cut short: the missing titles read as zeros)
    }
    else hds_store_le32(p + 0x68, 0);
    fclose(f);
    return p;
}

// ---------------------------------------------------------------------------
// Games list

struct Game
{
    char file[128];
    char title[96];
    char sub[96];
    char code[5];                 // game code ("" when not 4 letters / digits: homebrew)
    char dir[HDS_GAMEDIR_SIZE];   // its folder in saves / states / screenshots (hds_gamedir.h)
    IDirect3DTexture9 *icon;
    IDirect3DTexture9 *cover;     // box art (xb_art), NULL until it came
    int coverW, coverH;
    float coverAt;                // UiTime() when it came (its fade-in)
    int cartKb;                   // the cartridge's capacity from its header (KB), 0 unknown
    int unit;                     // header unit code: 0 DS, 2 DSi enhanced, 3 DSi only
    int zip;                      // the file is a .zip
};

static int s_updateCheck = 1;     // Settings "Check for updates": a newer release on GitHub offered at start (ini 2: as if
                                  // 0.0.0, 3: the same, installed without asking; checks)
static int s_coverDl = 1;         // Settings "Download covers": missing box art fetched from GameTDB
static int s_browserTest;
static int s_menuSet = -1;      // the frame set shown behind the menus (-1: the games list: the backdrop)
static int s_menuTest = -1;
static int s_screenTest;          // ini screentest=N (checks): every N DS frames the next screen filter + effect pair, logged
static int s_screenTestN;         // (pairs shown so far; the settings file is not written)
static u8 *s_key7;                 // a bios7.bin without bios9.bin: its KEY1 table only (hds_ds_set_key1_source)       // ini menutest=N: the in-game menu opens at DS frame N (checks, with menupad=)         // ini browsertest=N: the browser downloads all covers, moves down every 90 frames, quits after N

#define MAX_GAMES 512
static Game s_games[MAX_GAMES];
static int s_nGames;

// Banner (GBATEK "DS Cartridge Icon/Title"): 32x32 4-bit icon in 4x4 tiles of
// 8x8 at +20h, 16-colour BGR555 palette at +220h (colour 0 transparent),
// English title (UTF-16, lines split by 0Ah) at +340h.
static void read_banner(Game *g, const u8 *rom, u32 size)
{
    u32 off = size >= 0x6C ? hds_load_le32(rom + 0x68) : 0;
    static u8 rgba[32 * 32 * 4];
    int x, y, i, line = 0, k = 0;
    g->title[0] = g->sub[0] = 0;
    if (!off || off + 0x440 > size)
    {
        // no banner: the header title
        for (i = 0; i < 12 && rom[i]; i++) g->title[i] = (char)rom[i];
        g->title[i] = 0;
        return;
    }
    for (y = 0; y < 32; y++)
        for (x = 0; x < 32; x++)
        {
            u32 tile = (y / 8) * 4 + (x / 8);
            u8 b = rom[off + 0x20 + tile * 32 + (y & 7) * 4 + (x & 7) / 2];
            u32 c = (x & 1) ? (b >> 4) : (b & 15);
            u16 col = hds_load_le16(rom + off + 0x220 + c * 2);
            u8 *d = rgba + (y * 32 + x) * 4;
            d[0] = (u8)((col & 31) << 3);
            d[1] = (u8)(((col >> 5) & 31) << 3);
            d[2] = (u8)(((col >> 10) & 31) << 3);
            d[3] = c ? 0xFF : 0;
        }
    g->icon = UiImageCreate(s_dev, rgba, 32, 32);
    for (i = 0; i < 128; i++)
    {
        u16 ch = hds_load_le16(rom + off + 0x340 + i * 2);
        char *dst = line == 0 ? g->title : g->sub;
        if (!ch) break;
        if (ch == 0x0A)
        {
            if (line == 0) { g->title[k] = 0; k = 0; line = 1; continue; }
            dst[k++] = ' ';
            continue;
        }
        // UTF-8 (the font has the Latin letters, signs, kana and some kanji; others show as '?')
        if (ch < 0x80) { if (k < 94) dst[k++] = (char)ch; }
        else if (ch < 0x800) { if (k < 93) { dst[k++] = (char)(0xC0 | ch >> 6); dst[k++] = (char)(0x80 | (ch & 0x3F)); } }
        else if (ch < 0xD800 || ch > 0xDFFF) { if (k < 92) { dst[k++] = (char)(0xE0 | ch >> 12); dst[k++] = (char)(0x80 | ((ch >> 6) & 0x3F)); dst[k++] = (char)(0x80 | (ch & 0x3F)); } }
        else if (k < 94) dst[k++] = '?';
    }
    if (line == 0) g->title[k] = 0;
    else g->sub[k] = 0;
}

static void scan_games(void)
{
    WIN32_FIND_DATA fd;
    HANDLE h = FindFirstFile("game:\\roms\\*", &fd);
    DWORD t0 = GetTickCount();
    s_nGames = 0;
    if (h == INVALID_HANDLE_VALUE) return;
    do
    {
        Game *g;
        char path[300];
        u8 *rom;
        u32 size = 0;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        if (!has_ext(fd.cFileName, ".nds") && !has_ext(fd.cFileName, ".zip")) continue;
        if (s_nGames == MAX_GAMES) break;
        g = &s_games[s_nGames];
        memset(g, 0, sizeof(*g));
        _snprintf(g->file, sizeof(g->file) - 1, "%s", fd.cFileName);
        _snprintf(path, sizeof(path) - 1, "game:\\roms\\%s", fd.cFileName);
        path[sizeof(path) - 1] = 0;
        {
            DWORD tz = GetTickCount();
            rom = load_rom_banner(path, &size);
            if (has_ext(fd.cFileName, ".zip"))
                HDS_INFO("[browser] %s: %s in %u ms", fd.cFileName, !rom || size < 0x200 ? "no DS ROM" : size > 0x200 ? "header + banner" : "header",
                         (u32)(GetTickCount() - tz));
        }
        if (!rom || size < 0x200) { free(rom); continue; }
        read_banner(g, rom, size);
        {
            int k, ok = 1;
            for (k = 0; k < 4; k++)
                if (!((rom[0x0C + k] >= 'A' && rom[0x0C + k] <= 'Z') || (rom[0x0C + k] >= '0' && rom[0x0C + k] <= '9'))) ok = 0;
            if (ok) memcpy(g->code, rom + 0x0C, 4);
            hds_gamedir_name(rom, size, g->dir);
        }
        g->cartKb = rom[0x14] < 14 ? 128 << rom[0x14] : 0;
        g->unit = rom[0x12];
        g->zip = has_ext(fd.cFileName, ".zip");
        {
            // no usable title (empty, or no letter/digit, as rockwrestler's "."): the file name
            int k, alnum = 0;
            for (k = 0; g->title[k]; k++)
                if ((g->title[k] >= '0' && g->title[k] <= '9') || ((g->title[k] | 0x20) >= 'a' && (g->title[k] | 0x20) <= 'z')) alnum++;
            if (!alnum) _snprintf(g->title, sizeof(g->title) - 1, "%s", fd.cFileName);
        }
        free(rom);
        s_nGames++;
    } while (FindNextFile(h, &fd));
    FindClose(h);
    HDS_INFO("[browser] %d games in game:\\roms\\ (%u ms)", s_nGames, (u32)(GetTickCount() - t0));
}

// Pad: newly pressed buttons (with repeat for the D-pad), via xb_ui.
static UiInput s_input;

static void controls_menu(const char *code, int set, int cursorX, int cursorY);   // below

// Box art: the games around the selection are asked from xb_art (the selection first), the pictures
// that came are turned into textures, those far from the selection released.
#define COVER_KEEP 16

static void art_game(const Game *g, ArtGame *a)
{
    memset(a, 0, sizeof(*a));
    strncpy(a->key, g->file, sizeof(a->key) - 1);
    memcpy(a->id, g->code, 5);
}

static void covers_update(int sel)
{
    ArtGame want[12];
    ArtResult r;
    int n = 0, d, i;
    if (!s_nGames) return;
    art_game(&s_games[sel], &want[n++]);
    for (d = 1; n < 12 && d < s_nGames; d++)
    {
        if (sel + d < s_nGames) art_game(&s_games[sel + d], &want[n++]);
        if (n < 12 && sel - d >= 0) art_game(&s_games[sel - d], &want[n++]);
    }
    ArtWant(want, n);
    while (ArtTake(&r))
    {
        for (i = 0; i < s_nGames; i++)
            if (!strcmp(s_games[i].file, r.key))
            {
                Game *g = &s_games[i];
                if (r.cover && !g->cover && abs(i - sel) <= COVER_KEEP)
                {
                    g->cover = UiImageCreate(s_dev, r.cover, r.w, r.h);
                    g->coverW = r.w;
                    g->coverH = r.h;
                    g->coverAt = UiTime();
                }
                break;
            }
        ArtResultFree(&r);
    }
    for (i = 0; i < s_nGames; i++)
        if (s_games[i].cover && abs(i - sel) > COVER_KEEP)
        {
            UiImageRelease(s_dev, s_games[i].cover);
            s_games[i].cover = NULL;
            ArtForget(s_games[i].file);
        }
}

static void covers_download_all(void)
{
    ArtGame *all = (ArtGame *)malloc(sizeof(ArtGame) * (s_nGames ? s_nGames : 1));
    int i, n = 0;
    if (!all) return;
    for (i = 0; i < s_nGames; i++)
        if (s_games[i].code[0]) art_game(&s_games[i], &all[n++]);
    ArtBulkStart(all, n);
    free(all);
}

// ---- The games list: HarissaDC / Harissa64's layout (same author): the list on the left, the
// selection's card on the right (box art, title, publisher, tags, details), prompts at the foot.
#define LIST_W 556.0f
#define LIST_Y 128.0f
#define ROW_H 36.0f
#define LIST_ROWS 13
#define CARD_X 644.0f
#define CARD_Y 44.0f
#define CARD_W ((float)UI_WIDTH - UI_SAFE_X - CARD_X)
#define CARD_B 620.0f
#define STAGE_H 240.0f

static void settings_menu(HdsDs *ds, int set, int show);   // below
static void about_screen(void);
static void toast(const char *text);
static void toast_draw(void);

// The region a game code's last letter names (GBATEK "DS Cartridge Header", gamecode), "" unknown.
static const char *region_name(char c)
{
    switch (c)
    {
    case 'E': return TR("USA");
    case 'P': case 'V': case 'X': case 'Y': case 'Z': return TR("Europe");
    case 'J': return TR("Japan");
    case 'K': return TR("Korea");
    case 'C': return TR("China");
    case 'D': return TR("Germany");
    case 'F': return TR("France");
    case 'I': return TR("Italy");
    case 'S': return TR("Spain");
    case 'H': return TR("Netherlands");
    case 'U': return TR("Australia");
    case 'O': return TR("International");
    default: return "";
    }
}

static void card_draw(const Game *g, float selAt)
{
    const float x = CARD_X, y = CARD_Y, w = CARD_W, h = CARD_B - CARD_Y, ix = x + 22, iw = w - 44;
    const float sx = ix, sy = y + 22, sw = iw, sh = STAGE_H;
    float now = UiTime(), a = 0.3f + 0.7f * UiSmooth01((now - selAt) / 0.2f), slide = (1.0f - UiSmooth01((now - selAt) / 0.2f)) * 10.0f;
    float ty, divY = CARD_B - 76, ca = 0;
    char buf[256], ini[4];
    D3DCOLOR top, bottom;

    UiPanel(x, y, w, h, 22);
    // The picture area: the box art, else the game's own icon (sharp pixels) or its initials over its colours.
    if (g->cover) ca = UiSmooth01((now - (g->coverAt > selAt ? g->coverAt : selAt)) / 0.25f);
    UiRoundRect(sx, sy, sw, sh, 16, D3DCOLOR_ARGB(255, 22, 23, 31), D3DCOLOR_ARGB(255, 16, 17, 23));
    UiNameColors(g->title, &top, &bottom);
    {
        float pa = a * (1.0f - ca);
        if (pa > 0.01f)
        {
            UiRoundRect(sx, sy, sw, sh, 16, UiAlpha(top, pa * 0.85f), UiAlpha(bottom, pa * 0.85f));
            UiRoundRect(sx + 2, sy + 2, sw - 4, sh * 0.5f, 14, UiAlpha(D3DCOLOR_ARGB(30, 255, 255, 255), pa), D3DCOLOR_ARGB(0, 255, 255, 255));
            if (g->icon)
            {
                const float is = 160.0f;
                UiShadow(sx + (sw - is) * 0.5f, sy + (sh - is) * 0.5f + 6, is, is, 12, 22, UiAlpha(D3DCOLOR_ARGB(120, 0, 0, 0), pa));
                UiImageFilter(1);
                UiImage(g->icon, sx + (sw - is) * 0.5f, sy + (sh - is) * 0.5f, is, is, 0.0f, UiAlpha(D3DCOLOR_ARGB(255, 255, 255, 255), pa));
                UiImageFilter(0);
            }
            else
            {
                UiInitials(g->title, ini);
                UiTextShadowed(UI_BOLD, 92, sx + sw * 0.5f, sy + sh * 0.5f, UiAlpha(D3DCOLOR_ARGB(235, 255, 255, 255), pa), ini, UI_CENTER);
            }
        }
    }
    if (ca > 0)
    {
        float maxW = sw - 56, maxH = sh - 36, cw = (float)g->coverW, chh = (float)g->coverH, k, cx, cy;
        // the title's colours behind it under a veil, the box in front
        UiRoundRect(sx, sy, sw, sh, 16, UiAlpha(top, ca * a * 0.35f), UiAlpha(bottom, ca * a * 0.35f));
        UiRoundRect(sx, sy, sw, sh, 16, UiAlpha(D3DCOLOR_ARGB(120, 12, 13, 18), ca * a), UiAlpha(D3DCOLOR_ARGB(185, 12, 13, 18), ca * a));
        k = maxW / cw < maxH / chh ? maxW / cw : maxH / chh;
        if (k > 1.15f) k = 1.15f;
        cw *= k;
        chh *= k;
        cx = sx + (sw - cw) * 0.5f;
        cy = sy + (sh - chh) * 0.5f + (1.0f - ca) * 6.0f;
        UiShadow(cx, cy + 8, cw, chh, 8, 26, UiAlpha(D3DCOLOR_ARGB(170, 0, 0, 0), ca * a));
        UiImage(g->cover, cx, cy, cw, chh, 7, UiAlpha(D3DCOLOR_ARGB(255, 255, 255, 255), ca * a));
        UiRoundRing(cx, cy, cw, chh, 7, 1.0f, UiAlpha(D3DCOLOR_ARGB(40, 255, 255, 255), ca * a));
    }
    UiRoundRing(sx, sy, sw, sh, 16, 1.0f, UiAlpha(UI_COL_LINE, a));

    ty = sy + sh + 32 + slide;
    {
        int lines = UiTextWrap(UI_BOLD, 26, iw, 2, g->title, buf, sizeof(buf));
        UiText(UI_BOLD, 26, ix, ty, UiAlpha(UI_COL_TEXT, a), buf, UI_LEFT);
        ty += (lines - 1) * 26 * 1.35f + 32;
    }
    if (g->sub[0])
    {
        UiTextFit(UI_REGULAR, 18, iw, g->sub, buf, sizeof(buf));
        UiText(UI_REGULAR, 18, ix, ty, UiAlpha(UI_COL_TEXT2, a), buf, UI_LEFT);
        ty += 36;
    }
    {
        // tags: the region, DSi, homebrew, zipped
        float cx = ix;
        const char *region = g->code[0] ? region_name(g->code[3]) : "";
        if (region[0]) cx += UiChip(cx, ty, region, a) + 8;
        if (!g->code[0]) cx += UiChip(cx, ty, TR("Homebrew"), a) + 8;
        if (g->unit == 2) cx += UiChip(cx, ty, TR("DSi enhanced"), a) + 8;
        if (g->unit == 3) cx += UiChip(cx, ty, TR("DSi only"), a) + 8;
        if (g->zip) cx += UiChip(cx, ty, "ZIP", a) + 8;
    }
    if (g->cover) UiText(UI_REGULAR, 15, ix + iw, divY - 22, UI_COL_TEXT3, TR("Covers: GameTDB"), UI_RIGHT);
    UiRect(ix, divY, iw, 1, UI_COL_LINE);
    UiDetail(ix, divY + 22, 130, TR("GAME CODE"), g->code, 1.0f);
    if (g->cartKb) _snprintf(buf, sizeof(buf) - 1, g->cartKb >= 1024 ? "%d MB" : "%d KB", g->cartKb >= 1024 ? g->cartKb / 1024 : g->cartKb);
    else buf[0] = 0;
    buf[sizeof(buf) - 1] = 0;
    UiDetail(ix + 148, divY + 22, 110, TR("CARTRIDGE"), buf, 1.0f);
    UiDetail(ix + 276, divY + 22, iw - 276, TR("FILE"), g->file, 1.0f);
}

static void list_draw(int sel, int top, float selAt, const ArtStatus *st)
{
    static UiAnim selAnim;
    const float listX = UI_SAFE_X, listY = LIST_Y, listW = LIST_W, rowH = ROW_H, pad = 12;
    const float listH = LIST_ROWS * rowH + 2 * pad;
    int n = s_nGames, i;
    char buf[160];
    UiBackdrop();
    UiBrand(UI_SAFE_X, 72, 34);   // its badge shows the version
    if (n)
    {
        _snprintf(buf, sizeof(buf) - 1, "%d / %d", sel + 1, n);
        buf[sizeof(buf) - 1] = 0;
        UiText(UI_REGULAR, 19, listX + listW, 64, UI_COL_TEXT2, buf, UI_RIGHT);
        if (st->bulk)
        {
            // "Download all covers": its progress in place of the folder
            const float bw = 120, right = listX + listW, cy = 89;
            float frac = st->total ? (float)st->done / st->total : 0;
            _snprintf(buf, sizeof(buf) - 1, TR("Covers: %d / %d"), st->done, st->total);
            buf[sizeof(buf) - 1] = 0;
            UiText(UI_REGULAR, 15, right - bw - 12, cy, UI_COL_TEXT2, buf, UI_RIGHT);
            UiRoundRect(right - bw, cy - 3, bw, 6, 3, D3DCOLOR_ARGB(30, 255, 255, 255), D3DCOLOR_ARGB(30, 255, 255, 255));
            if (frac > 0) UiRoundRect(right - bw, cy - 3, bw * frac, 6, 3, UI_COL_ACCENT_HI, UI_COL_ACCENT);
        }
        else
            UiText(UI_REGULAR, 15, listX + listW, 88, UI_COL_TEXT3, "game:\\roms\\", UI_RIGHT);
    }
    UiPanel(listX, listY, listW, listH, 20);
    if (!n)
    {
        float cy = listY + listH * 0.5f;
        UiText(UI_BOLD, 30, listX + listW * 0.5f, cy - 50, UI_COL_TEXT, TR("No game found"), UI_CENTER);
        UiText(UI_REGULAR, 21, listX + listW * 0.5f, cy, UI_COL_TEXT2, TR("Copy your games (.nds or .zip)"), UI_CENTER);
        UiText(UI_REGULAR, 21, listX + listW * 0.5f, cy + 32, UI_COL_TEXT2, TR("into game:\\roms\\"), UI_CENTER);
    }
    else
    {
        float sy = UiAnimStep(&selAnim, listY + pad + (sel - top) * rowH, 0), textW = listW - 64;
        UiSelectionBar(listX + 10, sy + 1, listW - (n > LIST_ROWS ? 36 : 20), rowH - 2, 0);
        for (i = 0; i < LIST_ROWS && top + i < n; i++)
        {
            float cy = listY + pad + i * rowH + rowH * 0.5f;
            int s = top + i == sel;
            UiTextFit(s ? UI_BOLD : UI_REGULAR, 21, textW, s_games[top + i].title, buf, sizeof(buf));
            UiText(s ? UI_BOLD : UI_REGULAR, 21, listX + 30, cy, s ? UI_COL_TEXT : UI_COL_TEXT2, buf, UI_LEFT);
        }
        if (n > LIST_ROWS)
        {
            float tx = listX + listW - 16, ty = listY + pad + 4, th = listH - 2 * pad - 8;
            float hh = th * LIST_ROWS / n, yy;
            if (hh < 28) hh = 28;
            yy = ty + (th - hh) * top / (float)(n - LIST_ROWS);
            UiRoundRect(tx, ty, 4, th, 2, D3DCOLOR_ARGB(20, 255, 255, 255), D3DCOLOR_ARGB(20, 255, 255, 255));
            UiRoundRect(tx, yy, 4, hh, 2, D3DCOLOR_ARGB(150, 255, 255, 255), D3DCOLOR_ARGB(110, 255, 255, 255));
        }
        card_draw(&s_games[sel], selAt);
    }
    UiScreenFooter(n ? TR("A:Play|LB/RB:Page|Y:Settings|X:About|BACK:Quit") : TR("Y:Settings|X:About|BACK:Quit"));
}

static void update_offer(const char *version);   // below

// Returns the chosen game's index, or -1 to quit.
static int browser(void)
{
    static int sel = 0, top = 0;
    int frames = 0, lastSel = -1;
    float selAt = 0;
    s_menuSet = -1;   // the menus opened from the list draw over the backdrop
    ArtStart();
    ArtSetNetwork(s_coverDl);
    ArtPause(0);
    if (s_browserTest > 0) covers_download_all();
    // A newer release on GitHub (the check runs in the background and may answer later, or never
    // without a network).
    if (s_updateCheck) UpdateCheckStart(s_updateCheck >= 2 ? "0.0.0" : HDS_VERSION_STRING);
    for (;;)
    {
        WORD b = UiInputPoll(&s_input);
        int i, na, nb, nk, installable;
        char newVersion[32];
        ArtStatus st;
        if (UpdateCheckTake(newVersion, sizeof(newVersion), &installable))
        {
            // installable (its zip and SHA-256 known): offered; else the news only
            if (installable) update_offer(newVersion);
            else
            {
                char note[128];
                _snprintf(note, sizeof(note) - 1, TR("HarissaDS %s is available on GitHub"), newVersion);
                note[sizeof(note) - 1] = 0;
                toast(note);
            }
            UiInputInit(&s_input);
            b = 0;
        }
        if (b & XINPUT_GAMEPAD_DPAD_DOWN) sel = s_nGames && sel + 1 >= s_nGames ? 0 : sel + 1;
        else if (b & XINPUT_GAMEPAD_DPAD_UP) sel = sel <= 0 ? s_nGames - 1 : sel - 1;
        if (b & XINPUT_GAMEPAD_RIGHT_SHOULDER) sel += LIST_ROWS;
        if (b & XINPUT_GAMEPAD_LEFT_SHOULDER) sel -= LIST_ROWS;
        if (sel >= s_nGames) sel = s_nGames - 1;
        if (sel < 0) sel = 0;
        if (sel < top) top = sel;
        if (sel >= top + LIST_ROWS) top = sel - LIST_ROWS + 1;
        if ((b & XINPUT_GAMEPAD_A) && s_nGames)
        {
            // the pictures are made again on the way back: their memory goes to the game
            ArtPause(1);
            for (i = 0; i < s_nGames; i++)
                if (s_games[i].cover) { UiImageRelease(s_dev, s_games[i].cover); s_games[i].cover = NULL; }
            ArtForgetAll();
            return sel;
        }
        if (b & XINPUT_GAMEPAD_BACK) { ArtPause(1); return -1; }
        if (b & XINPUT_GAMEPAD_Y)
        {
            settings_menu(0, -1, 0);
            ArtSetNetwork(s_coverDl);
            UiInputInit(&s_input);
        }
        if (b & XINPUT_GAMEPAD_X)
        {
            about_screen();
            UiInputInit(&s_input);
        }
        if (s_browserTest > 0)
        {
            frames++;
            if (frames % 90 == 0 && sel + 1 < s_nGames) sel++;
            if (sel >= top + LIST_ROWS) top = sel - LIST_ROWS + 1;
            if (frames >= s_browserTest)
            {
                ArtStatus t;
                ArtGetStatus(&t);
                HDS_INFO("[browsertest] %d frames, selection %d of %d, covers: bulk %d, %d of %d done, %d found, offline %d",
                         frames, sel, s_nGames, t.bulk, t.done, t.total, t.found, t.offline);
                ArtPause(1);
                return -1;
            }
        }
        if (sel != lastSel)
        {
            lastSel = sel;
            selAt = UiTime();
        }
        covers_update(sel);
        ArtGetStatus(&st);
        nk = ArtTakeNote(&na, &nb);
        if (nk != ART_NOTE_NONE)
        {
            char note[128];
            if (nk == ART_NOTE_NO_NETWORK) _snprintf(note, sizeof(note) - 1, "%s", TR("No network: covers not downloaded"));
            else _snprintf(note, sizeof(note) - 1, nk == ART_NOTE_DONE ? TR("Covers: %d of %d games") : TR("Covers: %d of %d games (network lost)"), na, nb);
            note[sizeof(note) - 1] = 0;
            toast(note);
        }

        s_dev->Clear(0, NULL, D3DCLEAR_TARGET, UI_COL_BG_BOTTOM, 1.0f, 0);
        UiBegin(s_dev);
        list_draw(sel, top, selAt, &st);
        toast_draw();
        UiEnd();
        s_dev->Present(NULL, NULL, NULL, NULL);
    }
}

// ---------------------------------------------------------------------------
// Screens

static IDirect3DTexture9 *s_tex[2][2];

static void update_texture(IDirect3DTexture9 *tex, const u8 *rgb6)
{
    // Texture memory is write-combined: one aligned 32-bit store per pixel
    // (byte stores there cost ~13 ms/frame). No XMemCpy: it uses dcbz, which
    // faults on this memory (alignment exception).
    static u32 lut[3][64];
    static int lutReady;
    D3DLOCKED_RECT lr;
    int x, y;
    if (!lutReady)
    {
        for (x = 0; x < 64; x++)
        {
            u32 c = (u32)((x << 2) | (x >> 4));   // 6 -> 8 bits as the reference: c << 2 | c >> 4
            lut[0][x] = 0xFF000000u | (c << 16);
            lut[1][x] = c << 8;
            lut[2][x] = c;
        }
        lutReady = 1;
    }
    if (!tex || FAILED(tex->LockRect(0, &lr, NULL, 0))) return;
    for (y = 0; y < 192; y++)
    {
        const u8 *s = rgb6 + y * 256 * 3;
        u32 *d = (u32 *)((u8 *)lr.pBits + y * lr.Pitch);
        for (x = 0; x < 256; x++, s += 3) d[x] = lut[0][s[0] & 63] | lut[1][s[1] & 63] | lut[2][s[2] & 63];
    }
    tex->UnlockRect(0);
}

#define LAYOUTS 8
static const char *s_layoutName[LAYOUTS] = { TRN("Stacked"), TRN("Side by side"), TRN("Top screen large"), TRN("Bottom screen large"),
                                             TRN("Book (held left)"), TRN("Book (held right)"),
                                             TRN("Top screen only"), TRN("Bottom screen only") };

// rot: quarter turns clockwise of both pictures (books: the DS held on its side, games such as
// Brain Age or Hotel Dusk). Held left = turned counterclockwise: top screen on the left.
// A width of 0: that screen is not shown (one-screen layouts; "Swap screens" shows the other one).
struct Layout
{
    float x[2], y[2], w[2], h[2];
    int rot;
};

static int s_gap = 16;          // Settings: gap between the screens in the stacked / side by side layouts (TV pixels)
static int s_intScale;          // Settings: whole-number scales only
static int s_swap;              // screens swapped (action "Swap screens")

static void make_layout_base(int mode, Layout *l);

// The layout, then the gap, the swap and the whole-number scale applied.
static void make_layout(int mode, Layout *l)
{
    int s;
    make_layout_base(mode, l);
    if (s_intScale)
        for (s = 0; s < 2; s++)
        {
            if (l->w[s] <= 0) continue;
            // the largest whole scale that fits the rectangle, centred in it
            float pw = (l->rot & 1) ? 192.0f : 256.0f, ph = (l->rot & 1) ? 256.0f : 192.0f;
            float k = (float)(int)(l->w[s] / pw), kh = (float)(int)(l->h[s] / ph), cx = l->x[s] + l->w[s] / 2, cy = l->y[s] + l->h[s] / 2;
            if (kh < k) k = kh;
            if (k < 1.0f) k = 1.0f;
            l->w[s] = pw * k;
            l->h[s] = ph * k;
            l->x[s] = (float)(int)(cx - l->w[s] / 2);
            l->y[s] = (float)(int)(cy - l->h[s] / 2);
        }
    if (s_swap)
    {
        float t;
        t = l->x[0]; l->x[0] = l->x[1]; l->x[1] = t;
        t = l->y[0]; l->y[0] = l->y[1]; l->y[1] = t;
        t = l->w[0]; l->w[0] = l->w[1]; l->w[1] = t;
        t = l->h[0]; l->h[0] = l->h[1]; l->h[1] = t;
    }
}

static void make_layout_base(int mode, Layout *l)
{
    int s;
    l->rot = 0;
    if (mode == 4 || mode == 5)
    {
        // each screen 192 x 256 on its side, 2.6x, side by side
        const float w = 192.0f * 2.6f, h = 256.0f * 2.6f, gap = 24.0f, x0 = (1280.0f - 2 * w - gap) / 2;
        int first = mode == 4 ? 0 : 1;   // held left: top screen on the left; held right: on the right
        l->rot = mode == 4 ? 3 : 1;
        for (s = 0; s < 2; s++) { l->w[s] = w; l->h[s] = h; l->y[s] = (720.0f - h) / 2; }
        l->x[first] = x0;
        l->x[first ^ 1] = x0 + w + gap;
    }
    else if (mode == 6 || mode == 7)
    {
        // one screen, the full height (3.75x)
        s = mode - 6;
        l->w[s] = 960.0f; l->h[s] = 720.0f; l->x[s] = 160.0f; l->y[s] = 0;
        s ^= 1;
        l->w[s] = l->h[s] = l->x[s] = l->y[s] = 0;
    }
    else if (mode == 3)
    {
        // bottom screen 3x on the left (touch games), top screen small on the right
        l->w[1] = 768.0f; l->h[1] = 576.0f; l->x[1] = 40.0f; l->y[1] = 72.0f;
        l->w[0] = 384.0f; l->h[0] = 288.0f; l->x[0] = 852.0f; l->y[0] = 72.0f;
    }
    else if (mode == 1)
    {
        // side by side: as wide as the gap leaves (620 x 465 each with 16)
        float w = (1254.0f - s_gap) / 2, h = w * 0.75f;
        for (s = 0; s < 2; s++) { l->w[s] = w; l->h[s] = h; l->y[s] = (720.0f - h) / 2; }
        l->x[0] = 13.0f;
        l->x[1] = 13.0f + w + s_gap;
    }
    else if (mode == 2)
    {
        // top screen 3x on the left, bottom screen small on the right
        l->w[0] = 768.0f; l->h[0] = 576.0f; l->x[0] = 40.0f; l->y[0] = 72.0f;
        l->w[1] = 384.0f; l->h[1] = 288.0f; l->x[1] = 852.0f; l->y[1] = 360.0f;
    }
    else
    {
        // stacked, as on the console: 1.75x each with the default gap (16), smaller with a larger one
        float h = (688.0f - s_gap) / 2, w;
        if (h > 336.0f) h = 336.0f;
        w = h * 4.0f / 3.0f;
        for (s = 0; s < 2; s++) { l->w[s] = w; l->h[s] = h; l->x[s] = (1280.0f - w) / 2; }
        l->y[0] = (720.0f - 2 * h - s_gap) / 2;
        l->y[1] = l->y[0] + h + s_gap;
    }
}

static HdsScreenFx s_screen = { HDS_SCREEN_SHARPSMOOTH, HDS_SCREEN_FX_OFF };   // Settings: screen filter + effect (hds_screenfx.h)
static int s_colours;          // Settings: DS screen colours
// Settings: LCD ghosting (xb_screen.h XB_GHOST_*), -1 = automatic: flickering pixels for the games
// known to show objects every other frame for transparency (ghost_auto), off for the others.
static int s_ghost = -1;
static char s_gameCode[5];     // the running game's code (automatic choices)
static const char *const s_ghostName[4] = { TRN("Auto"), TRN("Off"), TRN("All pixels"), TRN("Flickering pixels") };

// Games whose transparency is an object drawn every other frame (the DS LCD blended it): Mario
// Kart DS (the Boo item and the respawn blink: the kart's polygons opaque, one frame in two).
static int ghost_auto(const char *code)
{
    return !memcmp(code, "AMC", 3) ? XB_GHOST_FLICKER : XB_GHOST_OFF;
}

static int ghost_mode(void)
{
    return s_ghost >= 0 ? s_ghost : ghost_auto(s_gameCode);
}
// Rewind (Settings, off by default: a state every s_rewindEvery frames costs a few ms of the
// emulation thread; the delta coding runs on a worker). ini rewindframes= (6), rewindmb= (48).
static int s_rewindOn, s_rewindEvery = 6, s_rewindMb = 48;
// Wireless (docs/WIRELESS_PLAN.md phase 2): 0 off, 1 other Xbox consoles on the local network (xb_lan). s_link: linked now.
static int s_wireless;
static HdsLink *s_link;
static int s_linkPaused, s_linkShown;
static int lan_refuse(void);   // (below, with the run loop)
static int s_frameSkip;        // Settings: frames left out in a row at most when a game is slow (0 off; ini frameskip=)
static int s_frameSkipTest;    // ini frameskiptest=N: one frame drawn in N + 1 whatever the speed (tests)
static int s_sinceSkip = 1000; // frames since one was left out (vsync_begin)
static int s_audioInterp;      // Settings: speaker output interpolation (hds_spu_set_interp), 0 off
static const char *const s_interpName[3] = { TRN("Off (as the DS)"), TRN("Linear"), TRN("Cosine") };
static int s_hires3d;          // Settings: 2x 3D (approximate GPU 3D mode at 512 x 384); applied when the menu closes (hires_apply)
static int s_hires3dOn;        // what the renderers use now (ini gpu3dscale= sets the setting at the start)
static int s_hires3dTest;      // ini gpu3dswitch=N (checks): the other resolution every N DS frames
static int s_hires3dFail;      // ini gpu3dswitchfail=K (checks): the Kth change counts as not possible
static int s_micWav;           // Settings: microphone = 0 noise (blowing), 1 a WAV clip (mic_apply)
static int s_micWavLoaded;     // the clip in use: 1 found and loaded

// The microphone's sound while its control is held: with s_micWav (or ini micwav=FILE) the clip
// game:\mic\<GAMECODE>.wav, else game:\mic.wav; white noise otherwise or when none is found.
static void mic_apply(HdsDs *ds)
{
    char path[96], v[80];
    const char *code = ds->cart.header.gameCode;
    u8 *data = 0;
    u32 n = 0;
    s_micWavLoaded = 0;
    hds_ds_set_mic_clip(ds, 0, 0, 0);
    if (ini_str("micwav", v, sizeof(v)))
    {
        _snprintf(path, sizeof(path) - 1, strchr(v, ':') ? "%s" : "game:\\%s", v);
        path[sizeof(path) - 1] = 0;
        data = load_file(path, &n);
    }
    else if (s_micWav)
    {
        _snprintf(path, sizeof(path) - 1, "game:\\mic\\%.4s.wav", code);
        path[sizeof(path) - 1] = 0;
        if (!(data = load_file(path, &n)))
        {
            strcpy(path, "game:\\mic.wav");
            data = load_file(path, &n);
        }
    }
    else
        return;
    if (data)
    {
        s16 *pcm;
        u32 count, rate;
        const char *why = "";
        if (hds_wav_decode(data, n, &pcm, &count, &rate, &why) == 0)
        {
            s_micWavLoaded = hds_ds_set_mic_clip(ds, pcm, count, rate) == 0;
            HDS_INFO("[mic] %s: %u samples at %u Hz", path, count, rate);
            free(pcm);
        }
        else
            HDS_WARN("[mic] %s: %s", path, why);
        free(data);
    }
    else
        HDS_INFO("[mic] no clip (game:\\mic\\%.4s.wav or game:\\mic.wav): noise", code);
}

// ---- Real microphone (docs/MIC_PLAN.md): xb_mic captures 16 kHz from the Kinect / a headset / a USB microphone,
// the core reads that stream by emulated time (hds_ds_mic_stream / hds_ds_mic_push). Source off (the default):
// nothing captured, the core exactly as without it. Scripted runs (frames= / trace= / input=): off unless ini mic=.
static XbMicConfig s_micCfg;   // Settings > Sound > Microphone (source, gain, noise gate, activation) + ini mic*=
static int s_micRecSec;        // ini micrec=SECONDS: the processed stream of the run into game:\mic_capture.wav
static int s_micListen;        // frames left before the game counts as not listening (60 after its last read)
static u32 s_micFrames, s_micReadSum, s_micPushSum, s_micHeldFrames;
static int s_micShownState = -1, s_micShownBackend = -1;   // what the last toast said
static const char *const s_micSrcName[XB_MIC_SOURCES] = { TRN("Button only"), TRN("Kinect"), TRN("Headset"), TRN("USB microphone"), TRN("Automatic") };
static const char *const s_micGateName[4] = { TRN("Off"), TRN("Low"), TRN("Medium"), TRN("High") };

// "Ready (Kinect)", "Not connected", ... for the Settings page and the toasts
static void mic_state_text(char *out, int size)
{
    static const char *const st[6] = { TRN("Only during a game"), TRN("Not connected"), TRN("Starting"), TRN("Ready"), TRN("Error"), TRN("Sign in a profile") };
    XbMicStatus ms;
    xb_mic_status(&ms);
    if (ms.state == XB_MIC_ST_READY)
    {
        // XHV2 captures headsets, and the Kinect as its shared microphone when the source is the Kinect
        const char *dev = ms.backend == XB_MIC_B_XMIC ? TR("USB microphone") :
                          ms.backend == XB_MIC_B_NUI || ms.source == XB_MIC_KINECT ? TR("Kinect") : TR("Headset");
        _snprintf(out, size - 1, "%s (%s)", TR("Ready"), dev);
    }
    else if (ms.state == XB_MIC_ST_UNSUPPORTED)
        _snprintf(out, size - 1, TR("Not available on this dashboard (%d)"), xb_mic_dashboard());
    else if (ms.state == XB_MIC_ST_ERROR)
        _snprintf(out, size - 1, "%s (%08lX)", TR("Error"), (unsigned long)ms.hr);
    else
        _snprintf(out, size - 1, "%s", TR(st[ms.state >= 0 && ms.state < 6 ? ms.state : 1]));
    out[size - 1] = 0;
}

// Capture on for this game when a source is chosen (and the core's stream with it); called at the game's start
// and after the in-game menu (a changed setting).
static void mic_game_start(HdsDs *ds)
{
    XbMicStatus ms;
    int on = s_micCfg.source != XB_MIC_OFF;
    xb_mic_status(&ms);
    if (hds_ds_mic_stream(ds, on, XB_MIC_RATE) != 0)
    {
        HDS_WARN("[mic] no memory for the stream: microphone off");
        on = 0;
    }
    if (on || ms.source != XB_MIC_OFF)
    {
        XbMicConfig c = s_micCfg;
        if (!on) c.source = XB_MIC_OFF;
        xb_mic_configure(&c);
    }
    if (on)
    {
        HDS_INFO("[mic] game: source %s, gain %+d dB, noise gate %d, %s, Kinect %s pipeline", xb_mic_source_name(s_micCfg.source),
                 s_micCfg.gainDb, s_micCfg.gate, s_micCfg.talk ? "only while Talk is held" : "always on",
                 s_micCfg.pipeline ? "speech" : "chat");
        if (s_micRecSec > 0) xb_mic_record_start(s_micRecSec);
    }
    xb_mic_flush();
    s_micListen = 0;
}

// Capture off when the game ends (nothing captured in the menus / the games list).
static void mic_game_end(HdsDs *ds)
{
    XbMicStatus ms;
    xb_mic_status(&ms);
    if (ms.source != XB_MIC_OFF)
    {
        XbMicConfig c = s_micCfg;
        c.source = XB_MIC_OFF;
        xb_mic_record_stop();
        xb_mic_configure(&c);
        xb_mic_frame(0);   // (stops the backends now)
    }
    hds_ds_mic_stream(ds, 0, 0);
}

// Once a frame before the DS frame: device polling, then what was captured since the last frame into the core while
// the game reads the microphone (dropped otherwise, and while paused or rewinding: no old sound later).
static void mic_frame(HdsDs *ds, int talkHeld, int hold)
{
    static s16 buf[4096];
    u32 reads, n = 0;
    if (s_micCfg.source == XB_MIC_OFF) return;
    xb_mic_frame(talkHeld);
    reads = hds_ds_mic_take_reads(ds);
    if (reads) s_micListen = 60;
    else if (s_micListen > 0) s_micListen--;
    if (hold || !s_micListen) xb_mic_flush();
    else if ((n = xb_mic_read(buf, 4096)) != 0) hds_ds_mic_push(ds, buf, n);
    {
        // a device found / lost during the game (hot plug): say so once
        XbMicStatus ms;
        xb_mic_status(&ms);
        if ((ms.state == XB_MIC_ST_READY || ms.state == XB_MIC_ST_ABSENT || ms.state == XB_MIC_ST_PROFILE || ms.state == XB_MIC_ST_ERROR ||
             ms.state == XB_MIC_ST_UNSUPPORTED) &&
            (ms.state != s_micShownState || ms.backend != s_micShownBackend))
        {
            char st[128], t[192];
            mic_state_text(st, sizeof(st));
            _snprintf(t, sizeof(t) - 1, TR("Microphone: %s"), st);
            t[sizeof(t) - 1] = 0;
            toast(t);
            HDS_INFO("[mic] shown: %s", st);
            s_micShownState = ms.state;
            s_micShownBackend = ms.backend;
        }
    }
    s_micReadSum += reads;
    s_micPushSum += n;
    if (s_micListen) s_micHeldFrames++;
    if (++s_micFrames >= 600)
    {
        XbMicStatus ms;
        u32 under = 0, skips = 0;
        xb_mic_status(&ms);
        hds_ds_mic_stats(ds, &under, &skips);
        HDS_INFO("[mic] 600 frames: game listening %u, reads a frame %.1f, samples pushed a frame %.1f, stream underruns %u, skips %u; "
                 "%s %s port %d, captured %u (dropped %u, clipped %u), peak %d, blows %u", s_micHeldFrames, s_micReadSum / 600.0,
                 s_micPushSum / 600.0, under, skips, xb_mic_backend_name(ms.backend), xb_mic_state_name(ms.state), ms.port,
                 ms.samples, ms.dropped, ms.clipped, ms.peak, ms.blows);
        s_micFrames = s_micReadSum = s_micPushSum = s_micHeldFrames = 0;
    }
}
static HdsRewind *s_rewind;

// Both screens with the layout's rotation and the player's filter (xb_screen).
static void draw_screens(const Layout *l, IDirect3DTexture9 *top, IDirect3DTexture9 *bottom)
{
    xb_screen_set(s_screen.filter, s_screen.effect, s_colours, ghost_mode());
    if (l->w[0] > 0) xb_screen_draw(top, 0, l->x[0], l->y[0], l->w[0], l->h[0], l->rot);
    if (l->w[1] > 0) xb_screen_draw(bottom, 1, l->x[1], l->y[1], l->w[1], l->h[1], l->rot);
}

// The stylus position (DS pixel x, y on the bottom screen) on the TV.
static void touch_to_screen(const Layout *l, int x, int y, float *sx, float *sy)
{
    float u = (x + 0.5f) / 256.0f, v = (y + 0.5f) / 192.0f, a = u, b = v;
    if (l->rot == 1) { a = 1.0f - v; b = u; }        // clockwise: DS +x goes down, +y goes left
    else if (l->rot == 3) { a = v; b = 1.0f - u; }   // counterclockwise: DS +x goes up, +y goes right
    *sx = l->x[1] + a * l->w[1];
    *sy = l->y[1] + b * l->h[1];
}

// A stick movement on the TV (dx right, dy down) as a stylus movement in DS pixels.
static void stick_to_touch(int rot, int dx, int dy, int *tx, int *ty)
{
    if (rot == 1) { *tx = dy; *ty = -dx; }
    else if (rot == 3) { *tx = -dy; *ty = dx; }
    else { *tx = dx; *ty = dy; }
}

static int s_btnLabel;         // settings buttons=label: the controls' preset when no controls file exists (A = A)

// ---- Controls (core/common/hds_padmap.h): every DS key and player action on any pad control or chord.
// Profiles: game:\system\harissads_controls.ini for every game, game:\config\<GAMECODE>.ini for one game
// ("profile=game": its own map; "profile=all": the global one; gbaslot=rumble|none either way).
// Not read nor written in unattended runs (frames= / trace=): the defaults then, ini gbaslot= for the pak.
static HdsPadMap s_map;
static HdsPadState s_padState;
static int s_mapGame;          // the game's own profile is in use (edits go to its file)
static int s_gbaSlot;          // HDS_GBA_* for the game running (its config file)
static int s_rumbleFrames;     // frames the pad's motors keep running
static int s_rumbleOn;         // motors last set on
static int s_cursorX = 128, s_cursorY = 96;   // the stylus cursor (DS pixels, bottom screen)

#define ACTBIT(a) ((u64)1 << (a))

// The pad's controls held, as hds_padmap sources (triggers past 1/4, sticks past half).
static u32 pad_sources(const XINPUT_GAMEPAD *g)
{
    static const struct { WORD bit; int src; } btn[] = {
        { XINPUT_GAMEPAD_A, HDS_PAD_A }, { XINPUT_GAMEPAD_B, HDS_PAD_B }, { XINPUT_GAMEPAD_X, HDS_PAD_X },
        { XINPUT_GAMEPAD_Y, HDS_PAD_Y }, { XINPUT_GAMEPAD_LEFT_SHOULDER, HDS_PAD_LB },
        { XINPUT_GAMEPAD_RIGHT_SHOULDER, HDS_PAD_RB }, { XINPUT_GAMEPAD_START, HDS_PAD_START },
        { XINPUT_GAMEPAD_BACK, HDS_PAD_BACK }, { XINPUT_GAMEPAD_LEFT_THUMB, HDS_PAD_L3 },
        { XINPUT_GAMEPAD_RIGHT_THUMB, HDS_PAD_R3 }, { XINPUT_GAMEPAD_DPAD_UP, HDS_PAD_DUP },
        { XINPUT_GAMEPAD_DPAD_DOWN, HDS_PAD_DDOWN }, { XINPUT_GAMEPAD_DPAD_LEFT, HDS_PAD_DLEFT },
        { XINPUT_GAMEPAD_DPAD_RIGHT, HDS_PAD_DRIGHT },
    };
    u32 m = 0;
    int i;
    for (i = 0; i < (int)(sizeof(btn) / sizeof(btn[0])); i++)
        if (g->wButtons & btn[i].bit) m |= 1u << btn[i].src;
    if (g->bLeftTrigger > 64) m |= 1u << HDS_PAD_LT;
    if (g->bRightTrigger > 64) m |= 1u << HDS_PAD_RT;
    if (g->sThumbLY > 16000) m |= 1u << HDS_PAD_LSUP;
    if (g->sThumbLY < -16000) m |= 1u << HDS_PAD_LSDOWN;
    if (g->sThumbLX < -16000) m |= 1u << HDS_PAD_LSLEFT;
    if (g->sThumbLX > 16000) m |= 1u << HDS_PAD_LSRIGHT;
    if (g->sThumbRY > 16000) m |= 1u << HDS_PAD_RSUP;
    if (g->sThumbRY < -16000) m |= 1u << HDS_PAD_RSDOWN;
    if (g->sThumbRX < -16000) m |= 1u << HDS_PAD_RSLEFT;
    if (g->sThumbRX > 16000) m |= 1u << HDS_PAD_RSRIGHT;
    return m;
}

static int s_controlsOn;       // = s_settingsOn (set at start-up): profiles read and written

// write: the file to write (game:\ when it can be written, else cache:\); else the one to read (game:\ when it
// exists), so loading never creates a file
static void controls_global_path(char *out, int size, int write)
{
    char path[XB_PATH];
    FILE *t;
    xb_files_system("harissads_controls.ini", path, sizeof(path));
    t = fopen(path, write ? "ab" : "rb");
    _snprintf(out, size - 1, "%s", t ? path : "cache:\\harissads_controls.ini");
    out[size - 1] = 0;
    if (t) fclose(t);
}

static void controls_game_path(const char *code, char *out, int size)
{
    _snprintf(out, size - 1, "game:\\config\\%.4s.ini", code);
    out[size - 1] = 0;
}

static void controls_apply_file(const char *path, int *game, int *slot)
{
    u32 n = 0;
    char *t = (char *)load_file(path, &n), v[16];
    if (!t || !(t = (char *)realloc(t, n + 1))) return;
    t[n] = 0;
    if (game) *game = ini_str_in(t, "profile", v, sizeof(v)) && v[0] == 'g';
    if (slot && ini_str_in(t, "gbaslot", v, sizeof(v))) *slot = v[0] == 'r' ? HDS_GBA_RUMBLE : HDS_GBA_NONE;
    if (!game || *game) hds_padmap_parse(&s_map, t, n);
    free(t);
}

// The controls for a game (code NULL: the games list, the global profile only).
static void controls_load(const char *code)
{
    char path[64];
    hds_padmap_default(&s_map, s_btnLabel);
    s_mapGame = 0;
    s_gbaSlot = HDS_GBA_NONE;
    if (!s_controlsOn) return;
    controls_global_path(path, sizeof(path), 0);
    controls_apply_file(path, 0, 0);
    if (!code) return;
    controls_game_path(code, path, sizeof(path));
    controls_apply_file(path, &s_mapGame, &s_gbaSlot);
}

static void controls_save(const char *code)
{
    static char text[8192];
    char path[64];
    FILE *f;
    if (!s_controlsOn) return;
    hds_padmap_format(&s_map, text, sizeof(text));
    if (code)
    {
        CreateDirectory("game:\\config", NULL);
        controls_game_path(code, path, sizeof(path));
        if ((f = fopen(path, "w")) != 0)
        {
            fprintf(f, "# HarissaDS: this game's options (rewritten by the player)\nprofile=%s\ngbaslot=%s\n",
                    s_mapGame ? "game" : "all", s_gbaSlot == HDS_GBA_RUMBLE ? "rumble" : "none");
            if (s_mapGame) fputs(text, f);
            fclose(f);
        }
        if (s_mapGame) return;
    }
    controls_global_path(path, sizeof(path), 1);
    if ((f = fopen(path, "w")) != 0)
    {
        fprintf(f, "# HarissaDS: controls for every game (rewritten by the player; core/common/hds_padmap.h)\n");
        fputs(text, f);
        fclose(f);
    }
}

// The pad's motors for the Rumble Pak: on while its motor pulses come, a few frames after.
static void rumble_frame(HdsDs *ds)
{
    XINPUT_VIBRATION vib;
    int on;
    if (hds_ds_take_rumble(ds)) s_rumbleFrames = 4;
    else if (s_rumbleFrames > 0) s_rumbleFrames--;
    on = s_rumbleFrames > 0;
    if (on == s_rumbleOn) return;
    s_rumbleOn = on;
    vib.wLeftMotorSpeed = (WORD)(on ? 36000 : 0);
    vib.wRightMotorSpeed = (WORD)(on ? 36000 : 0);
    XInputSetState(0, &vib);
}

static void message_box(const char *title, const char *text);   // below
static void message_screen(const char *title, const char *text)
{
    s_menuSet = -1;   // (no game picture behind it)
    message_box(title, text);
}

// ---------------------------------------------------------------------------
// Game

enum { GAME_QUIT, GAME_BROWSER };

static int s_layout, s_frames, s_perf, s_frameCount, s_slot = 1, s_bigGuard;
static int s_prof;   // ini prof=1
static int s_bench2d = -1, s_bench2dRuns;   // ini bench2d=, bench2druns=
static int s_benchSpu = -1, s_benchSpuRuns;   // ini benchspu=, benchspuruns=
static int s_benchGx = -1, s_benchGxRuns;     // ini gxbench=, gxbenchruns=
static int s_jitProf;                         // ini jitprof=
static int s_stateLoop, s_stateLoops, s_stateLoopN;   // ini stateloop=N,M: loadstate= loaded again every N frames, M times, unpaced
static char s_loadState[64];                  // ini loadstate=
static int s_spuCheck;                        // ini spucheck=
static int s_gpu2d, s_gpu2dCheck, s_gpu2dLog;   // ini gpu2d=, gpu2dcheck=, gpu2dlog= (s_gpu2d: the path initialised)
static int s_timing, s_gxQuantum, s_gxInstant, s_sliceCap, s_spuBatch, s_mathInstant, s_spiInstant, s_cartInstant;   // ini timing=exact|fast (and its three parts)
static int s_stats;                            // ini stats=0|1|2: on-screen statistics (off, FPS badge, full panel)
static int s_gpu3d, s_gpu3dCheck, s_gpu3dPixels;             // ini gpu3d= (the GPU 3D renderer initialised), gpu3dcheck=
static IDirect3DTexture9 *s_shown[2];       // the textures last shown for each screen (menu background)
static u64 prof_clock(void) { return __mftb(); }   // the timebase: 49.875 MHz
static void save_flush(HdsDs *ds, int now);   // game saves, below
static FILE *s_trace;   // ini trace=1: per-frame hashes to game:\logs\harissads_trace.txt
static char s_toast[160];
static DWORD s_toastAt;         // GetTickCount() when the toast was set (0: none)
#define TOAST_MS 2500

// ---- Settings kept between sessions: game:\system\harissads_settings.ini (cache:\ when game:\ is
// read-only), written when a menu choice changes. Its values win over harissads.ini's for the
// keys the menus change (layout, stats, timing, slot, autostate). Not read nor written in
// unattended runs (frames= or trace= in harissads.ini), so test inis behave as written.
static int s_settingsOn;
static u32 s_shotAt[16];        // ini shotat=F,F,...: screenshots of these DS frames (as shown, game:\screenshots\<CODE>_fNNNNNN.png)
static int s_shotAtCount;
static u32 s_loadAt;            // ini loadstateat=F,FILE: FILE loaded at DS frame F (once)
static char s_loadAtName[64];
static int s_loadAtOn;
static int s_rewindTestAt = -1, s_rewindTestLen;   // ini rewindtest=F,N: rewind held N frames from frame F (scripted check)
static int s_uiTest = -1;      // ini uitest=N: the state slot path checked at frame N ("[uitest]" line)
static int s_timingSet = -1;   // the timing the user chose last (-1: harissads.ini / its default)
static int s_rtcSync = 1;      // Settings "DS clock" (rtc=): the DS clock follows the console's; 0: it starts at 2000-01-01
static int s_autoState = 1;    // a state in slot 0 ("Auto") when leaving a game, offered at its next start
static int s_lid;              // the lid closed (in-game menu "Close the lid"; the game may go to sleep)
static int s_uiLang = -1;      // the player's interface language (xb_lang.h; -1: the console's), Settings "Language"
static int s_lang = -1;        // DS language for the firmware's user settings (-1: the firmware's own; 0-5 Japanese..Spanish)
static char s_nick[11];        // player name for the firmware's user settings ("": the firmware's own)
static int s_volume = 100;     // sound volume in percent
static int s_startScreen = 1;  // the start screen (game icon, title, publisher) before each game

static const char *settings_path(void)
{
    static const char *path = 0;
    if (!path)
    {
        static char sys[XB_PATH];
        FILE *t;
        xb_files_system("harissads_settings.ini", sys, sizeof(sys));
        t = fopen(sys, "ab");
        path = t ? sys : "cache:\\harissads_settings.ini";
        if (t) fclose(t);
    }
    return path;
}

static void settings_save(void)
{
    FILE *f;
    if (!s_settingsOn || !(f = fopen(settings_path(), "w"))) return;
    fprintf(f, "# HarissaDS: the in-game menu's choices (rewritten by the player)\n");
    fprintf(f, "layout=%d\nstats=%d\nslot=%d\nautostate=%d\n", s_layout, s_stats, s_slot, s_autoState);
    if (s_uiLang >= 0) fprintf(f, "uilang=%s\n", xb_lang_code(s_uiLang));
    fprintf(f, "coverdl=%d\n", s_coverDl);
    fprintf(f, "updatecheck=%d\n", s_updateCheck ? 1 : 0);
    if (s_timingSet >= 0) fprintf(f, "timing=%s\n", s_timingSet ? "fast" : "exact");
    fprintf(f, "mic=%s\nmicgain=%d\nmicgate=%d\nmictalk=%d\nmicblow=%d\n", xb_mic_source_name(s_micCfg.source), s_micCfg.gainDb,
            s_micCfg.gate, s_micCfg.talk, s_micCfg.blow);
    fprintf(f, "language=%d\nnickname=%s\nbuttons=%s\nfilter=%d\neffect=%d\ncolours=%d\nghost=%d\ngap=%d\nintscale=%d\nswap=%d\nvolume=%d\nstartscreen=%d\nrewind=%d\naudiointerp=%d\nmicwav=%d\nhires3d=%d\n",
            s_lang, s_nick, s_btnLabel ? "label" : "position", s_screen.filter, s_screen.effect, s_colours, s_ghost, s_gap, s_intScale, s_swap, s_volume, s_startScreen,
            s_rewindOn, s_audioInterp, s_micWav, s_hires3d);
    fprintf(f, "wireless=%d\nrtc=%d\nframeskip=%d\n", s_wireless, s_rtcSync, s_frameSkip);
    fclose(f);
}

static void settings_load(void)
{
    static char buf[4096];
    char v[24];
    FILE *f = fopen(settings_path(), "rb");
    size_t n = 0;
    if (!f) return;
    n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    buf[n] = 0;
    if (ini_str_in(buf, "layout", v, sizeof(v))) s_layout = ((int)strtol(v, 0, 0) % LAYOUTS + LAYOUTS) % LAYOUTS;
    if (ini_str_in(buf, "stats", v, sizeof(v))) s_stats = ((int)strtol(v, 0, 0) % 3 + 3) % 3;
    if (ini_str_in(buf, "slot", v, sizeof(v))) s_slot = ((int)strtol(v, 0, 0) % 10 + 10) % 10;
    if (ini_str_in(buf, "autostate", v, sizeof(v))) s_autoState = strtol(v, 0, 0) != 0;
    if (ini_str_in(buf, "timing", v, sizeof(v))) s_timingSet = v[0] == 'f' || v[0] == 'F' || v[0] == '1';
    if (ini_str_in(buf, "language", v, sizeof(v))) { s_lang = (int)strtol(v, 0, 0); if (s_lang < -1 || s_lang > 5) s_lang = -1; }
    if (ini_str_in(buf, "uilang", v, sizeof(v))) s_uiLang = xb_lang_from_code(v);
    if (ini_str_in(buf, "coverdl", v, sizeof(v))) s_coverDl = strtol(v, 0, 0) != 0;
    if (ini_str_in(buf, "updatecheck", v, sizeof(v))) s_updateCheck = strtol(v, 0, 0) != 0;
    if (ini_str_in(buf, "nickname", v, sizeof(v))) { memcpy(s_nick, v, 10); s_nick[10] = 0; }
    if (ini_str_in(buf, "buttons", v, sizeof(v))) s_btnLabel = v[0] == 'l' || v[0] == 'L';
    {
        // screen= (oldest), filter= (0.1.x: 4 / 5 = LCD grid / scanlines), effect=
        char sv[24], fv[24], ev[24];
        int hs = ini_str_in(buf, "screen", sv, sizeof(sv)), hf = ini_str_in(buf, "filter", fv, sizeof(fv));
        int he = ini_str_in(buf, "effect", ev, sizeof(ev));
        hds_screenfx_load(&s_screen, hs ? sv : NULL, hf ? fv : NULL, he ? ev : NULL);
    }
    if (ini_str_in(buf, "colours", v, sizeof(v))) s_colours = strtol(v, 0, 0) != 0;
    if (ini_str_in(buf, "ghost", v, sizeof(v)))   // auto / off / all / flicker (numbers: 0 off, 1 all, 2 flicker)
    {
        if (v[0] >= '0' && v[0] <= '9') s_ghost = (int)strtol(v, 0, 0);
        else s_ghost = v[0] == 'o' ? XB_GHOST_OFF : v[0] == 'a' && v[1] == 'l' ? XB_GHOST_ALL : v[0] == 'f' ? XB_GHOST_FLICKER : -1;
        if (s_ghost < -1 || s_ghost > XB_GHOST_FLICKER) s_ghost = -1;
    }
    if (ini_str_in(buf, "gap", v, sizeof(v))) { s_gap = (int)strtol(v, 0, 0); s_gap = s_gap < 0 ? 0 : s_gap > 96 ? 96 : s_gap; }
    if (ini_str_in(buf, "intscale", v, sizeof(v))) s_intScale = strtol(v, 0, 0) != 0;
    if (ini_str_in(buf, "swap", v, sizeof(v))) s_swap = strtol(v, 0, 0) != 0;
    if (ini_str_in(buf, "startscreen", v, sizeof(v))) s_startScreen = strtol(v, 0, 0) != 0;
    if (ini_str_in(buf, "rewind", v, sizeof(v))) s_rewindOn = strtol(v, 0, 0) != 0;
    if (ini_str_in(buf, "rtc", v, sizeof(v))) s_rtcSync = strtol(v, 0, 0) != 0;
    if (ini_str_in(buf, "wireless", v, sizeof(v))) s_wireless = strtol(v, 0, 0) == 1;
    if (ini_str_in(buf, "micwav", v, sizeof(v))) s_micWav = strtol(v, 0, 0) != 0;
    if (ini_str_in(buf, "mic", v, sizeof(v)) && xb_mic_source_from_name(v) >= 0) s_micCfg.source = xb_mic_source_from_name(v);
    if (ini_str_in(buf, "micgain", v, sizeof(v))) s_micCfg.gainDb = (int)strtol(v, 0, 0);
    if (ini_str_in(buf, "micgate", v, sizeof(v))) s_micCfg.gate = (int)strtol(v, 0, 0) & 3;
    if (ini_str_in(buf, "mictalk", v, sizeof(v))) s_micCfg.talk = strtol(v, 0, 0) != 0;
    if (ini_str_in(buf, "micblow", v, sizeof(v))) s_micCfg.blow = strtol(v, 0, 0) != 0;
    if (ini_str_in(buf, "hires3d", v, sizeof(v))) s_hires3d = strtol(v, 0, 0) != 0;
    if (ini_str_in(buf, "frameskip", v, sizeof(v))) { s_frameSkip = (int)strtol(v, 0, 0); if (s_frameSkip < 0 || s_frameSkip > HDS_FRAMESKIP_MAX) s_frameSkip = 0; }
    if (ini_str_in(buf, "audiointerp", v, sizeof(v))) { s_audioInterp = (int)strtol(v, 0, 0); if (s_audioInterp < 0 || s_audioInterp > 2) s_audioInterp = 0; }
    if (ini_str_in(buf, "volume", v, sizeof(v))) { s_volume = (int)strtol(v, 0, 0); s_volume = s_volume < 0 ? 0 : s_volume > 100 ? 100 : s_volume; }
    HDS_INFO("[settings] language %d, nickname \"%s\", buttons by %s, filter %s, effect %s, colours %d, ghost %d, gap %d, intscale %d, swap %d, volume %d",
             s_lang, s_nick, s_btnLabel ? "label" : "position", hds_screenfx_filter_name(s_screen.filter), hds_screenfx_effect_name(s_screen.effect), s_colours, s_ghost, s_gap, s_intScale, s_swap, s_volume);
    HDS_INFO("[settings] %s: layout %d, stats %d, slot %d, autostate %d, timing %d", settings_path(), s_layout, s_stats, s_slot,
             s_autoState, s_timingSet);
}

// ---- Save states: game:\states\<GAMECODE>_<slot>.hds, slot 0 = "Auto" (written when leaving a
// game). Each with a preview, <GAMECODE>_<slot>.thm: "HDST", width, height (u32 LE), then
// width x height RGBA bytes (both screens stacked, half size).
#define THUMB_W 128
#define THUMB_H 192
static IDirect3DTexture9 *s_thumbRt;       // CPU-cached resolve target of the preview
static u8 s_thumbPx[THUMB_W * THUMB_H * 4];
static IDirect3DTexture9 *s_thumbTex;      // the preview shown in the menu
static int s_thumbSlot = -1;               // the slot s_thumbTex shows (-1: none loaded)
static char s_thumbDate[48];               // its state's date ("" when the slot is empty)

// (write: the game's folder is created)
static void state_file(const HdsDs *ds, int slot, const char *ext, int write, char *out, int size)
{
    char name[32];
    _snprintf(name, sizeof(name) - 1, "%.4s_%d%s", ds->cart.header.gameCode, slot, ext);
    name[sizeof(name) - 1] = 0;
    xb_files_path(HDS_FILES_STATES, name, write, out, size);
}

static void state_path(const HdsDs *ds, int slot, char *out, int size) { state_file(ds, slot, ".hds", 0, out, size); }
static void thumb_path(const HdsDs *ds, int slot, char *out, int size) { state_file(ds, slot, ".thm", 0, out, size); }

static void slot_name(int slot, char *out, int size)
{
    if (slot) _snprintf(out, size - 1, "%d", slot);
    else _snprintf(out, size - 1, "%s", TR("Auto"));
    out[size - 1] = 0;
}

// Status lines of the run loop (the words translated, the glyphs kept)
static const char *paused_line(void)
{
    static char t[192];
    _snprintf(t, sizeof(t) - 1, "%s  " UI_CH_MIDDOT "  %s", TR("Paused"), TR("BACK + A: resume, BACK + B: one frame"));
    t[sizeof(t) - 1] = 0;
    return t;
}

static const char *lid_line(int asleep)
{
    static char t[192];
    _snprintf(t, sizeof(t) - 1, "%s  " UI_CH_MIDDOT "  %s", asleep ? TR("Sleep mode (lid closed)") : TR("Lid closed"), TR("BACK: menu, Open the lid"));
    t[sizeof(t) - 1] = 0;
    return t;
}

static const char *chevron_line(const char *glyphs, const char *words)
{
    static char t[2][128];
    static int k;
    k ^= 1;
    _snprintf(t[k], sizeof(t[k]) - 1, "%s %s", glyphs, words);
    t[k][sizeof(t[k]) - 1] = 0;
    return t[k];
}

static void toast(const char *text)
{
    _snprintf(s_toast, sizeof(s_toast) - 1, "%s", text);
    s_toast[sizeof(s_toast) - 1] = 0;
    s_toastAt = GetTickCount() | 1;
}

static void toast_draw(void)
{
    DWORD age = GetTickCount() - s_toastAt;
    if (!s_toastAt) return;
    if (age >= TOAST_MS) { s_toastAt = 0; return; }
    UiToast(s_toast, (float)age, (float)TOAST_MS);
}

// ---- Menu frames: the frozen game (dimmed) behind the in-game menus, the backdrop in the games list ----

static void menu_background(void *user)
{
    (void)user;
    if (s_menuSet >= 0)
    {
        Layout l;
        make_layout(s_layout, &l);
        draw_screens(&l, s_shown[0] ? s_shown[0] : s_tex[s_menuSet][0], s_shown[1] ? s_shown[1] : s_tex[s_menuSet][1]);
        UiDim();
    }
    else UiBackdrop();
}

static void menu_begin(void)
{
    s_dev->Clear(0, NULL, D3DCLEAR_TARGET, s_menuSet >= 0 ? 0xFF000000 : UI_COL_BG_BOTTOM, 1.0f, 0);
    UiBegin(s_dev);
    menu_background(0);
}

static void menu_end(void)
{
    toast_draw();
    UiEnd();
    s_dev->Present(NULL, NULL, NULL, NULL);
}

// ---- Update ----
// A newer release the check found: the player chooses whether to install it now (ini updatecheck=3,
// checks: yes without asking). The install (xb_update) changes default.xex only; on success HarissaDS
// starts again in the new version, else nothing was changed and the list goes on.
static void update_panel(const char *title, const char *line, const char *note, float f, const char *foot)
{
    const float w = 760.0f, bw = w - 96.0f, bx = (UI_WIDTH - w) / 2 + 48.0f;
    float y;
    menu_begin();
    y = UiDialog(w, 300.0f, 0, title, foot);
    if (f >= 0.0f)
    {
        UiRoundRect(bx, y + 14.0f, bw, 12.0f, 6.0f, D3DCOLOR_ARGB(40, 255, 255, 255), D3DCOLOR_ARGB(40, 255, 255, 255));
        if (f > 0.0f) UiRoundRect(xb_lang_rtl() ? bx + bw - (bw * f < 12.0f ? 12.0f : bw * f) : bx, y + 14.0f, bw * f < 12.0f ? 12.0f : bw * f, 12.0f,
                                  6.0f, UI_COL_ACCENT_HI, UI_COL_ACCENT);
    }
    if (line) UiText(UI_REGULAR, 19, xb_lang_rtl() ? bx + bw : bx, y + 56.0f, UI_COL_TEXT2, line, xb_lang_rtl() ? UI_RIGHT : UI_LEFT);
    UiText(UI_REGULAR, 17, xb_lang_rtl() ? bx + bw : bx, y + 92.0f, UI_COL_TEXT3, note, xb_lang_rtl() ? UI_RIGHT : UI_LEFT);
    menu_end();
}

static void update_offer(const char *version)
{
    char ask[256], title[128], line[128];
    UpdateProgress p;
    DWORD doneAt = 0;
    int old = s_menuSet;
    s_menuSet = -1;
    _snprintf(ask, sizeof(ask) - 1, TR("HarissaDS %s is available (you have %s). Install it now?"), version,
              s_updateCheck >= 2 ? "0.0.0" : HDS_VERSION_STRING);
    ask[sizeof(ask) - 1] = 0;
    if (s_updateCheck != 3)
    {
        int yes = -1;
        UiInputInit(&s_input);
        while (yes < 0)
        {
            WORD b = UiInputPoll(&s_input);
            char buf[512];
            float y;
            if (b & XINPUT_GAMEPAD_A) yes = 1;
            else if (b & (XINPUT_GAMEPAD_B | XINPUT_GAMEPAD_BACK)) yes = 0;
            menu_begin();
            y = UiDialog(760.0f, 300.0f, 0, TR("Update"), TR("A:Install|B:Later"));
            UiTextWrap(UI_REGULAR, 21, 680.0f, 4, ask, buf, sizeof(buf));
            UiText(UI_REGULAR, 21, xb_lang_rtl() ? 980.0f : 300.0f, y + 16.0f, UI_COL_TEXT2, buf, xb_lang_rtl() ? UI_RIGHT : UI_LEFT);
            UiText(UI_REGULAR, 17, xb_lang_rtl() ? 980.0f : 300.0f, y + 130.0f, UI_COL_TEXT3, TR("Your saves, settings and games are kept."),
                   xb_lang_rtl() ? UI_RIGHT : UI_LEFT);
            menu_end();
        }
        if (!yes)
        {
            HDS_INFO("[update] %s declined", version);
            s_menuSet = old;
            return;
        }
    }
    HDS_INFO("[update] installing %s", version);
    ArtPause(1);   // the box art downloads wait (one download at a time is faster)
    UpdateInstallStart();
    UiInputInit(&s_input);
    for (;;)
    {
        WORD b = UiInputPoll(&s_input);
        float f = -1.0f;
        const char *foot = NULL, *note = TR("Your saves, settings and games are kept.");
        UpdateInstallState(&p);
        line[0] = 0;
        if (p.total) f = (float)((double)p.done / (double)p.total);
        switch (p.stage)
        {
        case UPDATE_DOWNLOAD:
            _snprintf(title, sizeof(title) - 1, TR("Downloading HarissaDS %s"), version);
            _snprintf(line, sizeof(line) - 1, TR("%u / %u MB"), (u32)(p.done >> 20), (u32)(p.total >> 20));
            foot = TR("B:Cancel");
            if (b & XINPUT_GAMEPAD_B) UpdateInstallCancel();
            break;
        case UPDATE_VERIFY: _snprintf(title, sizeof(title) - 1, "%s", TR("Checking the download")); break;
        case UPDATE_EXTRACT: _snprintf(title, sizeof(title) - 1, "%s", TR("Unpacking")); break;
        case UPDATE_INSTALL: _snprintf(title, sizeof(title) - 1, "%s", TR("Installing")); f = -1.0f; break;
        case UPDATE_DONE:
            f = 1.0f;
            if (UpdateDryRun())
            {
                // checks (ini updatedry=1): downloaded, verified and unpacked; nothing replaced
                _snprintf(title, sizeof(title) - 1, "%s", TR("Update"));
                _snprintf(line, sizeof(line) - 1, "%s", TR("Update checked (test run): nothing was replaced."));
                if (!doneAt) doneAt = GetTickCount();
                else if (GetTickCount() - doneAt > 3000)
                {
                    ArtPause(0);
                    s_menuSet = old;
                    return;
                }
                break;
            }
            _snprintf(title, sizeof(title) - 1, TR("HarissaDS %s is installed. Restarting..."), version);
            if (!doneAt) doneAt = GetTickCount();
            else if (GetTickCount() - doneAt > 2000)
            {
                xb_log_flush();
                xb_mic_shutdown();
                UpdateRestart();   // returns only if the launch failed
                doneAt = GetTickCount();
            }
            break;
        case UPDATE_CANCELLED:
            HDS_INFO("[update] download cancelled");
            ArtPause(0);
            s_menuSet = old;
            return;
        default:   // failed
            _snprintf(title, sizeof(title) - 1, "%s", TR("Update"));
            _snprintf(line, sizeof(line) - 1, "%s", TR("The update failed: nothing was changed."));
            note = p.error;   // (English: the reason, as logged)
            f = -1.0f;
            foot = TR("A:OK");
            if (b & (XINPUT_GAMEPAD_A | XINPUT_GAMEPAD_B))
            {
                ArtPause(0);
                s_menuSet = old;
                return;
            }
            break;
        }
        title[sizeof(title) - 1] = 0;
        line[sizeof(line) - 1] = 0;
        update_panel(title, line[0] ? line : NULL, note, f, foot);
    }
}

// A message in a dialog until A / B (or 8 s).
static void message_box(const char *title, const char *text)
{
    DWORD t0 = GetTickCount();
    UiInputInit(&s_input);
    while (GetTickCount() - t0 < 8000)
    {
        WORD b = UiInputPoll(&s_input);
        char buf[512];
        float y;
        if (b & (XINPUT_GAMEPAD_A | XINPUT_GAMEPAD_B | XINPUT_GAMEPAD_BACK)) break;
        menu_begin();
        y = UiDialog(760.0f, 330.0f, 0, title, TR("A:OK"));
        UiTextWrap(UI_REGULAR, 21, 680.0f, 5, text, buf, sizeof(buf));
        UiText(UI_REGULAR, 21, xb_lang_rtl() ? 980.0f : 300.0f, y + 16.0f, UI_COL_TEXT2, buf, xb_lang_rtl() ? UI_RIGHT : UI_LEFT);
        menu_end();
    }
    UiInputInit(&s_input);
}

// Draws the screens last shown at half size into the back buffer's corner and reads them back
// (the GPU 2D path leaves no software picture). Returns 1 with s_thumbPx filled.
static int thumb_grab(void)
{
    D3DLOCKED_RECT lr;
    D3DRECT r;
    RECT ur;
    D3DPOINT p;
    POINT up;
    static u32 lin[THUMB_W * THUMB_H];
    int i;
    if (!s_shown[0] || !s_shown[1]) return 0;
    if (!s_thumbRt && FAILED(s_dev->CreateTexture(THUMB_W, THUMB_H, 1, D3DUSAGE_CPU_CACHED_MEMORY, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT,
                                                  &s_thumbRt, NULL)))
        return 0;
    UiBegin(s_dev);
    UiImage(s_shown[0], 0.0f, 0.0f, (float)THUMB_W, THUMB_H / 2.0f, 0.0f, 0xFFFFFFFF);
    UiImage(s_shown[1], 0.0f, THUMB_H / 2.0f, (float)THUMB_W, THUMB_H / 2.0f, 0.0f, 0xFFFFFFFF);
    UiEnd();
    r.x1 = 0; r.y1 = 0; r.x2 = THUMB_W; r.y2 = THUMB_H;
    p.x = 0; p.y = 0;
    s_dev->Resolve(D3DRESOLVE_RENDERTARGET0, &r, s_thumbRt, &p, 0, 0, NULL, 0.0f, 0, NULL);
    s_dev->BlockUntilIdle();
    if (FAILED(s_thumbRt->LockRect(0, &lr, NULL, D3DLOCK_READONLY))) return 0;
    for (i = 0; i < THUMB_W * THUMB_H * 4; i += 128) __dcbf(i, lr.pBits);   // the GPU wrote behind the caches
    ur.left = 0; ur.top = 0; ur.right = THUMB_W; ur.bottom = THUMB_H;
    up.x = 0; up.y = 0;
    XGUntileSurface(lin, THUMB_W * 4, &up, lr.pBits, THUMB_W, THUMB_H, &ur, 4);
    s_thumbRt->UnlockRect(0);
    for (i = 0; i < THUMB_W * THUMB_H; i++)
    {
        u32 c = lin[i];   // A8R8G8B8 word
        s_thumbPx[i * 4 + 0] = (u8)(c >> 16);
        s_thumbPx[i * 4 + 1] = (u8)(c >> 8);
        s_thumbPx[i * 4 + 2] = (u8)c;
        s_thumbPx[i * 4 + 3] = 0xFF;
    }
    return 1;
}

// The preview and date of `slot` into s_thumbTex / s_thumbDate (kept until the slot changes).
static void thumb_show(const HdsDs *ds, int slot)
{
    char path[XB_PATH];
    u32 n = 0;
    u8 *t;
    WIN32_FILE_ATTRIBUTE_DATA fa;
    if (slot == s_thumbSlot) return;
    if (s_thumbTex) UiImageRelease(s_dev, s_thumbTex);
    s_thumbTex = 0;
    s_thumbDate[0] = 0;
    s_thumbSlot = slot;
    state_path(ds, slot, path, sizeof(path));
    if (GetFileAttributesEx(path, GetFileExInfoStandard, &fa))
    {
        SYSTEMTIME st;
        if (FileTimeToSystemTime(&fa.ftLastWriteTime, &st))
            _snprintf(s_thumbDate, sizeof(s_thumbDate) - 1, "%04d-%02d-%02d %02d:%02d", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute);
        else _snprintf(s_thumbDate, sizeof(s_thumbDate) - 1, "saved");
    }
    thumb_path(ds, slot, path, sizeof(path));
    t = load_file(path, &n);
    if (t && n == 12 + THUMB_W * THUMB_H * 4 && !memcmp(t, "HDST", 4) && hds_load_le32(t + 4) == THUMB_W && hds_load_le32(t + 8) == THUMB_H)
        s_thumbTex = UiImageCreate(s_dev, t + 12, THUMB_W, THUMB_H);
    free(t);
}

// Saves a state in `slot` (quiet: no toast, for the automatic one).
static void save_state_slot(HdsDs *ds, int slot, int quiet)
{
    u8 *buf = 0;
    u32 size = 0;
    char path[XB_PATH], msg[96], name[8];
    int err = hds_state_save(ds, &buf, &size);
    FILE *f;
    state_file(ds, slot, ".hds", 1, path, sizeof(path));
    slot_name(slot, name, sizeof(name));
    if (err || !(f = fopen(path, "wb")))
    {
        _snprintf(msg, sizeof(msg) - 1, TR("Save state failed: %s"), err ? TR(hds_state_error(err)) : TR("cannot write the file"));
        msg[sizeof(msg) - 1] = 0;
        if (!quiet) toast(msg);
        HDS_WARN("[state] %s: %s", path, msg);
        free(buf);
        return;
    }
    fwrite(buf, 1, size, f);
    fclose(f);
    free(buf);
    HDS_INFO("[state] saved %s (%u bytes)", path, size);
    if (thumb_grab())
    {
        u8 head[12];
        memcpy(head, "HDST", 4);
        hds_store_le32(head + 4, THUMB_W);
        hds_store_le32(head + 8, THUMB_H);
        state_file(ds, slot, ".thm", 1, path, sizeof(path));
        if ((f = fopen(path, "wb")) != 0)
        {
            fwrite(head, 1, 12, f);
            fwrite(s_thumbPx, 1, sizeof(s_thumbPx), f);
            fclose(f);
        }
    }
    s_thumbSlot = -1;   // reload the preview
    _snprintf(msg, sizeof(msg) - 1, TR("State %s saved (%u KB)"), name, (size + 1023) / 1024);
    msg[sizeof(msg) - 1] = 0;
    if (!quiet) toast(msg);
}

static void save_state(HdsDs *ds) { save_state_slot(ds, s_slot, 0); }

// Screenshot (action "Screenshot"): both screens as shown, unfiltered (a DS pixel per PNG pixel; a
// larger picture with high-resolution 3D), top above bottom, game:\screenshots\<GAMECODE>_<date>.png.
// Each screen is drawn into the back buffer's corner and read back (the GPU 2D path leaves no software picture).
static void screenshot(const HdsDs *ds, int scripted)
{
    IDirect3DTexture9 *rt = NULL;
    u8 *rgb;
    u32 *lin;
    int w = 256, h = 192, w1 = 256, h1 = 192, s, ok = 1;
    if (!s_shown[0] || !s_shown[1]) return;
    xb_screen_size(s_shown[0], &w, &h);
    xb_screen_size(s_shown[1], &w1, &h1);
    if (w1 > w) w = w1;   // 2x 3D: only engine A's screen is larger; the other one is scaled up
    if (h1 > h) h = h1;
    if (w > 1280 || h > 720) return;
    rgb = (u8 *)malloc((size_t)w * h * 2 * 3);
    lin = (u32 *)malloc((size_t)w * h * 4);
    if (rgb && lin && SUCCEEDED(s_dev->CreateTexture(w, h, 1, D3DUSAGE_CPU_CACHED_MEMORY, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &rt, NULL)))
    {
        for (s = 0; s < 2 && ok; s++)
        {
            D3DLOCKED_RECT lr;
            D3DRECT r;
            RECT ur;
            D3DPOINT p;
            POINT up;
            int i, sw, sh;
            xb_screen_size(s_shown[s], &sw, &sh);
            s_dev->Clear(0, NULL, D3DCLEAR_TARGET, 0xFF000000, 1.0f, 0);
            UiBegin(s_dev);
            if (sw == w && sh == h) xb_screen_draw_native(s_shown[s], 0.0f, 0.0f);
            else UiImage(s_shown[s], 0.0f, 0.0f, (float)w, (float)h, 0.0f, 0xFFFFFFFF);
            UiEnd();
            r.x1 = 0; r.y1 = 0; r.x2 = w; r.y2 = h;
            p.x = 0; p.y = 0;
            s_dev->Resolve(D3DRESOLVE_RENDERTARGET0, &r, rt, &p, 0, 0, NULL, 0.0f, 0, NULL);
            s_dev->BlockUntilIdle();
            if (FAILED(rt->LockRect(0, &lr, NULL, D3DLOCK_READONLY))) { ok = 0; break; }
            for (i = 0; i < w * h * 4; i += 128) __dcbf(i, lr.pBits);   // the GPU wrote behind the caches
            ur.left = 0; ur.top = 0; ur.right = w; ur.bottom = h;
            up.x = 0; up.y = 0;
            XGUntileSurface(lin, w * 4, &up, lr.pBits, w, h, &ur, 4);
            rt->UnlockRect(0);
            for (i = 0; i < w * h; i++)
            {
                u8 *d = rgb + ((size_t)s * w * h + i) * 3;
                d[0] = (u8)(lin[i] >> 16);
                d[1] = (u8)(lin[i] >> 8);
                d[2] = (u8)lin[i];
            }
        }
        rt->Release();
    }
    else ok = 0;
    if (ok)
    {
        char path[XB_PATH], name[48], msg[192];
        SYSTEMTIME st;
        GetLocalTime(&st);
        if (scripted)   // ini shotat=: named by the DS frame
            _snprintf(name, sizeof(name) - 1, "%.4s_f%06u.png", ds->cart.header.gameCode, (unsigned)ds->frames);
        else
            _snprintf(name, sizeof(name) - 1, "%.4s_%04d%02d%02d_%02d%02d%02d.png", ds->cart.header.gameCode,
                      st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
        name[sizeof(name) - 1] = 0;
        xb_files_path(HDS_FILES_SHOTS, name, 1, path, sizeof(path));
        if (hds_png_write_rgb(path, rgb, w, h * 2) == 0)
        {
            _snprintf(msg, sizeof(msg) - 1, TR("Screenshot: %s"), name);
            HDS_INFO("[shot] %s (%dx%d)", path, w, h * 2);
        }
        else _snprintf(msg, sizeof(msg) - 1, TR("Screenshot not written"));
        msg[sizeof(msg) - 1] = 0;
        toast(msg);
    }
    else
    {
        toast(TR("Screenshot failed"));
        HDS_INFO("[shot] failed (%dx%d)", w, h);
    }
    free(rgb);
    free(lin);
}

// Loads a state file (ini loadstate= / loadstateat=: next to the xex unless the name has a ':'). Returns 0 when loaded.
static int load_state_file(HdsDs *ds, const char *name)
{
    char path[96];
    FILE *f;
    int err = -1;
    _snprintf(path, sizeof(path) - 1, strchr(name, ':') ? "%s" : "game:\\%s", name);
    path[sizeof(path) - 1] = 0;
    if ((f = fopen(path, "rb")) != 0)
    {
        u8 *buf;
        long size;
        fseek(f, 0, SEEK_END);
        size = ftell(f);
        fseek(f, 0, SEEK_SET);
        buf = (u8 *)malloc((size_t)size);
        if (buf && fread(buf, 1, (size_t)size, f) == (size_t)size)
        {
            err = hds_state_load(ds, buf, (u32)size);
            if (err) HDS_WARN("[state] %s: %s", path, hds_state_error(err));
            else HDS_INFO("[state] loaded %s (frame %d)", path, (int)ds->frames);
        }
        free(buf);
        fclose(f);
    }
    else
        HDS_WARN("[state] cannot open %s", path);
    return err;
}

// ini stateloop=: loadstate= again, read from the disk once.
static int state_loop_load(HdsDs *ds)
{
    static u8 *buf;
    static u32 size;
    char path[96];
    if (!buf)
    {
        _snprintf(path, sizeof(path) - 1, strchr(s_loadState, ':') ? "%s" : "game:\\%s", s_loadState);
        path[sizeof(path) - 1] = 0;
        buf = load_file(path, &size);
    }
    return !buf || hds_state_load(ds, buf, size) != 0;
}

// Loads `slot`'s state. Returns 0 when loaded.
static int load_state_slot(HdsDs *ds, int slot)
{
    char path[XB_PATH], msg[96], name[8];
    u32 size = 0;
    u8 *buf;
    int err;
    state_path(ds, slot, path, sizeof(path));
    slot_name(slot, name, sizeof(name));
    buf = load_file(path, &size);
    if (!buf)
    {
        _snprintf(msg, sizeof(msg) - 1, TR("No state in slot %s"), name);
        msg[sizeof(msg) - 1] = 0;
        toast(msg);
        return -1;
    }
    err = hds_state_load(ds, buf, size);
    free(buf);
    if (err) _snprintf(msg, sizeof(msg) - 1, TR("Load state failed: %s"), TR(hds_state_error(err)));
    else _snprintf(msg, sizeof(msg) - 1, TR("State %s loaded"), name);
    msg[sizeof(msg) - 1] = 0;
    toast(msg);
    HDS_INFO("[state] load %s: %s", path, err ? hds_state_error(err) : "ok");
    return err ? -1 : 0;
}

static void load_state(HdsDs *ds) { load_state_slot(ds, s_slot); }

// ---- Cheats: Action Replay DS codes, named cheats (core/cheat/hds_cheatfile.h). The file is
// game:\cheats\<GAMECODE>.txt, or one with the ROM's file name (hds_cheat_file_rank); a folder named
// "cheat" is read too. Each named cheat is turned on or off in the in-game menu; the ones turned off are
// kept in game:\cheats\<GAMECODE>.cfg ("off=N,N,..."). Without that file every cheat is on (as before).
// A RetroArch file has hundreds of cheats and says itself which are on (usually none); "on=N,N,..." is written
// when fewer are on than off.
#define MAX_CHEATS 4096
static HdsArdsList *s_cheatAll;   // every code line of the file
static HdsCheat *s_cheat;         // MAX_CHEATS of them; .first counts in s_cheatAll
static int s_nCheats;
static char s_cheatFile[MAX_PATH];   // the file found for the game running, "" when there is none

static void cheats_build(void)
{
    int i, k;
    if (!s_cheats || !s_cheatAll) return;
    memset(s_cheats, 0, sizeof(HdsArdsList));
    for (i = 0; i < s_nCheats; i++)
    {
        if (!s_cheat[i].on) continue;
        for (k = 0; k < s_cheat[i].count && s_cheats->count < HDS_ARDS_MAX_CODES; k++)
        {
            s_cheats->code[s_cheats->count][0] = s_cheatAll->code[s_cheat[i].first + k][0];
            s_cheats->code[s_cheats->count][1] = s_cheatAll->code[s_cheat[i].first + k][1];
            s_cheats->count++;
        }
        // a condition left open in one cheat must not hold for the next one
        if (s_cheats->count < HDS_ARDS_MAX_CODES)
        {
            s_cheats->code[s_cheats->count][0] = 0xD2000000u;
            s_cheats->code[s_cheats->count][1] = 0;
            s_cheats->count++;
        }
    }
}

static void cheats_cfg_path(const HdsDs *ds, char *out, int size)
{
    _snprintf(out, size - 1, "game:\\cheats\\%.4s.cfg", ds->cart.header.gameCode);
    out[size - 1] = 0;
}

static void cheats_save_cfg(const HdsDs *ds)
{
    char path[64];
    FILE *f;
    int i, n = 0, on = 0;
    cheats_cfg_path(ds, path, sizeof(path));
    if (!(f = fopen(path, "w"))) return;
    for (i = 0; i < s_nCheats; i++) on += s_cheat[i].on;
    on = on * 2 < s_nCheats;   // list the ones that are on
    fprintf(f, on ? "on=" : "off=");
    for (i = 0; i < s_nCheats; i++)
        if (s_cheat[i].on == on) fprintf(f, "%s%d", n++ ? "," : "", i);
    fprintf(f, "\n");
    fclose(f);
}

// The best file for this game in game:\cheats, else in game:\cheat ("" when none has its name).
static void cheats_find(const char *gameCode, const char *romFile)
{
    static const char *const dir[2] = { "game:\\cheats", "game:\\cheat" };
    int d;
    s_cheatFile[0] = 0;
    for (d = 0; d < 2 && !s_cheatFile[0]; d++)
    {
        WIN32_FIND_DATA fd;
        HANDLE h;
        char pat[40];
        int best = 0;
        _snprintf(pat, sizeof(pat) - 1, "%s\\*", dir[d]);
        pat[sizeof(pat) - 1] = 0;
        h = FindFirstFile(pat, &fd);
        if (h == INVALID_HANDLE_VALUE) continue;
        do
        {
            int r = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ? 0 : hds_cheat_file_rank(fd.cFileName, gameCode, romFile);
            if (r <= best) continue;
            best = r;
            _snprintf(s_cheatFile, sizeof(s_cheatFile) - 1, "%s\\%s", dir[d], fd.cFileName);
            s_cheatFile[sizeof(s_cheatFile) - 1] = 0;
        } while (FindNextFile(h, &fd));
        FindClose(h);
    }
}

static void cheats_load(const HdsDs *ds, const char *romPath)
{
    const char *romFile = strrchr(romPath, '\\');
    char code[5], *text;
    int i;
    if (!s_cheats) s_cheats = (HdsArdsList *)calloc(1, sizeof(HdsArdsList));
    if (!s_cheatAll) s_cheatAll = (HdsArdsList *)calloc(1, sizeof(HdsArdsList));
    if (!s_cheat) s_cheat = (HdsCheat *)calloc(MAX_CHEATS, sizeof(HdsCheat));
    s_nCheats = 0;
    s_cheatFile[0] = 0;
    if (!s_cheats || !s_cheatAll || !s_cheat) return;
    memset(s_cheats, 0, sizeof(HdsArdsList));
    memset(s_cheatAll, 0, sizeof(HdsArdsList));
    memcpy(code, ds->cart.header.gameCode, 4);
    code[4] = 0;
    cheats_find(code, romFile ? romFile + 1 : romPath);
    if (!s_cheatFile[0]) return;
    {
        u32 n = 0;
        u8 *raw = load_file(s_cheatFile, &n);
        text = raw ? hds_cheat_text(raw, n) : 0;
        free(raw);
    }
    if (!text) return;
    s_nCheats = hds_cheat_parse(text, s_cheatAll, s_cheat, MAX_CHEATS);
    free(text);
    for (i = 0; i < s_nCheats; i++)
    {
        if (!s_cheat[i].name[0]) _snprintf(s_cheat[i].name, sizeof(s_cheat[0].name) - 1, TR("Codes %d"), i + 1);
        s_cheat[i].name[sizeof(s_cheat[0].name) - 1] = 0;
    }
    {
        char path[64], *cfg, *v;
        int size, on = 0;
        cheats_cfg_path(ds, path, sizeof(path));
        cfg = load_text(path);
        size = cfg ? (int)strlen(cfg) + 1 : 0;
        v = cfg ? (char *)malloc((size_t)size) : 0;
        if (v && (ini_str_in(cfg, "off", v, size) || (on = ini_str_in(cfg, "on", v, size)) != 0))
        {
            char *p = v;
            for (i = 0; i < s_nCheats; i++) s_cheat[i].on = !on;
            while (*p)
            {
                char *end;
                long k = strtol(p, &end, 10);
                if (end == p) { p++; continue; }
                if (k >= 0 && k < s_nCheats) s_cheat[k].on = on;
                p = end;
            }
        }
        free(v);
        free(cfg);
    }
    cheats_build();
    HDS_INFO("[cheats] %s: %d cheats, %d code lines, %d lines running (separators included)", s_cheatFile, s_nCheats, s_cheatAll->count, s_cheats->count);
    if (s_nCheats)
    {
        // said at the start, so a file in the wrong place or with another name is noticed
        char t[96], v[64];
        int on = 0;
        for (i = 0; i < s_nCheats; i++) on += s_cheat[i].on;
        _snprintf(v, sizeof(v) - 1, TR("%d of %d on"), on, s_nCheats);
        v[sizeof(v) - 1] = 0;
        _snprintf(t, sizeof(t) - 1, "%s: %s", TR("Cheats"), v);
        t[sizeof(t) - 1] = 0;
        toast(t);
    }
}

// The cheats list (in-game menu "Cheats"): A turns the selected one on or off, B goes back.
#define CHEAT_ROWS 10
static void cheats_menu(const HdsDs *ds, int set)
{
    int sel = 0, changed = 0, i;
    s_menuSet = set;
    if (!s_nCheats)
    {
        char text[512];
        if (s_cheatFile[0]) _snprintf(text, sizeof(text) - 1, TR("No Action Replay codes in\n%s"), s_cheatFile);
        else
        {
            // the file's name with this game's code in the place of "<GAME CODE>"
            const char *t = TR("No cheats for this game.\nPut Action Replay codes in\ngame:\\cheats\\<GAME CODE>.txt");
            const char *lt = strchr(t, '<'), *gt = lt ? strchr(lt, '>') : 0;
            if (gt) _snprintf(text, sizeof(text) - 1, "%.*s%.4s%s", (int)(lt - t), t, ds->cart.header.gameCode, gt + 1);
            else _snprintf(text, sizeof(text) - 1, "%s", t);
        }
        text[sizeof(text) - 1] = 0;
        message_box(TR("Cheats"), text);
        return;
    }
    UiInputInit(&s_input);
    for (;;)
    {
        WORD b = UiInputPoll(&s_input);
        UiMenu m;
        int top;
        char title[96];
        if (b & (XINPUT_GAMEPAD_B | XINPUT_GAMEPAD_BACK)) break;
        if (b & XINPUT_GAMEPAD_DPAD_UP) sel = (sel + s_nCheats - 1) % s_nCheats;
        if (b & XINPUT_GAMEPAD_DPAD_DOWN) sel = (sel + 1) % s_nCheats;
        if (b & XINPUT_GAMEPAD_LEFT_SHOULDER) sel = sel >= CHEAT_ROWS ? sel - CHEAT_ROWS : 0;
        if (b & XINPUT_GAMEPAD_RIGHT_SHOULDER) sel = sel + CHEAT_ROWS < s_nCheats ? sel + CHEAT_ROWS : s_nCheats - 1;
        if (b & (XINPUT_GAMEPAD_A | XINPUT_GAMEPAD_DPAD_LEFT | XINPUT_GAMEPAD_DPAD_RIGHT))
        {
            s_cheat[sel].on ^= 1;
            changed = 1;
        }
        top = sel / CHEAT_ROWS * CHEAT_ROWS;
        _snprintf(title, sizeof(title) - 1, "%s  %d / %d", TR("Cheats"), sel + 1, s_nCheats);
        title[sizeof(title) - 1] = 0;
        UiMenuClear(&m, title, TR("A:On/Off|LB/RB:Page|B:Back"));
        m.w = 760.0f;
        for (i = top; i < s_nCheats && i < top + CHEAT_ROWS; i++) UiMenuAdd(&m, i, s_cheat[i].name, UiChev(s_cheat[i].on ? TR("On") : TR("Off")));
        m.sel = sel - top;
        menu_begin();
        UiMenuDraw(&m);
        menu_end();
    }
    if (changed)
    {
        CreateDirectory("game:\\cheats", NULL);
        cheats_save_cfg(ds);
        cheats_build();
        HDS_INFO("[cheats] %d code lines on", s_cheats ? s_cheats->count : 0);
    }
}

// Waits for a control (or two pressed together: the first held, then the second) and its release.
// Returns 1 with the chord, 0 when nothing came in 6 s.
static int capture_chord(HdsPadChord *c, const char *what)
{
    XINPUT_STATE st;
    DWORD t0 = GetTickCount();
    int a = 0, b = 0, released = 0;
    for (;;)
    {
        u32 held = 0;
        int i;
        if (UiFrontPad(&st) >= 0) held = pad_sources(&st.Gamepad);
        if (!released) { if (!held) { released = 1; t0 = GetTickCount(); } }
        else if (!a)
        {
            for (i = 1; i < HDS_PAD_COUNT && !a; i++) if (held & (1u << i)) a = i;
            if (!a && GetTickCount() - t0 > 6000) return 0;
        }
        else
        {
            for (i = 1; i < HDS_PAD_COUNT && !b; i++) if (i != a && (held & (1u << i))) b = i;
            if (!held) break;
        }
        {
            float y0;
            menu_begin();
            y0 = UiDialog(800.0f, 330.0f, 0, what, NULL);
            UiText(UI_REGULAR, 21, 640.0f, y0 + 20.0f, UI_COL_TEXT2, TR("Press a control, or hold one and press a second (a combination)"), UI_CENTER);
            if (a)
            {
                char t[96];
                _snprintf(t, sizeof(t) - 1, b ? "%s + %s" : "%s", TR(hds_padmap_source_label(a)), TR(hds_padmap_source_label(b)));
                t[sizeof(t) - 1] = 0;
                UiText(UI_BOLD, 30, 640.0f, y0 + 90.0f, UI_COL_ACCENT_HI, t, UI_CENTER);
            }
            else
            {
                // waiting: three pulsing dots
                float now = UiTime();
                int d;
                for (d = 0; d < 3; d++)
                    UiCircle(640.0f - 18.0f + d * 18.0f, y0 + 90.0f, 5.0f, UiAlpha(UI_COL_ACCENT_HI, 0.35f + 0.65f * (0.5f + 0.5f * sinf(now * 6.0f - d * 0.9f))));
            }
            UiText(UI_REGULAR, 17, 640.0f, y0 + 160.0f, UI_COL_TEXT3, TR("Nothing for 6 seconds: unchanged"), UI_CENTER);
            menu_end();
        }
    }
    c->a = (u8)a;
    c->b = (u8)b;
    UiInputInit(&s_input);
    return 1;
}

// An action's controls for the Controls screen (hds_padmap_binding_label with the names translated).
static void binding_label(int act, char *out, int size)
{
    int n = 0, k;
    out[0] = 0;
    for (k = 0; k < HDS_PADMAP_ALTS; k++)
    {
        const HdsPadChord *c = &s_map.bind[act][k];
        if (!c->a) continue;
        if (c->b)
            n += _snprintf(out + n, size - 1 - n, "%s%s + %s", n ? ", " : "", TR(hds_padmap_source_label(c->a)), TR(hds_padmap_source_label(c->b)));
        else
            n += _snprintf(out + n, size - 1 - n, "%s%s", n ? ", " : "", TR(hds_padmap_source_label(c->a)));
        if (n < 0 || n >= size - 1) { n = size - 1; break; }
    }
    out[size - 1] = 0;
    if (!n) _snprintf(out, size - 1, "%s", TR("None"));
}

// Controls (browser Y: every game; in-game menu "Controls": this game, or every game). code: the
// running game's code, NULL in the games list. cursorX / Y: the stylus, for "set the tap point here".
static void controls_menu(const char *code, int set, int cursorX, int cursorY)
{
    enum { C_PROFILE, C_RESET, C_CURSOR, C_SPEED, C_TURBO, C_RUMBLE, C_ACTIONS };
    const int nRows = C_ACTIONS + HDS_ACT_COUNT, page = 10;
    static const char *const cursorName[3] = { TRN("Right stick"), TRN("Left stick"), TRN("None") };
    int sel = 0, top = 0, dirty = 0, preset = s_btnLabel, i;
    s_menuSet = set;
    UiInputInit(&s_input);
    for (;;)
    {
        WORD b = UiInputPoll(&s_input);
        int lr = (b & XINPUT_GAMEPAD_DPAD_LEFT) ? -1 : (b & XINPUT_GAMEPAD_DPAD_RIGHT) ? 1 : 0;
        int act = sel - C_ACTIONS;
        if (b & XINPUT_GAMEPAD_DPAD_DOWN) sel = (sel + 1) % nRows;
        if (b & XINPUT_GAMEPAD_DPAD_UP) sel = (sel + nRows - 1) % nRows;
        if (b & XINPUT_GAMEPAD_RIGHT_SHOULDER) sel = sel + page < nRows ? sel + page : nRows - 1;
        if (b & XINPUT_GAMEPAD_LEFT_SHOULDER) sel = sel > page ? sel - page : 0;
        if (!code && (sel == C_PROFILE || sel == C_RUMBLE)) sel = (b & XINPUT_GAMEPAD_DPAD_UP) || (b & XINPUT_GAMEPAD_LEFT_SHOULDER) ? (sel + nRows - 1) % nRows : sel + 1;
        if (b & XINPUT_GAMEPAD_B) break;
        act = sel - C_ACTIONS;
        if (lr || (b & XINPUT_GAMEPAD_A))
        {
            int step = lr ? lr : 1;
            switch (sel)
            {
            case C_PROFILE:
                // this game's own controls (a copy of the current ones), or back to every game's
                s_mapGame ^= 1;
                if (!s_mapGame)
                {
                    controls_save(code);   // the game's file: profile=all
                    controls_load(code);
                }
                dirty = 1;
                break;
            case C_RESET:
                if (lr) preset ^= 1;
                else
                {
                    HdsPadMap old = s_map;
                    hds_padmap_default(&s_map, preset);
                    s_map.cursor = old.cursor;
                    s_map.cursorSpeed = old.cursorSpeed;
                    memcpy(s_map.tapX, old.tapX, sizeof(old.tapX));
                    memcpy(s_map.tapY, old.tapY, sizeof(old.tapY));
                    toast(preset ? TR("Controls reset (A = A)") : TR("Controls reset (A = B, as on the DS)"));
                    dirty = 1;
                }
                break;
            case C_CURSOR: s_map.cursor = (s_map.cursor + 3 + step) % 3; dirty = 1; break;
            case C_SPEED: s_map.cursorSpeed = s_map.cursorSpeed + step < 1 ? 10 : s_map.cursorSpeed + step > 10 ? 1 : s_map.cursorSpeed + step; dirty = 1; break;
            case C_TURBO: s_map.turboRate = s_map.turboRate + step < 1 ? 10 : s_map.turboRate + step > 10 ? 1 : s_map.turboRate + step; dirty = 1; break;
            case C_RUMBLE: s_gbaSlot = s_gbaSlot == HDS_GBA_RUMBLE ? HDS_GBA_NONE : HDS_GBA_RUMBLE; dirty = 1; break;
            default:
                if (b & XINPUT_GAMEPAD_A)
                {
                    HdsPadChord c;
                    if (capture_chord(&c, TR(hds_padmap_action_label(act))))
                    {
                        s_map.bind[act][0] = c;
                        dirty = 1;
                    }
                }
                break;
            }
        }
        if (sel >= C_ACTIONS && (b & XINPUT_GAMEPAD_Y))
        {
            HdsPadChord c;
            if (capture_chord(&c, TR("Second control")))
            {
                s_map.bind[act][1] = c;
                dirty = 1;
            }
        }
        if (sel >= C_ACTIONS && (b & XINPUT_GAMEPAD_X))
        {
            if (act == HDS_ACT_MENU) toast(TR("The menu needs a control"));
            else
            {
                memset(s_map.bind[act], 0, sizeof(s_map.bind[act]));
                dirty = 1;
            }
        }
        if (sel >= C_ACTIONS && act < HDS_ACT_DS_COUNT && (b & XINPUT_GAMEPAD_START))
        {
            s_map.turbo ^= 1u << act;
            dirty = 1;
        }
        if (sel >= C_ACTIONS && act >= HDS_ACT_TAP1 && act < HDS_ACT_TAP1 + HDS_PADMAP_TAPS && (b & UI_BTN_LT) && code)
        {
            s_map.tapX[act - HDS_ACT_TAP1] = cursorX;
            s_map.tapY[act - HDS_ACT_TAP1] = cursorY;
            toast(TR("Tap point set to the stylus position"));
            dirty = 1;
        }
        top = sel / page * page;
        {
            UiMenu m;
            char title[96], where[128];
            float mx, my, mw, mh;
            _snprintf(title, sizeof(title) - 1, "%s  %d / %d", TR("Controls"), sel + 1, nRows);
            title[sizeof(title) - 1] = 0;
            if (sel < C_ACTIONS) UiMenuClear(&m, title, TR("A / DPAD:Change|LB / RB:Page|B:Back"));
            else if (act < HDS_ACT_DS_COUNT) UiMenuClear(&m, title, TR("A:Set|Y:Second|X:Clear|START:Turbo|B:Back"));
            else if (act >= HDS_ACT_TAP1 && act < HDS_ACT_TAP1 + HDS_PADMAP_TAPS) UiMenuClear(&m, title, code ? TR("A:Set|Y:Second|X:Clear|LT:Point = stylus|B:Back") : TR("A:Set|Y:Second|X:Clear|B:Back"));
            else UiMenuClear(&m, title, TR("A:Set|Y:Second|X:Clear|B:Back"));
            m.w = 900.0f;
            for (i = top; i < nRows && i < top + page; i++)
            {
                char name[96], v[96];
                int a = i - C_ACTIONS, dim = 0, k;
                name[0] = v[0] = 0;
                switch (i)
                {
                case C_PROFILE:
                    _snprintf(name, sizeof(name) - 1, "%s", TR("Profile"));
                    _snprintf(v, sizeof(v) - 1, s_mapGame ? TR("This game (%.4s)") : TR("Every game"), code);
                    _snprintf(v, sizeof(v) - 1, "%s", UiChev(v));
                    dim = !code;
                    break;
                case C_RESET:
                    _snprintf(name, sizeof(name) - 1, "%s", TR("Reset all"));
                    _snprintf(v, sizeof(v) - 1, "%s", UiChev(preset ? TR("A = A (by label)") : TR("A = B (as on the DS)")));
                    break;
                case C_CURSOR:
                    _snprintf(name, sizeof(name) - 1, "%s", TR("Stylus moved by"));
                    _snprintf(v, sizeof(v) - 1, "%s", UiChev(TR(cursorName[s_map.cursor])));
                    break;
                case C_SPEED:
                    _snprintf(name, sizeof(name) - 1, "%s", TR("Stylus speed"));
                    _snprintf(v, sizeof(v) - 1, "< %d >", s_map.cursorSpeed);
                    break;
                case C_TURBO:
                    _snprintf(name, sizeof(name) - 1, "%s", TR("Turbo speed"));
                    _snprintf(v, sizeof(v) - 1, TR("%.1f presses a second"), 60.0 / (2.0 * s_map.turboRate));
                    _snprintf(v, sizeof(v) - 1, "%s", UiChev(v));
                    break;
                case C_RUMBLE:
                    _snprintf(name, sizeof(name) - 1, "%s", TR("Rumble Pak (this game)"));
                    _snprintf(v, sizeof(v) - 1, "%s", UiChev(s_gbaSlot == HDS_GBA_RUMBLE ? TR("Inserted") : TR("None")));
                    dim = !code;
                    break;
                default:
                    _snprintf(name, sizeof(name) - 1, "%s%s", TR(hds_padmap_action_label(a)),
                              a < HDS_ACT_DS_COUNT && ((s_map.turbo >> a) & 1) ? TR("  (turbo)") : "");
                    binding_label(a, v, sizeof(v));
                    if (a >= HDS_ACT_TAP1 && a < HDS_ACT_TAP1 + HDS_PADMAP_TAPS)
                    {
                        size_t n = strlen(v);
                        _snprintf(v + n, sizeof(v) - 1 - n, "  @ %d,%d", s_map.tapX[a - HDS_ACT_TAP1], s_map.tapY[a - HDS_ACT_TAP1]);
                    }
                    break;
                }
                name[sizeof(name) - 1] = v[sizeof(v) - 1] = 0;
                k = UiMenuAdd(&m, i, name, v);
                if (k >= 0) m.off[k] = dim;
            }
            m.sel = sel - top;
            menu_begin();
            UiMenuDraw(&m);
            // where the controls are kept, on the title's line
            _snprintf(where, sizeof(where) - 1, "%s",
                      code ? (s_mapGame ? TR("Saved for this game") : TR("Saved for every game")) : TR("Saved for every game (per-game: in-game menu)"));
            where[sizeof(where) - 1] = 0;
            UiMenuRect(&m, &mx, &my, &mw, &mh);
            UiText(UI_REGULAR, 17, xb_lang_rtl() ? mx + 40 : mx + mw - 40, my + 50, UI_COL_TEXT3, where, xb_lang_rtl() ? UI_LEFT : UI_RIGHT);
            menu_end();
        }
    }
    if (dirty) controls_save(code);
    UiInputInit(&s_input);
}

// On-screen statistics (ini stats=, the in-game menu's "Statistics"), refreshed twice a second:
//   FPS   emulated frames shown per second, and the speed against the DS (59.83 frames a second);
//   CPU   emulation time per frame on the main hardware thread, and its share of a DS frame's time;
//   RAM   physical memory in use / installed (GlobalMemoryStatus: the whole console);
//   Video the output mode and the size each DS screen (256x192) is drawn at; the renderers in use.
struct Stats
{
    LARGE_INTEGER t0;
    int frames;      // drawn
    int skipped;     // emulated, not drawn (frame skip)
    double emuMs;
    char badge[96], line[5][160];
};
static Stats s_st;
static const char *s_timingName[2] = { TRN("Exact (can be slow)"), TRN("Recommended mode") };

// Timing mode (ini timing=, the in-game menu's "Timing"): exact = the reference model (with the
// ini's own gxquantum= / gxinstant= / slicecap=, all off by default); fast = geometry commands take
// no engine time, 512-cycle CPU slices and 3D events (hds_ds.h: results differ from the exact mode).
static void apply_timing(HdsDs *ds)
{
    hds_ds_set_gx_quantum(ds, s_timing ? 512 : s_gxQuantum);
    hds_ds_set_gx_instant(ds, s_timing ? 1 : s_gxInstant);
    hds_ds_set_slice_cap(ds, s_timing ? 512 : s_sliceCap);
    hds_ds_set_spu_batch(ds, s_timing && s_spuBatch < 2 ? 8 : s_spuBatch);
    hds_ds_set_math_instant(ds, s_timing || s_mathInstant);
    hds_ds_set_spi_instant(ds, s_timing || s_spiInstant);
    hds_ds_set_cart_instant(ds, s_timing || s_cartInstant);
}
static const char *s_statsName[3] = { TRN("Off"), TRN("FPS"), TRN("Full") };

// A frame that was not drawn (frame skip): in the speed, not in the FPS
static void stats_skipped(double emuMs)
{
    s_st.skipped++;
    s_st.emuMs += emuMs;
}

static void stats_frame(double emuMs, const Layout *l, int jit)
{
    LARGE_INTEGER now, freq;
    double sec;
    QueryPerformanceCounter(&now);
    QueryPerformanceFrequency(&freq);
    if (!s_st.t0.QuadPart) s_st.t0 = now;
    s_st.frames++;
    s_st.emuMs += emuMs;
    sec = (double)(now.QuadPart - s_st.t0.QuadPart) / (double)freq.QuadPart;
    if (sec >= 0.5 && s_st.frames > 0)
    {
        MEMORYSTATUS ms;
        XVIDEO_MODE vm;
        int all = s_st.frames + s_st.skipped;
        double fps = s_st.frames / sec, speed = all / sec * 100.0 / 59.8261, emu = s_st.emuMs / all;
        int i;
        ms.dwLength = sizeof(ms);
        GlobalMemoryStatus(&ms);
        ZeroMemory(&vm, sizeof(vm));
        XGetVideoMode(&vm);
        _snprintf(s_st.badge, sizeof(s_st.badge) - 1, TR("%.0f FPS  %.0f %%"), fps, speed);
        _snprintf(s_st.line[0], 159, TR("FPS  %.1f   speed %.0f %%"), fps, speed);
        _snprintf(s_st.line[1], 159, TR("CPU  %.1f ms a frame  %.0f %%  %s"), emu, emu * 100.0 / (1000.0 / 59.8261), jit ? "JIT" : TR("interpreter"));
        _snprintf(s_st.line[2], 159, TR("RAM  %u / %u MB"), (unsigned)((ms.dwTotalPhys - ms.dwAvailPhys) >> 20), (unsigned)(ms.dwTotalPhys >> 20));
        _snprintf(s_st.line[3], 159, TR("Video  %ux%u%s %.0f Hz   DS %.0fx%.0f"), (unsigned)vm.dwDisplayWidth, (unsigned)vm.dwDisplayHeight,
                  vm.fIsInterlaced ? "i" : "p", (double)vm.RefreshRate, (double)(l->w[0] > 0 ? l->w[0] : l->w[1]), (double)(l->w[0] > 0 ? l->h[0] : l->h[1]));
        _snprintf(s_st.line[4], 159, TR("3D %s   2D %s   timing %s"), s_gpu3d ? "GPU" : TR("software"), s_gpu2d ? "GPU" : TR("software"), s_timing ? TR("fast") : TR("exact"));
        s_st.badge[sizeof(s_st.badge) - 1] = 0;
        for (i = 0; i < 5; i++) s_st.line[i][159] = 0;
        s_st.t0 = now;
        s_st.frames = s_st.skipped = 0;
        s_st.emuMs = 0;
    }
}

// The statistics panel, top right (one UiText per line).
static void stats_panel(void)
{
    const float size = 17.0f, step = 17.0f * 1.35f;
    float w = 0, h, x, y;
    int i;
    for (i = 0; i < 5; i++)
    {
        float lw = UiTextWidth(UI_BOLD, size, s_st.line[i]);
        if (lw > w) w = lw;
    }
    w += 30.0f;
    h = 14.0f + 5 * step;
    x = UI_WIDTH - UI_SAFE_X - w;
    y = UI_SAFE_Y;
    UiRoundRect(x, y, w, h, 14.0f, D3DCOLOR_ARGB(190, 24, 26, 34), D3DCOLOR_ARGB(190, 16, 17, 23));
    UiRoundRing(x, y, w, h, 14.0f, 1.0f, UI_COL_LINE);
    for (i = 0; i < 5; i++) UiText(UI_BOLD, size, x + 15.0f, y + 7.0f + step * (i + 0.5f), UI_COL_TEXT, s_st.line[i], UI_LEFT);
}

static const char *s_langName[7] = { TRN("From the firmware"), TRN("Japanese"), TRN("English"), TRN("French"), TRN("German"), TRN("Italian"), TRN("Spanish") };

// Player name with the system keyboard (ASCII kept, up to 10 characters; empty = the firmware's).
// Returns 1 if it changed.
static int edit_nickname(void)
{
    WCHAR def[11], out[16];
    XOVERLAPPED ov;
    DWORD r;
    int i, k;
    char nick[11];
    memset(&ov, 0, sizeof(ov));
    memset(out, 0, sizeof(out));
    for (i = 0; i < 11; i++) def[i] = (WCHAR)(u8)s_nick[i];
    r = XShowKeyboardUI(0, VKBD_DEFAULT, def, L"Player name", L"Up to 10 characters, shown by the games (empty: the firmware's)",
                        out, 11, &ov);
    if (r != ERROR_IO_PENDING)
    {
        HDS_WARN("[settings] XShowKeyboardUI failed (%u)", (u32)r);
        toast(TR("The keyboard is not available"));
        return 0;
    }
    while (!XHasOverlappedIoCompleted(&ov))
    {
        s_dev->Clear(0, NULL, D3DCLEAR_TARGET, UI_COL_BG_BOTTOM, 1.0f, 0);
        UiBegin(s_dev);
        UiBackdrop();
        UiEnd();
        s_dev->Present(NULL, NULL, NULL, NULL);
    }
    if (XGetOverlappedResult(&ov, NULL, TRUE) != ERROR_SUCCESS) return 0;   // cancelled
    for (i = k = 0; out[i] && k < 10; i++)
        if (out[i] >= 32 && out[i] < 127) nick[k++] = (char)out[i];
    nick[k] = 0;
    if (!strcmp(nick, s_nick)) return 0;
    memcpy(s_nick, nick, sizeof(s_nick));
    return 1;
}

// UTF-16 banner text (up to n characters, lines split by 0Ah) to UTF-8 lines; returns the line count (<= 3).
static int banner_lines(const u8 *t, int n, char out[3][160])
{
    int i, line = 0, k = 0;
    out[0][0] = out[1][0] = out[2][0] = 0;
    for (i = 0; i < n; i++)
    {
        u32 ch = hds_load_le16(t + i * 2);
        if (!ch) break;
        if (ch == 0x0A)
        {
            out[line][k] = 0;
            if (line == 2) break;
            line++;
            k = 0;
            continue;
        }
        if (k > 150) continue;
        if (ch < 0x80) out[line][k++] = (char)ch;
        else if (ch < 0x800) { out[line][k++] = (char)(0xC0 | ch >> 6); out[line][k++] = (char)(0x80 | (ch & 0x3F)); }
        else
        {
            out[line][k++] = (char)(0xE0 | ch >> 12);
            out[line][k++] = (char)(0x80 | ((ch >> 6) & 0x3F));
            out[line][k++] = (char)(0x80 | (ch & 0x3F));
        }
    }
    out[line][k] = 0;
    return out[0][0] ? line + 1 : 0;
}

// Our own start screen (not the DS's): the game's icon, title in the DS language and publisher, from its
// banner (GBATEK "DS Cartridge Icon/Title"), 2.5 s, A / START / B skips it. Off in scripted runs.
static void start_screen(const HdsDs *ds, const char *path)
{
    static u8 rgba[32 * 32 * 4];
    static const char *const langName[6] = { TRN("Japanese"), TRN("English"), TRN("French"), TRN("German"), TRN("Italian"), TRN("Spanish") };
    char lines[3][160], info[160];
    IDirect3DTexture9 *icon = 0;
    u32 size = 0, off, us;
    u8 *rom = load_rom_banner(path, &size);
    int i, x, y, n = 0, lang = 1, f;
    DWORD t0;
    if (!rom) return;
    // the language the game will see: the Settings choice, else the firmware's
    us = (u32)hds_load_le16(ds->firmware + 0x20) * 8;
    if (s_lang >= 0) lang = s_lang;
    else if (us + 0x100 <= HDS_FIRMWARE_SIZE) lang = hds_load_le16(ds->firmware + us + 0x64) & 7;
    if (lang > 5) lang = 1;
    off = size >= 0x6C ? hds_load_le32(rom + 0x68) : 0;
    if (off && off + 0x440 <= size)
    {
        for (y = 0; y < 32; y++)
            for (x = 0; x < 32; x++)
            {
                u32 tile = (y / 8) * 4 + (x / 8);
                u8 b = rom[off + 0x20 + tile * 32 + (y & 7) * 4 + (x & 7) / 2];
                u32 c = (x & 1) ? (b >> 4) : (b & 15);
                u16 col = hds_load_le16(rom + off + 0x220 + c * 2);
                u8 *d = rgba + (y * 32 + x) * 4;
                d[0] = (u8)((col & 31) << 3);
                d[1] = (u8)(((col >> 5) & 31) << 3);
                d[2] = (u8)(((col >> 10) & 31) << 3);
                d[3] = c ? 0xFF : 0;
            }
        icon = UiImageCreate(s_dev, rgba, 32, 32);
        // the title in the game's language (Japanese shown in English: the UI font has no kana / kanji)
        if (lang != 0 && off + 0x240 + (u32)(lang + 1) * 0x100 <= size) n = banner_lines(rom + off + 0x240 + lang * 0x100, 128, lines);
        if (!n) n = banner_lines(rom + off + 0x340, 128, lines);
    }
    if (!n)
    {
        for (i = 0; i < 12 && rom[i]; i++) lines[0][i] = (char)rom[i];
        lines[0][i] = 0;
        n = 1;
    }
    _snprintf(info, sizeof(info) - 1, "%.4s   " UI_CH_MIDDOT "   %s   " UI_CH_MIDDOT "   %s", rom + 0x0C, TR(langName[lang]),
              ds->hleBios ? TR("built-in BIOS") : TR("BIOS dumps"));
    info[sizeof(info) - 1] = 0;
    free(rom);
    UiInputInit(&s_input);
    t0 = GetTickCount();
    for (;;)
    {
        WORD b = UiInputPoll(&s_input);
        // 2.5 s by the clock (presents are not tied to the TV's refresh), faded in and out over 0.3 s
        f = (int)(GetTickCount() - t0);
        float a = f < 300 ? f / 300.0f : f > 2200 ? (2500 - f) / 300.0f : 1.0f;
        if (f >= 2500) break;
        D3DCOLOR white = D3DCOLOR_ARGB((int)(a * 255), 255, 255, 255), grey = D3DCOLOR_ARGB((int)(a * 255), 176, 176, 184);
        if (b & (XINPUT_GAMEPAD_A | XINPUT_GAMEPAD_START | XINPUT_GAMEPAD_B)) break;
        s_dev->Clear(0, NULL, D3DCLEAR_TARGET, UI_COL_BG_BOTTOM, 1.0f, 0);
        UiBegin(s_dev);
        UiBackdrop();
        if (icon)
        {
            UiImageFilter(1);   // the 32 x 32 icon in sharp pixels
            UiImage(icon, 640.0f - 96.0f, 120.0f, 192.0f, 192.0f, 12.0f, white);
            UiImageFilter(0);
        }
        UiText(UI_BOLD, 40.0f, 640.0f, 380.0f, white, lines[0], UI_CENTER);
        for (i = 1; i < n; i++) UiText(0, 28.0f, 640.0f, 380.0f + i * 46.0f, grey, lines[i], UI_CENTER);
        UiText(0, 20.0f, 640.0f, 600.0f, grey, info, UI_CENTER);
        UiScreenFooter(TR("A:Start"));
        UiEnd();
        s_dev->Present(NULL, NULL, NULL, NULL);
        Sleep(10);
    }
    if (icon) UiImageRelease(s_dev, icon);
    UiInputInit(&s_input);
}

// The Settings screen (in-game menu): the player's choices, kept in the settings file.
// show > 0: displayed that many frames without input, then closed (uitest=).
enum { ST_MAIN, ST_PICTURE, ST_SOUND, ST_EMU, ST_IFACE, ST_CONSOLE, ST_MIC };
enum
{
    S_LANGUAGE = 1, S_PICTURE, S_SOUND, S_EMU, S_IFACE, S_CONSOLE, S_CONTROLS, S_BACK,
    S_LAYOUT, S_FILTER, S_EFFECT, S_COLOURS, S_GHOST, S_GAP, S_INTSCALE, S_HIRES, S_VOLUME, S_INTERP, S_MIC,
    S_TIMING, S_FSKIP, S_AUTO, S_REWIND, S_STATS, S_START, S_COVERS, S_COVERS_ALL, S_UPDATES, S_LANG, S_NICK,
    S_MIC_SRC, S_MIC_STATE, S_MIC_BTN, S_MIC_TALK, S_MIC_GAIN, S_MIC_GATE, S_MIC_BLOW, S_MIC_LEVEL, S_WIRELESS, S_RTC
};

// The Microphone page captures (when a source is chosen) so its level meter moves, also from the games list;
// what it captures goes nowhere. Leaving it: capture off outside a game (a game restarts it: mic_game_start).
static void mic_page_enter(void)
{
    xb_mic_configure(&s_micCfg);
    xb_mic_frame(0);
}

static void mic_page_frame(void)
{
    static s16 sink[2048];
    if (s_micCfg.source == XB_MIC_OFF) return;
    xb_mic_frame(0);
    while (xb_mic_read(sink, 2048) == 2048) {}
}

static void mic_page_leave(HdsDs *ds)
{
    XbMicConfig c = s_micCfg;
    if (ds) return;   // (the in-game menu: mic_game_start after it)
    c.source = XB_MIC_OFF;
    xb_mic_configure(&c);
    xb_mic_frame(0);
}

static void settings_page(UiMenu *m, const HdsDs *ds, int page, int sel)
{
    static const char *const title[7] = { TRN("Settings"), TRN("Picture"), TRN("Sound"), TRN("Emulation"), TRN("Interface"), TRN("DS console"), TRN("Microphone") };
    char v[96];
    UiMenuClear(m, TR(title[page]), page == ST_MAIN ? TR("A:Select|B:Back") : TR("A / DPAD:Change|B:Back"));
    switch (page)
    {
    case ST_MAIN:
        // each page's row says where it stands
        UiMenuAdd(m, S_LANGUAGE, TR("Language"), UiOpens(xb_lang_name(xb_lang_get())));
        UiMenuAdd(m, S_PICTURE, TR("Picture"), UiOpens(TR(s_layoutName[s_layout])));
        _snprintf(v, sizeof(v) - 1, "%d %%", s_volume);
        v[sizeof(v) - 1] = 0;
        UiMenuAdd(m, S_SOUND, TR("Sound"), UiOpens(v));
        UiMenuAdd(m, S_EMU, TR("Emulation"), UiOpens(TR(s_timingName[s_timing])));
        UiMenuAdd(m, S_IFACE, TR("Interface"), UiOpens(TR(s_statsName[s_stats])));
        UiMenuAdd(m, S_CONSOLE, TR("DS console"), UiOpens(s_nick[0] ? s_nick : TR(s_langName[s_lang + 1])));
        UiMenuAdd(m, S_CONTROLS, TR("Controls"), UiOpens(ds && s_mapGame ? TR("This game") : TR("Every game")));
        break;
    case ST_PICTURE:
        UiMenuAdd(m, S_LAYOUT, TR("Screen layout"), UiChev(TR(s_layoutName[s_layout])));
        UiMenuAdd(m, S_FILTER, TR("Screen filter"), UiChev(TR(hds_screenfx_filter_name(s_screen.filter))));
        UiMenuAdd(m, S_EFFECT, TR("Screen effect"), UiChev(TR(hds_screenfx_effect_name(s_screen.effect))));
        UiMenuAdd(m, S_COLOURS, TR("DS screen colours"), UiChev(s_colours ? TR("On") : TR("Off")));
        if (s_ghost < 0) _snprintf(v, sizeof(v) - 1, TR("Auto (%s)"), TR(s_ghostName[ghost_mode() + 1]));
        else _snprintf(v, sizeof(v) - 1, "%s", TR(s_ghostName[s_ghost + 1]));
        v[sizeof(v) - 1] = 0;
        UiMenuAdd(m, S_GHOST, TR("LCD ghosting (blend frames)"), UiChev(v));
        _snprintf(v, sizeof(v) - 1, TR("%d pixels"), s_gap);
        v[sizeof(v) - 1] = 0;
        UiMenuAdd(m, S_GAP, TR("Gap between the screens"), UiChev(v));
        UiMenuAdd(m, S_INTSCALE, TR("Whole-number scale"), UiChev(s_intScale ? TR("On") : TR("Off (fit)")));
        UiMenuAdd(m, S_HIRES, TR("High-resolution 3D"), UiChev(s_hires3d ? TR("2x (approximate 3D)") : TR("Off (exact 3D)")));
        break;
    case ST_SOUND:
        _snprintf(v, sizeof(v) - 1, "%d %%", s_volume);
        v[sizeof(v) - 1] = 0;
        UiMenuAdd(m, S_VOLUME, TR("Volume"), UiChev(v));
        UiMenuAdd(m, S_INTERP, TR("Audio interpolation"), UiChev(TR(s_interpName[s_audioInterp])));
        UiMenuAdd(m, S_MIC, TR("Microphone"), UiOpens(TR(s_micSrcName[s_micCfg.source])));
        break;
    case ST_MIC:
    {
        // the real microphone (docs/MIC_PLAN.md): source and its state, the button's sound, activation, gain, gate, level
        XbMicStatus ms;
        int i, bars;
        xb_mic_status(&ms);
        UiMenuAdd(m, S_MIC_SRC, TR("Source"), UiChev(TR(s_micSrcName[s_micCfg.source])));
        if (s_micCfg.source != XB_MIC_OFF)
        {
            mic_state_text(v, sizeof(v));
            UiMenuAdd(m, S_MIC_STATE, TR("Status"), v);
        }
        UiMenuAdd(m, S_MIC_BTN, TR("Button sound"), UiChev(!s_micWav ? TR("Noise (blowing)") : s_micWavLoaded ? TR("WAV clip") : TR("WAV clip (none found)")));
        if (s_micCfg.source != XB_MIC_OFF)
        {
            UiMenuAdd(m, S_MIC_TALK, TR("Activation"), UiChev(s_micCfg.talk ? TR("While Talk is held") : TR("Always on")));
            _snprintf(v, sizeof(v) - 1, "%+d dB", s_micCfg.gainDb);
            v[sizeof(v) - 1] = 0;
            UiMenuAdd(m, S_MIC_GAIN, TR("Gain"), UiChev(v));
            UiMenuAdd(m, S_MIC_GATE, TR("Noise gate"), UiChev(TR(s_micGateName[s_micCfg.gate & 3])));
            UiMenuAdd(m, S_MIC_BLOW, TR("Blow detection"), UiChev(s_micCfg.blow ? TR("On") : TR("Off")));
            // level: 20 bars over -60 .. 0 dBFS (3 dB a bar)
            bars = 0;
            if (ms.peak > 0)
            {
                double db = 20.0 * log10((double)ms.peak / 32768.0);
                bars = (int)((db + 60.0) / 3.0);
                bars = bars < 0 ? 0 : bars > 20 ? 20 : bars;
            }
            for (i = 0; i < 20; i++) v[i] = i < bars ? '|' : '.';
            v[20] = 0;
            UiMenuAdd(m, S_MIC_LEVEL, TR("Level"), v);
        }
        break;
    }
    case ST_EMU:
        UiMenuAdd(m, S_TIMING, TR("Timing"), UiChev(TR(s_timingName[s_timing])));
        if (s_frameSkip) _snprintf(v, sizeof(v) - 1, TR("%d at most"), s_frameSkip);
        else _snprintf(v, sizeof(v) - 1, "%s", TR("Off"));
        v[sizeof(v) - 1] = 0;
        UiMenuAdd(m, S_FSKIP, TR("Frame skip"), UiChev(v));
        UiMenuAdd(m, S_AUTO, TR("Auto state"), UiChev(s_autoState ? TR("On") : TR("Off")));
        UiMenuAdd(m, S_REWIND, TR("Rewind (BACK + X)"), UiChev(s_rewindOn ? TR("On") : TR("Off")));
        break;
    case ST_IFACE:
        UiMenuAdd(m, S_STATS, TR("Statistics"), UiChev(TR(s_statsName[s_stats])));
        UiMenuAdd(m, S_START, TR("Start screen"), UiChev(s_startScreen ? TR("On") : TR("Off")));
        UiMenuAdd(m, S_COVERS, TR("Download covers"), UiChev(s_coverDl ? TR("On") : TR("Off")));
        if (!ds) UiMenuAdd(m, S_COVERS_ALL, TR("Download all covers"), NULL);
        UiMenuAdd(m, S_UPDATES, TR("Check for updates"), UiChev(s_updateCheck ? TR("On") : TR("Off")));
        break;
    default:
        UiMenuAdd(m, S_LANG, TR("DS language"), UiChev(TR(s_langName[s_lang + 1])));
        UiMenuAdd(m, S_NICK, TR("Player name"), UiOpens(s_nick[0] ? s_nick : TR("From the firmware")));
        UiMenuAdd(m, S_RTC, TR("Date and time"), UiChev(s_rtcSync ? TR("The console's") : "2000-01-01"));
        UiMenuAdd(m, S_WIRELESS, TR("Wireless"), UiChev(s_wireless ? TR("Xbox consoles on my network") : TR("Off")));
        break;
    }
    UiMenuAdd(m, S_BACK, TR("Back"), NULL);
    m->sel = sel < m->count ? sel : 0;
}

// One change (D-pad step or A) of a settings row; returns 1 when something changed. *boot: the change
// applies when the game restarts.
static int settings_change(HdsDs *ds, int id, int step, int a, int *boot)
{
    switch (id)
    {
    case S_LAYOUT: s_layout = (s_layout + LAYOUTS + step) % LAYOUTS; break;
    case S_FILTER: s_screen.filter = hds_screenfx_next_filter(s_screen.filter, step); break;
    case S_EFFECT: s_screen.effect = hds_screenfx_next_effect(s_screen.effect, step); break;
    case S_COLOURS: s_colours ^= 1; break;
    case S_GHOST: s_ghost = (s_ghost + 1 + 4 + step) % 4 - 1; break;
    case S_GAP: s_gap = (s_gap + 112 + step * 16) % 112; break;
    case S_INTSCALE: s_intScale ^= 1; break;
    case S_HIRES: s_hires3d ^= 1; break;   // (hires_apply when the menu closes)
    case S_STATS: s_stats = (s_stats + 3 + step) % 3; break;
    case S_TIMING:
        s_timing ^= 1;
        s_timingSet = s_timing;
        if (ds) apply_timing(ds);
        break;
    case S_AUTO: s_autoState ^= 1; break;
    case S_REWIND: s_rewindOn ^= 1; break;
    case S_FSKIP: s_frameSkip = (s_frameSkip + HDS_FRAMESKIP_MAX + 1 + step) % (HDS_FRAMESKIP_MAX + 1); break;
    case S_WIRELESS:
        s_wireless ^= 1;
        if (s_wireless) xb_lan_start();
        if (ds) toast(TR("Wireless: applies at the next start"));
        break;
    case S_RTC:
        s_rtcSync ^= 1;
        if (ds && !s_rtcSync) toast(TR("Date and time: applies at the next start"));
        break;
    case S_START: s_startScreen ^= 1; break;
    case S_VOLUME:
        s_volume += step * 10;
        if (a && s_volume > 100) s_volume = 0;
        s_volume = s_volume < 0 ? 0 : s_volume > 100 ? 100 : s_volume;
        xb_audio_set_volume(s_volume);
        break;
    case S_INTERP: s_audioInterp = (s_audioInterp + 3 + step) % 3; hds_spu_set_interp(s_audioInterp); break;
    case S_MIC_BTN:
        s_micWav ^= 1;
        if (ds) mic_apply(ds);
        break;
    case S_MIC_SRC:
        s_micCfg.source = (s_micCfg.source + XB_MIC_SOURCES + step) % XB_MIC_SOURCES;
        xb_mic_configure(&s_micCfg);   // (capture for the level meter while the page is open)
        s_micShownState = s_micShownBackend = -1;
        break;
    case S_MIC_TALK: s_micCfg.talk ^= 1; xb_mic_configure(&s_micCfg); break;
    case S_MIC_GAIN:
        s_micCfg.gainDb += step * 3;
        if (a && s_micCfg.gainDb > 36) s_micCfg.gainDb = -12;
        s_micCfg.gainDb = s_micCfg.gainDb < -12 ? -12 : s_micCfg.gainDb > 36 ? 36 : s_micCfg.gainDb;
        xb_mic_configure(&s_micCfg);
        break;
    case S_MIC_BLOW: s_micCfg.blow ^= 1; xb_mic_configure(&s_micCfg); break;
    case S_MIC_GATE: s_micCfg.gate = (s_micCfg.gate + 4 + step) % 4; xb_mic_configure(&s_micCfg); break;
    case S_COVERS: s_coverDl ^= 1; ArtSetNetwork(s_coverDl); break;
    case S_UPDATES: s_updateCheck = !s_updateCheck; break;
    case S_LANG: s_lang = (s_lang + 1 + 7 + step) % 7 - 1; *boot = 1; break;
    default: return 0;
    }
    return 1;
}

// The Settings screen (games list: Y; in-game menu "Settings"): a main page of pages, as HarissaDC's.
// ds: the game running (NULL in the games list). show > 0: displayed that many frames without input,
// then closed (uitest=).
// The GPU 3D renderer started for a resolution (the 2D path is running). 0; 1: running, but not as asked (2x not
// possible, or the exact mode without its extra targets: memory); -1: not running.
static int gpu3d_start(int hires)
{
    int exact = !hires && ini_int("gpu3dexact", 1) != 0, mode;
    int r = xb_gpu2d_change_hires(hires ? 2 : 1);
    xb_gpu3d_set_exact(exact, ini_int("gpu3dzenc", 0));
    xb_gpu3d_set_hires(hires ? 2 : 1);
    if (r || xb_gpu3d_init(s_dev)) return -1;
    mode = xb_gpu3d_mode();
    return (hires && mode != XB_GPU3D_2X) || (exact && mode != XB_GPU3D_EXACT) ? 1 : 0;
}

// The game's 3D frames to the GPU renderer, or to the software one (on 0). Between two frames.
static void gpu3d_attach(HdsDs *ds, int on)
{
    // (each call first ends what the renderer still does for the last frame)
    hds_ds_set_gpu3d(ds, on ? xb_gpu3d_sink : 0, on ? ds : 0);
    hds_ds_set_gpu3d_join(ds, on ? xb_gpu3d_join : 0);
    hds_ds_set_gpu3d_check(ds, on && s_gpu3dCheck);
    // gpu3dpixels=1: captures and other pixel consumers read the exact mode's GPU picture (not the software render)
    hds_ds_set_gpu3d_pixels(ds, on && s_gpu3dPixels ? xb_gpu3d_pixels : 0);
}

// The renderers changed to the resolution of the setting, a game running (ds) or not. The emulation is not touched and
// the picture on the screen stays until the next frame. Not possible (memory): back to the resolution of before, the
// setting too, with a message. Returns 0 when it changed.
static int hires_apply(HdsDs *ds)
{
    int want = s_hires3d, r;
    DWORD t0 = GetTickCount();
    MEMORYSTATUS m0, m1;
    if (want == s_hires3dOn || xb_gpu_hung()) return 0;
    if (!s_gpu3d)
    {
        s_hires3d = s_hires3dOn;   // (no GPU 3D in this run)
        toast(TR("High-resolution 3D is not available"));
        return -1;
    }
    m0.dwLength = m1.dwLength = sizeof(m0);
    GlobalMemoryStatus(&m0);
    if (ds) gpu3d_attach(ds, 0);
    xb_gpu3d_log();
    xb_gpu3d_shutdown();
    r = gpu3d_start(want);
    if (s_hires3dFail > 0 && --s_hires3dFail == 0) r = -1;
    if (r)
    {
        HDS_WARN("[main] 3D resolution %s: not possible (%d), back to %s", want ? "2x" : "native", r, want ? "native" : "2x");
        xb_gpu3d_shutdown();
        s_hires3d = want = s_hires3dOn;
        if (gpu3d_start(want) < 0)
        {
            // neither: the software renderer, always there
            HDS_ERROR("[main] the GPU 3D renderer does not start again: software 3D");
            s_gpu3d = 0;
            s_hires3d = want = 0;
        }
        toast(TR("The 3D resolution could not be changed"));
    }
    s_hires3dOn = want;
    if (ds && s_gpu3d) gpu3d_attach(ds, 1);
    GlobalMemoryStatus(&m1);
    HDS_INFO("[main] 3D resolution now %s (renderer mode %d), changed in %u ms, free memory %u -> %u KB", want ? "2x" : "native",
             xb_gpu3d_mode(), (u32)(GetTickCount() - t0), (u32)(m0.dwAvailPhys >> 10), (u32)(m1.dwAvailPhys >> 10));
    return r ? -1 : 0;
}

static void settings_menu(HdsDs *ds, int set, int show)
{
    UiMenu m;
    int page = ST_MAIN, mainSel = 0, dirty = 0, boot = 0, keepSet = s_menuSet;
    s_menuSet = ds ? set : -1;
    settings_page(&m, ds, page, 0);
    for (;;)
    {
        WORD b = show ? 0 : UiInputPoll(&s_input);
        int id, lr = (b & XINPUT_GAMEPAD_DPAD_LEFT) ? -1 : (b & XINPUT_GAMEPAD_DPAD_RIGHT) ? 1 : 0;
        if (show && --show == 0) break;
        UiMenuNavigate(&m, b);
        id = UiMenuSelected(&m);
        if ((b & (XINPUT_GAMEPAD_B | XINPUT_GAMEPAD_BACK)) || ((b & XINPUT_GAMEPAD_A) && id == S_BACK))
        {
            if (page == ST_MAIN) break;
            if (page == ST_MIC)
            {
                // back to Sound, on the Microphone row; capture off again outside a game
                mic_page_leave(ds);
                page = ST_SOUND;
                settings_page(&m, ds, page, 2);
                continue;
            }
            // back to the main page, on the row that opened the page
            page = ST_MAIN;
            settings_page(&m, ds, page, mainSel);
            continue;
        }
        if (b & XINPUT_GAMEPAD_A)
        {
            if (id >= S_PICTURE && id <= S_CONSOLE)
            {
                page = ST_PICTURE + (id - S_PICTURE);
                mainSel = m.sel;
                settings_page(&m, ds, page, 0);
                continue;
            }
            if (id == S_MIC)
            {
                page = ST_MIC;
                mic_page_enter();
                settings_page(&m, ds, page, 0);
                continue;
            }
            if (id == S_LANGUAGE)
            {
                // the language changes at once
                int k = UiLanguageScreen(s_dev, xb_lang_get(), menu_background, 0);
                if (k >= 0)
                {
                    s_uiLang = k;
                    xb_lang_set(k);
                    dirty = 1;
                }
                UiInputInit(&s_input);
                settings_page(&m, ds, page, m.sel);
                continue;
            }
            if (id == S_CONTROLS)
            {
                controls_menu(ds ? ds->cart.header.gameCode : 0, ds ? set : -1, s_cursorX, s_cursorY);
                s_menuSet = ds ? set : -1;
                settings_page(&m, ds, page, m.sel);
                continue;
            }
            if (id == S_COVERS_ALL)
            {
                // back to the list, which shows the progress
                covers_download_all();
                break;
            }
            if (id == S_NICK)
            {
                if (edit_nickname()) dirty = boot = 1;
                UiInputInit(&s_input);
                settings_page(&m, ds, page, m.sel);
                continue;
            }
        }
        if (lr || (b & XINPUT_GAMEPAD_A))
        {
            int wasBoot = boot;
            if (settings_change(ds, id, lr ? lr : 1, !lr, &boot)) dirty = 1;
            if (boot && !wasBoot && ds) toast(TR("Language and name apply when the game restarts (menu: Reset)"));
        }
        if (page == ST_MIC) mic_page_frame();
        settings_page(&m, ds, page, m.sel);
        menu_begin();
        UiMenuDraw(&m);
        menu_end();
    }
    if (page == ST_MIC) mic_page_leave(ds);
    if (dirty && s_hires3d != s_hires3dOn)
    {
        // a moment (its shaders are compiled the first time: about 5 s)
        menu_begin();
        UiDialog(760.0f, 200.0f, 0, TR("Changing the 3D resolution"), "");
        menu_end();
        hires_apply(ds);
    }
    s_menuSet = keepSet;
    if (dirty) settings_save();
}

// ---- About (games list: X): HarissaDC's credits panel
static void about_screen(void)
{
    const float x = 150, y = 46, w = 980, h = 628, cx = x + 52, col2 = x + 560;
    UiInputInit(&s_input);
    for (;;)
    {
        WORD b = UiInputPoll(&s_input);
        float ty;
        char t[128];
        if (b & (XINPUT_GAMEPAD_A | XINPUT_GAMEPAD_B | XINPUT_GAMEPAD_X | XINPUT_GAMEPAD_BACK)) break;
        menu_begin();
        UiDim();
        UiPanel(x, y, w, h, 24);
        UiBrand(cx, y + 72, 44);
        _snprintf(t, sizeof(t) - 1, TR("Version %s"), HDS_VERSION_STRING);
        t[sizeof(t) - 1] = 0;
        UiText(UI_REGULAR, 18, x + w - 52, y + 62, UI_COL_TEXT2, t, UI_RIGHT);
        _snprintf(t, sizeof(t) - 1, TR("Built %s"), __DATE__);
        t[sizeof(t) - 1] = 0;
        UiText(UI_REGULAR, 16, x + w - 52, y + 88, UI_COL_TEXT3, t, UI_RIGHT);
        UiText(UI_REGULAR, 24, cx, y + 146, UI_COL_TEXT, TR("A Nintendo DS emulator for the Xbox 360, accuracy first"), UI_LEFT);
        {
            float a = UiText(UI_REGULAR, 20, cx, y + 184, UI_COL_TEXT2, TR("Created by"), UI_LEFT);
            UiText(UI_BOLD, 20, cx + a + 6, y + 184, UI_COL_TEXT, "Mohamed Aymen (kernel64)", UI_LEFT);
        }
        UiRect(x + 32, y + 246, w - 64, 1, UI_COL_LINE);
        ty = y + 280;
        {
            // two columns, mirrored right to left (the engine first in the reading order)
            int rtl = xb_lang_rtl();
            float ex = rtl ? x + w - 52 - 460 : cx, tx = rtl ? cx : col2;
            if (rtl) UiText(UI_BOLD, 15, ex + 460, ty, UI_COL_ACCENT_HI, TR("THE ENGINE"), UI_RIGHT);
            else UiHeading(ex, ty, TR("THE ENGINE"));
            UiParagraph(UI_REGULAR, 19, ex, ty + 16, 460, 9, UI_COL_TEXT2,
                    TR("Written from scratch. The ARM9 and ARM7 are recompiled to PowerPC; the 2D engines and the 3D run on the Xenos GPU, the 3D in an exact mode that matches the DS pixel for pixel. Checked frame by frame against a reference emulator."));
            if (rtl) UiText(UI_BOLD, 15, tx + 368, ty, UI_COL_ACCENT_HI, TR("THANKS"), UI_RIGHT);
            else UiHeading(tx, ty, TR("THANKS"));
            UiParagraph(UI_REGULAR, 19, tx, ty + 16, 368, 9, UI_COL_TEXT2,
                        TR("Martin Korth (GBATEK); the melonDS, NooDS and DeSmuME authors; StrikerX3 and Jakly for their DS hardware research; GameTDB for the covers."));
        }
        UiRect(x + 32, y + h - 72, w - 64, 1, UI_COL_LINE);
        UiFooter(cx, y + h - 36, TR("B:Back"));
        menu_end();
    }
    UiInputInit(&s_input);
}

// The in-game menu. Returns 0 resume, 1 reset, 2 games list, 3 quit.
static int game_menu(HdsDs *ds, int set)
{
    enum { M_RESUME = 1, M_SAVE, M_LOAD, M_SLOT, M_CHEATS, M_LID, M_SETTINGS, M_RESET, M_LIST, M_QUIT };
    UiMenu m;
    int sel = 0, dirty = 0, r = -1;
    s_thumbSlot = -1;
    s_menuSet = set;
    while (r < 0)
    {
        WORD b = UiInputPoll(&s_input);
        int i, on = 0, id, lr = (b & XINPUT_GAMEPAD_DPAD_LEFT) ? -1 : (b & XINPUT_GAMEPAD_DPAD_RIGHT) ? 1 : 0;
        char v[96], name[16];
        thumb_show(ds, s_slot);
        slot_name(s_slot, name, sizeof(name));
        for (i = 0; i < s_nCheats; i++) on += s_cheat[i].on;
        UiMenuClear(&m, TR("Paused"), TR("A:Select|DPAD:Change|B:Back"));
        m.x = 110.0f;
        m.w = 600.0f;
        UiMenuAdd(&m, M_RESUME, TR("Resume"), NULL);
        UiMenuAdd(&m, M_SAVE, TR("Save state"), NULL);
        UiMenuAdd(&m, M_LOAD, TR("Load state"), s_thumbDate[0] ? NULL : TR("Empty"));
        _snprintf(v, sizeof(v) - 1, "< %s " UI_CH_MIDDOT " %s >", name, s_thumbDate[0] ? TR("Saved") : TR("Empty"));
        v[sizeof(v) - 1] = 0;
        UiMenuAdd(&m, M_SLOT, TR("State slot"), v);
        _snprintf(v, sizeof(v) - 1, TR("%d of %d on"), on, s_nCheats);
        v[sizeof(v) - 1] = 0;
        UiMenuAdd(&m, M_CHEATS, TR("Cheats"), on ? v : NULL);
        UiMenuAdd(&m, M_SETTINGS, TR("Settings"), NULL);
        UiMenuAdd(&m, M_LID, s_lid ? TR("Open the lid") : TR("Close the lid"), NULL);
        UiMenuAdd(&m, M_RESET, TR("Reset"), NULL);
        UiMenuAdd(&m, M_LIST, TR("Games list"), NULL);
        UiMenuAdd(&m, M_QUIT, TR("Quit"), NULL);
        m.sel = sel;
        UiMenuNavigate(&m, b);
        sel = m.sel;
        id = UiMenuSelected(&m);
        if (b & (XINPUT_GAMEPAD_B | XINPUT_GAMEPAD_BACK)) { r = 0; break; }
        if (id == M_SLOT && (lr || (b & XINPUT_GAMEPAD_A)))
        {
            s_slot = (s_slot + 10 + (lr ? lr : 1)) % 10;
            dirty = 1;
            continue;
        }
        if (b & XINPUT_GAMEPAD_A)
        {
            switch (id)
            {
            case M_RESUME: r = 0; break;
            case M_SAVE: save_state(ds); r = 0; break;
            case M_LOAD: if (!lan_refuse() && !load_state_slot(ds, s_slot)) r = 0; break;
            case M_CHEATS: cheats_menu(ds, set); s_menuSet = set; UiInputInit(&s_input); break;
            case M_LID: s_lid ^= 1; r = 0; break;   // back to the game: it sees the lid move
            case M_SETTINGS: settings_menu(ds, set, 0); UiInputInit(&s_input); break;
            case M_RESET: r = 1; break;
            case M_LIST: r = 2; break;
            default: r = 3; break;
            }
            if (r >= 0) break;
        }
        menu_begin();
        UiMenuDraw(&m);
        {
            // the slot's card: its preview (both screens) and date
            const float cx = 750.0f, cw = 420.0f, ch = 560.0f, cy = (UI_HEIGHT - ch) * 0.5f, pw = 240.0f, ph = 360.0f;
            const float px = cx + (cw - pw) * 0.5f, py = cy + 92.0f;
            char head[48];
            UiPanel(cx, cy, cw, ch, 22);
            _snprintf(head, sizeof(head) - 1, TR("Slot %s"), name);
            head[sizeof(head) - 1] = 0;
            UiText(UI_BOLD, 26, xb_lang_rtl() ? cx + cw - 36 : cx + 36, cy + 46, UI_COL_TEXT, head, xb_lang_rtl() ? UI_RIGHT : UI_LEFT);
            UiRoundRect(xb_lang_rtl() ? cx + cw - 66 : cx + 36, cy + 68, 30, 4, 2, UI_COL_ACCENT_HI, UI_COL_ACCENT);
            UiRoundRect(px, py, pw, ph, 10, D3DCOLOR_ARGB(255, 22, 23, 31), D3DCOLOR_ARGB(255, 16, 17, 23));
            if (s_thumbTex)
            {
                UiShadow(px, py + 6, pw, ph, 10, 20, D3DCOLOR_ARGB(150, 0, 0, 0));
                UiImage(s_thumbTex, px, py, pw, ph, 10, 0xFFFFFFFF);
            }
            else UiText(UI_REGULAR, 20, px + pw * 0.5f, py + ph * 0.5f, UI_COL_TEXT3, s_thumbDate[0] ? TR("(no preview)") : TR("Empty"), UI_CENTER);
            UiRoundRing(px, py, pw, ph, 10, 1.0f, UI_COL_LINE);
            if (s_thumbDate[0]) UiText(UI_REGULAR, 18, cx + cw * 0.5f, py + ph + 34, UI_COL_TEXT2, s_thumbDate, UI_CENTER);
        }
        menu_end();
    }
    if (dirty) settings_save();
    return r;
}

// gpu2dlog=1: the frames rendered in software and why (hds_g2d.h reasons):
// each of the first 200 such frames, then counts every 600 frames.
static HdsDs *s_logDs;
static void gpu2d_log(int frame)
{
    static int lines;
    HdsG2dStats st;
    int e, r;
    hds_gpu2d_stats(s_logDs, &st, 0);
    for (e = 0; e < 2; e++)
        if (st.lastReason[e] != HDS_G2D_R_NONE && lines < 200)
        {
            HDS_INFO("[gpu2d] frame %d engine %c: software (%s, line %d)", frame, e ? 'B' : 'A',
                     hds_g2d_reason_name(st.lastReason[e]), st.lastLine[e]);
            lines++;
        }
    if (frame % 600 != 0) return;
    hds_gpu2d_stats(s_logDs, &st, 1);
    for (e = 0; e < 2; e++)
    {
        char text[400];
        int n = 0;
        text[0] = 0;
        for (r = 1; r < HDS_G2D_R_COUNT; r++)
            if (st.reasons[e][r] && n < 300)
                n += _snprintf(text + n, sizeof(text) - 1 - n, "%s%s %u", n ? ", " : "", hds_g2d_reason_name(r), (u32)st.reasons[e][r]);
        HDS_INFO("[gpu2d] last %u frames, engine %c: GPU %u, software: %s", (u32)st.frames, e ? 'B' : 'A',
                 (u32)st.gpuFrames[e], n ? text : "none");
    }
}

// At a game's start, when its automatic state exists: offer to go on from it (A) or to start (B).
static void resume_prompt(HdsDs *ds)
{
    char path[XB_PATH];
    WIN32_FILE_ATTRIBUTE_DATA fa;
    state_path(ds, 0, path, sizeof(path));
    if (!GetFileAttributesEx(path, GetFileExInfoStandard, &fa)) return;
    s_thumbSlot = -1;
    thumb_show(ds, 0);
    UiInputInit(&s_input);
    for (;;)
    {
        WORD b = UiInputPoll(&s_input);
        if (b & XINPUT_GAMEPAD_A) { load_state_slot(ds, 0); break; }
        if (b & (XINPUT_GAMEPAD_B | XINPUT_GAMEPAD_BACK)) break;
        {
            float y0;
            s_menuSet = -1;
            menu_begin();
            y0 = UiDialog(720.0f, 640.0f, 0, TR("Continue where you left off?"), TR("A:Continue|B:Start the game"));
            UiText(UI_REGULAR, 20, 640.0f, y0 + 8.0f, UI_COL_TEXT2, ds->cart.header.title, UI_CENTER);
            UiRoundRect(560.0f, y0 + 34.0f, 160.0f, 240.0f, 10, D3DCOLOR_ARGB(255, 22, 23, 31), D3DCOLOR_ARGB(255, 16, 17, 23));
            if (s_thumbTex)
            {
                UiShadow(560.0f, y0 + 40.0f, 160.0f, 240.0f, 10, 20, D3DCOLOR_ARGB(150, 0, 0, 0));
                UiImage(s_thumbTex, 560.0f, y0 + 34.0f, 160.0f, 240.0f, 10, 0xFFFFFFFF);
            }
            UiRoundRing(560.0f, y0 + 34.0f, 160.0f, 240.0f, 10, 1.0f, UI_COL_LINE);
            if (s_thumbDate[0]) UiText(UI_REGULAR, 18, 640.0f, y0 + 304.0f, UI_COL_TEXT3, s_thumbDate, UI_CENTER);
            menu_end();
        }
    }
    UiInputInit(&s_input);
}

// Rewind: the buffer for this game (s_rewindOn, not in scripted runs), emptied.
static void rewind_start(void)
{
    if (!s_rewindOn || (s_script.count && s_rewindTestAt < 0))
    {
        hds_rewind_destroy(s_rewind);
        s_rewind = 0;
        return;
    }
    if (!s_rewind)
    {
        s_rewind = hds_rewind_create((u32)s_rewindMb << 20);
        if (s_rewind && hds_rewind_set_worker(s_rewind, 1) != 0) HDS_WARN("[rewind] no worker thread: states coded on the emulation thread");
        HDS_INFO("[rewind] on: a state every %d frames, %d MB", s_rewindEvery, s_rewindMb);
    }
    hds_rewind_clear(s_rewind);
}

// One state into the rewind buffer (raw: no coding on this thread), into a buffer it used before
// (no 5 MB allocation and growth copies a state). Returns 0 when the worker is still coding the
// last one: no state is made then, the caller tries again next frame.
static int rewind_push(HdsDs *ds)
{
    u8 *st;
    u32 size = 0, cap;
    if (!hds_rewind_ready(s_rewind)) return 0;
    st = hds_rewind_spare(s_rewind, &cap);
    if (hds_state_save_buf(ds, &st, &cap, &size, HDS_STATE_RAW) == HDS_STATE_OK) hds_rewind_push_buf(s_rewind, st, size, cap);
    else free(st);
    return 1;
}

static int run_game_loop(HdsDs *ds, int direct);

// ---- Wireless (xb_lan): a link to another console, taken when one connects, dropped when it breaks
static void lan_idle(void)   // paused, or in a menu: the other console waits for nothing from this one
{
    if (!s_link) return;
    if (!s_linkPaused) { hds_link_pause(s_link, 1); s_linkPaused = 1; }
    hds_link_idle(s_link);
}
static void lan_close(HdsDs *ds, const char *why)
{
    if (!s_link) return;
    HDS_INFO("[lan] link over: %s", why);
    hds_ds_set_air(ds, 0);
    xb_lan_drop(s_link);
    s_link = 0;
}
static void lan_frame(HdsDs *ds)   // before each DS frame
{
    const char *why;
    if (!s_wireless) return;
    xb_lan_frame();
    if (!s_link)
    {
        s_link = xb_lan_take();
        if (s_link && hds_ds_set_air(ds, hds_link_air(s_link))) { xb_lan_drop(s_link); s_link = 0; }
        s_linkShown = s_linkPaused = 0;
        return;
    }
    if (s_linkPaused) { hds_link_pause(s_link, 0); s_linkPaused = 0; }
    switch (hds_link_state(s_link, &why))
    {
    case 1:
        if (!s_linkShown)
        {
            char t[96];
            _snprintf(t, sizeof(t) - 1, TR("Linked to %s"), hds_link_peer(s_link)->name);
            t[sizeof(t) - 1] = 0;
            toast(t);
            s_linkShown = 1;
        }
        break;
    case -1:
        lan_close(ds, why);
        toast(TR("Wireless link lost"));
        break;
    }
}
static void lan_game_start(HdsDs *ds)
{
    char game[16];
    if (!s_wireless) return;
    memset(game, 0, sizeof(game));
    memcpy(game, ds->cart.header.gameCode, 4);
    game[4] = ' ';
    memcpy(game + 5, ds->cart.header.title, 10);
    xb_lan_game(game, s_nick[0] ? s_nick : "Xbox 360");
    UiSetIdleHook(lan_idle);
}
static void lan_game_end(HdsDs *ds)
{
    if (!s_wireless) return;
    lan_close(ds, "the game ended");
    xb_lan_game(0, 0);
    UiSetIdleHook(0);
}
// Things that would break a link (a save state, rewind, fast forward): refused while linked, with a message
static int lan_refuse(void)
{
    if (!s_link) return 0;
    toast(TR("Not while linked to another console"));
    return 1;
}

static int run_game(HdsDs *ds, int direct)
{
    int r;
    s_micShownState = s_micShownBackend = -1;   // (the device's state shown once at the start)
    mic_game_start(ds);
    lan_game_start(ds);
    r = run_game_loop(ds, direct);
    lan_game_end(ds);
    mic_game_end(ds);
    return r;
}

// ---- V-Sync. The sound queue paces the game, so a Present may fall anywhere in the TV's scan: shown at once, the
// picture is torn (seen on Sonic Rush's scrolling levels). While the queue is full the swap waits for the refresh (a TV
// at 59.94 Hz is faster than the DS's 59.83: nothing is lost). Below full speed the queue stays near two thirds of its
// target (xb_audio): the swaps are then immediate again, as a wait for the refresh could cost a whole one a frame.
static int s_vsync = 1;         // ini vsync=
static int s_vsyncHeld;         // the game holds full speed
static volatile u32 s_swaps, s_swapTorn, s_swapGap[3];   // since the last report; gap in refreshes: 0, 1, 2+
static DWORD s_swapLastVb;

// ---- GPU hang ----
// D3D finds a GPU that made no progress for 5 s: it calls this once a line of its report (registers, the command it
// stopped at), then with NULL, and every later wait returns at once. Without a callback it only traps and goes on blind.
// Only a cold boot brings the GPU back: the run loop saves and leaves. Whichever thread waits makes the call.
static volatile LONG s_gpuHung;
static int s_gpuHangTest = -1;   // ini gpuhangtest=N: the report and the way out tried at frame N, without a hang

int xb_gpu_hung(void) { return s_gpuHung != 0; }

static void WINAPI gpu_hang_line(const char *text)
{
    char b[400];
    size_t n;
    InterlockedExchange(&s_gpuHung, 1);
    if (!text)
    {
        HDS_ERROR("[gpuhang] end of the report");
        return;
    }
    n = strlen(text);
    if (n > sizeof(b) - 1) n = sizeof(b) - 1;
    memcpy(b, text, n);
    while (n && (b[n - 1] == '\n' || b[n - 1] == '\r')) n--;
    b[n] = 0;
    if (n) HDS_ERROR("[gpuhang] %s", b);   // (an error line is on the disk when this returns)
    if (strstr(b, "GPU fence")) xb_gpu3d_log_aa_fences();
}

// The GPU finished a frame (interrupt context: integers only)
static void WINAPI swap_callback(D3DSWAPDATA *d)
{
    DWORD gap = d->SwapVBlank - s_swapLastVb;
    s_swapLastVb = d->SwapVBlank;
    s_swaps++;
    if (d->SwapVBlank == d->LastVBlank && d->PercentScanned > 0) s_swapTorn++;
    s_swapGap[gap > 2 ? 2 : gap]++;
}

// Before a game picture's Present
static void vsync_begin(int fast)
{
    static int refresh;
    int q = xb_audio_queued_ms(), target = xb_audio_target_ms(), on;
    if (!refresh)
    {
        XVIDEO_MODE vm;
        ZeroMemory(&vm, sizeof(vm));
        XGetVideoMode(&vm);
        refresh = (int)(vm.RefreshRate + 0.5f);
        HDS_INFO("[main] display %d Hz, vsync=%d", refresh, s_vsync);
    }
    if (q >= target) s_vsyncHeld = 1;
    else if (q < target * 3 / 4) s_vsyncHeld = 0;
    // (frames being left out: a wait for the screen would cost more of them)
    on = s_vsync == 2 || (s_vsync && s_vsyncHeld && !fast && refresh >= 59 && s_sinceSkip >= 120);   // (50 Hz: slower than the DS)
    s_dev->SetRenderState(D3DRS_PRESENTINTERVAL, on ? D3DPRESENT_INTERVAL_ONE : D3DPRESENT_INTERVAL_IMMEDIATE);
}

// After it: the menus draw as before
static void vsync_end(void)
{
    s_dev->SetRenderState(D3DRS_PRESENTINTERVAL, D3DPRESENT_INTERVAL_IMMEDIATE);
}

static int run_game_loop(HdsDs *ds, int direct)
{
    int ffwd = 0, asleep = 0;   // fast forward (toggle action): no pacing, sound dropped when ahead
    int paused = 0, slowmo = 0;  // pause / slow motion (actions)
    int rewinding = 0, sinceRewind = 0;   // rewind: frames shown going back; frames since the last state
    int set = 0, s, frame = 0;
    HdsFrameSkip skip;
    LARGE_INTEGER freq, t0, t1, skipT;
    int skipOn = 0, skipped = 0, skipCount = 0;   // the clock below runs; this frame was not drawn; how many ([perf])
    hds_frameskip_reset(&skip);
    double emuMs = 0, frameEmuMs = 0;
    QueryPerformanceFrequency(&freq);
    hds_prof_set_clock(prof_clock, 49875000);       // (here: the unit tests set their own)
    if (s_spuCheck)   // where a stray writer would come from: the sound state's neighbours
        HDS_INFO("[spucheck] sound state at %p, main RAM at %p, machine at %p", ds->spu, ds->mainRam, (void *)ds);
    // loadstate=FILE: a save state loaded before the first frame (next to the xex unless the
    // name has a ':'); frame numbers (frames=, input=, benchmarks) go on from the state's
    if (s_loadState[0])
    {
        if (load_state_file(ds, s_loadState) == 0) frame = (int)ds->frames;
    }
    else if (s_settingsOn && s_autoState && !s_script.count) resume_prompt(ds);
    if (s_prof)
    {
        hds_prof_enable(s_prof);                     // totals from this game's first frame
    }
    rewind_start();
    for (;;)
    {
        XINPUT_STATE st;
        u16 keys = 0;
        int touch = 0;
        Layout l;
        static s16 audio[2048 * 2];
        u32 n;
        HdsPadOut po;
        u32 src = 0;
        int tapX = -1, tapY = -1, step = 0, fast;
        ZeroMemory(&st, sizeof(st));
        if (XInputGetState(0, &st) == ERROR_SUCCESS) src = pad_sources(&st.Gamepad);
        hds_padmap_step(&s_map, &s_padState, src, &po);
        if (po.pressed & ACTBIT(HDS_ACT_QUIT)) return GAME_QUIT;
        if (s_screenTest > 0 && frame % s_screenTest == 0)
        {
            int k = s_screenTestN++ % (HDS_SCREEN_FILTERS * HDS_SCREEN_EFFECTS);
            s_screen.filter = k / HDS_SCREEN_EFFECTS;
            s_screen.effect = k % HDS_SCREEN_EFFECTS;
            HDS_INFO("[screentest] frame %d: filter %s, effect %s", frame, hds_screenfx_filter_name(s_screen.filter),
                     hds_screenfx_effect_name(s_screen.effect));
        }
        if (s_hires3dTest > 0 && frame && frame % s_hires3dTest == 0)
        {
            s_hires3d ^= 1;
            hires_apply(ds);
        }
        if ((po.pressed & ACTBIT(HDS_ACT_MENU)) || frame == s_menuTest)
        {
            int r;
            s_menuTest = -1;   // (once: the frame count does not move while the menu is open)
            save_flush(ds, 1);
            UiInputInit(&s_input);
            r = game_menu(ds, set);
            UiInputInit(&s_input);
            hds_padmap_resume(&s_padState);   // the BACK that closed the menu does not open it again
            rewind_start();                   // a reset, a loaded state or a new setting
            mic_game_start(ds);               // (a new microphone setting; what was captured meanwhile dropped)
            if (r == 1) hds_ds_reset(ds, direct);
            else if (r == 2) return GAME_BROWSER;
            else if (r == 3) return GAME_QUIT;
            continue;
        }
        if (po.pressed & ACTBIT(HDS_ACT_QSAVE)) save_state(ds);
        if ((po.pressed & ACTBIT(HDS_ACT_QLOAD)) && !lan_refuse())
        {
            load_state_slot(ds, s_slot);
            if (s_rewind) hds_rewind_clear(s_rewind);
        }
        if ((po.pressed & ACTBIT(HDS_ACT_FFWD)) && !lan_refuse())
        {
            ffwd ^= 1;
            toast(ffwd ? TR("Fast forward on") : TR("Fast forward off"));
        }
        if (po.pressed & ACTBIT(HDS_ACT_SWAP))
        {
            s_swap ^= 1;
            toast(s_swap ? TR("Screens swapped") : TR("Screens in their places"));
        }
        if (po.pressed & ACTBIT(HDS_ACT_LAYOUT))
        {
            char t[64];
            s_layout = (s_layout + 1) % LAYOUTS;
            _snprintf(t, sizeof(t) - 1, TR("Layout: %s"), TR(s_layoutName[s_layout]));
            t[sizeof(t) - 1] = 0;
            toast(t);
            settings_save();
        }
        if (po.pressed & ACTBIT(HDS_ACT_LID)) s_lid ^= 1;
        if (po.pressed & ACTBIT(HDS_ACT_PAUSE))
        {
            paused ^= 1;
            toast(paused ? TR("Paused") : TR("Resumed"));
        }
        if (po.pressed & ACTBIT(HDS_ACT_STEP))
        {
            if (paused) step = 1;
            else { paused = 1; toast(TR("Paused (frame advance)")); }
        }
        if (po.pressed & ACTBIT(HDS_ACT_SLOWMO))
        {
            slowmo ^= 1;
            toast(slowmo ? TR("Slow motion (half speed)") : TR("Normal speed"));
        }
        if (po.pressed & ACTBIT(HDS_ACT_SHOT)) screenshot(ds, 0);
        for (int si = 0; si < s_shotAtCount; si++)
            if (s_shotAt[si] == ds->frames) screenshot(ds, 1);
        if (s_loadAtOn && ds->frames == s_loadAt)
        {
            // ini loadstateat=F,FILE: a state loaded mid-game at DS frame F (as the menu's load does)
            s_loadAtOn = 0;
            if (load_state_file(ds, s_loadAtName) == 0)
            {
                frame = (int)ds->frames;
                if (s_rewind) hds_rewind_clear(s_rewind);
            }
        }
        if (s_stateLoop > 0 && s_loadState[0] && s_frameCount && s_frameCount % s_stateLoop == 0)
        {
            if (++s_stateLoopN >= s_stateLoops) return GAME_QUIT;
            if (s_stateLoopN % 20 == 0) HDS_INFO("[stateloop] %d rounds done", s_stateLoopN);
            if (state_loop_load(ds)) return GAME_QUIT;
            frame = (int)ds->frames;
        }
        fast = ffwd || (po.active & ACTBIT(HDS_ACT_FFWD_HOLD)) != 0 || s_stateLoop > 0;
        if (fast && s_link) fast = ffwd = 0;   // (no fast forward while linked)
        keys = po.keys;
        if (s_map.cursor != HDS_CURSOR_NONE)
        {
            // the stylus stick: up to ~6 DS pixels a frame at speed 5
            int sx = s_map.cursor == HDS_CURSOR_LEFT ? st.Gamepad.sThumbLX : st.Gamepad.sThumbRX;
            int sy = s_map.cursor == HDS_CURSOR_LEFT ? st.Gamepad.sThumbLY : st.Gamepad.sThumbRY;
            int dx = (sx > 8000 || sx < -8000) ? sx * s_map.cursorSpeed / 25000 : 0;
            int dy = (sy > 8000 || sy < -8000) ? -(sy * s_map.cursorSpeed / 25000) : 0, tx, ty;
            make_layout(s_layout, &l);
            stick_to_touch(l.rot, dx, dy, &tx, &ty);
            s_cursorX += tx;
            s_cursorY += ty;
        }
        if (s_cursorX < 0) s_cursorX = 0;
        if (s_cursorX > 255) s_cursorX = 255;
        if (s_cursorY < 0) s_cursorY = 0;
        if (s_cursorY > 191) s_cursorY = 191;
        touch = (po.active & ACTBIT(HDS_ACT_TOUCH)) != 0;
        {
            int t;
            for (t = 0; t < HDS_PADMAP_TAPS; t++)
                if (po.active & ACTBIT(HDS_ACT_TAP1 + t))
                {
                    tapX = s_map.tapX[t];
                    tapY = s_map.tapY[t];
                    touch = 1;
                }
        }
        if (s_script.count)
        {
            // ini input=: the script's keys and touch for this frame instead of the pad
            int tx, ty;
            hds_input_at(&s_script, frame, &keys, &touch, &tx, &ty);
            s_cursorX = tx;
            s_cursorY = ty;
            tapX = -1;
        }
        int rwTest = s_rewindTestAt >= 0 && frame >= s_rewindTestAt && frame < s_rewindTestAt + s_rewindTestLen;
        if (rwTest && frame == s_rewindTestAt) HDS_INFO("[rewind] test: held from DS frame %u", (unsigned)ds->frames);
        if ((po.pressed & ACTBIT(HDS_ACT_REWIND)) && s_link) lan_refuse();
        if (s_rewind && ((po.active & ACTBIT(HDS_ACT_REWIND)) || rwTest) && !paused && !s_link)
        {
            // rewind: the state before (one every s_rewindEvery frames), then one frame from it to show
            const u8 *rs;
            u32 rsize;
            if (hds_rewind_pop(s_rewind, &rs, &rsize) == 0 && hds_state_load_ex(ds, rs, rsize, HDS_STATE_RAW) == 0) rewinding++;
            else if (rewinding >= 0)
            {
                if (rewinding > 0) HDS_INFO("[rewind] %d states back, no older state (DS frame %u)", rewinding, (unsigned)ds->frames);
                toast(TR("Rewind: no older state"));
                rewinding = -1;   // until released
            }
            keys = 0;
            touch = 0;
            sinceRewind = 0;
        }
        else if (rewinding)
        {
            if (rewinding > 0) HDS_INFO("[rewind] %d states back (DS frame %u)", rewinding, (unsigned)ds->frames);
            rewinding = 0;
        }
        if (s_lid) keys |= HDS_KEY_LID;
        mic_frame(ds, (po.active & ACTBIT(HDS_ACT_TALK)) != 0, (paused && !step) || rewinding);
        // a blow heard by the real microphone = the blow control held (the sound games expect of a blow)
        hds_ds_set_keys(ds, keys | (s_micCfg.source != XB_MIC_OFF && xb_mic_blowing() ? HDS_KEY_MIC : 0));
        hds_ds_set_touch(ds, touch, tapX >= 0 ? tapX : s_cursorX, tapX >= 0 ? tapY : s_cursorY);
        rumble_frame(ds);
        if (paused && !step)
        {
            // paused: the last picture, no emulation, no sound
            lan_idle();
            make_layout(s_layout, &l);
            s_dev->Clear(0, NULL, D3DCLEAR_TARGET, 0xFF000000, 1.0f, 0);
            UiBegin(s_dev);
            if (!asleep) draw_screens(&l, s_shown[0], s_shown[1]);
            UiTextShadowed(UI_BOLD, 26.0f, 640.0f, 40.0f, 0xFFFFFFFF, paused_line(), UI_CENTER);
            toast_draw();
            UiEnd();
            s_dev->Present(NULL, NULL, NULL, NULL);
            Sleep(16);
            continue;
        }

        lan_frame(ds);
        if (s_rtcSync && !s_trace && !s_script.count)
        {
            // every frame: also after a pause, a reset, a loaded state. Traces and input scripts keep the fixed date.
            SYSTEMTIME now;
            u32 t[6];
            GetLocalTime(&now);
            t[0] = now.wYear; t[1] = now.wMonth; t[2] = now.wDay;
            t[3] = now.wHour; t[4] = now.wMinute; t[5] = now.wSecond;
            hds_rtc_sync(ds, t, fast);
        }
        QueryPerformanceCounter(&t0);
        if (s_frameSkipTest > 0) hds_ds_set_skip_draw(ds, frame % (s_frameSkipTest + 1) != 0);
        else
        {
            // frame skip: only in normal play, and only while the game is behind real time
            int on = s_frameSkip > 0 && !fast && !slowmo && !rewinding && !paused && !asleep && !s_gpu3dCheck && !s_gpu2dCheck, late = 0;
            if (on && skipOn)
                late = hds_frameskip_next(&skip, s_frameSkip, (double)(t0.QuadPart - skipT.QuadPart) * 1000.0 / (double)freq.QuadPart);
            else hds_frameskip_reset(&skip);
            skipT = t0;
            skipOn = on;
            hds_ds_set_skip_draw(ds, late);
        }
        hds_ds_run_frame(ds);
        skipped = hds_ds_draw_skipped(ds) && !hds_ds_sleeping(ds);
        if (skipped) { skipCount++; s_sinceSkip = 0; }
        else if (s_sinceSkip < 1000) s_sinceSkip++;
        if (s_cheats && s_cheats->count) hds_ards_run(ds, s_cheats);
        if (s_spuCheck)
        {
            // ini spucheck=1: the sound fast path's cache against a recomputation, every frame
            int bad = hds_spu_check(ds);
            if (bad) HDS_WARN("[spucheck] frame %d: %d cached fields differed (rebuilt)", frame, bad);
        }
        QueryPerformanceCounter(&t1);
        emuMs += (double)(t1.QuadPart - t0.QuadPart) * 1000.0 / (double)freq.QuadPart;
        frameEmuMs = (double)(t1.QuadPart - t0.QuadPart) * 1000.0 / (double)freq.QuadPart;

        // sound: native-order 16-bit stereo = the console's big-endian PCM
        {
            HDS_PROF_BEGIN(prof, HDS_PROF_HOST_AUDIO);
            n = hds_spu_take(ds, audio, 2048);
            if (n && !slowmo && !rewinding && !(fast && xb_audio_queued_ms() > xb_audio_target_ms())) xb_audio_sink(0, (const u8 *)audio, n * 4, 32728);
            HDS_PROF_END(prof);
        }

        asleep = hds_ds_sleeping(ds);   // sleep mode (lid closed): no new picture, black screens
        // the GPU 2D path's screens (xb_gpu2d.h); the others from ds->screen
        if (!asleep && !skipped)
        {
            IDirect3DTexture9 *gpu[2];
            xb_gpu2d_draw(gpu);
            if (s_gpu2dCheck)
            {
                const u8 *const scr[2] = { ds->screen[0], ds->screen[1] };
                xb_gpu2d_check(scr, ds->frames);
            }
            set ^= 1;
            {
                HDS_PROF_BEGIN(prof, HDS_PROF_HOST_TEXTURE);
                for (s = 0; s < 2; s++)
                {
                    if (!gpu[s]) update_texture(s_tex[set][s], ds->screen[s]);
                    s_shown[s] = gpu[s] ? gpu[s] : s_tex[set][s];
                }
                HDS_PROF_END(prof);
            }
            // ghosting and xBR's edge decisions for this frame's pictures (256 x 192 passes)
            xb_screen_set(s_screen.filter, s_screen.effect, s_colours, ghost_mode());
            xb_screen_prepare(s_shown);
        }
        if (s_gpu2dLog) gpu2d_log(frame);
        if (s_gpu3d && frame % 600 == 0) xb_gpu3d_log();
        if (frame % 600 == 0)
        {
            u32 st, kept;
            hds_ds_gpu3d_spec_stats(ds, &st, &kept);
            if (st) HDS_INFO("[gx] early renders: %u started, %u kept", st, kept);
            hds_ds_gpu3d_help_stats(ds, &st, &kept);
            if (kept) HDS_INFO("[gx] emulation thread: %u waits for the rasterizer, %u blocks drawn meanwhile", st, kept);
        }
        if (s_gpu3dCheck && !(s_hires3dTest && s_hires3dOn)) xb_gpu3d_check(ds, frame);   // (gpu3dswitch: the exact frames only)
        if (skipped) stats_skipped(frameEmuMs);   // the last picture stays on the TV
        else
        {
        HDS_PROF_BEGIN(profDraw, HDS_PROF_HOST_PRESENT);
        make_layout(s_layout, &l);
        s_dev->Clear(0, NULL, D3DCLEAR_TARGET, 0xFF000000, 1.0f, 0);
        UiBegin(s_dev);
        if (!asleep) draw_screens(&l, s_shown[0], s_shown[1]);
        {
            float cx, cy;
            touch_to_screen(&l, tapX >= 0 ? tapX : s_cursorX, tapX >= 0 ? tapY : s_cursorY, &cx, &cy);
            if (l.w[1] > 0) UiCircle(cx, cy, touch ? 6.0f : 4.0f, touch ? 0xFFFF4020 : 0xC0FFFFFF);
        }
        toast_draw();
        stats_frame(frameEmuMs, &l, ds->arm9.jit != 0);
        if (s_lid) UiTextShadowed(UI_BOLD, 24.0f, 640.0f, 360.0f, 0xFFFFFFFF, lid_line(asleep), UI_CENTER);
        if (fast) UiTextShadowed(UI_BOLD, 22.0f, UI_SAFE_X, UI_SAFE_Y + 14.0f, 0xFFFFC090, chevron_line(UI_CH_RCHEVRON UI_CH_RCHEVRON, TR("Fast forward")), UI_LEFT);
        else if (slowmo) UiTextShadowed(UI_BOLD, 22.0f, UI_SAFE_X, UI_SAFE_Y + 14.0f, 0xFFFFC090, TR("Slow motion"), UI_LEFT);
        if (rewinding > 0) UiTextShadowed(UI_BOLD, 22.0f, UI_SAFE_X, UI_SAFE_Y + 44.0f, 0xFFFFC090, chevron_line(UI_CH_LCHEVRON UI_CH_LCHEVRON, TR("Rewind")), UI_LEFT);
        if (paused) UiTextShadowed(UI_BOLD, 22.0f, 640.0f, 40.0f, 0xFFFFFFFF, TR("Paused (frame advance)"), UI_CENTER);
        if (s_stats == 1 && s_st.badge[0]) UiFpsBadge(s_st.badge);
        else if (s_stats == 2 && s_st.line[0][0]) stats_panel();
        UiEnd();
        vsync_begin(fast);
        s_dev->Present(NULL, NULL, NULL, NULL);
        vsync_end();
        HDS_PROF_END(profDraw);
        }

        frame++;
        s_frameCount++;
        if (frame == s_gpuHangTest)
        {
            gpu_hang_line("test line (ini gpuhangtest=): the GPU is fine\n");
            gpu_hang_line(NULL);
        }
        if (s_gpuHung)
        {
            // nothing can be drawn any more, a message included: the save on the disk, and out
            HDS_ERROR("[main] the GPU stopped, frame %d: game saved, quitting (the console needs a cold boot)", frame);
            save_flush(ds, 1);
            return GAME_QUIT;
        }
        if (s_rewind && !rewinding && ++sinceRewind >= s_rewindEvery && rewind_push(ds)) sinceRewind = 0;
        if (frame % 120 == 0) save_flush(ds, 0);   // every 2 s while the game writes its save
        if (s_bigGuard)
        {
            // bigguard=1: the pattern around the physical blocks changed (logged once)
            u32 off, bad = hds_mem_check_guards(&off);
            if (bad)
            {
                HDS_INFO("[mem] frame %d: %u guard bytes changed, first at block offset %d", frame - 1, bad, (int)off);
                s_bigGuard = 0;
            }
        }
        if (s_trace)
        {
            // the same lines as hdstest --trace-out (plus instruction counts), to compare runs
            fprintf(s_trace, "%d %016llx %016llx %016llx %llu %llu %lld %lld\n", frame - 1,
                    (unsigned long long)hds_fnv1a64(HDS_FNV_BASIS, ds->screen[0], 256 * 192 * 3),
                    (unsigned long long)hds_fnv1a64(HDS_FNV_BASIS, ds->screen[1], 256 * 192 * 3),
                    (unsigned long long)hds_fnv1a64(HDS_FNV_BASIS, ds->mainRam, HDS_MAIN_RAM_SIZE),
                    (unsigned long long)ds->arm9.instructions, (unsigned long long)ds->arm7.instructions,
                    (long long)ds->arm9.cycles, (long long)ds->arm7.cycles);
        }
        if (s_perf && frame % 60 == 0)
        {
            XbAudioStats as;
            xb_audio_stats(&as, 1);
            HDS_INFO("[perf] frame %d: emulation %.1f ms/frame (%.0f %% of real time), ARM9 %llu ARM7 %llu instructions, "
                     "audio underruns %u fill %u ms, stretch %u.%03u, log write %.1f ms", frame,
                     emuMs / 60.0, (emuMs / 60.0) / (1000.0 / 59.8261) * 100.0,
                     (unsigned long long)ds->arm9.instructions, (unsigned long long)ds->arm7.instructions,
                     as.underruns, as.fillMs, as.ratioPermille / 1000, as.ratioPermille % 1000, xb_log_worst_ms());
            emuMs = 0;
            if (skipCount) HDS_INFO("[skip] frame %d: %d of the last 60 frames not drawn", frame, skipCount);
            skipCount = 0;
            if (s_link)
            {
                char t[160];
                if (xb_lan_cost(t, sizeof(t), 60)) HDS_INFO("[lan] frame %d: %s", frame, t);
            }
            HDS_INFO("[swap] frame %d: %u pictures, %u torn; refreshes between two: 0 %u, 1 %u, 2+ %u; synced now: %d", frame,
                     s_swaps, s_swapTorn, s_swapGap[0], s_swapGap[1], s_swapGap[2], s_vsyncHeld);
            s_swaps = s_swapTorn = s_swapGap[0] = s_swapGap[1] = s_swapGap[2] = 0;
        }
        hds_prof_frame();
        if (s_prof && frame % 60 == 0)
        {
            HdsProfStats ps;
            char line[1024];
            hds_prof_get(&ps, 1);
            hds_prof_format(&ps, line, sizeof(line));
            HDS_INFO("[prof] frame %d: %s", frame, line);
            if (s_prof >= 3)
            {
                hds_ds_prof_jit_line(ds, line, sizeof(line));
                HDS_INFO("[prof] jit per frame: %s", line);
                hds_ds_prof_sched_line(ds, line, sizeof(line));
                HDS_INFO("[prof] sched per frame: %s", line);
            }
        }
        if (frame == s_uiTest)
        {
            // uitest=N: the player's state slot path checked at frame N (slot 9: state, preview, date, load back)
            u64 h0 = hds_fnv1a64(HDS_FNV_BASIS, ds->mainRam, HDS_MAIN_RAM_SIZE), h1;
            int i, lit = 0, err;
            save_state_slot(ds, 9, 0);
            for (i = 0; i < THUMB_W * THUMB_H; i++) lit += (s_thumbPx[i * 4] | s_thumbPx[i * 4 + 1] | s_thumbPx[i * 4 + 2]) != 0;
            s_thumbSlot = -1;
            thumb_show(ds, 9);
            err = load_state_slot(ds, 9);
            h1 = hds_fnv1a64(HDS_FNV_BASIS, ds->mainRam, HDS_MAIN_RAM_SIZE);
            HDS_INFO("[uitest] frame %d: preview %s (%d of %d pixels not black), date \"%s\", load %s, main RAM %s, cheats %d",
                     frame, s_thumbTex ? "loaded" : "MISSING", lit, THUMB_W * THUMB_H, s_thumbDate, err ? "FAILED" : "ok",
                     h0 == h1 ? "same" : "DIFFERS", s_nCheats);
            if (ini_int("uilangtour", 0))
            {
                // the Settings screen in every interface language, 3 s each (captures check the fonts)
                int keep = xb_lang_get(), k;
                s_menuSet = set;
                UiLanguageScreenAuto(3000);
                UiLanguageScreen(s_dev, keep, menu_background, 0);
                UiLanguageScreenAuto(0);
                for (k = 0; k < XB_LANG_COUNT; k++)
                {
                    xb_lang_set(k);
                    HDS_INFO("[uitest] language %s", xb_lang_code(k));
                    settings_menu(ds, set, 450);   // (menu screens present faster than 60 Hz: ~3 s)
                }
                xb_lang_set(keep);
            }
            else
                settings_menu(ds, set, 180);   // the Settings screen for 3 s (a capture can check it)
        }
        if (frame == s_bench2d) hds_gpu2d_bench(ds, s_bench2dRuns);
        if (frame == s_benchSpu) hds_spu_bench(ds, s_benchSpuRuns);
        if (s_jitProf && frame % 300 == 0) hds_ds_jit_prof_report(ds, 16);
        if (frame + 1 == s_benchGx) hds_gpu3d_bench_arm(ds);   // the next frame's render input is copied
        if (frame == s_benchGx) hds_gpu3d_bench_run(ds, s_benchGxRuns);
        if (s_frames && frame >= s_frames) return GAME_QUIT;
        // pacing: wait while the sound queue is ahead of its target
        {
            HDS_PROF_BEGIN(prof, HDS_PROF_HOST_WAIT);
            static LARGE_INTEGER last;
            while (!fast && !slowmo && xb_audio_queued_ms() > xb_audio_target_ms()) Sleep(1);
            if (asleep && !fast) Sleep(16);   // no sound to pace on
            if (slowmo && !fast)
            {
                // half speed by the clock (no sound): two DS frames' time a frame
                LARGE_INTEGER now;
                for (;;)
                {
                    QueryPerformanceCounter(&now);
                    if ((double)(now.QuadPart - last.QuadPart) * 1000.0 / (double)freq.QuadPart >= 2000.0 / 59.8261) break;
                    Sleep(1);
                }
            }
            QueryPerformanceCounter(&last);
            HDS_PROF_END(prof);
        }
    }
}

// ---- Game saves, in the game's folder of game:\saves (xb_files.h): <GAMECODE>.sav (the chip's contents) and, for an
// auto-detected chip, <GAMECODE>.chip ("<GAMECODE> save=TYPE SIZE", the profile
// syntax). Overrides: game:\saves\profiles.txt (core/cart/hds_save_profile.h).

static void save_file(const HdsDs *ds, const char *ext, int write, char *out, int size)
{
    char name[16];
    _snprintf(name, sizeof(name) - 1, "%.4s%s", ds->cart.header.gameCode, ext);
    name[sizeof(name) - 1] = 0;
    xb_files_path(HDS_FILES_SAVES, name, write, out, size);
}

static void save_paths(const HdsDs *ds, int write, char *sav, char *chip, int size)
{
    save_file(ds, ".sav", write, sav, size);
    save_file(ds, ".chip", write, chip, size);
}

// The copy written before the save file itself (core/cart/hds_save_journal.h). It exists only between the two writes.
static void save_journal_path(const HdsDs *ds, int write, char *out, int size)
{
    save_file(ds, ".jnl", write, out, size);
}

// Overwrites `path` with n bytes then nt bytes; 1 when all of it was written.
static int write_file(const char *path, const u8 *p, u32 n, const u8 *tail, u32 nt)
{
    FILE *f = fopen(path, "wb");
    int ok;
    if (!f) return 0;
    ok = fwrite(p, 1, n, f) == n && (!nt || fwrite(tail, 1, nt, f) == nt);
    if (fclose(f)) ok = 0;
    return ok;
}

// 0.2.0 wrote <GAMECODE>.sav.new and renamed it. On a FAT32 drive (USB) the console's file system takes a name of at most
// 12 characters with a 3-letter ending for a short 8.3 name and drops its middle part: the file became <GAMECODE>.new
// (found by elliottjonestw, issue #20). The rename did not find it, the .sav was already deleted, and each new try added one
// more file of the same name, since opening did not find the earlier one either (issue #19). So: never two dots in a
// short name here.
static int save_old_name(const HdsDs *ds, const char *file)
{
    char name[24];
    int i;
    for (i = 0; i < 2; i++)
    {
        _snprintf(name, sizeof(name) - 1, i ? "%.4s.new" : "%.4s.sav.new", ds->cart.header.gameCode);
        name[sizeof(name) - 1] = 0;
        if (!_stricmp(file, name)) return 1;
    }
    return 0;
}

// The save of a game that 0.2.0 left without a .sav: the newest of its leftover files. Files of one name can only be
// reached one after the other (a name opens the first), so older ones are deleted on the way; the contents that differ
// go to old\<GAMECODE>_N.sav in the game's folder first (at most 8, then nothing more is deleted). NULL: there is none.
static u8 *save_recover_old(const HdsDs *ds, u32 *size)
{
    WIN32_FIND_DATA fd;
    WIN32_FILE_ATTRIBUTE_DATA at;
    FILETIME newest;
    HANDLE h = FindFirstFile("game:\\saves\\*", &fd);
    char path[MAX_PATH], keep[XB_PATH + 24], dir[XB_PATH];
    u64 seen[8], hash;
    u8 *data = 0;
    u32 n = 0;
    int left = 0, gone = 0, kept = 0, i;
    DWORD shownAt = GetTickCount();
    path[0] = 0;
    if (h == INVALID_HANDLE_VALUE) return 0;
    do
    {
        if (!save_old_name(ds, fd.cFileName)) continue;
        if (!left++ || CompareFileTime(&fd.ftLastWriteTime, &newest) >= 0)
        {
            newest = fd.ftLastWriteTime;
            _snprintf(path, sizeof(path) - 1, "game:\\saves\\%s", fd.cFileName);
            path[sizeof(path) - 1] = 0;
        }
    } while (FindNextFile(h, &fd));
    FindClose(h);
    if (!left) return 0;
    for (;;)
    {
        n = 0;
        free(data);
        data = load_file(path, &n);
        if (left == 1 || !GetFileAttributesExA(path, GetFileExInfoStandard, &at) || CompareFileTime(&at.ftLastWriteTime, &newest) >= 0) break;
        hash = hds_fnv1a64(HDS_FNV_BASIS, data, data ? n : 0);
        for (i = 0; i < kept && seen[i] != hash; i++) {}
        if (i == kept && data && n)
        {
            if (kept == 8) break;
            save_file(ds, ".sav", 1, dir, sizeof(dir));
            strcpy(strrchr(dir, '\\') + 1, "");   // the folder, with its last backslash
            _snprintf(keep, sizeof(keep) - 1, "%sold", dir);
            keep[sizeof(keep) - 1] = 0;
            CreateDirectory(keep, NULL);
            _snprintf(keep, sizeof(keep) - 1, "%sold\\%.4s_%d.sav", dir, ds->cart.header.gameCode, kept + 1);
            keep[sizeof(keep) - 1] = 0;
            if (GetFileAttributesA(keep) != (DWORD)-1 || !write_file(keep, data, n, 0, 0)) break;
            seen[kept++] = hash;
        }
        if (!DeleteFile(path)) break;
        gone++;
        left--;
        if (GetTickCount() - shownAt >= 200)
        {
            // hundreds of files can take a minute on a slow drive
            const float bx = 300.0f, bw = 680.0f;
            float y;
            shownAt = GetTickCount();
            menu_begin();
            y = UiDialog(760.0f, 200.0f, 0, TR("Preparing the game"), "");
            UiRoundRect(bx, y + 50.0f, bw, 8, 4, D3DCOLOR_ARGB(30, 255, 255, 255), D3DCOLOR_ARGB(30, 255, 255, 255));
            UiRoundRect(bx, y + 50.0f, bw * gone / (gone + left), 8, 4, UI_COL_ACCENT_HI, UI_COL_ACCENT);
            menu_end();
        }
    }
    if (!data || !n)
    {
        free(data);
        return 0;
    }
    HDS_WARN("[save] taken from %s, left by 0.2.0: %u bytes (%d older ones deleted, %d different ones kept in old, %d left)",
             path, n, gone, kept, left);
    *size = n;
    return data;
}

// Deletes what 0.2.0 left. Only called once the .sav itself is good.
static void save_clean_old(const HdsDs *ds)
{
    char pat[40], path[MAX_PATH];
    WIN32_FIND_DATA fd;
    HANDLE h;
    int files = 0, gone = 0, failed = 0;
    DWORD t0 = GetTickCount();
    strcpy(pat, "game:\\saves\\*");
    h = FindFirstFile(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do
    {
        files++;
        if (!save_old_name(ds, fd.cFileName)) continue;
        _snprintf(path, sizeof(path) - 1, "game:\\saves\\%s", fd.cFileName);
        path[sizeof(path) - 1] = 0;
        if (DeleteFile(path)) gone++;
        else failed++;
    } while (failed < 16 && GetTickCount() - t0 < 5000 && FindNextFile(h, &fd));
    FindClose(h);
    if (gone || failed || files > 200)
        HDS_WARN("[save] saves folder: %d files seen, %d left by 0.2.0 deleted, %d could not be, %u ms", files, gone, failed,
                 (u32)(GetTickCount() - t0));
}

static int s_saveFailures;    // writes failed in a row
static DWORD s_saveRetryAt;
static int s_saveCleaned;     // save_clean_old done for the game running

// A cut while the save was written: a complete journal is the newest save, a partial one was never needed. Its data, or NULL.
static u8 *save_take_journal(const char *jnl, const char *sav, u32 *size)
{
    u32 n = 0;
    u8 *data = load_file(jnl, &n);
    if (!data) return 0;
    n = hds_save_journal_check(data, n);
    if (n && write_file(sav, data, n, 0, 0)) DeleteFile(jnl);
    HDS_WARN("[save] %s: %s", jnl, n ? "complete, taken as the save" : "not complete, ignored");
    if (!n)
    {
        free(data);
        DeleteFile(jnl);
        return 0;
    }
    *size = n;
    return data;
}

static char s_gameDir[HDS_GAMEDIR_SIZE];   // the name of the running game's folder if it has none yet (play)

// Before the reset: a profile, else an earlier detection, else savesize=, else the save file's own
// size (a save copied from elsewhere, without a .chip), else auto (hds_save_choose).
static void save_setup(HdsDs *ds)
{
    char sav[XB_PATH], chip[XB_PATH], jnl[XB_PATH], code[5];
    int kind = 0, from, bad = 0;
    u32 size = 0, n = 0;
    u8 *data;
    char *profiles, *detected;
    memcpy(code, ds->cart.header.gameCode, 4);
    code[4] = 0;
    s_saveFailures = 0;
    s_saveCleaned = 0;
    // a journal at the old place belongs to the save beside it: before both move
    _snprintf(sav, sizeof(sav) - 1, "game:\\saves\\%s.sav", code);
    sav[sizeof(sav) - 1] = 0;
    _snprintf(jnl, sizeof(jnl) - 1, "game:\\saves\\%s.jnl", code);
    jnl[sizeof(jnl) - 1] = 0;
    free(save_take_journal(jnl, sav, &n));
    xb_files_game(code, s_gameDir);
    save_paths(ds, 0, sav, chip, sizeof(sav));
    save_journal_path(ds, 0, jnl, sizeof(jnl));
    n = 0;
    data = save_take_journal(jnl, sav, &n);
    if (!data)
    {
        n = 0;
        data = load_file(sav, &n);
        if (data)
        {
            save_clean_old(ds);
            s_saveCleaned = 1;
        }
    }
    if (!data)
    {
        // 0.2.0 stopped between its delete and its rename, or could not rename. Made the .sav at once: the leftovers
        // go only when it is written.
        n = 0;
        data = save_recover_old(ds, &n);
        if (data) save_paths(ds, 1, sav, chip, sizeof(sav));
        if (data && write_file(sav, data, n, 0, 0))
        {
            save_clean_old(ds);
            s_saveCleaned = 1;
        }
    }
    profiles = load_text("game:\\saves\\profiles.txt");
    detected = load_text(chip);
    if (profiles)
    {
        int k;
        u32 z;
        hds_save_profile_find(profiles, code, &k, &z, &bad);
        if (bad) HDS_WARN("[save] profiles.txt: line %d does not parse", bad);
    }
    from = hds_save_choose(profiles, detected, n, code, &kind, &size);
    if (from != HDS_SAVE_FROM_PROFILE && from != HDS_SAVE_FROM_CHIP && ini_int("savesize", 0))
    {
        hds_ds_set_save(ds, (u32)ini_int("savesize", 0), data, n);
        HDS_INFO("[save] savesize=%d", ini_int("savesize", 0));
    }
    else if (from)
    {
        static const char *const why[4] = { "", "profile", "detected earlier", "from the save file's size" };
        hds_ds_set_save_chip(ds, kind, size, data, n, from != HDS_SAVE_FROM_PROFILE);
        HDS_INFO("[save] %s: %s %u bytes, save file %u bytes", why[from], hds_save_kind_name(kind), size, n);
    }
    else if (data)
    {
        // not a save of a known size: the game starts without it, and a copy is kept
        char bak[XB_PATH];
        save_file(ds, ".bak", 1, bak, sizeof(bak));
        HDS_WARN("[save] %s: %u bytes is no known save size: not used, %s %s", sav, n,
                 write_file(bak, data, n, 0, 0) ? "copied to" : "could not be copied to", bak);
    }
    free(profiles);
    free(detected);
    free(data);
}

// Writes the save when the chip was written since the last call. After a failure the next tries come 2, 4, 8... seconds
// later, unless `now` (the game is being left).
static void save_flush(HdsDs *ds, int now)
{
    HdsSaveInfo si;
    char sav[XB_PATH], chip[XB_PATH], jnl[XB_PATH];
    u8 tail[HDS_SAVE_JOURNAL_TAIL];
    FILE *f;
    int ok, kept;
    DWORD t0 = GetTickCount();
    hds_ds_get_save_chip(ds, &si);
    if (!si.dirty || !si.data || !si.size || si.state == HDS_SAVE_STATE_UNDETECTED) return;
    if (!now && s_saveFailures && (LONG)(t0 - s_saveRetryAt) < 0) return;
    save_paths(ds, 1, sav, chip, sizeof(sav));
    save_journal_path(ds, 1, jnl, sizeof(jnl));
    // the kind first: the save file of a game whose chip is not known is of no use
    if (si.state == HDS_SAVE_STATE_DETECTED && (f = fopen(chip, "w")) != 0)
    {
        fprintf(f, "%.4s save=%s %u\n", ds->cart.header.gameCode, hds_save_kind_name(si.kind), si.size);
        fclose(f);
    }
    // the journal, then the save file in place, then the journal goes: one of the two is complete at any time
    hds_save_journal_tail(si.data, si.size, tail);
    kept = write_file(jnl, si.data, si.size, tail, sizeof(tail));
    SetLastError(0);
    ok = write_file(sav, si.data, si.size, 0, 0);
    if (!ok)
    {
        // still dirty: tried again later (said once)
        u32 err = (u32)GetLastError(), wait = hds_save_retry_delay(++s_saveFailures, 2000);
        s_saveRetryAt = GetTickCount() + wait;
        HDS_WARN("[save] cannot write %s (error %u, journal %s), failure %d, next try in %u s", sav, err, kept ? "written" : "not written",
                 s_saveFailures, wait / 1000);
        if (s_saveFailures == 1) toast(TR("Cannot write the save file"));
        return;
    }
    DeleteFile(jnl);
    s_saveFailures = 0;
    if (!s_saveCleaned)
    {
        save_clean_old(ds);
        s_saveCleaned = 1;
    }
    hds_ds_clear_save_dirty(ds);
    HDS_INFO("[save] %s written: %s %u bytes, %u ms", sav, hds_save_kind_name(si.kind), si.size, (u32)(GetTickCount() - t0));
}

static DWORD s_sortT0;

static void sort_progress(int done, int total)
{
    static DWORD shownAt;
    const float bx = 300.0f, bw = 680.0f;
    float y;
    if (GetTickCount() - s_sortT0 < 300 || GetTickCount() - shownAt < 100) return;   // usually done before anyone sees it
    shownAt = GetTickCount();
    s_menuSet = -1;
    menu_begin();
    y = UiDialog(760.0f, 200.0f, 0, TR("Sorting your files by game"), "");
    UiRoundRect(bx, y + 50.0f, bw, 8, 4, D3DCOLOR_ARGB(30, 255, 255, 255), D3DCOLOR_ARGB(30, 255, 255, 255));
    UiRoundRect(bx, y + 50.0f, bw * done / total, 8, 4, UI_COL_ACCENT_HI, UI_COL_ACCENT);
    menu_end();
}

// The saves, states and screenshots that versions up to 0.2.0 wrote side by side, into the folders of the listed games.
// Those of a game that is not in the list stay until it is.
static void sort_files(void)
{
    static XbFilesGame g[MAX_GAMES];
    int i, n = 0, moved;
    for (i = 0; i < s_nGames; i++)
    {
        if (!s_games[i].code[0]) continue;
        g[n].code = s_games[i].code;
        g[n++].dirName = s_games[i].dir;
    }
    s_sortT0 = GetTickCount();
    moved = xb_files_sort(g, n, sort_progress);
    if (moved) HDS_INFO("[files] %d files sorted by game in %u ms", moved, (u32)(GetTickCount() - s_sortT0));
}

// Loads `path` into a fresh machine and runs it. Returns GAME_QUIT / GAME_BROWSER.
// ---- Zipped ROMs over 128 MB: inflated once to game:\romcache\XXXXXXXX.nds (the entry's CRC-32:
// FATX names are at most 42 characters; a new dump gets a new name) and streamed from there like a
// big .nds. A .part file renamed at the end (the CRC is checked), so a cut is never taken as done; where
// renaming does not work (seen on a user's console, issue #19) the .part file itself is played.
struct ZipUnpack
{
    FILE *out;
    DWORD shownAt;
    int cancel;
};

static int zip_unpack_write(void *user, const u8 *p, u32 n)
{
    return fwrite(p, 1, n, ((ZipUnpack *)user)->out) != n;
}

static int zip_unpack_progress(void *user, u32 done, u32 total)
{
    ZipUnpack *u = (ZipUnpack *)user;
    WORD b = UiInputPoll(&s_input);
    if (b & XINPUT_GAMEPAD_B) u->cancel = 1;
    if (GetTickCount() - u->shownAt >= 100 || done == total)
    {
        char buf[160];
        float y, frac = total ? (float)done / total : 0.0f;
        const float bx = 300.0f, bw = 680.0f;
        u->shownAt = GetTickCount();
        menu_begin();
        y = UiDialog(760.0f, 300.0f, 0, TR("Preparing the game"), TR("B:Cancel"));
        UiTextWrap(UI_REGULAR, 21, bw, 3, TR("A zipped game over 128 MB is unpacked to the hard disk once (game:\\romcache\\)."),
                   buf, sizeof(buf));
        UiText(UI_REGULAR, 21, xb_lang_rtl() ? bx + bw : bx, y + 16.0f, UI_COL_TEXT2, buf, xb_lang_rtl() ? UI_RIGHT : UI_LEFT);
        UiRoundRect(bx, y + 110.0f, bw, 8, 4, D3DCOLOR_ARGB(30, 255, 255, 255), D3DCOLOR_ARGB(30, 255, 255, 255));
        if (frac > 0) UiRoundRect(bx, y + 110.0f, bw * frac, 8, 4, UI_COL_ACCENT_HI, UI_COL_ACCENT);
        _snprintf(buf, sizeof(buf) - 1, "%u / %u MB", done >> 20, total >> 20);
        buf[sizeof(buf) - 1] = 0;
        UiText(UI_REGULAR, 19, bx + bw, y + 140.0f, UI_COL_TEXT3, buf, UI_RIGHT);
        menu_end();
    }
    return u->cancel;
}

// 1: `out` names the unpacked ROM (unpacked now or before); 0: not a big zip (load it as before);
// -1: failed or cancelled (message shown).
static int zip_unpack_big(const char *path, int rs, char *out, int outSize)
{
    HdsZipReader r;
    HdsZipEntry e;
    ZipUnpack u;
    char part[MAX_PATH];
    FILE *f;
    WIN32_FILE_ATTRIBUTE_DATA fa;
    ULARGE_INTEGER freeB;
    DWORD t0;
    int ok;
    if (!has_ext(path, ".zip") || !rs || !(f = zip_open(path, &r, &e))) return 0;
    if (rs < 0 && e.size <= (128u << 20)) { fclose(f); return 0; }
    CreateDirectoryA("game:\\romcache", NULL);
    _snprintf(out, outSize - 1, "game:\\romcache\\%08X.nds", e.crc);
    out[outSize - 1] = 0;
    if (GetFileAttributesExA(out, GetFileExInfoStandard, &fa) && !fa.nFileSizeHigh && fa.nFileSizeLow == e.size)
    {
        fclose(f);
        HDS_INFO("[main] %s: unpacked copy %s", path, out);
        return 1;
    }
    if (GetDiskFreeSpaceExA("game:\\", &freeB, NULL, NULL) && freeB.QuadPart < (u64)e.size + (16u << 20))
    {
        char msg[256];
        fclose(f);
        HDS_ERROR("[main] %s: %u MB to unpack, %u MB free", path, e.size >> 20, (u32)(freeB.QuadPart >> 20));
        _snprintf(msg, sizeof(msg) - 1, TR("Not enough free space on the hard disk to unpack this game (%u MB needed)."), e.size >> 20);
        msg[sizeof(msg) - 1] = 0;
        message_screen(TR("HarissaDS"), msg);
        return -1;
    }
    _snprintf(part, sizeof(part) - 1, "%s.part", out);
    part[sizeof(part) - 1] = 0;
    memset(&u, 0, sizeof(u));
    UiInputInit(&s_input);
    t0 = GetTickCount();
    if ((u.out = fopen(part, "wb")) != 0) setvbuf(u.out, 0, _IOFBF, 256 << 10);
    ok = u.out && hds_zip_extract_stream(&r, &e, zip_unpack_write, zip_unpack_progress, &u) == 0;
    if (u.out && fclose(u.out)) ok = 0;
    fclose(f);
    UiInputInit(&s_input);
    DeleteFileA(out);
    if (ok && !MoveFileA(part, out))
    {
        HDS_WARN("[main] %s cannot be renamed (error %u): used as it is", part, (u32)GetLastError());
        strncpy(out, part, outSize - 1);
        out[outSize - 1] = 0;
    }
    if (!ok)
    {
        DeleteFileA(part);
        HDS_ERROR("[main] %s: unpacking to %s %s", path, out, u.cancel ? "cancelled" : "failed");
        if (!u.cancel) message_screen(TR("HarissaDS"), TR("Cannot unpack this game (damaged .zip or hard disk error)."));
        return -1;
    }
    HDS_INFO("[main] %s: unpacked to %s (%u MB in %u ms)", path, out, e.size >> 20, (u32)(GetTickCount() - t0));
    return 1;
}

static int play(const char *path, const u8 *b9, const u8 *b7, const u8 *fw, u32 nf)
{
    HdsDs *ds = hds_ds_create();
    u8 *data;
    u32 size = 0;
    char v[32];
    int direct, r;
    if (!ds) { HDS_ERROR("[main] out of memory"); return GAME_QUIT; }
    // jitopts=MASK: recompiler code paths (HDS_DS_JIT_*, results identical), for speed A/B tests
    // jitprof=1: per-block time of generated code, "[jitprof]" lines every 300 frames (a diagnostic)
    s_jitProf = ini_int("jitprof", 0);
    if (ini_int("jitopts", -1) >= 0 || s_jitProf)
    {
        hds_ds_jit_set_options(ds, (u32)ini_int("jitopts", (int)HDS_DS_JIT_DEFAULT) | (s_jitProf ? HDS_DS_JIT_PROF : 0u));
        HDS_INFO("[main] jitopts 0x%02X", (u32)ini_int("jitopts", 0));
    }
    hds_ds_set_bios(ds, b9, b7, fw, nf);
    if (!b9 || !b7)
    {
        hds_ds_set_bios_hle(ds);   // no dumps: the built-in BIOS
        if (s_key7) hds_ds_set_key1_source(ds, s_key7);   // a bios7.bin alone: its KEY1 table for encrypted dumps
    }
    if (s_settingsOn && (s_lang >= 0 || s_nick[0]))   // Settings: language / player name (save states then need the same)
        HDS_INFO("[main] firmware user settings: language %d, name \"%s\" (%d copies)", s_lang, s_nick,
                 hds_firmware_set_user(ds->firmware, s_lang, s_nick));
    if (s_wireless)
    {
        // wireless: this console's own address (two consoles with the same firmware dump would have the same one)
        u8 mac[6];
        if (!xb_lan_mac(mac, 3000) || !hds_firmware_set_mac(ds->firmware, mac)) HDS_INFO("[lan] no wireless address for this game");
    }
    // romstream=-1 (default): .nds files over 128 MB read from the file as the game asks (they
    // do not fit in memory next to the emulator); 1 every .nds, 0 never. romcache=MB: its cache.
    data = 0;
    r = -1;
    {
        int rs = ini_int("romstream", -1);
        char unz[MAX_PATH];
        int zu = zip_unpack_big(path, rs, unz, sizeof(unz));
        FILE *rf;
        if (zu < 0)
        {
            hds_ds_destroy(ds);
            return GAME_BROWSER;
        }
        rf = zu ? fopen(unz, "rb") : has_ext(path, ".zip") || !rs ? 0 : fopen(path, "rb");
        long rn = -1;
        if (rf && !fseek(rf, 0, SEEK_END)) rn = ftell(rf);
        if (rf && rn > 0 && (zu || rs > 0 || rn > (128L << 20)))
        {
            r = hds_ds_load_rom_stream(ds, (u32)rn, rom_file_read, rom_file_close, rf, (u32)ini_int("romcache", 32) << 20);
            if (r) fclose(rf);
            rf = 0;
            size = (u32)rn;
        }
        if (rf) fclose(rf);
    }
    if (r && (data = load_rom(path, &size)) != 0) r = hds_ds_load_rom(ds, data, size);
    if (r)
    {
        free(data);
        hds_ds_destroy(ds);
        HDS_ERROR("[main] cannot load %s", path);
        message_screen(TR("HarissaDS"), TR("Cannot load this ROM"));
        return GAME_BROWSER;
    }
    free(data);
    if (ds->hleBios && hds_cart_needs_key1(ds))
    {
        hds_ds_destroy(ds);
        HDS_ERROR("[main] %s: encrypted secure area, needs bios7.bin (the built-in BIOS has no KEY1 table)", path);
        message_screen(TR("HarissaDS"), TR("This ROM's secure area is encrypted: copy bios7.bin to game:\\bios\\ or use a decrypted dump"));
        return GAME_BROWSER;
    }
    // startscreen=2 (ini): also in a scripted run (frames= / input=), for checks
    if ((s_settingsOn && s_startScreen && !ini_int("frames", 0) && !ini_str("input", v, sizeof(v))) || ini_int("startscreen", 1) == 2) start_screen(ds, path);
    if (ini_int("jit", 1))
    {
        if (hds_ds_jit_enable(ds, 16u << 20, 6u << 20)) HDS_WARN("[main] JIT unavailable: interpreter");
        else HDS_INFO("[main] JIT on (machine %p, mainRam %p, code %p; poison %d, bigphys %d, bigguard %d seed %08x)", (void *)ds, (void *)ds->mainRam,
                      (void *)xb_codemem_base(), hds_mem_poison_mode(), ini_int("bigphys", 0), s_bigGuard, hds_mem_guard_seed());
    }
    if (ini_int("meminfo", 0))
    {
        // meminfo=1: the page size / protection of the memories the emulation thread touches most
        // (VirtualQuery: MEM_LARGE_PAGES 20000000h = 64 KB pages, MEM_16MB_PAGES 80000000h)
        void *probe = calloc(1, 16u << 20);
        int local = 0;
        log_mem("machine", ds);
        log_mem("mainRam", ds->mainRam);
        log_mem("vram", ds->vram);
        log_mem("gpu3d", ds->gpu3d);
        log_mem("jit9", ds->arm9.jit);
        log_mem("jitcode", xb_codemem_base());
        log_mem("calloc16M", probe);
        log_mem("stack", &local);
        log_mem("code", (void *)&log_mem);
        free(probe);
    }
    {
        // the name of its folder, from the ROM's banner
        u32 bs = 0;
        u8 *b = load_rom_banner(path, &bs);
        if (b && bs >= 0x200) hds_gamedir_name(b, bs, s_gameDir);
        else _snprintf(s_gameDir, sizeof(s_gameDir) - 1, "(%.4s)", ds->cart.header.gameCode);
        free(b);
    }
    save_setup(ds);
    // gxthread=0|1: 3D rasterizer on its own hardware thread (gxcpu=, default 2); same results
    hds_ds_set_gx_thread(ds, ini_int("gxthread", 1));
    // gxthreads=1-3: rasterizer threads (helpers on gxcpub=, default 5, and gxcpuc=, default 3); same results
    hds_ds_set_gx_threads(ds, ini_int("gxthreads", 3));
    // gxspec=0|1: a frame rendered in software (display capture) starts at V-Blank on the worker (default on); same results
    hds_ds_set_gx_spec(ds, ini_int("gxspec", 1));
    // gxhelp=0|1: the emulation thread draws blocks of a software 3D frame while it waits for it (default on); same results
    hds_ds_set_gx_help(ds, ini_int("gxhelp", 1));
    // rasterfast=MASK: the software rasterizer's specialised paths (hds_gx.h: 1 inside-span loops, 2 edge parts,
    // 4 layer under an edge, 8 translucent blend, 16 fog pass, 32 shadows, 64 edge attributes, 128 edge writes;
    // default all, 0 = the general loop); same results
    hds_gx_raster_fast = ini_int("rasterfast", HDS_GX_RASTER_FAST_ALL);
    // gxquantum=N: coarse 3D engine timing, one geometry event per N master cycles at most
    // (a speed option that changes results; 0, the default, is exact)
    // Timing: timing=fast (or 1; the default since 2026-11-28, user decision) = gxinstant=1 slicecap=512
    // gxquantum=512 spubatch=8 mathinstant spiinstant cartinstant at once, also in the in-game menu;
    // timing=exact (or 0; the default of trace=1 runs, which are compared with exact host traces) with
    // the parts from their own keys: gxinstant=1 geometry
    // commands take no engine time, slicecap=N the CPUs alternate every N master cycles (128 = exact),
    // gxquantum=N as above. All but the defaults change results.
    s_gxQuantum = ini_int("gxquantum", 0);
    s_gxInstant = ini_int("gxinstant", 0);
    s_sliceCap = ini_int("slicecap", 128);
    s_spiInstant = ini_int("spiinstant", 0);     // SPI bytes at once (timing=fast: on)
    s_cartInstant = ini_int("cartinstant", 0);   // cartridge ROM words at once (timing=fast: on)
    s_mathInstant = ini_int("mathinstant", 0);   // divider / square root never busy (timing=fast: on)
    s_spuBatch = ini_int("spubatch", 0);   // samples per sound event (0 / 1: exact; timing=fast: 8 unless set)
    {
        char t[16];
        if (s_timingSet >= 0) s_timing = s_timingSet;   // the menu's last choice (harissads_settings.ini)
        else if (ini_str("timing", t, sizeof(t))) s_timing = t[0] == 'f' || t[0] == 'F' || t[0] == '1';
        else s_timing = ini_int("trace", 0) ? 0 : 1;
    }
    apply_timing(ds);
    // gx2dthread=0|1: 2D engine B on its own hardware thread (gx2dcpu=, default 1); same results
    hds_ds_set_gx2d_thread(ds, ini_int("gx2dthread", 1));
    // gx2dthreada=0|1: 2D engine A's software lines (capture, display FIFO) on that thread too (default on); same results
    hds_ds_set_gx2d_thread_a(ds, ini_int("gx2dthreada", 1));
    // gxgeomthread=0|1: 3D geometry commands on their own hardware thread (gxgeomcpu=, default 4); same results
    hds_ds_set_gx_geom_thread(ds, ini_int("gxgeomthread", 1));
    hds_ds_set_compose2d(ds, ini_int("compose2d", 0));
    hds_ds_set_long_idle(ds, ini_int("longidle", 1));
    hds_ds_set_fast_slice(ds, ini_int("fastslice", 1));
    hds_ds_set_gx_fifo_fast(ds, ini_int("gxfifofast", 1));
    hds_ds_set_gx_word_fast(ds, ini_int("gxwordfast", 1));   // instant mode: CPU GXFIFO words' short path (NSMB -0.6 ms)
    hds_spu_set_fast(ds, ini_int("spufast", 1));
    ini_str("boot", v, sizeof(v));
    direct = strcmp(v, "bios") != 0;
    if (!direct && ds->hleBios)
    {
        HDS_WARN("[main] boot=bios needs the BIOS dumps: direct boot with the built-in BIOS");
        toast(TR("No BIOS dumps: direct boot"));
        direct = 1;
    }
    hds_ds_reset(ds, direct);
    if (ini_int("jitlockstep", 0))
    {
        // JIT diagnostic: a second machine with the JIT, compared with this
        // one (interpreter) dispatcher turn by dispatcher turn; the first
        // difference is reported in the log
        HdsDs *jit = hds_ds_create();
        HdsJitLockstepOptions o;
        r = -1;
        u32 rs = 0;
        u8 *rd = load_rom(path, &rs);
        if (jit) hds_ds_set_bios(jit, b9, b7, fw, nf);
        if (jit && (!b9 || !b7))
        {
            hds_ds_set_bios_hle(jit);
            if (s_key7) hds_ds_set_key1_source(jit, s_key7);
        }
        if (jit && rd && !hds_ds_load_rom(jit, rd, rs))
        {
            save_setup(jit);   // the same chip as the player's machine
            hds_ds_reset(jit, direct);
            // jitswap=1: the JIT on the first machine (the player's), the reference on the second
            if (ini_int("jitswap", 0)) { HdsDs *t = ds; ds = jit; jit = t; }
            if (!hds_ds_jit_enable(jit, 16u << 20, 6u << 20))
            {
                memset(&o, 0, sizeof(o));
                o.frames = ini_int("jitlockstep", 60);
                o.noLinks = ini_int("jitnolinks", 0);
                o.maxInsns = ini_int("jitmaxinsns", 0);
                HDS_INFO("[lockstep] %d frames, noLinks %d, maxInsns %d", o.frames, o.noLinks, o.maxInsns);
                HDS_INFO("[lockstep] ref %p mainRam %p, jit %p mainRam %p", (void *)ds, (void *)ds->mainRam, (void *)jit, (void *)jit->mainRam);
                r = hds_jit_lockstep_run(ds, jit, &o);
            }
        }
        HDS_INFO("[lockstep] result %d (0 = identical, 1 = difference reported above)", r);
        free(rd);
        hds_ds_destroy(jit);
        hds_ds_destroy(ds);
        return GAME_QUIT;
    }
    // the 2D engines on the GPU: with the software render too when it is checked or traced
    if (s_gpu2d)
    {
        hds_ds_set_gpu2d(ds, (s_gpu2dCheck || s_trace) ? HDS_G2D_GPU_SOFT : HDS_G2D_GPU, xb_gpu2d_sink, 0);
        HDS_INFO("[main] 2D engines on the GPU%s", (s_gpu2dCheck || s_trace) ? " (and in software: check / trace)" : "");
        // gpu3d=1: the 3D layer drawn by the GPU too (not bit-exact; emulation results unchanged)
        if (s_gpu3d) gpu3d_attach(ds, 1);
    }
    s_logDs = ds;
    s_shown[0] = s_shown[1] = 0;
    // Action Replay DS codes: game:\cheats\<GAMECODE>.txt or <ROM name>.txt, turned on / off in the menu
    cheats_load(ds, path);
    // controls: every game's profile, then this game's file (its own map, the Rumble Pak)
    controls_load(ds->cart.header.gameCode);
    memcpy(s_gameCode, ds->cart.header.gameCode, 4);
    s_gameCode[4] = 0;
    hds_padmap_reset(&s_padState);
    {
        char v[16];
        if (ini_str("gbaslot", v, sizeof(v))) s_gbaSlot = v[0] == 'r' ? HDS_GBA_RUMBLE : HDS_GBA_NONE;   // scripted runs
    }
    hds_ds_set_gba_slot(ds, s_gbaSlot);
    mic_apply(ds);
    HDS_INFO("[controls] profile %s, GBA slot %s", s_mapGame ? "this game's" : "every game's", s_gbaSlot == HDS_GBA_RUMBLE ? "Rumble Pak" : "empty");
    HDS_INFO("[main] %s: \"%s\" %s, %s boot%s", path, ds->cart.header.title, ds->cart.header.gameCode,
             direct ? "direct" : "BIOS", ds->hleBios ? " (built-in BIOS)" : "");
    UiInputInit(&s_input);
    s_lid = 0;
    r = run_game(ds, direct);
    s_rumbleFrames = 0;
    if (s_rumbleOn)
    {
        XINPUT_VIBRATION vib;
        vib.wLeftMotorSpeed = vib.wRightMotorSpeed = 0;
        XInputSetState(0, &vib);
        s_rumbleOn = 0;
    }
    save_flush(ds, 1);
    if (s_settingsOn && s_autoState && !s_script.count) save_state_slot(ds, 0, 1);   // offered at the next start
    hds_ds_destroy(ds);
    xb_mic_suspend();      // XHV2 holds voices of the engine re-created below
    xb_audio_shutdown();   // drop the queued sound of this game
    xb_audio_init();
    xb_audio_set_target_ms(ini_int("audioms", 150));
    xb_audio_set_stretch(ini_int("audiostretch", 1));
    xb_mic_resume();
    return r;
}

// Start-up milestones in the log ("[startup] <step>: N ms since start"): where the black screen goes.
static DWORD s_bootT0;
static void startup_mark(const char *step)
{
    HDS_INFO("[startup] %s: %u ms since start", step, (u32)(GetTickCount() - s_bootT0));
}

void __cdecl main()
{
    IDirect3D9 *d3d;
    D3DPRESENT_PARAMETERS pp;
    char rom[512], path[600];
    u8 *b9 = 0, *b7 = 0, *fw = 0;
    u32 n9 = 0, n7 = 0, nf = 0;
    int s, k;

    s_bootT0 = GetTickCount();
    xb_files_log(path, sizeof(path));   // game:\logs\harissads.log
    xb_log_open(path, "cache:\\harissads.log");   // cache:\: read-only game:\ (Xenia)
    hds_log_set_sink(xb_log_line);
    HDS_INFO("HarissaDS %s (Xbox 360)", HDS_VERSION_STRING);
    xb_files_tidy();   // what older versions left beside default.xex (before the settings are read)
    ini_load("game:\\harissads.ini");
#ifdef HDS_TEST_BUILD
    if (ini_int("unittests", 0))   // off by default: the suite takes minutes on the console (black screen)
    {
        int tests = 0, checks = 0, failed = hds_run_all_unit_tests(&tests, &checks);
        HDS_INFO("UNIT %s: %d tests, %d checks, %d failed", failed ? "FAIL" : "OK", tests, checks, failed);
    }
#endif

    d3d = Direct3DCreate9(D3D_SDK_VERSION);
    ZeroMemory(&pp, sizeof(pp));
    pp.BackBufferWidth = 1280;
    pp.BackBufferHeight = 720;
    pp.BackBufferFormat = D3DFMT_X8R8G8B8;
    pp.BackBufferCount = 1;
    pp.SwapEffect = D3DSWAPEFFECT_DISCARD;
    pp.EnableAutoDepthStencil = FALSE;
    pp.PresentationInterval = D3DPRESENT_INTERVAL_IMMEDIATE;   // paced by the sound queue; the game's pictures: vsync_begin
    if (!d3d || FAILED(d3d->CreateDevice(0, D3DDEVTYPE_HAL, NULL, D3DCREATE_HARDWARE_VERTEXPROCESSING, &pp, &s_dev)))
    {
        HDS_ERROR("[main] CreateDevice failed");
        goto quit;
    }
    s_dev->SetHangCallback(gpu_hang_line);
    startup_mark("D3D device");
    s_vsync = ini_int("vsync", 1);
    if (ini_int("perf", 0)) s_dev->SetSwapCallback(swap_callback);
    xb_audio_init();
    xb_audio_set_target_ms(ini_int("audioms", 150));
    xb_audio_set_stretch(ini_int("audiostretch", 1));
    xb_mic_init();
    {
        char module[128];
        if (ini_str("micmodule", module, sizeof(module))) xb_mic_module_path(module);
    }
    xb_mic_config_default(&s_micCfg);   // (source off; the settings file / ini below)
    if (ini_int("mictest", 0) > 0)
    {
        // mictest=SECONDS: every microphone backend tried in turn ("[mictest]" lines, game:\logs\mic_<backend>.wav)
        XbMicConfig mc;
        xb_mic_config_default(&mc);
        mc.cpu = ini_int("miccpu", 5);
        mc.xhvMode = ini_int("micxhvmode", 1);
        xb_mic_configure(&mc);
        xb_mic_test(ini_int("mictest", 0), ini_int("mictestforce", 0));
        startup_mark("microphone test");
    }
    hds_thread_set_cpu(HDS_THREAD_ROLE_GX3D, ini_int("gxcpu", 2));   // 3D worker's hardware thread
    // (hardware thread 1, the emulation thread's core: 3 is a rasterizer helper's, and engine A's lines there cost
    // Zelda ST's two-screen 3D 1.7 ms a frame more: 24.0 / 25.1 / 23.8 against 22.3 / 23.1 / 22.2 ms)
    hds_thread_set_cpu(HDS_THREAD_ROLE_GX2D, ini_int("gx2dcpu", 1));   // 2D worker's (engines B and A)
    hds_thread_set_cpu(HDS_THREAD_ROLE_GXGEOM, ini_int("gxgeomcpu", 4));   // geometry worker's
    hds_thread_set_cpu(HDS_THREAD_ROLE_GX3D_B, ini_int("gxcpub", 5));      // rasterizer helpers'
    hds_thread_set_cpu(HDS_THREAD_ROLE_GX3D_C, ini_int("gxcpuc", 3));
    hds_thread_set_cpu(HDS_THREAD_ROLE_REWIND, ini_int("rewindcpu", 3));   // rewind's delta coding (not the 2D worker's core 0)
    // exactness diagnostics (hds_mem.h, hds_jit.h): allocation poisoning, heap
    // instead of physical memory for the guest memories, JIT code placement seed
    hds_mem_set_poison(ini_int("poison", 0), (u32)ini_int("poisonseed", 1));
    // bigphys=1: guest memories in XPhysicalAlloc large pages. Off by default: with it the free-running
    // JIT diverged from the interpreter in 2 of 3 NSMB runs on the console (heap: 3 of 3 identical).
    hds_mem_set_big_physical(ini_int("bigphys", 0));
    // bigguard=1|2 (with bigphys=1): 64 KB of a pattern (2: random) around each physical block, checked every frame
    s_bigGuard = ini_int("bigguard", 0);
    hds_mem_set_big_guard(s_bigGuard);
    hds_jit_set_layout_seed((u32)ini_int("jitlayout", 0));
    hds_jit_set_code_memory(xb_codemem_base(), XB_CODEMEM_BYTES, xb_codemem_flush);
    s_frames = ini_int("frames", 0);
    {
        // ini input=FILE: scripted pad presses (tests that must get past menus)
        char name[200], path[260];
        if (ini_str("input", name, sizeof(name)))
        {
            u32 size = 0;
            int line = 0;
            u8 *text;
            if (strchr(name, ':')) _snprintf(path, sizeof(path) - 1, "%s", name);
            else _snprintf(path, sizeof(path) - 1, "game:\\%s", name);
            path[sizeof(path) - 1] = 0;
            text = load_file(path, &size);
            if (!text) HDS_ERROR("[input] cannot read %s", path);
            else if (hds_input_parse(&s_script, (const char *)text, size, &line))
                HDS_ERROR("[input] %s line %d: bad frame range or unknown key (script ignored)", path, line);
            else
                HDS_INFO("[input] %s: %d rules, last frame %ld", path, s_script.count, s_script.lastFrame);
            free(text);
        }
    }
    s_layout = ini_int("layout", 0) % LAYOUTS;
    // stats=0|1|2: off, FPS badge, full panel (also in the in-game menu). Default: the full panel in a local
    // test build (HDS_TEST_BUILD), ALWAYS off in a release or a public-source build.
#ifdef HDS_TEST_BUILD
    s_stats = ini_int("stats", 2) % 3;
#else
    s_stats = ini_int("stats", 0) % 3;
#endif
    if (s_stats < 0) s_stats = 0;
    // the menus' choices from the last session (not in unattended runs: frames= / trace=)
    // settings=2: the settings file also in a scripted run (frames= / trace=)
    s_settingsOn = ini_int("settings", 1) == 2 || (!ini_int("frames", 0) && !ini_int("trace", 0) && ini_int("settings", 1));
    if (s_settingsOn) settings_load();
    if (s_settingsOn) CreateDirectory("game:\\cheats", NULL);   // there to be found, with its right name
    {
        // the interface language: ini uilang= (scripted checks), else the Settings choice, else the console's
        char ul[8];
        if (ini_str("uilang", ul, sizeof(ul)) && xb_lang_from_code(ul) >= 0) s_uiLang = xb_lang_from_code(ul);
        xb_lang_set(s_uiLang >= 0 ? s_uiLang : xb_lang_console());
        HDS_INFO("[settings] interface language %s", xb_lang_code(xb_lang_get()));
    }
    s_rewindOn = ini_int("rewind", s_rewindOn) != 0;             // ini overrides the Settings choice
    s_wireless = ini_int("wireless", s_wireless) == 1;
    s_rtcSync = ini_int("rtc", s_settingsOn ? s_rtcSync : 0) != 0;
    if (s_wireless) xb_lan_start();
    {
        // the microphone: ini mic=off|kinect|headset|usb|auto over the Settings choice; scripted runs (frames= / trace= /
        // input=) off unless mic= is given. micgain= (dB), micgate=0-3, mictalk=0|1, micpipeline=0 chat|1 speech,
        // miccpu= (capture threads' hardware thread), micxhvkinect=1 (Kinect through XHV2), micxhvmode=0|1, micrec=SECONDS
        char mv[200];
        int scripted = ini_int("frames", 0) || ini_int("trace", 0) || ini_str("input", mv, sizeof(mv));
        if (ini_str("mic", mv, sizeof(mv)))
        {
            int src = xb_mic_source_from_name(mv);
            if (src >= 0) s_micCfg.source = src;
            else HDS_WARN("[mic] ini mic=%s: unknown source (off, kinect, headset, usb, auto)", mv);
        }
        else if (scripted)
            s_micCfg.source = XB_MIC_OFF;
        s_micCfg.gainDb = ini_int("micgain", s_micCfg.gainDb);
        s_micCfg.gate = ini_int("micgate", s_micCfg.gate);
        s_micCfg.talk = ini_int("mictalk", s_micCfg.talk) != 0;
        s_micCfg.blow = ini_int("micblow", s_micCfg.blow) != 0;
        s_micCfg.pipeline = ini_int("micpipeline", s_micCfg.pipeline) != 0;
        s_micCfg.cpu = ini_int("miccpu", s_micCfg.cpu);
        s_micCfg.xhvKinect = ini_int("micxhvkinect", s_micCfg.xhvKinect) != 0;
        s_micCfg.xhvMode = ini_int("micxhvmode", s_micCfg.xhvMode) != 0;
        s_micRecSec = ini_int("micrec", 0);
        HDS_INFO("[settings] microphone: %s", xb_mic_source_name(s_micCfg.source));
    }
    s_rewindEvery = ini_int("rewindframes", 6);
    if (s_rewindEvery < 1) s_rewindEvery = 1;
    s_frameSkip = ini_int("frameskip", s_frameSkip);
    if (s_frameSkip < 0 || s_frameSkip > HDS_FRAMESKIP_MAX) s_frameSkip = 0;
    s_frameSkipTest = ini_int("frameskiptest", 0);
    s_audioInterp = ini_int("audiointerp", s_audioInterp);
    if (s_audioInterp < 0 || s_audioInterp > 2) s_audioInterp = 0;
    hds_spu_set_interp(s_audioInterp);
    s_rewindMb = ini_int("rewindmb", 48);
    if (s_rewindMb < 8) s_rewindMb = 8;
    if (s_rewindMb > 160) s_rewindMb = 160;
    s_controlsOn = s_settingsOn;
    controls_load(0);
    xb_audio_set_volume(s_volume);   // Settings: volume (kept by the audio module across its voices)
    s_uiTest = ini_int("uitest", -1);
    s_gpuHangTest = ini_int("gpuhangtest", -1);
    s_browserTest = ini_int("browsertest", 0);
    // updatecheck=0|1 (ini over the settings; scripted runs: off unless given), 2 / 3 (checks: as if
    // 0.0.0; 3 installs without asking), updaterepo=OWNER/NAME, updatedry=1 (no swap)
    s_updateCheck = ini_int("updatecheck", s_settingsOn ? s_updateCheck : 0);
    {
        char repo[64];
        if (ini_str("updaterepo", repo, sizeof(repo))) UpdateSetSource(repo);
    }
    UpdateSetDryRun(ini_int("updatedry", 0));
    s_menuTest = ini_int("menutest", -1);
    s_screenTest = ini_int("screentest", 0);
    // menupad=U,D,A,1500,... (checks): the menus read these presses (xb_ui.h), one every menupadms
    ini_str("menupad", g_uiPadScript, sizeof(g_uiPadScript));
    g_uiPadMs = ini_int("menupadms", 1200);
    {
        char rt[32];
        if (ini_str("rewindtest", rt, sizeof(rt)))
        {
            const char *c = strchr(rt, ',');
            s_rewindTestAt = (int)strtol(rt, 0, 0);
            s_rewindTestLen = c ? (int)strtol(c + 1, 0, 0) : 60;
        }
    }
    {
        char sa[160];
        const char *c = sa;
        s_shotAtCount = 0;
        if (ini_str("shotat", sa, sizeof(sa)))
            while (*c && s_shotAtCount < 16)
            {
                char *e;
                u32 f = (u32)strtoul(c, &e, 0);
                if (e == c) break;
                s_shotAt[s_shotAtCount++] = f;
                c = *e == ',' ? e + 1 : e;
            }
    }
    {
        char la[96];
        const char *c;
        s_loadAtOn = 0;
        if (ini_str("loadstateat", la, sizeof(la)) && (c = strchr(la, ',')) != 0)
        {
            s_loadAt = (u32)strtoul(la, 0, 0);
            _snprintf(s_loadAtName, sizeof(s_loadAtName) - 1, "%s", c + 1);
            s_loadAtName[sizeof(s_loadAtName) - 1] = 0;
            s_loadAtOn = 1;
        }
    }
#ifdef HDS_TEST_BUILD
    if (ini_int("nettest", 0)) NetLinkTest(ini_int("nettest", 0), ini_int("nettestcpu", 1));   // xb_nettest.cpp
#endif
    s_perf = ini_int("perf", 1);
    s_prof = ini_int("prof", 0);
    s_bench2d = ini_int("bench2d", -1);
    s_bench2dRuns = ini_int("bench2druns", 20);
    s_benchSpu = ini_int("benchspu", -1);
    s_benchSpuRuns = ini_int("benchspuruns", 20);
    if (!ini_str("loadstate", s_loadState, sizeof(s_loadState))) s_loadState[0] = 0;
    s_stateLoop = ini_int("stateloop", 0);
    s_stateLoops = ini_int("stateloops", 1);
    s_benchGx = ini_int("gxbench", -1);
    s_benchGxRuns = ini_int("gxbenchruns", 10);
    s_spuCheck = ini_int("spucheck", 0);
    s_gpu2dCheck = ini_int("gpu2dcheck", 0) != 0;
    s_gpu2dLog = ini_int("gpu2dlog", 0) != 0;
    if (ini_int("gpu2d", 1) || s_gpu2dCheck)
    {
        // shader microcode cache next to the log (game:\ is read-only in Xenia: cache:\ then)
        char sys[XB_PATH];
        FILE *t;
        const char *cache;
        xb_files_system("harissads_shaders.bin", sys, sizeof(sys));
        t = fopen(sys, "ab");
        cache = t ? sys : "cache:\\harissads_shaders.bin";
        if (t) fclose(t);
        // 2x 3D (Settings "High-resolution 3D", ini gpu3dscale=1|2): the approximate GPU 3D mode at 512 x 384 and
        // engine A composited at that size; not with gpu3dcheck (it compares native pictures)
        s_hires3d = ini_int("gpu3dscale", s_hires3d ? 2 : 1) == 2;
        s_hires3dTest = ini_int("gpu3dswitch", 0);
        s_hires3dFail = ini_int("gpu3dswitchfail", 0);
        s_gpu2d = xb_gpu2d_init(s_dev, cache, s_gpu2dCheck) == 0;
        startup_mark("GPU 2D renderer");
        xb_gpu2d_set_full_upload(ini_int("gpu2dfullupload", 0));
        xb_gpu2d_set_dump(ini_int("gpu2ddump", 0), t ? "game:\\logs\\" : "cache:\\");
        if (!s_gpu2d) HDS_WARN("[main] GPU 2D path unavailable: software 2D");
        // gpu3dcheck=1 (gpu3d with each frame compared with the software render: "[gpu3dcheck]" lines),
        // gpu3ddump=N (the first N frames differing by more than 1 % as PNG pairs)
        s_gpu3dCheck = ini_int("gpu3dcheck", 0) != 0;
        xb_gpu3d_set_check(s_gpu3dCheck, ini_int("gpu3ddump", 0), t ? "game:\\logs\\" : "cache:\\");
        {
            char at[160];
            if (ini_str("gpu3ddumpat", at, sizeof(at))) xb_gpu3d_set_check_frames(at);   // frames to dump in any case
        }
        xb_gpu3d_set_equal(ini_int("gpu3deq", 1));
        xb_gpu3d_set_shadow_run(ini_int("gpu3dshadowrun", 1));
        xb_gpu3d_set_exact_debug(ini_int("gpu3dexactdbg", 0));
        xb_gpu3d_set_exact_bands(ini_int("gpu3dexactbands", 1));
        xb_gpu3d_set_exact_band_pad(ini_int("gpu3dexactbandpad", 1));
        xb_gpu3d_set_exact_inval(ini_int("gpu3dinval", 1));
        xb_gpu3d_set_exact_reorder(ini_int("gpu3dexactreorder", 1));
        xb_gpu3d_set_exact_noaa(ini_int("gpu3dexactnoaa", 0));
        xb_gpu3d_set_hiz(ini_int("gpu3dhiz", 1));
        xb_gpu3d_set_aa_test(ini_int("gpu3daafence", 0), ini_int("gpu3daaquiet", 1));
        xb_gpu3d_set_exact_his(ini_int("gpu3dexacthis", 1));
        s_gpu3dPixels = ini_int("gpu3dpixels", 0) != 0;
        xb_gpu3d_set_pixels(s_gpu3dPixels);
        // gpu3dexact=1 (default): the GPU 3D renderer's exact mode (span records, xb_gpu3d.h); 0: the faster
        // approximate mode; gpu3dzenc=0|1: its depth encoding (gpu3d_start)
        if (s_gpu2d && (ini_int("gpu3d", 1) || s_gpu3dCheck))
        {
            int hires = s_hires3d && ini_int("gpu3d", 1), r = gpu3d_start(hires);
            if (hires && r)
            {
                HDS_WARN("[main] 2x 3D not possible (%d): native", r);
                xb_gpu3d_shutdown();
                hires = 0;
                r = gpu3d_start(0);
            }
            s_gpu3d = r >= 0;
            s_hires3dOn = s_gpu3d && hires;
        }
        startup_mark("GPU 3D renderer");
        if (xb_screen_init(s_dev) != 0) HDS_WARN("[main] screen filters unavailable: plain drawing");
        startup_mark("screen filters");
        {
            u32 hits, compiled;
            double ms;
            xb_shcache_stats(&hits, &compiled, &ms);
            HDS_INFO("[main] shaders: %u from the cache, %u compiled in %.0f ms (%s)", hits, compiled, ms, cache);
        }
    }
    if (ini_int("trace", 0))
    {
        s_trace = fopen("game:\\logs\\harissads_trace.txt", "w");
        if (!s_trace) s_trace = fopen("cache:\\harissads_trace.txt", "w");
    }
    {
        static u8 black[256 * 192 * 4];
        for (s = 0; s < 2; s++)
            for (k = 0; k < 2; k++) s_tex[s][k] = UiImageCreate(s_dev, black, 256, 192);
    }

    b9 = load_file("game:\\bios\\bios9.bin", &n9);
    b7 = load_file("game:\\bios\\bios7.bin", &n7);
    fw = load_file("game:\\bios\\firmware.bin", &nf);
    startup_mark("BIOS files");
    if (ini_int("hlebios", 0))
    {
        // as without dumps (a state made without them needs this)
        free(b9);
        free(b7);
        free(fw);
        b9 = b7 = fw = 0;
        n9 = n7 = nf = 0;
    }
    if (!b9 || !b7 || n9 != HDS_BIOS9_SIZE || n7 != HDS_BIOS7_SIZE)
    {
        // no (valid) dumps: the built-in BIOS, direct boot only
        HDS_WARN("[main] BIOS dumps missing or of the wrong size in game:\\bios\\ (bios9.bin 4 KB: %s %u, bios7.bin 16 KB: %s %u): "
                 "built-in BIOS", b9 ? "found" : "missing", n9, b7 ? "found" : "missing", n7);
        // bios7.bin alone: kept for its KEY1 table (encrypted secure areas), the built-in BIOS runs
        if (b7 && n7 == HDS_BIOS7_SIZE)
        {
            s_key7 = b7;
            b7 = 0;
            HDS_INFO("[main] bios7.bin used for its KEY1 table only (encrypted secure areas)");
        }
        free(b9);
        free(b7);
        b9 = b7 = 0;
    }

    if (ini_str("rom", rom, sizeof(rom)))
    {
        // unattended start of one game
        if (strchr(rom, ':')) _snprintf(path, sizeof(path) - 1, "%s", rom);
        else _snprintf(path, sizeof(path) - 1, "game:\\roms\\%s", rom);
        path[sizeof(path) - 1] = 0;
        play(path, b9, b7, fw, nf);
        goto quit;
    }
    startup_mark("ready for the menus");
    if ((s_settingsOn && s_uiLang < 0 && !s_browserTest) || ini_int("langscreen", 0))
    {
        // no language chosen yet: the list of languages first (starting on the console's); ini
        // langscreen=MS shows it in a scripted run and confirms it after MS
        int k;
        UiLanguageScreenAuto(ini_int("langscreen", 0));
        k = UiLanguageScreen(s_dev, xb_lang_get(), NULL, 0);
        UiLanguageScreenAuto(0);
        s_uiLang = k >= 0 ? k : xb_lang_get();
        xb_lang_set(s_uiLang);
        settings_save();
        HDS_INFO("[settings] interface language %s (chosen at the first start)", xb_lang_code(s_uiLang));
    }
    scan_games();
    sort_files();
    UiInputInit(&s_input);
    startup_mark("games list scanned");
    for (;;)
    {
        int i = browser();
        if (i < 0) break;
        _snprintf(path, sizeof(path) - 1, "game:\\roms\\%s", s_games[i].file);
        path[sizeof(path) - 1] = 0;
        if (play(path, b9, b7, fw, nf) == GAME_QUIT) break;
        UiInputInit(&s_input);
    }

quit:
    if (s_trace) fclose(s_trace);
    if (s_gpu3d) xb_gpu3d_log();   // what the last periodic line left
    xb_gpu3d_shutdown();
    xb_gpu2d_shutdown();
    HDS_INFO("[main] quit after %d frames", s_frameCount);
    free(b9);
    free(b7);
    free(fw);
    xb_mic_shutdown();   // before the audio engine XHV2 uses
    xb_audio_shutdown();
    hds_log_set_sink(0);
    xb_log_close();
    XLaunchNewImage(XLAUNCH_KEYWORD_DEFAULT_APP, 0);
}
