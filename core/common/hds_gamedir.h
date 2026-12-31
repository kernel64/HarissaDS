// HarissaDS - the folder of one game inside saves\, states\ and screenshots\: "<Game Name> (<GAMECODE>)".
// The code at the end finds the folder again, so the user may change the name before it.
#ifndef HDS_GAMEDIR_H
#define HDS_GAMEDIR_H

#include "hds_types.h"

#define HDS_GAMEDIR_SIZE 43   // FATX: 42 characters at most

enum { HDS_FILES_SAVES, HDS_FILES_STATES, HDS_FILES_SHOTS, HDS_FILES_KINDS };

// 1: four letters / digits. The others (homebrew: "####", zeros) are shared by many programs and get no folder.
int hds_gamedir_code_ok(const char *code);

// The folder's name for a ROM: `rom` holds the header, and the banner at the offset its 68h says (as far as `size` goes).
// ASCII letters, digits, spaces and ' & ! - _ only: valid on FATX and FAT32, and no dot (see main.cpp, issue #20).
void hds_gamedir_name(const u8 *rom, u32 size, char out[HDS_GAMEDIR_SIZE]);

// 1: `dir` is the folder of the game `code` (it ends with "(<code>)", any case).
int hds_gamedir_match(const char *dir, const char *code);

// 1: `file`, found beside the folders (where versions up to 0.2.0 wrote), belongs to the game `code` and goes to its folder.
int hds_gamedir_owns(int kind, const char *file, const char *code);

#endif
