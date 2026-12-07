// HarissaDS - box art for the games list (Xbox 360), after HarissaCube's xb_art (same author), for DS
// game codes.
//
// Everything lives in game:\covers\:
//   <CODE>.png  a game's box from GameTDB (art.gametdb.com/ds/box/<region>/<CODE>.png, 240x216; else
//               ds/coverS/<region>/<CODE>.png, 128x115), kept as downloaded once it decodes
//   <CODE>.txt  what was found: a picture, none on the server (asked again only by "download all
//               covers"); nothing is written when the network failed (asked again 30 s later)
// A game is its 4-character game code (AMCE); the regions tried come from its 4th letter (E: US,
// P: EN then the European languages, J: JA...), then US / EN / JA, at most 8.
//
// A worker thread reads, decodes and, when allowed, downloads; the UI thread never waits for it. The
// list says which games it wants (the selection first, then its neighbours: those only from the files
// already there) and takes the results when they are ready.
#ifndef XB_ART_H
#define XB_ART_H

#include "../../core/common/hds_types.h"

// The size covers are decoded to at most (pixels).
#define ART_COVER_W 240
#define ART_COVER_H 216

struct ArtGame
{
    char key[128];       // the list's key (the ROM's file name)
    char id[8];          // "AMCE" ("": no box art)
};

struct ArtResult
{
    char key[128];
    u8 *cover;           // RGBA, w x h, or NULL (no picture for this game)
    int w, h;
};

struct ArtStatus
{
    int bulk;            // "download all covers" running
    int done, total;     // its progress
    int found;           // games with a picture after it so far
    int offline;         // the last attempt found no network
};

enum { ART_NOTE_NONE = -1, ART_NOTE_NO_NETWORK, ART_NOTE_DONE, ART_NOTE_DONE_LOST };

void ArtStart(void);
// Whether missing pictures may be downloaded (Settings "Download covers").
void ArtSetNetwork(int allowed);
// While a game runs: the worker finishes what it is doing and waits.
void ArtPause(int paused);
// The games the list shows, the selection first (up to 12): only the first one is downloaded when
// missing. Each game's result comes once until ArtForgetAll.
void ArtWant(const ArtGame *games, int count);
// The next result (1), to free with ArtResultFree.
int ArtTake(ArtResult *r);
void ArtResultFree(ArtResult *r);
// The list dropped a game's picture: sent again when wanted.
void ArtForget(const char *key);
// The list dropped its pictures: they are sent again when wanted.
void ArtForgetAll(void);
// Downloads what is missing for all these games, in the background (a run going on is left as it is).
void ArtBulkStart(const ArtGame *games, int count);
void ArtGetStatus(ArtStatus *s);
// A message for the user, once: ART_NOTE_*; *a / *b: found / total for the summaries.
int ArtTakeNote(int *a, int *b);

#endif
