// HarissaDS - box art for the games list (see xb_art.h), after HarissaCube's xb_art (same author).
#include "xb_art.h"

#include <xtl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <deque>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "../../core/common/hds_log.h"
#include "../../core/common/hds_png.h"
#include "xb_net.h"

#define ART_MAX_PNG (4u << 20)          // bytes of a downloaded or cached picture
#define ART_MAX_PIXELS (2048u * 2048u)   // pixels of a picture we decode
#define ART_WANT_MAX 12
#define ART_MAX_RESULTS 24               // results waiting for the list (older ones are sent again later)
#define ART_REGIONS 8                    // regions tried for one game
#define ART_RETRY_MS 30000               // a game whose download found no network: tried again after this

static const char s_artHost[] = "art.gametdb.com";

static CRITICAL_SECTION s_lock;
static HANDLE s_event, s_thread;
static volatile LONG s_started, s_netAllowed, s_paused;
static const char s_coverDir[] = "game:\\covers";

// Shared with the UI thread (under s_lock).
static std::vector<ArtGame> s_wants;
static std::set<std::string> s_delivered;
static std::deque<ArtResult> s_results;
static std::vector<ArtGame> s_bulk;
static size_t s_bulkPos;
static ArtStatus s_status;
static int s_note = ART_NOTE_NONE, s_noteA, s_noteB;

// The worker's own.
static std::set<std::string> s_tried;            // IDs whose download was tried this session
static std::map<std::string, DWORD> s_failAt;    // ... and failed for want of a network

// ---- Files ----
static int file_read(const char *path, u8 **data, u32 *len, u32 maxLen)
{
    HANDLE h = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    DWORD size, got = 0;
    u8 *buf;
    *data = NULL;
    *len = 0;
    if (h == INVALID_HANDLE_VALUE) return 0;
    size = GetFileSize(h, NULL);
    if (size == (DWORD)0xFFFFFFFF || size > maxLen)
    {
        CloseHandle(h);
        return 0;
    }
    buf = (u8 *)malloc(size + 1);
    if (!buf || !ReadFile(h, buf, size, &got, NULL) || got != size)
    {
        free(buf);
        CloseHandle(h);
        return 0;
    }
    CloseHandle(h);
    buf[size] = 0;
    *data = buf;
    *len = size;
    return 1;
}

static int file_write(const char *path, const void *data, u32 len)
{
    HANDLE h = CreateFileA(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    DWORD put = 0;
    int ok;
    if (h == INVALID_HANDLE_VALUE) return 0;
    ok = WriteFile(h, data, len, &put, NULL) && put == len;
    CloseHandle(h);
    if (!ok) DeleteFileA(path);
    return ok;
}

static int file_exists(const char *path) { return GetFileAttributesA(path) != (DWORD)0xFFFFFFFF; }

// A game code safe for a file name and a URL (4 capital letters or digits; homebrew "####" has none).
static int id_ok(const char *id)
{
    int i;
    for (i = 0; i < 4; i++)
    {
        char c = id[i];
        if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'))) return 0;
    }
    return id[4] == 0;
}

static void cover_file(const char *id, const char *ext, char *out, size_t size)
{
    _snprintf(out, size - 1, "%s\\%s.%s", s_coverDir, id, ext);
    out[size - 1] = 0;
}

// <ID>.txt: "cover=1|0" (a picture, none on the server). Missing: never asked,
// or the network failed.
static int info_load(const char *id)
{
    char path[96];
    u8 *data;
    u32 len;
    const char *p;
    int cover = -1;
    cover_file(id, "txt", path, sizeof(path));
    if (!file_read(path, &data, &len, 4096)) return -1;
    if ((p = strstr((const char *)data, "cover=")) != NULL) cover = atoi(p + 6);
    free(data);
    return cover;
}

static void info_save(const char *id, int cover, const char *region)
{
    char path[96], text[96];
    int n;
    cover_file(id, "txt", path, sizeof(path));
    n = _snprintf(text, sizeof(text) - 1, "cover=%d\r\nregion=%s\r\n", cover, region ? region : "");
    if (n < 0) n = (int)sizeof(text) - 1;
    text[sizeof(text) - 1] = 0;
    if (!file_write(path, text, (u32)n)) HDS_WARN("[art] cannot write %s", path);
}

// ---- GameTDB ----
// The regions to try for a game code, from its ID's 4th character: its own first,
// then the big ones.
static int regions_for(const char *id, const char **out)
{
    static const char *const eu[] = { "EN", "FR", "DE", "ES", "IT", "NL" };
    const char *own[8];
    int n = 0, k = 0, i, j;
    switch (id[3])
    {
    case 'E': own[n++] = "US"; break;
    case 'P': case 'V': case 'X': case 'Y': case 'Z':
        for (i = 0; i < 6; i++) own[n++] = eu[i];
        break;
    case 'J': own[n++] = "JA"; break;
    case 'K': case 'Q': case 'T': own[n++] = "KO"; break;
    case 'O': own[n++] = "US"; own[n++] = "EN"; break;
    case 'D': own[n++] = "DE"; break;
    case 'F': own[n++] = "FR"; break;
    case 'S': own[n++] = "ES"; break;
    case 'I': own[n++] = "IT"; break;
    case 'H': own[n++] = "NL"; break;
    case 'U': own[n++] = "AU"; break;
    }
    own[n++] = "US";
    own[n++] = "EN";
    if (n < 8) own[n++] = "JA";
    for (i = 0; i < n && k < ART_REGIONS; i++)
    {
        for (j = 0; j < k && strcmp(out[j], own[i]); j++) {}
        if (j == k) out[k++] = own[i];
    }
    return k;
}

// Tries the regions in turn; 1: a picture was saved to `dest`, 0: none has
// one, -1: the network failed (unknown).
static int fetch_cover(const char *id, const char *dest, const char **found)
{
    const char *regions[ART_REGIONS];
    int n = regions_for(id, regions), i;
    static const char *const kinds[2] = { "box", "coverS" };   // the box (240x216), else the small front
    for (i = 0; i < 2 * n; i++)
    {
        char path[64];
        u8 *png = NULL;
        u32 len = 0;
        int st;
        _snprintf(path, sizeof(path) - 1, "/ds/%s/%s/%s.png", kinds[i / n], regions[i % n], id);
        path[sizeof(path) - 1] = 0;
        st = NetGet(s_artHost, path, 1, &png, &len, ART_MAX_PNG, NULL, 0);
        if (st == 200 && png)
        {
            // Decoded before it is kept: a cut download is never cached.
            int w = 0, h = 0;
            u8 *px = hds_png_decode(png, len, &w, &h, ART_MAX_PIXELS);
            if (px)
            {
                free(px);
                if (file_write(dest, png, len))
                {
                    HDS_INFO("[art] %s: %s from %s (%dx%d, %u bytes)", id, kinds[i / n], regions[i % n], w, h, len);
                    free(png);
                    *found = regions[i % n];
                    return 1;
                }
            }
            else
                HDS_INFO("[art] %s %s: not a usable PNG (%u bytes)", id, regions[i % n], len);
        }
        free(png);
        if (!st) return -1;   // no answer: the next regions would not get one either
    }
    return 0;
}

static void set_offline(int v)
{
    EnterCriticalSection(&s_lock);
    s_status.offline = v;
    LeaveCriticalSection(&s_lock);
}

// Downloads a game's picture when it is missing. `bulk`: also retries what
// was not found before. Returns 1 when its picture appeared, -1 when the
// network failed.
static int download_missing(const ArtGame *g, int bulk)
{
    char png[96];
    const char *region = NULL;
    int r;
    if (!id_ok(g->id)) return 0;
    cover_file(g->id, "png", png, sizeof(png));
    if (file_exists(png)) return 0;
    // What is known to be missing is only asked again by "download all covers".
    if (!bulk && info_load(g->id) == 0) return 0;
    if (!NetStart(0))
    {
        set_offline(1);
        return -1;
    }
    r = fetch_cover(g->id, png, &region);
    if (r < 0)
        set_offline(1);
    else
    {
        set_offline(0);
        if (!r) HDS_INFO("[art] %s: no box art on GameTDB", g->id);
        info_save(g->id, r, region);
    }
    return r;
}

// ---- Results ----
// Decodes a cached picture into a result fitted to the list's card.
static void decode_cover(const char *file, ArtResult *r)
{
    u8 *png = NULL, *rgba;
    u32 len = 0;
    int w = 0, h = 0, fw, fh;
    if (!file_read(file, &png, &len, ART_MAX_PNG)) return;
    rgba = hds_png_decode(png, len, &w, &h, ART_MAX_PIXELS);
    free(png);
    if (!rgba)
    {
        HDS_INFO("[art] cannot decode %s", file);
        return;
    }
    hds_image_fit(w, h, ART_COVER_W, ART_COVER_H, &fw, &fh);
    if (fw != w || fh != h)
    {
        u8 *small = hds_image_scale(rgba, w, h, fw, fh);
        free(rgba);
        rgba = small;
    }
    if (!rgba) return;
    r->cover = rgba;
    r->w = fw;
    r->h = fh;
}

static void result_free(ArtResult *r)
{
    free(r->cover);
    r->cover = NULL;
}

// Reads a game's cached picture and queues it for the list.
static void deliver(const ArtGame *g)
{
    char file[96];
    ArtResult r;
    memset(&r, 0, sizeof(r));
    strncpy(r.key, g->key, sizeof(r.key) - 1);
    if (id_ok(g->id))
    {
        cover_file(g->id, "png", file, sizeof(file));
        if (file_exists(file)) decode_cover(file, &r);
    }
    EnterCriticalSection(&s_lock);
    while (s_results.size() >= ART_MAX_RESULTS)
    {
        s_delivered.erase(s_results.front().key);   // never reached the list: sent again when wanted
        result_free(&s_results.front());
        s_results.pop_front();
    }
    s_results.push_back(r);
    s_delivered.insert(g->key);
    LeaveCriticalSection(&s_lock);
}

// ---- The worker ----
// One step of the wanted list (the selection first): what is cached is sent
// before anything is downloaded; only the selection is downloaded. Returns 1
// when it did something (the wanted list is read again after each step, so
// a new selection is followed at once).
static int step_wants(void)
{
    std::vector<ArtGame> wants;
    size_t i;
    EnterCriticalSection(&s_lock);
    wants = s_wants;
    LeaveCriticalSection(&s_lock);
    for (i = 0; i < wants.size(); i++)
    {
        int sent;
        EnterCriticalSection(&s_lock);
        sent = s_delivered.count(wants[i].key) != 0;
        LeaveCriticalSection(&s_lock);
        if (!sent)
        {
            deliver(&wants[i]);
            return 1;
        }
    }
    if (!wants.empty() && s_netAllowed && id_ok(wants[0].id) && !s_tried.count(wants[0].id))
    {
        std::string id = wants[0].id;
        std::map<std::string, DWORD>::iterator f = s_failAt.find(id);
        int r;
        if (f != s_failAt.end() && GetTickCount() - f->second < ART_RETRY_MS) return 0;
        s_tried.insert(id);
        r = download_missing(&wants[0], 0);
        if (r < 0)
        {
            // No network: again when it is selected after a while.
            s_tried.erase(id);
            s_failAt[id] = GetTickCount();
        }
        else
            s_failAt.erase(id);
        if (r > 0)
        {
            // Sent again, now with its picture, when the list wants it.
            EnterCriticalSection(&s_lock);
            s_delivered.erase(wants[0].key);
            LeaveCriticalSection(&s_lock);
        }
        return 1;
    }
    return 0;
}

static int step_bulk(void)
{
    ArtGame g;
    size_t pos, total;
    int found;
    char png[96];
    EnterCriticalSection(&s_lock);
    if (!s_status.bulk || s_bulkPos >= s_bulk.size())
    {
        LeaveCriticalSection(&s_lock);
        return 0;
    }
    pos = s_bulkPos;
    total = s_bulk.size();
    g = s_bulk[pos];
    LeaveCriticalSection(&s_lock);
    if (pos == 0)
    {
        // what failed before is tried again (the worker's own sets: cleared here)
        s_tried.clear();
        s_failAt.clear();
    }
    if (pos == 0 && !NetStart(1))
    {
        // The network first (a fresh wait for it); none: stop here.
        EnterCriticalSection(&s_lock);
        s_status.bulk = 0;
        s_status.offline = 1;
        s_bulk.clear();
        s_bulkPos = 0;
        s_note = ART_NOTE_NO_NETWORK;
        s_noteA = s_noteB = 0;
        LeaveCriticalSection(&s_lock);
        HDS_INFO("[art] download all: no network");
        return 1;
    }
    if (download_missing(&g, 1) > 0)
    {
        EnterCriticalSection(&s_lock);
        s_delivered.erase(g.key);   // shown again if the list still wants it
        LeaveCriticalSection(&s_lock);
    }
    found = 0;
    if (id_ok(g.id))
    {
        cover_file(g.id, "png", png, sizeof(png));
        found = file_exists(png);
    }
    EnterCriticalSection(&s_lock);
    s_bulkPos = pos + 1;
    s_status.done = (int)s_bulkPos;
    s_status.found += found;
    if (s_bulkPos >= total)
    {
        s_status.bulk = 0;
        s_note = s_status.offline ? ART_NOTE_DONE_LOST : ART_NOTE_DONE;
        s_noteA = s_status.found;
        s_noteB = s_status.total;
        s_bulk.clear();
        s_bulkPos = 0;
        HDS_INFO("[art] download all: %d games, %d with a cover", (int)total, s_status.found);
    }
    LeaveCriticalSection(&s_lock);
    return 1;
}

static DWORD WINAPI worker(LPVOID)
{
    for (;;)
    {
        WaitForSingleObject(s_event, 100);
        while (!s_paused && (step_wants() || step_bulk())) {}
    }
}

// ---- The UI's side ----
void ArtStart(void)
{
    if (InterlockedExchange(&s_started, 1)) return;
    InitializeCriticalSection(&s_lock);
    CreateDirectoryA(s_coverDir, NULL);
    s_event = CreateEvent(NULL, FALSE, FALSE, NULL);
    s_thread = CreateThread(NULL, 256 * 1024, worker, NULL, CREATE_SUSPENDED, NULL);
    if (s_thread)
    {
        // Paused while a game runs (ArtPause): it only works over the games list.
        XSetThreadProcessor(s_thread, 1);
        SetThreadPriority(s_thread, THREAD_PRIORITY_BELOW_NORMAL);
        ResumeThread(s_thread);
    }
}

void ArtSetNetwork(int allowed) { InterlockedExchange(&s_netAllowed, allowed ? 1 : 0); }

void ArtPause(int paused)
{
    InterlockedExchange(&s_paused, paused ? 1 : 0);
    if (!paused && s_event) SetEvent(s_event);
}

void ArtWant(const ArtGame *games, int count)
{
    int i, same;
    if (!s_started) return;
    if (count > ART_WANT_MAX) count = ART_WANT_MAX;
    EnterCriticalSection(&s_lock);
    same = (int)s_wants.size() == count;
    for (i = 0; same && i < count; i++)
        if (strcmp(s_wants[i].key, games[i].key)) same = 0;
    if (!same)
    {
        s_wants.assign(games, games + count);
        SetEvent(s_event);
    }
    LeaveCriticalSection(&s_lock);
}

int ArtTake(ArtResult *r)
{
    int got = 0;
    if (!s_started) return 0;
    EnterCriticalSection(&s_lock);
    if (!s_results.empty())
    {
        *r = s_results.front();
        s_results.pop_front();
        got = 1;
    }
    LeaveCriticalSection(&s_lock);
    return got;
}

void ArtResultFree(ArtResult *r) { result_free(r); }

void ArtForget(const char *key)
{
    if (!s_started) return;
    EnterCriticalSection(&s_lock);
    s_delivered.erase(key);
    LeaveCriticalSection(&s_lock);
    SetEvent(s_event);
}

void ArtForgetAll(void)
{
    if (!s_started) return;
    EnterCriticalSection(&s_lock);
    while (!s_results.empty())
    {
        result_free(&s_results.front());
        s_results.pop_front();
    }
    s_delivered.clear();
    s_wants.clear();
    LeaveCriticalSection(&s_lock);
}

void ArtBulkStart(const ArtGame *games, int count)
{
    if (!s_started) return;
    EnterCriticalSection(&s_lock);
    if (!s_status.bulk && count > 0)   // a run going on: left as it is
    {
        s_bulk.assign(games, games + count);
        s_bulkPos = 0;
        memset(&s_status, 0, sizeof(s_status));
        s_status.bulk = 1;
        s_status.total = count;
        SetEvent(s_event);
    }
    LeaveCriticalSection(&s_lock);
}

void ArtGetStatus(ArtStatus *s)
{
    if (!s_started)
    {
        memset(s, 0, sizeof(*s));
        return;
    }
    EnterCriticalSection(&s_lock);
    *s = s_status;
    LeaveCriticalSection(&s_lock);
}

int ArtTakeNote(int *a, int *b)
{
    int n;
    if (!s_started) return ART_NOTE_NONE;
    EnterCriticalSection(&s_lock);
    n = s_note;
    *a = s_noteA;
    *b = s_noteB;
    s_note = ART_NOTE_NONE;
    LeaveCriticalSection(&s_lock);
    return n;
}
