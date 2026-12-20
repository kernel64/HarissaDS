// HarissaDS - one console's end of a link to another console (docs/WIRELESS_PLAN.md phase 2). It is the HdsAir carrier the
// Wi-Fi unit talks to, over an ordered, reliable byte stream (TCP between consoles, a simulated network in tests): frames,
// replies and what each console says about itself (its air time, whether it follows the other) travel through it in order.
//
// strict = 1 (tests): a console never takes a frame before the other has passed its moment, and while they have not joined,
// both start each DS frame together (hds_link_frame_end): two runs give the same results whatever the network does.
// strict = 0 (the player): consoles that have not joined run freely and frames come when they come; a console that waits
// for the other gives up after a few seconds without news (the other is gone), and a console that is paused says so.
//
// Two consoles do not start together: in loose mode the one with the higher MAC address keeps an offset that maps the
// other's air time onto its own (re-aligned while they have not joined, frozen while they have).
// Everything is called from the console's emulation thread; the stream's pump hands incoming bytes to hds_link_input.
#ifndef HDS_LINK_H
#define HDS_LINK_H
#include "hds_air.h"

#define HDS_LINK_VERSION 1
#define HDS_LINK_MSG_MAX 2400   // longest message on the stream (a frame with its header)

struct HdsLink;
struct HdsLinkIo
{
    void *user;
    // Sends one message whole, in order. 0, or -1: the link is broken.
    int (*write)(void *user, const u8 *p, u32 n);
    // Waits up to `ms` milliseconds for bytes from the other console and hands them to hds_link_input (ms 0: only what has
    // come). Returns 0, or -1: broken, or the player left the link.
    int (*pump)(void *user, int ms);
    // Wall-clock seconds (any origin).
    double (*clock)(void *user);
    // Optional (NULL): every frame this console sends / takes, for logs.
    void (*sent)(void *user, const HdsAirFrame *f);
    void (*taken)(void *user, const HdsAirFrame *f);
};
struct HdsLinkHello
{
    u8 mac[6];
    char name[24];   // the player's name (UTF-8, NUL-terminated)
    char game[16];   // the game's code and title
};
struct HdsLinkStats
{
    double waited, worstWait;   // wall-clock seconds spent waiting for the other, the longest wait
    u32 stalls;                 // waits longer than a DS frame
    u32 dropped;                // frames that came while this console's queue was full
    u32 messages[2];            // messages sent, received
};
// delay: air microseconds a frame takes before the other console may hear it (17000 in the tests).
HdsLink *hds_link_create(const HdsLinkIo *io, int strict, u64 delay, const HdsLinkHello *me);
void hds_link_destroy(HdsLink *k);
// The carrier, for hds_ds_set_air.
const HdsAir *hds_link_air(HdsLink *k);
// Bytes from the stream, in any pieces. Returns 0, or -1: a malformed message (the link is then broken).
int hds_link_input(HdsLink *k, const u8 *p, u32 n);
// 0 waiting for the other's hello, 1 linked, -1 broken (why: a short reason in English, for logs).
int hds_link_state(const HdsLink *k, const char **why);
const HdsLinkHello *hds_link_peer(const HdsLink *k);
// Frame `done` (count) finished. Strict mode: waits for the other as the rules say.
void hds_link_frame_end(HdsLink *k, long done);
// Loose mode: the player paused this console (or resumed it). While paused, call hds_link_idle once in a while.
void hds_link_pause(HdsLink *k, int paused);
void hds_link_idle(HdsLink *k);
// This console has finished (the other no longer waits for it).
void hds_link_finish(HdsLink *k);
void hds_link_stats(const HdsLink *k, HdsLinkStats *s);
// Loose mode: seconds without news from the other before it counts as gone (default 6).
void hds_link_set_timeout(HdsLink *k, double seconds);
#endif
