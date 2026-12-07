// HarissaDS - (from HarissaDC / Harissa64, same author) a newer release on GitHub: found once at
// start, then downloaded and installed if the player agrees.
#ifndef XB_UPDATE_H
#define XB_UPDATE_H

#include <stddef.h>

#include "../../core/common/hds_types.h"

// Checks only (ini updaterepo=OWNER/NAME, updatedry=1): the release source (default
// kernel64/HarissaDS; the zip's folder is NAME) and an install that stops before the swap
// (download, SHA-256, unpacking checked; nothing replaced).
void UpdateSetSource(const char *repo);
void UpdateSetDryRun(int on);
int UpdateDryRun(void);

// Starts the check (first call only): a thread asks GitHub for the latest release (the newest one
// that is not a pre-release, however many came after the running version) and compares it with
// `current` (HDS_VERSION_STRING; "0.1.0-dev" counts as 0.1.0).
void UpdateCheckStart(const char *current);

// 1 (once) when the check found a newer release: its version ("0.2.0") goes to `version`, and
// `installable` says whether it can be installed from here (its zip and that zip's SHA-256 known;
// else only the news is shown).
int UpdateCheckTake(char *version, size_t size, int *installable);

// Installing the release the check found, on a worker thread. Only game:\default.xex changes (the
// old one kept as default_previous.xex). Saves, states, settings, ROMs, box art, cheats and BIOS
// files are never touched. The download goes to game:\update (deleted at the end). An install whose
// xex has another name than default.xex (a developer's copy) is refused before anything is
// downloaded.
enum
{
    UPDATE_IDLE,
    UPDATE_DOWNLOAD,   // done/total: bytes
    UPDATE_VERIFY,     // done/total: bytes hashed
    UPDATE_EXTRACT,    // done/total: bytes unpacked
    UPDATE_INSTALL,
    UPDATE_DONE,       // installed: restart into game:\default.xex (dry run: nothing replaced)
    UPDATE_FAILED,     // nothing changed in the install; `error` says why (English, for the log)
    UPDATE_CANCELLED
};
struct UpdateProgress
{
    int stage;
    u64 done, total;
    char error[128];
};
void UpdateInstallStart(void);
void UpdateInstallState(UpdateProgress *p);
// Stops the download (the install itself is not interrupted once begun).
void UpdateInstallCancel(void);
// Starts the installed version (does not return when it works).
void UpdateRestart(void);

#endif
