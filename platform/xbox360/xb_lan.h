// HarissaDS - other Xbox consoles on the local network as wireless partners (docs/WIRELESS_PLAN.md phase 2).
// A worker thread starts the network, says every second by UDP broadcast that this console runs a game with wireless on
// (port 47470: version, MAC, name, game), listens for TCP connections (port 47471) and, when it hears a free console with
// a higher MAC address, connects to it. A connected socket waits for the emulation thread (xb_lan_take), which runs the
// link (core/ds/hds_link) on it itself. One partner at a time.
#ifndef XB_LAN_H
#define XB_LAN_H
#include "../../core/ds/hds_link.h"

// Starts the worker (once; the network may take a few seconds to come up).
void xb_lan_start(void);
// This console's wireless MAC address: Nintendo's 00:09:BF and three bytes from a hash of the console's Ethernet address,
// so every console has its own and keeps it. 0 while the network is not up (yet).
int xb_lan_mac(u8 *mac, int waitMs);
// A game runs (code + title for the others' lists) with this name, or none (game NULL): no announcements, no connections.
void xb_lan_game(const char *game, const char *name);
// Emulation thread: a link to another console once a TCP connection is up, else NULL. The link is loose (hds_link.h).
HdsLink *xb_lan_take(void);
// Emulation thread, before each DS frame (a wait for the other console longer than a second lets BACK leave the link).
void xb_lan_frame(void);
// Emulation thread: the link is over (broken or the game ended): closes it; back to looking for consoles.
void xb_lan_drop(HdsLink *k);
// What the link's network calls cost the emulation thread since the last call, as text (0: no link).
int xb_lan_cost(char *text, u32 size, int frames);
// Consoles heard in the last few seconds (for the Settings page): their names, up to `max`.
int xb_lan_peers(char names[][24], int max);
#endif
