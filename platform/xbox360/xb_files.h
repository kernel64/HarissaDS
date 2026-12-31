// HarissaDS - where the player's own files are, and the move of those written by versions up to 0.2.0.
//
//   system\       settings, controls, shader cache, microphone module, default_previous.xex
//   logs\         harissads.log (and what the diagnostic ini options write)
//   saves\, states\, screenshots\   one folder per game: "<Game Name> (<GAMECODE>)" (hds_gamedir.h)
//
// One rule makes the move safe: a file still at its old place is the one used. It is newer than the one in the folder
// (this version only writes there when the folder cannot be used), so it takes that one's place, which goes to
// the folder's old\. A file that cannot be moved stays where it is and the game goes on with it.
// (Also compiled on the PC by its unit test.)
#ifndef XB_FILES_H
#define XB_FILES_H

#include "../../core/common/hds_gamedir.h"

#define XB_PATH 160   // room for any path made here

void xb_files_root(const char *root);   // "game:\" unless a test says otherwise

// The log's path (logs\ created).
void xb_files_log(char *out, int size);
// Moves what older versions left beside default.xex. Before the settings are read.
void xb_files_tidy(void);
// The path of a file of ours (harissads_settings.ini...): system\, or the old place while it is still there.
void xb_files_system(const char *name, char *out, int size);

// The game that runs: `code` and its folder's name if it has none yet. Moves its files.
void xb_files_game(const char *code, const char *dirName);
// The path of `file` of that game. write: its folder is created.
void xb_files_path(int kind, const char *file, int write, char *out, int size);

// Every game of the list at once, in the games list's start. Saves that need save_setup's repairs wait for their game.
typedef struct XbFilesGame { const char *code, *dirName; } XbFilesGame;
int xb_files_sort(const XbFilesGame *g, int n, void (*progress)(int done, int total));   // files moved

#endif
