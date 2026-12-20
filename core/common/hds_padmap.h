// Controller mapping of the player: which physical controls (Xbox 360 pad
// buttons, triggers and stick directions, the "sources") drive which DS keys
// and which player actions (menu, quick save, fast forward ...).
//
// Portable (no platform headers): the player turns its pad state into a
// source mask, hds_padmap_step gives the DS keys and the actions for the
// frame. Profiles are text, one "key=value" per line:
//   a=B             DS A on the pad's B button
//   up=DUP|LSUP     two alternatives (D-pad up, or left stick up)
//   qsave=BACK+RB   a chord: BACK held, then RB
//   turbo=a,b       auto-fire on DS A and B
//   turborate=4     frames on, then frames off
//   cursor=right    the stick that moves the stylus (right, left, none)
//   cursorspeed=5   1-10
//   tap1pos=128,96  the point tap action 1 touches (tap1= is its binding)
// Unknown keys are ignored; a missing key keeps its value.
//
// Chords: while a chord's two sources are held, single bindings on those
// sources do nothing (BACK+RB saves, RB does not reach the game). Actions
// with the "on release" kind (the menu) act when their control is let go,
// only if no chord used it meanwhile; while such a control is held no DS
// key reaches the game.
#ifndef HDS_PADMAP_H
#define HDS_PADMAP_H

#include "hds_types.h"

// Sources: bit (1 << n) of the source mask. 0 = none.
enum
{
    HDS_PAD_NONE = 0,
    HDS_PAD_A, HDS_PAD_B, HDS_PAD_X, HDS_PAD_Y,
    HDS_PAD_LB, HDS_PAD_RB, HDS_PAD_LT, HDS_PAD_RT,
    HDS_PAD_START, HDS_PAD_BACK, HDS_PAD_L3, HDS_PAD_R3,
    HDS_PAD_DUP, HDS_PAD_DDOWN, HDS_PAD_DLEFT, HDS_PAD_DRIGHT,
    HDS_PAD_LSUP, HDS_PAD_LSDOWN, HDS_PAD_LSLEFT, HDS_PAD_LSRIGHT,
    HDS_PAD_RSUP, HDS_PAD_RSDOWN, HDS_PAD_RSLEFT, HDS_PAD_RSRIGHT,
    HDS_PAD_COUNT
};

// Actions. The first HDS_ACT_DS_COUNT are DS inputs (keys in HDS_KEY_* order
// of their bits, see hds_padmap_key_bit), then the player's.
enum
{
    HDS_ACT_A, HDS_ACT_B, HDS_ACT_X, HDS_ACT_Y, HDS_ACT_L, HDS_ACT_R,
    HDS_ACT_START, HDS_ACT_SELECT, HDS_ACT_UP, HDS_ACT_DOWN, HDS_ACT_LEFT, HDS_ACT_RIGHT,
    HDS_ACT_MIC,
    HDS_ACT_DS_COUNT,
    HDS_ACT_TOUCH = HDS_ACT_DS_COUNT,   // the stylus down at the cursor
    HDS_ACT_MENU,          // on release
    HDS_ACT_FFWD,          // fast forward on / off
    HDS_ACT_FFWD_HOLD,     // fast forward while held
    HDS_ACT_QSAVE, HDS_ACT_QLOAD,
    HDS_ACT_SWAP,          // swap the screens
    HDS_ACT_LAYOUT,        // next screen layout
    HDS_ACT_SHOT,          // screenshot
    HDS_ACT_REWIND,        // while held
    HDS_ACT_PAUSE,         // pause on / off
    HDS_ACT_STEP,          // one frame while paused
    HDS_ACT_SLOWMO,        // slow motion on / off
    HDS_ACT_LID,           // close / open the lid
    HDS_ACT_TAP1, HDS_ACT_TAP2, HDS_ACT_TAP3, HDS_ACT_TAP4,   // the stylus at a stored point while held
    HDS_ACT_TALK,          // the real microphone heard only while held (Settings: activation "While Talk is held")
    HDS_ACT_QUIT,
    HDS_ACT_COUNT
};

#define HDS_PADMAP_ALTS 2   // alternative bindings per action
#define HDS_PADMAP_TAPS 4

enum { HDS_CURSOR_RIGHT, HDS_CURSOR_LEFT, HDS_CURSOR_NONE };

struct HdsPadChord
{
    u8 a, b;   // sources; b = 0 for a single control; a = 0: unbound
};

struct HdsPadMap
{
    HdsPadChord bind[HDS_ACT_COUNT][HDS_PADMAP_ALTS];
    u32 turbo;          // bit n: auto-fire on DS action n
    int turboRate;      // frames on, then as many off (1-30)
    int cursor;         // HDS_CURSOR_*
    int cursorSpeed;    // 1-10
    int tapX[HDS_PADMAP_TAPS], tapY[HDS_PADMAP_TAPS];
};

// Per-frame tracking (zero it, or hds_padmap_reset, when input starts again).
struct HdsPadState
{
    u32 prevHeld;           // sources held last frame
    u64 prevActive;         // actions active last frame
    u64 spoiled;            // on-release actions whose control a chord used
    u32 frame;              // turbo phase
};

struct HdsPadOut
{
    u16 keys;       // HDS_KEY_* bits (with HDS_KEY_MIC)
    u64 active;     // actions active this frame (bit = action)
    u64 pressed;    // actions that became active this frame, and on-release actions that fire
};

// Presets: by position (pad A = DS B, as on the DS's layout) or by label (A = A).
void hds_padmap_default(HdsPadMap *m, int byLabel);
void hds_padmap_reset(HdsPadState *s);
// After a menu or a pause in input: what is held now acts only once let go and pressed again
// (the BACK that closed the menu does not open it again on release).
void hds_padmap_resume(HdsPadState *s);
// held: source mask (1 << HDS_PAD_*).
void hds_padmap_step(const HdsPadMap *m, HdsPadState *s, u32 held, HdsPadOut *out);

// Profile text: applies every recognised line of text (len bytes) to m.
// Returns the number of lines applied.
int hds_padmap_parse(HdsPadMap *m, const char *text, u32 len);
// Writes the whole map; returns the length (out terminated; truncated to size - 1).
int hds_padmap_format(const HdsPadMap *m, char *out, int size);

// Names.
const char *hds_padmap_source_name(int src);    // profile token: "A", "LSUP" ...
const char *hds_padmap_source_label(int src);   // for people: "A", "Left stick up" ...
const char *hds_padmap_action_key(int act);     // profile key: "a", "qsave" ...
const char *hds_padmap_action_label(int act);   // for people: "DS A", "Quick save" ...
// "LB + RB", "D-pad up, Left stick up", "None" (out terminated).
void hds_padmap_binding_label(const HdsPadMap *m, int act, char *out, int size);
u16 hds_padmap_key_bit(int act);                // the HDS_KEY_* bit of a DS action (0 otherwise)
int hds_padmap_on_release(int act);             // 1 for the menu

#endif
