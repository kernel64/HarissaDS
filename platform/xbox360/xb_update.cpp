// HarissaDS - a newer release on GitHub, and its installation (see xb_update.h). From HarissaDC's
// xb_update.cpp (same author).
//
// The check asks GitHub's API for the latest release (GET /repos/kernel64/HarissaDS/releases/latest:
// the newest one that is not a pre-release): its version (tag_name) and its zip asset's address,
// size and SHA-256 ("digest", computed by GitHub when the file was uploaded). When the API does not
// answer (it allows 60 requests an hour per address), the version is taken from the redirect of
// github.com/.../releases/latest, and only the news is shown.
//
// The install downloads the zip, checks its size and SHA-256 against the API's (xb_net.h: TLS
// certificates are not checked on the console, so the hash catches a damaged or cut download, not
// a forged answer), unpacks HarissaDS/default.xex under game:\update, and only then replaces the
// running default.xex (kept as default_previous.xex). Any failure before the swap leaves the
// install as it was; a failed swap puts the old default.xex back.

#include <xtl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../core/common/hds_log.h"
#include "../../core/file/hds_zip.h"
#include "xb_net.h"
#include "xb_update.h"

#define UPDATE_DIR "game:\\update"
#define INSTALL_XEX "game:\\default.xex"
#define PREVIOUS_XEX "game:\\default_previous.xex"
#define NEW_XEX UPDATE_DIR "\\default.xex"

static char s_repo[64] = "kernel64/HarissaDS";   // OWNER/NAME
static char s_folder[32] = "HarissaDS";          // the release zip's top folder (NAME)
static int s_dry;

static volatile LONG s_started, s_found;
static char s_current[32], s_latest[32];
static HANDLE s_thread;

// The release found (filled by the check thread before s_found is set).
static char s_url[384], s_sha[65];
static u32 s_size;
static int s_installable;

void UpdateSetSource(const char *repo)
{
    const char *slash = strchr(repo, '/');
    if (!slash || !slash[1] || strlen(repo) >= sizeof(s_repo) || strlen(slash + 1) >= sizeof(s_folder)) return;
    strcpy(s_repo, repo);
    strcpy(s_folder, slash + 1);
}

void UpdateSetDryRun(int on) { s_dry = on; }
int UpdateDryRun(void) { return s_dry; }

// "v0.2.1", "0.1.0-dev" -> 0, 2, 1 (missing parts 0); returns whether a suffix ("-dev") follows.
static int parse_version(const char *s, int v[3])
{
    int i;
    if (*s == 'v' || *s == 'V') s++;
    for (i = 0; i < 3; i++)
    {
        v[i] = atoi(s);
        while (*s >= '0' && *s <= '9') s++;
        if (*s == '.') s++;
    }
    return *s == '-';
}

// A release 0.1.0 is newer than a build 0.1.0-dev; 0.1.0-dev is not newer than 0.1.0.
static int newer(const char *latest, const char *current)
{
    int a[3], b[3], i, sa = parse_version(latest, a), sb = parse_version(current, b);
    for (i = 0; i < 3; i++)
        if (a[i] != b[i]) return a[i] > b[i];
    return sb && !sa;
}

// Fills `version` from the Location header of the redirect; 0 on failure.
static int fetch_latest(char *version, size_t size)
{
    char loc[512], path[96];
    const char *p, *e;
    int status;
    _snprintf(path, sizeof(path) - 1, "/%s/releases/latest", s_repo);
    path[sizeof(path) - 1] = 0;
    status = NetGet("github.com", path, 0, NULL, NULL, 0, loc, sizeof(loc));
    if (!status) return 0;
    // "Location: https://github.com/kernel64/HarissaDS/releases/tag/v0.2.0"
    p = strstr(loc, "/releases/tag/");
    if (p)
    {
        p += 14;
        for (e = p; *e && *e != '"' && *e != '/'; e++) ;
        if (e > p && (size_t)(e - p) < size)
        {
            memcpy(version, p, e - p);
            version[e - p] = 0;
            if (*version == 'v' || *version == 'V') memmove(version, version + 1, strlen(version));
            if (version[0] >= '0' && version[0] <= '9') return 1;
        }
    }
    HDS_INFO("[update] no release in the answer (status %d, %.60s)", status, loc);
    return 0;
}

// The string value of "key" at or after `from` (before `end` when given), copied to `out`; 0 if
// missing or too long. JSON escapes are not expected in the fields read here (versions, addresses,
// hex digests).
static int json_str(const char *from, const char *end, const char *key, char *out, size_t size)
{
    char pat[48];
    const char *p, *q;
    _snprintf(pat, sizeof(pat) - 1, "\"%s\":", key);
    pat[sizeof(pat) - 1] = 0;
    p = strstr(from, pat);
    if (!p || (end && p >= end)) return 0;
    p += strlen(pat);
    while (*p == ' ') p++;
    if (*p != '"') return 0;
    q = strchr(++p, '"');
    if (!q || (size_t)(q - p) >= size) return 0;
    memcpy(out, p, q - p);
    out[q - p] = 0;
    return 1;
}

// The last "key": number before `before` and after `after`; 0 if none.
static int json_num_before(const char *after, const char *before, const char *key, u32 *out)
{
    char pat[48];
    const char *p, *last = NULL;
    _snprintf(pat, sizeof(pat) - 1, "\"%s\":", key);
    pat[sizeof(pat) - 1] = 0;
    for (p = strstr(after, pat); p && p < before; p = strstr(p + 1, pat)) last = p;
    if (!last) return 0;
    *out = (u32)strtoul(last + strlen(pat), NULL, 10);
    return 1;
}

static int json_str_before(const char *after, const char *before, const char *key, char *out, size_t size)
{
    char pat[48];
    const char *p, *last = NULL;
    _snprintf(pat, sizeof(pat) - 1, "\"%s\":", key);
    pat[sizeof(pat) - 1] = 0;
    for (p = strstr(after, pat); p && p < before; p = strstr(p + 1, pat)) last = p;
    return last && json_str(last, before, key, out, size);
}

// The latest release from the API: its version, and its zip's address, size and SHA-256
// (installable). Returns 0 when the API gave no version.
static int fetch_api(char *version, size_t size)
{
    u8 *body = NULL;
    u32 len = 0;
    char path[96];
    const char *text, *assets, *p;
    int status;
    _snprintf(path, sizeof(path) - 1, "/repos/%s/releases/latest", s_repo);
    path[sizeof(path) - 1] = 0;
    status = NetGet("api.github.com", path, 1, &body, &len, 1u << 20, NULL, 0);
    if (status != 200 || !body)
    {
        HDS_INFO("[update] the release API did not answer (status %d)", status);
        free(body);
        return 0;
    }
    text = (const char *)body;
    if (!json_str(text, NULL, "tag_name", version, size))
    {
        free(body);
        return 0;
    }
    if (*version == 'v' || *version == 'V') memmove(version, version + 1, strlen(version));
    // Each asset's fields end with "browser_download_url"; its "size" and "digest" come before it
    // (after the previous asset's address).
    assets = strstr(text, "\"assets\":");
    for (p = assets ? strstr(assets, "\"browser_download_url\":") : NULL; p; p = strstr(p + 1, "\"browser_download_url\":"))
    {
        char url[sizeof(s_url)], digest[80];
        size_t n;
        if (!json_str(p, NULL, "browser_download_url", url, sizeof(url))) continue;
        n = strlen(url);
        if (n < 4 || _stricmp(url + n - 4, ".zip") || strncmp(url, "https://github.com/", 19)) continue;
        if (!json_num_before(assets, p, "size", &s_size) || !json_str_before(assets, p, "digest", digest, sizeof(digest)) ||
            strncmp(digest, "sha256:", 7) || strlen(digest + 7) != 64)
        {
            HDS_INFO("[update] %s: no size or SHA-256 given: not installable from here", url);
            break;
        }
        strcpy(s_url, url);
        strcpy(s_sha, digest + 7);
        _strlwr(s_sha);
        s_installable = 1;
        break;
    }
    free(body);
    return 1;
}

static DWORD WINAPI update_thread(LPVOID)
{
    char latest[32];
    DWORD t0 = GetTickCount();
    if (!NetStart(0)) return 0;
    if (!fetch_api(latest, sizeof(latest)) && !fetch_latest(latest, sizeof(latest))) return 0;
    HDS_INFO("[update] latest release of %s: %s, running %s (%u ms)%s", s_repo, latest, s_current,
             (unsigned)(GetTickCount() - t0), s_installable ? ", installable" : "");
    if (newer(latest, s_current))
    {
        strncpy(s_latest, latest, sizeof(s_latest) - 1);
        InterlockedExchange(&s_found, 1);
    }
    return 0;
}

void UpdateCheckStart(const char *current)
{
    if (InterlockedExchange(&s_started, 1)) return;
    strncpy(s_current, current, sizeof(s_current) - 1);
    // A big stack for the TLS handshake (RSA/ECDHE); hardware thread 3 (no game runs in the
    // games list; the box art worker is on 1).
    s_thread = CreateThread(NULL, 256 * 1024, update_thread, NULL, CREATE_SUSPENDED, NULL);
    if (!s_thread) return;
    XSetThreadProcessor(s_thread, 3);
    SetThreadPriority(s_thread, THREAD_PRIORITY_BELOW_NORMAL);
    ResumeThread(s_thread);
}

int UpdateCheckTake(char *version, size_t size, int *installable)
{
    if (!InterlockedExchange(&s_found, 0)) return 0;
    strncpy(version, s_latest, size - 1);
    version[size - 1] = 0;
    *installable = s_installable;
    return 1;
}

// ---- Installation ----
static volatile LONG s_stage, s_cancel;
static volatile u64 s_done, s_total;
static char s_error[128];
static HANDLE s_install;

static void set_stage(int stage, u64 total)
{
    s_done = 0;
    s_total = total;
    InterlockedExchange(&s_stage, stage);
}

static int fail(const char *why)
{
    strncpy(s_error, why, sizeof(s_error) - 1);
    HDS_ERROR("[update] %s", why);
    InterlockedExchange(&s_stage, UPDATE_FAILED);
    return 0;
}

static int net_progress(void *, u32 done, u32 total)
{
    s_done = done;
    if (total) s_total = total;
    return s_cancel ? 1 : 0;
}

static int file_exists(const char *path)
{
    return GetFileAttributesA(path) != (DWORD)-1;   // (INVALID_FILE_ATTRIBUTES: not in the XDK headers)
}

static u64 file_size(const char *path)
{
    WIN32_FILE_ATTRIBUTE_DATA a;
    if (!GetFileAttributesExA(path, GetFileExInfoStandard, &a)) return 0;
    return ((u64)a.nFileSizeHigh << 32) | a.nFileSizeLow;
}

// An Xbox 360 executable: "XEX2" at its start, at least 1 MB.
static int looks_like_xex(const char *path)
{
    FILE *f = fopen(path, "rb");
    char magic[4];
    int ok = f && fread(magic, 1, 4, f) == 4 && !memcmp(magic, "XEX2", 4);
    if (f) fclose(f);
    return ok && file_size(path) >= (1u << 20);
}

// ---- The zip: HarissaDS/default.xex out of it (core/file/hds_zip) ----
static u32 zip_read(void *user, u32 offset, void *buf, u32 len)
{
    FILE *f = (FILE *)user;
    if (fseek(f, (long)offset, SEEK_SET)) return 0;
    return (u32)fread(buf, 1, len, f);
}

static int zip_write(void *user, const u8 *p, u32 n)
{
    return fwrite(p, 1, n, (FILE *)user) == n ? 0 : 1;
}

static int zip_progress(void *, u32 done, u32 total)
{
    s_done = done;
    s_total = total;
    return 0;
}

// Unpacks <folder>/default.xex of `zip` to `out`. 0, or an error text.
static const char *unpack_xex(const char *zip, const char *out)
{
    HdsZipReader r;
    HdsZipEntry e;
    char name[64];
    FILE *in = fopen(zip, "rb"), *o;
    int st;
    if (!in) return "cannot open the download";
    r.user = in;
    r.size = (u32)file_size(zip);
    r.read = zip_read;
    _snprintf(name, sizeof(name) - 1, "%s/default.xex", s_folder);
    name[sizeof(name) - 1] = 0;
    if (hds_zip_find(&r, name, &e))
    {
        fclose(in);
        return "no default.xex in the release";
    }
    o = fopen(out, "wb");
    if (!o)
    {
        fclose(in);
        return "cannot write to game:\\update";
    }
    st = hds_zip_extract_stream(&r, &e, zip_write, zip_progress, o);
    fclose(o);
    fclose(in);
    if (st)
    {
        DeleteFileA(out);
        return "the release cannot be unpacked";
    }
    return 0;
}

static DWORD WINAPI install_thread(LPVOID)
{
    char zip[96], hex[65], err[128];
    const char *why;
    int r;
    _snprintf(zip, sizeof(zip) - 1, UPDATE_DIR "\\%s-%s.zip", s_folder, s_latest);
    zip[sizeof(zip) - 1] = 0;
    // The folder: a download of this version left by an earlier try is resumed.
    CreateDirectoryA(UPDATE_DIR, NULL);
    DeleteFileA(NEW_XEX);
    if (!s_dry && !file_exists(INSTALL_XEX)) return fail("game:\\default.xex not found: the running copy has another name");

    set_stage(UPDATE_DOWNLOAD, s_size);
    HDS_INFO("[update] downloading %s (%u bytes)%s", s_url, s_size, s_dry ? " (dry run)" : "");
    r = NetDownload(s_url, zip, s_size, net_progress, NULL);
    if (r < 0 || s_cancel)
    {
        InterlockedExchange(&s_stage, UPDATE_CANCELLED);   // the part downloaded stays for the next try
        return 0;
    }
    if (r == 0) return fail("the download failed");
    if (file_size(zip) != s_size)
    {
        DeleteFileA(zip);
        return fail("the download has the wrong size");
    }

    set_stage(UPDATE_VERIFY, s_size);
    if (NetSha256File(zip, hex, net_progress, NULL) != 1) return fail("cannot read the download");
    if (strcmp(hex, s_sha))
    {
        HDS_ERROR("[update] SHA-256 %s, expected %s", hex, s_sha);
        DeleteFileA(zip);
        return fail("the download is damaged (SHA-256)");
    }

    set_stage(UPDATE_EXTRACT, s_size);
    why = unpack_xex(zip, NEW_XEX);
    if (why) return fail(why);
    if (!looks_like_xex(NEW_XEX))
    {
        DeleteFileA(NEW_XEX);
        return fail("the release's default.xex is not an Xbox 360 program");
    }

    set_stage(UPDATE_INSTALL, 0);
    if (s_dry)
    {
        HDS_INFO("[update] dry run: %s %s downloaded, checked and unpacked (%u bytes of xex); nothing replaced", s_folder,
                 s_latest, (u32)file_size(NEW_XEX));
        DeleteFileA(NEW_XEX);
        DeleteFileA(zip);
        RemoveDirectoryA(UPDATE_DIR);
        InterlockedExchange(&s_stage, UPDATE_DONE);
        return 0;
    }
    // The swap: only default.xex changes.
    DeleteFileA(PREVIOUS_XEX);
    if (!MoveFileA(INSTALL_XEX, PREVIOUS_XEX))
    {
        _snprintf(err, sizeof(err) - 1, "cannot set the running default.xex aside (error %lu)", GetLastError());
        err[sizeof(err) - 1] = 0;
        DeleteFileA(NEW_XEX);
        return fail(err);
    }
    if (!MoveFileA(NEW_XEX, INSTALL_XEX))
    {
        _snprintf(err, sizeof(err) - 1, "cannot put the new default.xex in place (error %lu)", GetLastError());
        err[sizeof(err) - 1] = 0;
        MoveFileA(PREVIOUS_XEX, INSTALL_XEX);
        DeleteFileA(NEW_XEX);
        return fail(err);
    }
    DeleteFileA(zip);
    RemoveDirectoryA(UPDATE_DIR);
    HDS_INFO("[update] HarissaDS %s installed (the previous version kept as default_previous.xex)", s_latest);
    InterlockedExchange(&s_stage, UPDATE_DONE);
    return 0;
}

void UpdateInstallStart(void)
{
    if (!s_installable) return;
    if (s_install)
    {
        // another try after a cancel or a failure (the thread has ended); never while one runs
        if (s_stage != UPDATE_CANCELLED && s_stage != UPDATE_FAILED) return;
        WaitForSingleObject(s_install, INFINITE);
        CloseHandle(s_install);
        s_install = 0;
    }
    s_cancel = 0;
    s_error[0] = 0;
    set_stage(UPDATE_DOWNLOAD, s_size);
    s_install = CreateThread(NULL, 256 * 1024, install_thread, NULL, CREATE_SUSPENDED, NULL);
    if (!s_install)
    {
        fail("cannot start the installer");
        return;
    }
    XSetThreadProcessor(s_install, 3);
    ResumeThread(s_install);
}

void UpdateInstallState(UpdateProgress *p)
{
    p->stage = (int)s_stage;
    p->done = s_done;
    p->total = s_total;
    strncpy(p->error, s_error, sizeof(p->error) - 1);
    p->error[sizeof(p->error) - 1] = 0;
}

void UpdateInstallCancel(void)
{
    InterlockedExchange(&s_cancel, 1);
}

void UpdateRestart(void)
{
    HDS_INFO("[update] restarting into %s", INSTALL_XEX);
    XLaunchNewImage(INSTALL_XEX, 0);
}
