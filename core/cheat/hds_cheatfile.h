// HarissaDS - which file holds a game's cheats, and the named cheats in it.
#ifndef HDS_CHEATFILE_H
#define HDS_CHEATFILE_H

#include "hds_ards.h"

// How well a file name of the cheats folder names this game (0: not its file;
// the highest wins). Case and the extensions .txt / .cht do not matter, nor
// does a doubled one ("ACVE.txt.txt": Windows hides the last).
//   (.dct and .mch, other emulators' cheat files, count as .txt)
//   4 "<game code>.txt", 3 the game code otherwise, 2 the ROM's file name,
//   1 that name apart from punctuation and (...) / [...] tags.
int hds_cheat_file_rank(const char *name, const char *gameCode, const char *romFile);

#define HDS_CHEAT_NAME 56
struct HdsCheat
{
    char name[HDS_CHEAT_NAME];
    int first, count;   // code lines in the list
    int on;             // what the file says (1 in a file that does not say)
};

// A cheat file's bytes as a zero-terminated text (malloc'd, NULL without memory): UTF-16 with a byte
// order mark (Notepad's "Unicode") becomes UTF-8, a UTF-8 mark is dropped.
char *hds_cheat_text(const u8 *data, u32 n);

// Parses a cheat file: "XXXXXXXX YYYYYYYY" code lines (several codes may share
// a line) appended to `all`, any
// other non-empty line ("[Infinite lives]", "# Max money", "Moon jump") names
// the codes after it. Codes without a name get an empty one. A name without
// codes is dropped. DeSmuME's .dct lines ("AR 1 XXXXXXXXYYYYYYYY,... ;name")
// are read too, and melonDS's .mch ("CODE 1 name", then code lines) and RetroArch's .cht (cheatN_desc / _code /
// _enable, the codes joined with '+'): those three say which cheats are on. `text` may start with a UTF-8 byte order mark. Returns the
// number of cheats (at most max).
int hds_cheat_parse(const char *text, HdsArdsList *all, HdsCheat *out, int max);

#endif
